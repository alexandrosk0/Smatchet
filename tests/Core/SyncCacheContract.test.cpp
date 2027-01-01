// SyncCacheContract — the executable spec for ISyncCache (ADR-0020, plan ilocalcache-seam #3).
//
// Authored against the REAL LocalCacheManager(":memory:") first (it passes by definition — it IS
// the contract). `FakeSyncCache` is appended as a second TEST_CASE_TEMPLATE type so the identical
// assertions run against both impls; the fake is then built until this suite is green, which is
// the per-method fake-fidelity gate. Every one of the 37 ISyncCache methods is touched here.
//
// This TU is SQLite-by-design (real-LCM half) — on the construction/direct-include purity gate's
// named-exemption allow-list.

#include "ISyncCache.h"
#include "LocalCacheManager.h"

#include "../support/FakeSyncCache.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

struct RealCacheMaker {
    static std::unique_ptr<ISyncCache> Make() { return std::make_unique<LocalCacheManager>(":memory:"); }
};

// The fake is the second contract subject — identical assertions run against both, so
// the fake cannot silently diverge from the production cache (the fidelity gate, grill Q3).
struct FakeCacheMaker {
    static std::unique_ptr<ISyncCache> Make() { return std::make_unique<smatchet_tests::FakeSyncCache>(); }
};

// A row's creation time has whole seconds: waits until "now" is a later one, so a copy that took the time anew shows.
void WaitForLaterSecond(std::int64_t epochSec) {
    while (static_cast<std::int64_t>(std::time(nullptr)) <= epochSec) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

CachedTicket MakeTicket(const std::string& id, const std::string& summary) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = summary;
    return t;
}

std::vector<std::string> SortedIds(const std::vector<CachedTicket>& v) {
    std::vector<std::string> ids;
    ids.reserve(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        ids.push_back(v[i].id);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

} // namespace

// --- Tickets: backend-key namespacing + GetAllTickets set-equality + Try/Delete round-trip ---
TEST_CASE_TEMPLATE("ISyncCache: ticket storage is backend-key namespaced; GetAllTickets is a set", M, RealCacheMaker,
                   FakeCacheMaker) {
    auto c = M::Make();
    c->SaveTicket("Jira", MakeTicket("PROJ-1", "a"));
    c->SaveTickets("Jira", {MakeTicket("PROJ-2", "b"), MakeTicket("PROJ-3", "c")});
    c->SaveTicket("GitHub", MakeTicket("o/r#9", "z"));

    // Namespacing: a key sees only its own rows.
    CHECK(SortedIds(c->GetAllTickets("Jira")) == std::vector<std::string>{"PROJ-1", "PROJ-2", "PROJ-3"});
    CHECK(c->GetAllTickets("GitHub").size() == 1u);

    // GetAllTicketIds matches GetAllTickets (as a set).
    std::vector<std::string> ids = c->GetAllTicketIds("Jira");
    std::sort(ids.begin(), ids.end());
    CHECK(ids == std::vector<std::string>{"PROJ-1", "PROJ-2", "PROJ-3"});

    // TryGetTicket round-trips field values; misses return false.
    CachedTicket out;
    REQUIRE(c->TryGetTicket("Jira", "PROJ-2", out));
    CHECK(out.GetFieldValue("summary") == "b");
    CHECK_FALSE(c->TryGetTicket("Jira", "o/r#9", out)); // wrong namespace
    CHECK_FALSE(c->TryGetTicket("GitHub", "PROJ-2", out));

    c->DeleteTicket("Jira", "PROJ-2");
    CHECK(c->GetAllTickets("Jira").size() == 2u);
    CHECK_FALSE(c->TryGetTicket("Jira", "PROJ-2", out));
}

// --- Pending creates: FIFO load order + per-row backend-key capture (the #1081 latch) ---
TEST_CASE_TEMPLATE("ISyncCache: LoadPendingCreates is FIFO by enqueue id and carries the per-row backend key", M,
                   RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t id1 = c->EnqueuePendingCreate("Jira", "p1");
    const std::int64_t id2 = c->EnqueuePendingCreate("Jira", "p2");
    const std::int64_t id3 = c->EnqueuePendingCreate("GitHub", "p3");
    CHECK(id1 < id2);
    CHECK(id2 < id3);

    std::vector<PendingCreate> rows = c->LoadPendingCreates();
    REQUIRE(rows.size() == 3u);
    // FIFO: rows arrive in ascending enqueue id, NOT grouped by key.
    CHECK(rows[0].Id == id1);
    CHECK(rows[1].Id == id2);
    CHECK(rows[2].Id == id3);
    CHECK(rows[0].Payload == "p1");
    // Per-row backend key captured at enqueue — never a global/replay-time re-read.
    CHECK(rows[0].BackendKey == "Jira");
    CHECK(rows[2].BackendKey == "GitHub");

    // UpdatePendingCreate bumps attempts + last error; UpdatePendingCreatePayload rewrites payload.
    c->UpdatePendingCreate(id1, 2, "boom");
    c->UpdatePendingCreatePayload(id2, "p2-rewritten");
    rows = c->LoadPendingCreates();
    CHECK(rows[0].Attempts == 2);
    CHECK(rows[0].LastError == "boom");
    CHECK(rows[1].Payload == "p2-rewritten");

    c->DeletePendingCreate(id3);
    CHECK(c->LoadPendingCreates().size() == 2u);
}

// --- Pending creates: the claim a send takes first (#2892) ---
TEST_CASE_TEMPLATE("ISyncCache: a pending create is claimed once, and only a release makes it claimable again", M,
                   RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t id = c->EnqueuePendingCreate("Jira", "p");
    CHECK(c->LoadPendingCreates()[0].ClaimedAtEpochSec == 0);
    CHECK_FALSE(c->LoadPendingCreates()[0].ClaimIsOwn);
    CHECK(c->ClaimPendingCreate(id));
    CHECK_FALSE(c->ClaimPendingCreate(id));
    CHECK_FALSE(c->ClaimPendingCreate(id + 100)); // no such row

    c->UpdatePendingCreate(id, 1, "still claimed");
    std::vector<PendingCreate> rows = c->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].ClaimedAtEpochSec > 0);
    CHECK(rows[0].ClaimIsOwn);

    c->ReleasePendingCreate(id, 2, "refused");
    rows = c->LoadPendingCreates();
    CHECK(rows[0].ClaimedAtEpochSec == 0);
    CHECK_FALSE(rows[0].ClaimIsOwn);
    CHECK(rows[0].Attempts == 2);
    CHECK(rows[0].LastError == "refused");
    CHECK(c->ClaimPendingCreate(id));

    // A restored row is a new one: nobody has claimed it.
    c->ArchivePendingCreate(id, "ambiguous_create", "");
    REQUIRE(c->RestoreDeadPendingCreate(id));
    CHECK(c->LoadPendingCreates()[0].ClaimedAtEpochSec == 0);
}

// --- Dead-letter creates: archive → newest-first load → restore (key preserved, attempts reset) ---
TEST_CASE_TEMPLATE("ISyncCache: create dead-letters load newest-first; restore re-queues under the same key", M,
                   RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t a = c->EnqueuePendingCreate("Jira", "pa");
    const std::int64_t b = c->EnqueuePendingCreate("Jira", "pb");
    c->ArchivePendingCreate(a, "cap", "err-a");
    c->ArchivePendingCreate(b, "cap", "err-b");
    CHECK(c->LoadPendingCreates().empty()); // archived rows leave the active queue
    CHECK(c->GetDeadPendingCreateCount() == 2u);

    std::vector<DeadPendingCreate> dead = c->LoadDeadPendingCreates();
    REQUIRE(dead.size() == 2u);
    CHECK(dead[0].OriginalId == b); // newest-archived first (archived_at DESC, dead_id DESC)
    CHECK(dead[1].OriginalId == a);
    CHECK(dead[0].BackendKey == "Jira");

    // Restore the latest dead row for original `a` → back in the active queue, attempts reset, key kept.
    REQUIRE(c->RestoreDeadPendingCreate(a));
    std::vector<PendingCreate> active = c->LoadPendingCreates();
    REQUIRE(active.size() == 1u);
    CHECK(active[0].Attempts == 0);
    CHECK(active[0].BackendKey == "Jira");
    CHECK(c->GetDeadPendingCreateCount() == 1u);

    // Discard the remaining dead row.
    c->DeleteDeadPendingCreates({dead[0].DeadId});
    CHECK(c->GetDeadPendingCreateCount() == 0u);
}

TEST_CASE_TEMPLATE("ISyncCache: failed rows are deleted together, an unknown id is skipped (#2985)", M, RealCacheMaker,
                   FakeCacheMaker) {
    auto c = M::Make();
    for (int i = 0; i < 3; ++i) {
        c->ArchivePendingCreate(c->EnqueuePendingCreate("Jira", "{}"), "retry_cap", "err");
        c->ArchivePendingFieldEdit(c->EnqueuePendingFieldEdit("Jira", "PROJ-1", "summary", "{}"), "retry_cap", "err");
    }
    const std::vector<DeadPendingCreate> creates = c->LoadDeadPendingCreates();
    const std::vector<DeadPendingFieldEdit> edits = c->LoadDeadPendingFieldEdits();
    REQUIRE(creates.size() == 3u);
    REQUIRE(edits.size() == 3u);
    CHECK(c->DeleteDeadPendingCreates({creates[0].DeadId, 987654, creates[2].DeadId}) ==
          std::vector<std::int64_t>{creates[0].DeadId, creates[2].DeadId}); // the ids that had a row
    c->DeleteDeadPendingFieldEdits({edits[1].DeadId, edits[2].DeadId});
    REQUIRE(c->LoadDeadPendingCreates().size() == 1u);
    CHECK(c->LoadDeadPendingCreates().front().DeadId == creates[1].DeadId);
    REQUIRE(c->LoadDeadPendingFieldEdits().size() == 1u);
    CHECK(c->LoadDeadPendingFieldEdits().front().DeadId == edits[0].DeadId);
}

// --- Pending field edits: FIFO + key + conflict mark/resolve + dead-letter restore ---
TEST_CASE_TEMPLATE("ISyncCache: field-edit queue FIFO, conflict mark/resolve, and dead-letter restore", M,
                   RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t e1 = c->EnqueuePendingFieldEdit("Jira", "PROJ-1", "summary", "{\"summary\":\"v1\"}");
    const std::int64_t e2 = c->EnqueuePendingFieldEdit("GitHub", "o/r#2", "title", "{\"title\":\"v2\"}");
    CHECK(e1 < e2);

    std::vector<PendingFieldEditRecord> rows = c->LoadPendingFieldEdits();
    REQUIRE(rows.size() == 2u);
    CHECK(rows[0].Id == e1); // FIFO
    CHECK(rows[0].BackendKey == "Jira");
    CHECK(rows[0].IssueKey == "PROJ-1");
    CHECK(rows[1].BackendKey == "GitHub");

    c->UpdatePendingFieldEdit(e1, 1, "retry");
    c->MarkFieldEditConflict(e1, "{\"kind\":\"scalar\"}");
    rows = c->LoadPendingFieldEdits();
    CHECK(rows[0].Attempts == 1);
    CHECK(rows[0].HasMergeConflict);
    CHECK(rows[0].ConflictContextJson == "{\"kind\":\"scalar\"}");

    // Resolve clears the conflict flag and replaces the payload.
    c->ResolveFieldEditConflict(e1, "{\"summary\":\"resolved\"}");
    rows = c->LoadPendingFieldEdits();
    CHECK_FALSE(rows[0].HasMergeConflict);
    CHECK(rows[0].FieldsPayloadJson == "{\"summary\":\"resolved\"}");

    // Archive → dead-letter twin → restore round-trip.
    c->ArchivePendingFieldEdit(e2, "cap", "err");
    std::vector<DeadPendingFieldEdit> dead = c->LoadDeadPendingFieldEdits();
    REQUIRE(dead.size() == 1u);
    CHECK(dead[0].OriginalId == e2);
    CHECK(dead[0].BackendKey == "GitHub");
    REQUIRE(c->RestoreDeadPendingFieldEdit(e2));
    CHECK(c->LoadDeadPendingFieldEdits().empty());

    c->DeletePendingFieldEdit(e1);
    CHECK(c->LoadPendingFieldEdits().size() == 1u); // only the restored e2 remains
}

// --- Meta flags: set-once idempotent membership ---
TEST_CASE_TEMPLATE("ISyncCache: cache-meta flags are idempotent set-membership", M, RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    CHECK_FALSE(c->HasCacheMetaFlag("migrated"));
    c->SetCacheMetaFlag("migrated");
    c->SetCacheMetaFlag("migrated"); // idempotent — no throw, still set
    CHECK(c->HasCacheMetaFlag("migrated"));
    CHECK_FALSE(c->HasCacheMetaFlag("other"));
}

// --- Archive field mapping + fresh-create restore scrub ------------------------------------
TEST_CASE_TEMPLATE("ISyncCache: archive maps terminal fields; restore scrubs a fresh-create payload", M, RealCacheMaker,
                   FakeCacheMaker) {
    auto c = M::Make();
    // last_error: terminalError wins when non-empty, else the row's own LastError survives.
    const std::int64_t a = c->EnqueuePendingCreate("Jira", "not-json");
    c->UpdatePendingCreate(a, 3, "row-error");
    c->ArchivePendingCreate(a, "cap", "");
    const std::int64_t b = c->EnqueuePendingCreate("Jira", "{\"fields\":{\"issuekey\":\"PROJ-9\"}}");
    c->ArchivePendingCreate(b, "rejected", "terminal-error");
    std::vector<DeadPendingCreate> dead = c->LoadDeadPendingCreates();
    REQUIRE(dead.size() == 2u);
    CHECK(dead[0].OriginalId == b); // newest-first
    CHECK(dead[0].TerminalReason == "rejected");
    CHECK(dead[0].LastError == "terminal-error");
    CHECK(dead[1].TerminalReason == "cap");
    CHECK(dead[1].LastError == "row-error");
    CHECK(dead[1].Attempts == 3);

    // Restore scrubs a new issue's stray key field (production IssueDraftHelpers::ScrubFreshCreatePayload)...
    REQUIRE(c->RestoreDeadPendingCreate(b));
    std::vector<PendingCreate> active = c->LoadPendingCreates();
    REQUIRE(active.size() == 1u);
    CHECK(active[0].Payload.find("PROJ-9") == std::string::npos);
    // ...an update keeps the key of the issue it is for (#2938)...
    const std::string update = "{\"existingIssueKey\":\"PROJ-9\",\"fields\":{\"summary\":\"s\"}}";
    const std::int64_t u = c->EnqueuePendingCreate("Jira", update);
    c->ArchivePendingCreate(u, "cap", "");
    REQUIRE(c->RestoreDeadPendingCreate(u));
    active = c->LoadPendingCreates();
    REQUIRE(active.size() == 2u);
    CHECK(active[1].Payload == update);
    c->DeletePendingCreate(active[1].Id);
    // ...and an unparseable payload restores verbatim (the replay tick dead-letters garbage).
    REQUIRE(c->RestoreDeadPendingCreate(a));
    active = c->LoadPendingCreates();
    REQUIRE(active.size() == 2u);
    CHECK(active[1].Payload == "not-json");
}

// --- Dead-letter key + merge-bases round-trip (pinned against BOTH impls here; service-level
// siblings live in OfflineQueueBackendKey.test.cpp) -----------------------------------------
TEST_CASE_TEMPLATE("ISyncCache: dead-letter rows carry the key; restore re-queues under the original key with bases", M,
                   RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t createId = c->EnqueuePendingCreate("Plane", "{\"k\":1}");
    c->ArchivePendingCreate(createId, "max_attempts", "terminal");
    std::vector<DeadPendingCreate> deadCreates = c->LoadDeadPendingCreates();
    REQUIRE(deadCreates.size() == 1u);
    CHECK(deadCreates.front().BackendKey == "Plane");
    REQUIRE(c->RestoreDeadPendingCreate(createId));
    std::vector<PendingCreate> active = c->LoadPendingCreates();
    REQUIRE(active.size() == 1u);
    CHECK(active.front().BackendKey == "Plane"); // original key, NOT any focused context's key
    CHECK(active.front().Attempts == 0);

    const std::int64_t editId = c->EnqueuePendingFieldEdit("GitHub", "OWN/REPO#7", "summary", "{}", "rich base",
                                                           "scalar base", true, "account");
    c->ArchivePendingFieldEdit(editId, "replay_rejected", "terminal");
    std::vector<DeadPendingFieldEdit> deadEdits = c->LoadDeadPendingFieldEdits();
    REQUIRE(deadEdits.size() == 1u);
    CHECK(deadEdits.front().BackendKey == "GitHub");
    // Discard path: a second archived edit removed permanently via DeleteDeadPendingFieldEdit.
    const std::int64_t editId2 = c->EnqueuePendingFieldEdit("GitHub", "OWN/REPO#8", "title", "{}");
    c->ArchivePendingFieldEdit(editId2, "cap", "err");
    REQUIRE(c->LoadDeadPendingFieldEdits().size() == 2u);
    c->DeleteDeadPendingFieldEdits({c->LoadDeadPendingFieldEdits().front().DeadId}); // newest = editId2's
    REQUIRE(c->LoadDeadPendingFieldEdits().size() == 1u);

    REQUIRE(c->RestoreDeadPendingFieldEdit(editId));
    CHECK(c->LoadDeadPendingFieldEdits().empty());
    std::vector<PendingFieldEditRecord> activeEdits = c->LoadPendingFieldEdits();
    REQUIRE(activeEdits.size() == 1u);
    CHECK(activeEdits.front().BackendKey == "GitHub");
    CHECK(activeEdits.front().IssueKey == "OWN/REPO#7");
    CHECK(activeEdits.front().FieldId == "summary");
    CHECK(activeEdits.front().Attempts == 0);
    CHECK(activeEdits.front().OriginalRichValue == "rich base");
    CHECK(activeEdits.front().OriginalValue == "scalar base");
    CHECK(activeEdits.front().HasOriginalValue);
    CHECK(activeEdits.front().QueuedAccount == "account"); // else a restored edit could go to another account
}

// --- Resolve clears BOTH bases (production UPDATE column list; HasOriginalValue untouched) --
TEST_CASE_TEMPLATE("ISyncCache: ResolveFieldEditConflict clears flag, context, and both bases", M, RealCacheMaker,
                   FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t e =
        c->EnqueuePendingFieldEdit("Jira", "PROJ-1", "summary", "{}", "rich", "scalar", true, "account");
    c->MarkFieldEditConflict(e, "{\"kind\":\"scalar\"}");
    c->ResolveFieldEditConflict(e, "{\"summary\":\"r\"}");
    std::vector<PendingFieldEditRecord> rows = c->LoadPendingFieldEdits();
    REQUIRE(rows.size() == 1u);
    CHECK_FALSE(rows[0].HasMergeConflict);
    CHECK(rows[0].ConflictContextJson.empty());
    CHECK(rows[0].OriginalRichValue.empty());
    CHECK(rows[0].OriginalValue.empty());
    CHECK(rows[0].FieldsPayloadJson == "{\"summary\":\"r\"}");
    CHECK(rows[0].QueuedAccount == "account");
}

// --- Pending actions (comments / worklogs / watch; Quality Pillar 6) ---------------------------
TEST_CASE_TEMPLATE("ISyncCache: pending actions are FIFO, keep backend key and state, and update in place", M,
                   RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t a = c->EnqueuePendingAction("Jira", "comment_add", "PROJ-1", "{\"body\":\"a\"}", "pending");
    const std::int64_t b = c->EnqueuePendingAction("Plane", "comment_add", "P-2", "{\"body\":\"b\"}", "ambiguous");
    CHECK(b > a);
    std::vector<PendingActionRecord> rows = c->LoadPendingActions();
    REQUIRE(rows.size() == 2u);
    CHECK(rows[0].Id == a);
    CHECK(rows[0].BackendKey == "Jira");
    CHECK(rows[0].Kind == "comment_add");
    CHECK(rows[0].IssueKey == "PROJ-1");
    CHECK(rows[0].PayloadJson == "{\"body\":\"a\"}");
    CHECK(rows[0].State == "pending");
    CHECK(rows[0].Attempts == 0);
    CHECK(rows[0].CreatedAtEpochSec > 0);
    CHECK(rows[1].BackendKey == "Plane");
    CHECK(rows[1].State == "ambiguous");

    c->UpdatePendingAction(a, "sending", 2, "timeout");
    rows = c->LoadPendingActions();
    CHECK(rows[0].State == "sending");
    CHECK(rows[0].Attempts == 2);
    CHECK(rows[0].LastError == "timeout");

    c->DeletePendingAction(a);
    rows = c->LoadPendingActions();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Id == b);
}

TEST_CASE_TEMPLATE("ISyncCache: only a move to `sending` writes a claim, and a claim is taken over by the claim read",
                   M, RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t id = c->EnqueuePendingAction("Jira", "comment_add", "PROJ-1", "{}", "pending");
    CHECK(c->LoadPendingActions()[0].ClaimedAtEpochSec == 0);
    CHECK_FALSE(c->LoadPendingActions()[0].ClaimIsOwn);

    REQUIRE(c->TransitionPendingAction(id, "pending", "sending", 1, ""));
    PendingActionRecord row = c->LoadPendingActions()[0];
    CHECK(row.State == "sending");
    CHECK(row.ClaimedAtEpochSec > 0);
    CHECK(row.ClaimIsOwn);

    // A take-over names the claim it read: a stale read (another claim, or none) matches nothing.
    CHECK_FALSE(c->TakeOverPendingActionClaim(id, row.ClaimedAtEpochSec - 5000, 2, "stale"));
    CHECK(c->LoadPendingActions()[0].Attempts == 1);
    CHECK(c->TakeOverPendingActionClaim(id, row.ClaimedAtEpochSec, 2, "taken"));
    row = c->LoadPendingActions()[0];
    CHECK(row.State == "sending");
    CHECK(row.Attempts == 2);
    CHECK(row.LastError == "taken");
    CHECK(row.ClaimIsOwn);

    // Any other state releases the claim, and a row that is not `sending` cannot be taken over.
    c->UpdatePendingAction(id, "ambiguous", 2, "lost");
    row = c->LoadPendingActions()[0];
    CHECK(row.ClaimedAtEpochSec == 0);
    CHECK_FALSE(row.ClaimIsOwn);
    CHECK_FALSE(c->TakeOverPendingActionClaim(id, 0, 3, "x"));
    CHECK_FALSE(c->TakeOverPendingActionClaim(id + 99, 0, 3, "x")); // a row that is gone
}

TEST_CASE_TEMPLATE("ISyncCache: a dead pending action keeps its state and key; restore resumes from it", M,
                   RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t first = c->EnqueuePendingAction("Jira", "comment_add", "PROJ-1", "{\"body\":\"1\"}", "pending");
    const std::int64_t second =
        c->EnqueuePendingAction("GitHub", "comment_add", "o/r#3", "{\"body\":\"2\"}", "pending");
    c->UpdatePendingAction(first, "ambiguous", 4, "response lost");
    c->ArchivePendingAction(first, "max_attempts", std::string()); // keeps the row's last error
    c->ArchivePendingAction(second, "replay_rejected", "Issue is closed");
    CHECK(c->LoadPendingActions().empty());

    const std::vector<DeadPendingAction> dead = c->LoadDeadPendingActions();
    REQUIRE(dead.size() == 2u);
    CHECK(dead[0].Row.Id == second); // newest first
    CHECK(dead[0].TerminalReason == "replay_rejected");
    CHECK(dead[0].Row.LastError == "Issue is closed");
    CHECK(dead[0].Row.BackendKey == "GitHub");
    CHECK(dead[1].Row.Id == first);
    CHECK(dead[1].Row.State == "ambiguous");
    CHECK(dead[1].Row.Attempts == 4);
    CHECK(dead[1].Row.LastError == "response lost");
    CHECK(dead[1].Row.PayloadJson == "{\"body\":\"1\"}");
    CHECK(dead[1].ArchivedAtEpochSec > 0);

    CHECK(c->RestoreDeadPendingAction(first));
    CHECK_FALSE(c->RestoreDeadPendingAction(first)); // already restored
    const std::vector<PendingActionRecord> rows = c->LoadPendingActions();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].Id > second); // a new id, like AUTOINCREMENT
    CHECK(rows[0].BackendKey == "Jira");
    CHECK(rows[0].State == "ambiguous");
    CHECK(rows[0].Attempts == 0);
    CHECK(rows[0].IssueKey == "PROJ-1");

    c->DeleteDeadPendingAction(dead[0].DeadId);
    CHECK(c->LoadDeadPendingActions().empty());
}

TEST_CASE_TEMPLATE("ISyncCache: a pending-action transition applies only from the expected state", M, RealCacheMaker,
                   FakeCacheMaker) {
    auto c = M::Make();
    const std::int64_t id = c->EnqueuePendingAction("Jira", "comment_add", "PROJ-1", "{\"body\":\"1\"}", "pending");
    CHECK_FALSE(c->TransitionPendingAction(id, "needs_review", "pending", 0, std::string())); // wrong state
    std::vector<PendingActionRecord> rows = c->LoadPendingActions();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].State == "pending");

    CHECK(c->TransitionPendingAction(id, "pending", "sending", 2, "retrying"));
    rows = c->LoadPendingActions();
    CHECK(rows[0].State == "sending");
    CHECK(rows[0].Attempts == 2);
    CHECK(rows[0].LastError == "retrying");

    c->DeletePendingAction(id);
    CHECK_FALSE(c->TransitionPendingAction(id, "sending", "pending", 0, std::string())); // discarded
    CHECK(c->LoadPendingActions().empty());
}

TEST_CASE_TEMPLATE("ISyncCache: archiving a missing pending action throws", M, RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    CHECK_THROWS(c->ArchivePendingAction(12345, "replay_rejected", "x"));
    CHECK(c->LoadDeadPendingActions().empty());
}

// --- Delta-sync metadata: the tracker version each cached row was fetched at ---
namespace {
CachedTicket MetaRow(const std::string& id, const std::string& updated, const std::string& field,
                     const std::string& value) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["updated"] = updated;
    t.fieldValues[field] = value;
    return t;
}
TicketSyncMeta MetaOf(const std::string& updated, std::vector<std::string> fields) {
    TicketSyncMeta m;
    m.RemoteUpdated = updated;
    m.Fields = std::move(fields);
    m.SyncedAtEpochSec = 77;
    return m;
}
} // namespace

TEST_CASE_TEMPLATE("ISyncCache: sync meta is stored per backend key and goes with its ticket", M, RealCacheMaker,
                   FakeCacheMaker) {
    auto c = M::Make();
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", "T1", "summary", "a"), MetaRow("A-2", "T1", "summary", "b")},
                               {MetaOf("T1", {"summary", "updated"}), MetaOf("T2", {"summary", "updated"})});
    c->SaveTicketsWithSyncMeta("GitHub", {MetaRow("A-1", "G1", "summary", "g")}, {MetaOf("G1", {"summary"})});

    const auto jira = c->GetTicketSyncMeta("Jira");
    REQUIRE(jira.size() == 2u);
    CHECK(jira.at("A-1").RemoteUpdated == "T1");
    CHECK(jira.at("A-2").RemoteUpdated == "T2");
    CHECK(jira.at("A-1").Fields == std::vector<std::string>{"summary", "updated"});
    CHECK(jira.at("A-1").SyncedAtEpochSec == 77);
    CHECK(c->GetTicketSyncMeta("GitHub").size() == 1u);
    CHECK(c->GetTicketSyncMeta("Plane").empty());

    // The rows themselves were saved by the same call.
    CachedTicket out;
    REQUIRE(c->TryGetTicket("Jira", "A-2", out));
    CHECK(out.GetFieldValue("summary") == "b");

    // Deleting a ticket takes its meta with it; the batch delete does the same.
    c->DeleteTicket("Jira", "A-1");
    CHECK(c->GetTicketSyncMeta("Jira").count("A-1") == 0u);
    c->DeleteTickets("Jira", {"A-2"});
    CHECK(c->GetTicketSyncMeta("Jira").empty());
    CHECK(c->GetTicketSyncMeta("GitHub").size() == 1u); // another namespace is untouched
}

TEST_CASE_TEMPLATE("ISyncCache: a plain save or a save without a stamp drops the stored meta", M, RealCacheMaker,
                   FakeCacheMaker) {
    auto c = M::Make();
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", "T1", "summary", "a")}, {MetaOf("T1", {"summary"})});
    // A plain save rewrites the row without knowing its version: the stored meta no longer vouches for it.
    c->SaveTickets("Jira", {MetaRow("A-1", "T1", "summary", "edited")});
    CHECK(c->GetTicketSyncMeta("Jira").empty());
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", "T1", "summary", "a")}, {MetaOf("T1", {"summary"})});
    c->SaveTicket("Jira", MetaRow("A-1", "T1", "summary", "edited again"));
    CHECK(c->GetTicketSyncMeta("Jira").empty());
    // A save with an unknown version drops it too.
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", "T1", "summary", "a")}, {MetaOf("T1", {"summary"})});
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", "", "summary", "x")}, {TicketSyncMeta()});
    CHECK(c->GetTicketSyncMeta("Jira").empty());
}

TEST_CASE_TEMPLATE("ISyncCache: saving at the same version merges the columns; a newer version replaces them", M,
                   RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    // Pane A fetched {summary, updated}; pane B then fetches {labels, updated} of the SAME version.
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", "T1", "summary", "s")}, {MetaOf("T1", {"summary", "updated"})});
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", "T1", "labels", "l")}, {MetaOf("T1", {"labels", "updated"})});

    CachedTicket out;
    REQUIRE(c->TryGetTicket("Jira", "A-1", out));
    CHECK(out.GetFieldValue("summary") == "s"); // kept: pane A's column survives pane B's save
    CHECK(out.GetFieldValue("labels") == "l");
    CHECK(c->GetTicketSyncMeta("Jira").at("A-1").Fields == std::vector<std::string>{"labels", "summary", "updated"});

    // A newer version replaces the row outright (no stale columns carried over).
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", "T2", "labels", "l2")}, {MetaOf("T2", {"labels", "updated"})});
    REQUIRE(c->TryGetTicket("Jira", "A-1", out));
    CHECK(out.GetFieldValue("summary").empty());
    CHECK(out.GetFieldValue("labels") == "l2");
    CHECK(c->GetTicketSyncMeta("Jira").at("A-1").Fields == std::vector<std::string>{"labels", "updated"});
}

TEST_CASE_TEMPLATE("ISyncCache: an older version never overwrites a stored row unless overwriteOlder", M,
                   RealCacheMaker, FakeCacheMaker) {
    const std::string newer = "2024-05-02T10:00:00.000+0000";
    const std::string older = "2024-05-01T10:00:00.000+0000";
    auto c = M::Make();
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", newer, "summary", "new")}, {MetaOf(newer, {"summary"})});

    // A late save of an older version is skipped: row and meta stay.
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", older, "summary", "old")}, {MetaOf(older, {"summary"})});
    CachedTicket out;
    REQUIRE(c->TryGetTicket("Jira", "A-1", out));
    CHECK(out.GetFieldValue("summary") == "new");
    CHECK(c->GetTicketSyncMeta("Jira").at("A-1").RemoteUpdated == newer);

    // The Full-sync bypass replaces it anyway.
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", older, "summary", "old")}, {MetaOf(older, {"summary"})},
                               /*overwriteOlder=*/true);
    REQUIRE(c->TryGetTicket("Jira", "A-1", out));
    CHECK(out.GetFieldValue("summary") == "old");
    CHECK(c->GetTicketSyncMeta("Jira").at("A-1").RemoteUpdated == older);
}

TEST_CASE_TEMPLATE("ISyncCache: an equal version merges and a far-future stored stamp does not block", M,
                   RealCacheMaker, FakeCacheMaker) {
    const std::string stamp = "2024-05-01T10:00:00.000+0000";
    auto c = M::Make();
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", stamp, "summary", "s")}, {MetaOf(stamp, {"summary"})});
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-1", stamp, "labels", "l")}, {MetaOf(stamp, {"labels"})});
    CachedTicket out;
    REQUIRE(c->TryGetTicket("Jira", "A-1", out));
    CHECK(out.GetFieldValue("summary") == "s");
    CHECK(out.GetFieldValue("labels") == "l");

    // A stored stamp more than a day ahead of the clock is unknown, so an older-looking row still lands.
    const std::string future = "2999-01-01T00:00:00.000+0000";
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-2", future, "summary", "wedged")}, {MetaOf(future, {"summary"})});
    c->SaveTicketsWithSyncMeta("Jira", {MetaRow("A-2", stamp, "summary", "real")}, {MetaOf(stamp, {"summary"})});
    REQUIRE(c->TryGetTicket("Jira", "A-2", out));
    CHECK(out.GetFieldValue("summary") == "real");
    CHECK(c->GetTicketSyncMeta("Jira").at("A-2").RemoteUpdated == stamp);
}

TEST_CASE_TEMPLATE("ISyncCache: GetTicketsByIds returns the existing rows and skips the rest", M, RealCacheMaker,
                   FakeCacheMaker) {
    auto c = M::Make();
    c->SaveTickets("Jira", {MakeTicket("A-1", "a"), MakeTicket("A-2", "b"), MakeTicket("A-3", "c")});
    c->SaveTicket("GitHub", MakeTicket("A-9", "other namespace"));
    const std::vector<CachedTicket> rows = c->GetTicketsByIds("Jira", {"A-3", "A-1", "A-9", "NOPE-1"});
    CHECK(SortedIds(rows) == std::vector<std::string>{"A-1", "A-3"});
    CHECK(c->GetTicketsByIds("Jira", {}).empty());
}

TEST_CASE_TEMPLATE(
    "ISyncCache: GetTicketsByIds returns exactly the requested subset of a namespace larger than a chunk", M,
    RealCacheMaker, FakeCacheMaker) {
    auto c = M::Make();
    std::vector<CachedTicket> all;
    for (int i = 0; i < 400; ++i) {
        all.push_back(MakeTicket("A-" + std::to_string(i), "row " + std::to_string(i)));
    }
    c->SaveTickets("Jira", all);
    std::vector<std::string> want;
    for (int i = 0; i < 400; i += 2) { // 200 ids: more than one 150-id chunk
        want.push_back("A-" + std::to_string(i));
    }
    want.push_back("A-0"); // a repeat is returned once
    want.push_back("MISSING");
    std::vector<std::string> expected(want.begin(), want.end() - 2);
    std::sort(expected.begin(), expected.end());
    const std::vector<CachedTicket> rows = c->GetTicketsByIds("Jira", want);
    CHECK(SortedIds(rows) == expected);
}

// --- What an undo of a discarded queue row relies on: ids are never handed out twice, and archiving a row loses
// nothing but its place in the queue. ---
TEST_CASE_TEMPLATE("ISyncCache: a queue id is never reused after its row left", M, RealCacheMaker, FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    const std::int64_t create = cache->EnqueuePendingCreate("Jira", "{}");
    cache->ArchivePendingCreate(create, "gone", "");
    CHECK(cache->EnqueuePendingCreate("Jira", "{}") > create);
    const std::int64_t edit = cache->EnqueuePendingFieldEdit("Jira", "ABC-1", "summary", "{}");
    cache->DeletePendingFieldEdit(edit);
    CHECK(cache->EnqueuePendingFieldEdit("Jira", "ABC-1", "summary", "{}") > edit);
    const std::int64_t action = cache->EnqueuePendingAction("Jira", "comment_add", "ABC-1", "{}", "pending");
    cache->DeletePendingAction(action);
    CHECK(cache->EnqueuePendingAction("Jira", "comment_add", "ABC-1", "{}", "pending") > action);
}

TEST_CASE_TEMPLATE("ISyncCache: an archived row keeps its payload, attempts, creation time and state", M,
                   RealCacheMaker, FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    const std::string payload = "{\"ExistingIssueKey\":\"ABC-9\"}";
    const std::int64_t create = cache->EnqueuePendingCreate("Jira", payload);
    cache->UpdatePendingCreate(create, 3, "timeout");
    const std::int64_t createdAt = cache->LoadPendingCreates()[0].CreatedAtEpochSec;
    const std::int64_t action = cache->EnqueuePendingAction("Jira", "comment_add", "ABC-1", "{\"b\":1}", "pending");
    const std::int64_t actionCreatedAt = cache->LoadPendingActions()[0].CreatedAtEpochSec;
    WaitForLaterSecond(actionCreatedAt);
    cache->ArchivePendingCreate(create, "gone", "");
    const std::vector<DeadPendingCreate> creates = cache->LoadDeadPendingCreates();
    REQUIRE(creates.size() == 1);
    CHECK(creates[0].OriginalId == create);
    CHECK(creates[0].Payload == payload);
    CHECK(creates[0].Attempts == 3);
    CHECK(creates[0].LastError == "timeout");
    CHECK(creates[0].CreatedAtEpochSec == createdAt);

    cache->UpdatePendingAction(action, "ambiguous", 2, "lost");
    cache->ArchivePendingAction(action, "gone", "");
    const std::vector<DeadPendingAction> actions = cache->LoadDeadPendingActions();
    REQUIRE(actions.size() == 1);
    CHECK(actions[0].Row.Id == action);
    CHECK(actions[0].Row.State == "ambiguous");
    CHECK(actions[0].Row.Attempts == 2);
    CHECK(actions[0].Row.LastError == "lost");
    CHECK(actions[0].Row.PayloadJson == "{\"b\":1}");
    CHECK(actions[0].Row.CreatedAtEpochSec == actionCreatedAt);
}

// --- Discard with Undo: the row comes back as it was, in its place, and a send that settled it meanwhile wins. ---
TEST_CASE_TEMPLATE("ISyncCache: an undone discard is the same row in the same place", M, RealCacheMaker,
                   FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    const std::string payload = "{\"ExistingIssueKey\":\"ABC-9\"}";
    const std::int64_t create = cache->EnqueuePendingCreate("Jira", payload);
    cache->UpdatePendingCreate(create, 3, "timeout");
    const std::int64_t createdAt = cache->LoadPendingCreates()[0].CreatedAtEpochSec;
    cache->EnqueuePendingCreate("Jira", "{}");
    WaitForLaterSecond(createdAt);
    REQUIRE(cache->DiscardPendingRow(SyncQueue::Creates, create));
    CHECK_FALSE(cache->HasPendingRow(SyncQueue::Creates, create));
    REQUIRE(cache->LoadDeadPendingCreates().size() == 1);
    CHECK(cache->LoadDeadPendingCreates()[0].TerminalReason == kDiscardedByUserReason);
    REQUIRE(cache->UndoDiscardedRow(SyncQueue::Creates, create));
    const std::vector<PendingCreate> creates = cache->LoadPendingCreates();
    REQUIRE(creates.size() == 2);
    CHECK(creates[0].Id == create);
    CHECK(creates[0].Payload == payload); // not scrubbed: this is not a retry
    CHECK(creates[0].Attempts == 3);
    CHECK(creates[0].LastError == "timeout");
    CHECK(creates[0].CreatedAtEpochSec == createdAt);
    CHECK(cache->LoadDeadPendingCreates().empty());

    const std::int64_t edit =
        cache->EnqueuePendingFieldEdit("Plane", "ABC-1", "summary", "{\"a\":1}", "<p>old</p>", "old", true, "account");
    REQUIRE(cache->DiscardPendingRow(SyncQueue::FieldEdits, edit));
    REQUIRE(cache->UndoDiscardedRow(SyncQueue::FieldEdits, edit));
    const std::vector<PendingFieldEditRecord> edits = cache->LoadPendingFieldEdits();
    REQUIRE(edits.size() == 1);
    CHECK(edits[0].Id == edit);
    CHECK(edits[0].BackendKey == "Plane");
    CHECK(edits[0].FieldsPayloadJson == "{\"a\":1}");
    CHECK(edits[0].OriginalRichValue == "<p>old</p>");
    CHECK(edits[0].OriginalValue == "old");
    CHECK(edits[0].HasOriginalValue);
    CHECK(edits[0].QueuedAccount == "account"); // or replay cannot tell which workspace it was written for

    const std::int64_t action = cache->EnqueuePendingAction("Jira", "comment_add", "ABC-1", "{}", "pending");
    REQUIRE(cache->TransitionPendingAction(action, "pending", "sending", 1, "x"));
    REQUIRE(cache->DiscardPendingRow(SyncQueue::Actions, action));
    REQUIRE(cache->UndoDiscardedRow(SyncQueue::Actions, action));
    const std::vector<PendingActionRecord> actions = cache->LoadPendingActions();
    REQUIRE(actions.size() == 1);
    CHECK(actions[0].Id == action);
    CHECK(actions[0].State == "sending");    // replay checks the tracker before it sends this again
    CHECK(actions[0].ClaimedAtEpochSec > 0); // and not while the send may still be under way, here or elsewhere
    CHECK_FALSE(actions[0].ClaimIsOwn);

    cache->UpdatePendingAction(action, "pending", 1, "x");
    REQUIRE(cache->DiscardPendingRow(SyncQueue::Actions, action));
    REQUIRE(cache->UndoDiscardedRow(SyncQueue::Actions, action));
    CHECK(cache->LoadPendingActions()[0].ClaimedAtEpochSec == 0); // nobody was sending this one

    // Retry from the failed rows, of one discarded during its send, waits for that send the same way.
    REQUIRE(cache->TransitionPendingAction(action, "pending", "sending", 1, "x"));
    REQUIRE(cache->DiscardPendingRow(SyncQueue::Actions, action));
    REQUIRE(cache->RestoreDeadPendingAction(action));
    const std::vector<PendingActionRecord> retried = cache->LoadPendingActions();
    REQUIRE(retried.size() == 1);
    CHECK(retried[0].State == "sending");
    CHECK(retried[0].ClaimedAtEpochSec > 0);
    CHECK_FALSE(retried[0].ClaimIsOwn);
    const std::int64_t idle = cache->EnqueuePendingAction("Jira", "comment_add", "ABC-2", "{}", "pending");
    REQUIRE(cache->DiscardPendingRow(SyncQueue::Actions, idle));
    REQUIRE(cache->RestoreDeadPendingAction(idle));
    CHECK(cache->LoadPendingActions().back().ClaimedAtEpochSec == 0);
}

TEST_CASE_TEMPLATE("ISyncCache: a create discarded while it is being sent keeps its claim until the send ends (#2892)",
                   M, RealCacheMaker, FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    const std::int64_t id = cache->EnqueuePendingCreate("Jira", "{}");
    REQUIRE(cache->ClaimPendingCreate(id));
    const std::int64_t claimedAt = cache->LoadPendingCreates()[0].ClaimedAtEpochSec;
    REQUIRE(claimedAt > 0);
    REQUIRE(cache->DiscardPendingRow(SyncQueue::Creates, id));
    CHECK_FALSE(cache->ClaimPendingCreate(id));
    SUBCASE("undone during the send") {
        REQUIRE(cache->UndoDiscardedRow(SyncQueue::Creates, id));
        REQUIRE(cache->LoadPendingCreates().size() == 1);
        CHECK(cache->LoadPendingCreates()[0].ClaimedAtEpochSec == claimedAt);
        CHECK(cache->LoadPendingCreates()[0].ClaimIsOwn);
        CHECK_FALSE(cache->ClaimPendingCreate(id)); // not free for a second send
    }
    SUBCASE("undone after the send was refused") {
        cache->ReleasePendingCreate(id, 2, "timeout");
        REQUIRE(cache->UndoDiscardedRow(SyncQueue::Creates, id));
        REQUIRE(cache->LoadPendingCreates().size() == 1);
        CHECK(cache->LoadPendingCreates()[0].Attempts == 2);
        CHECK(cache->LoadPendingCreates()[0].LastError == "timeout");
        CHECK(cache->LoadPendingCreates()[0].ClaimedAtEpochSec == 0);
        CHECK(cache->ClaimPendingCreate(id));
    }
    SUBCASE("retried from the failed rows, where a crash leaves it") {
        REQUIRE(cache->RestoreDeadPendingCreate(id));
        REQUIRE(cache->LoadPendingCreates().size() == 1);
        CHECK(cache->LoadPendingCreates()[0].ClaimedAtEpochSec == claimedAt);
    }
    SUBCASE("retried after its send was found to have failed for good") {
        cache->ArchivePendingCreate(id, "ambiguous_create", "response lost");
        REQUIRE(cache->RestoreDeadPendingCreate(id));
        REQUIRE(cache->LoadPendingCreates().size() == 1);
        CHECK(cache->LoadPendingCreates()[0].ClaimedAtEpochSec == 0); // the user checked: it may go out again
    }
}

TEST_CASE_TEMPLATE("ISyncCache: an undone field edit still belongs to the account it was written with", M,
                   RealCacheMaker, FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    PendingFieldEditRecord edit;
    edit.BackendKey = "Linear";
    edit.IssueKey = "ENG-1";
    edit.FieldId = "title";
    edit.FieldsPayloadJson = "{\"title\":\"x\"}";
    edit.QueuedAccount = "0123456789abcdef";
    const std::int64_t id = cache->AddPendingFieldEdit(edit);
    REQUIRE(id > 0);
    REQUIRE(cache->DiscardPendingRow(SyncQueue::FieldEdits, id));
    REQUIRE(cache->UndoDiscardedRow(SyncQueue::FieldEdits, id));
    REQUIRE(cache->LoadPendingFieldEdits().size() == 1);
    CHECK(cache->LoadPendingFieldEdits()[0].QueuedAccount == "0123456789abcdef");
}

TEST_CASE_TEMPLATE("ISyncCache: a sent value survives load, archive, restore and discard-undo; blank is not never sent",
                   M, RealCacheMaker, FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    PendingFieldEditRecord edit;
    edit.BackendKey = "Jira";
    edit.IssueKey = "ABC-1";
    edit.FieldId = "status";
    edit.FieldsPayloadJson = "{}";
    edit.HasSentDisplayValue = true;
    SUBCASE("a value") { edit.SentDisplayValue = "In Progress"; }
    SUBCASE("a cleared field") {}
    SUBCASE("never sent") { edit.HasSentDisplayValue = false; }

    std::int64_t id = cache->AddPendingFieldEdit(edit);
    const auto same = [&]() {
        const std::vector<PendingFieldEditRecord> rows = cache->LoadPendingFieldEdits();
        REQUIRE(rows.size() == 1);
        id = rows[0].Id;
        CHECK(rows[0].HasSentDisplayValue == edit.HasSentDisplayValue);
        CHECK(rows[0].SentDisplayValue == edit.SentDisplayValue);
    };
    same();
    REQUIRE(cache->DiscardPendingRow(SyncQueue::FieldEdits, id));
    REQUIRE(cache->UndoDiscardedRow(SyncQueue::FieldEdits, id));
    same();
    cache->ArchivePendingFieldEdit(id, "cap", "err");
    REQUIRE(cache->RestoreDeadPendingFieldEdit(id));
    same();
    // The user has decided: what an earlier send left at the tracker no longer matters.
    cache->ResolveFieldEditConflict(id, "{}");
    REQUIRE(cache->LoadPendingFieldEdits().size() == 1);
    CHECK_FALSE(cache->LoadPendingFieldEdits()[0].HasSentDisplayValue);
}

TEST_CASE_TEMPLATE("ISyncCache: a discarded row that was sent or failed meanwhile cannot be undone", M, RealCacheMaker,
                   FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    const SyncQueue queues[] = {SyncQueue::Creates, SyncQueue::FieldEdits, SyncQueue::Actions};
    for (const SyncQueue queue : queues) {
        const auto enqueue = [&]() {
            return queue == SyncQueue::Creates ? cache->EnqueuePendingCreate("Jira", "{}")
                   : queue == SyncQueue::FieldEdits
                       ? cache->EnqueuePendingFieldEdit("Jira", "ABC-1", "summary", "{}")
                       : cache->EnqueuePendingAction("Jira", "comment_add", "ABC-1", "{}", "pending");
        };
        const std::int64_t sent = enqueue();
        const std::int64_t failed = enqueue();
        const std::int64_t gone = enqueue();
        REQUIRE(cache->DiscardPendingRow(queue, sent));
        REQUIRE(cache->DiscardPendingRow(queue, failed));
        REQUIRE(cache->DiscardPendingRow(queue, gone));
        CHECK_FALSE(cache->DiscardPendingRow(queue, gone));
        std::string reason;
        if (queue == SyncQueue::Creates) {
            cache->DeletePendingCreate(sent);
            cache->ArchivePendingCreate(failed, "max_attempts", "boom");
            reason = cache->LoadDeadPendingCreates().back().TerminalReason;
        } else if (queue == SyncQueue::FieldEdits) {
            cache->DeletePendingFieldEdit(sent);
            cache->ArchivePendingFieldEdit(failed, "max_attempts", "boom");
            reason = cache->LoadDeadPendingFieldEdits().back().TerminalReason;
        } else {
            cache->DeletePendingAction(sent);
            cache->ArchivePendingAction(failed, "max_attempts", "boom");
            reason = cache->LoadDeadPendingActions().back().TerminalReason;
        }
        CHECK(reason == "max_attempts"); // newest first, and `failed` is the oldest one left
        CHECK_FALSE(cache->UndoDiscardedRow(queue, sent));
        CHECK_FALSE(cache->UndoDiscardedRow(queue, failed));
        CHECK_FALSE(cache->DeleteDiscardedRow(queue, failed));
        CHECK(cache->DeleteDiscardedRow(queue, gone));
        CHECK_FALSE(cache->UndoDiscardedRow(queue, gone));
        CHECK_FALSE(cache->HasPendingRow(queue, sent));
    }
}

TEST_CASE_TEMPLATE("ISyncCache: a conflicted edit is not discarded, so its conflict cannot be lost", M, RealCacheMaker,
                   FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    const std::int64_t edit = cache->EnqueuePendingFieldEdit("Jira", "ABC-1", "summary", "{}");
    cache->MarkFieldEditConflict(edit, "{\"kind\":\"text\"}");
    CHECK_FALSE(cache->DiscardPendingRow(SyncQueue::FieldEdits, edit));
    REQUIRE(cache->LoadPendingFieldEdits().size() == 1);
    CHECK(cache->LoadPendingFieldEdits()[0].HasMergeConflict);
}

namespace {

/// The parts of a live row that a change of its account may touch, and those it must leave.
struct LiveRow {
    PendingRowAccount Holds;
    int Attempts = 0;
    std::string LastError;
    std::string Kept; ///< the state of an action, the open conflict of an edit
};

LiveRow OnlyRow(ISyncCache& cache, SyncQueue queue) {
    LiveRow row;
    if (queue == SyncQueue::Creates) {
        const std::vector<PendingCreate> rows = cache.LoadPendingCreates();
        REQUIRE(rows.size() == 1u);
        row.Holds = {rows[0].BackendKey, "", rows[0].Payload};
        row.Attempts = rows[0].Attempts;
        row.LastError = rows[0].LastError;
    } else if (queue == SyncQueue::FieldEdits) {
        const std::vector<PendingFieldEditRecord> rows = cache.LoadPendingFieldEdits();
        REQUIRE(rows.size() == 1u);
        row.Holds = {rows[0].BackendKey, rows[0].QueuedAccount, rows[0].FieldsPayloadJson};
        row.Attempts = rows[0].Attempts;
        row.LastError = rows[0].LastError;
        row.Kept = rows[0].HasMergeConflict ? rows[0].ConflictContextJson : "";
    } else {
        const std::vector<PendingActionRecord> rows = cache.LoadPendingActions();
        REQUIRE(rows.size() == 1u);
        row.Holds = {rows[0].BackendKey, "", rows[0].PayloadJson};
        row.Attempts = rows[0].Attempts;
        row.LastError = rows[0].LastError;
        row.Kept = rows[0].State;
    }
    return row;
}

bool SameHolds(const PendingRowAccount& a, const PendingRowAccount& b) {
    return a.BackendKey == b.BackendKey && a.Account == b.Account && a.Payload == b.Payload;
}

} // namespace

TEST_CASE_TEMPLATE("ISyncCache: a row changes its account only while it still is the row that was read", M,
                   RealCacheMaker, FakeCacheMaker) {
    for (const SyncQueue queue : {SyncQueue::Creates, SyncQueue::FieldEdits, SyncQueue::Actions}) {
        CAPTURE(static_cast<int>(queue));
        const bool edit = queue == SyncQueue::FieldEdits;
        std::unique_ptr<ISyncCache> cache = M::Make();
        const PendingRowAccount from{"old", edit ? "mark-1" : "", "{\"v\":1}"};
        const PendingRowAccount to{"new", edit ? "mark-2" : "", "{\"v\":1,\"a\":2}"};
        std::int64_t id = 0;
        std::string kept;
        if (queue == SyncQueue::Creates) {
            id = cache->EnqueuePendingCreate(from.BackendKey, from.Payload);
            cache->UpdatePendingCreate(id, 3, "held");
        } else if (edit) {
            id = cache->EnqueuePendingFieldEdit(from.BackendKey, "ENG-1", "summary", from.Payload, "", "base", true,
                                                from.Account);
            kept = "{\"kind\":\"text\"}";
            cache->MarkFieldEditConflict(id, kept);
            cache->UpdatePendingFieldEdit(id, 3, "held");
        } else {
            id = cache->EnqueuePendingAction(from.BackendKey, "comment_add", "ENG-1", from.Payload, "pending");
            kept = PendingActionState::kNeedsReview;
            cache->UpdatePendingAction(id, kept, 3, "held");
        }

        PendingRowAccount other = from;
        other.BackendKey = "elsewhere";
        CHECK_FALSE(cache->ReassignPendingRow(queue, id, other, to));
        other = from;
        other.Payload = "{\"v\":2}";
        CHECK_FALSE(cache->ReassignPendingRow(queue, id, other, to));
        if (edit) {
            other = from;
            other.Account = "mark-3";
            CHECK_FALSE(cache->ReassignPendingRow(queue, id, other, to));
        }
        CHECK_FALSE(cache->ReassignPendingRow(queue, id + 1, from, to));
        CHECK(SameHolds(OnlyRow(*cache, queue).Holds, from));
        CHECK(OnlyRow(*cache, queue).Attempts == 3);

        CHECK(cache->ReassignPendingRow(queue, id, from, to));
        const LiveRow after = OnlyRow(*cache, queue);
        CHECK(SameHolds(after.Holds, to));
        CHECK(after.Attempts == 0);
        CHECK(after.LastError.empty());
        CHECK(after.Kept == kept);
        CHECK_FALSE(cache->ReassignPendingRow(queue, id, from, to)); // a second click finds another row
    }
}

TEST_CASE_TEMPLATE("ISyncCache: an edit moved to another account was not sent there", M, RealCacheMaker,
                   FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    PendingFieldEditRecord edit;
    edit.BackendKey = "old";
    edit.IssueKey = "ENG-1";
    edit.FieldId = "summary";
    edit.FieldsPayloadJson = "{}";
    edit.QueuedAccount = "mark-1";
    edit.HasSentDisplayValue = true;
    edit.SentDisplayValue = "New";
    const std::int64_t id = cache->AddPendingFieldEdit(edit);
    REQUIRE(cache->ReassignPendingRow(SyncQueue::FieldEdits, id, {"old", "mark-1", "{}"}, {"new", "mark-2", "{}"}));
    REQUIRE(cache->LoadPendingFieldEdits().size() == 1u);
    CHECK_FALSE(cache->LoadPendingFieldEdits().front().HasSentDisplayValue);
    CHECK(cache->LoadPendingFieldEdits().front().SentDisplayValue.empty());
}

TEST_CASE_TEMPLATE("ISyncCache: a claimed create keeps its account until it is released", M, RealCacheMaker,
                   FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    const std::int64_t id = cache->EnqueuePendingCreate("old", "{}");
    REQUIRE(cache->ClaimPendingCreate(id));
    CHECK_FALSE(cache->ReassignPendingRow(SyncQueue::Creates, id, {"old", "", "{}"}, {"new", "", "{}"}));
    CHECK(cache->LoadPendingCreates().at(0).BackendKey == "old");
    CHECK(cache->LoadPendingCreates().at(0).ClaimedAtEpochSec != 0);
    cache->ReleasePendingCreate(id, 0, "");
    CHECK(cache->ReassignPendingRow(SyncQueue::Creates, id, {"old", "", "{}"}, {"new", "", "{}"}));
    CHECK(cache->LoadPendingCreates().at(0).BackendKey == "new");
}

TEST_CASE_TEMPLATE("ISyncCache: an action being sent keeps its account", M, RealCacheMaker, FakeCacheMaker) {
    std::unique_ptr<ISyncCache> cache = M::Make();
    const std::int64_t id = cache->EnqueuePendingAction("old", "comment_add", "ENG-1", "{}", "pending");
    REQUIRE(cache->TransitionPendingAction(id, "pending", "sending", 0, ""));
    CHECK_FALSE(cache->ReassignPendingRow(SyncQueue::Actions, id, {"old", "", "{}"}, {"new", "", "{}"}));
    CHECK(cache->LoadPendingActions()[0].BackendKey == "old");
}
