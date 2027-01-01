// QueuedRowDiscards — a queued row discarded with its Undo on offer is not sent, and an undone one is sent once, from
// its old place (audit finding #90). Runs against the in-memory FakeSyncCache; the SQL half of the same rules is in
// SyncCacheContract.test.cpp.

#include "Sync/QueuedRowDiscards.h"

#include "../support/FakeOfflineQueueDeps.h"
#include "../support/FakeSyncCache.h"
#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"
#include "PendingActionPolicyPure.h"
#include "PendingActionTypes.h"
#include "Sync/OfflineQueueService.h"
#include "Sync/OfflineQueueTypes.h"
#include "Sync/PendingActionQueueService.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using smatchet::sync::QueuedRowDiscards;
using smatchet::sync::QueuedRowRef;
using smatchet::sync::QueuedRowUndoResult;

namespace {

QueuedRowRef Ref(SyncQueue queue, std::int64_t id, bool dead = false) {
    QueuedRowRef ref;
    ref.Queue = queue;
    ref.Id = id;
    ref.Dead = dead;
    return ref;
}

struct DiscardDeps : smatchet_tests::FakeOfflineQueueDeps {
    const QueuedRowDiscards* Discards = nullptr;
    const QueuedRowDiscards* QueuedDiscards() const override { return Discards; }
    std::shared_ptr<ISyncCache> Current; ///< the cache that took the place of CacheImpl; null while none did
    std::shared_ptr<ISyncCache> CacheShared() override {
        return Current ? Current : smatchet_tests::FakeOfflineQueueDeps::CacheShared();
    }
};

// The services and the discards over one fake cache. Workers run inline unless `hold` is set, when the discard tasks
// wait for Flush.
struct Rig {
    DiscardDeps deps;
    std::shared_ptr<ISyncCache> cache{deps.CacheImpl.get(), [](ISyncCache*) {}};
    bool hold = false;
    const std::unique_ptr<OfflineQueueService> queueOwner = smatchet_tests::NewQueueService(deps);
    OfflineQueueService& queue = *queueOwner;
    PendingActionQueueService actions{deps};
    std::unique_ptr<QueuedRowDiscards> discards;
    // After `discards`: a task that never ran calls into it while it is destroyed.
    std::vector<std::function<void()>> held;
    std::size_t notDiscarded = 0;
    std::size_t stillQueued = 0;
    std::size_t deletedBatches = 0;
    QueuedRowUndoResult undone;

    Rig() {
        deps.BackendImpl->EnableCollaboration(true);
        QueuedRowDiscards::Deps d;
        d.CacheNow = [this]() { return cache; };
        d.Launch = [this](std::function<void()> task) {
            if (hold) {
                held.push_back(std::move(task));
            } else {
                task();
            }
        };
        d.Republish = [this](ISyncCache& c) {
            queue.PublishSnapshot(c);
            actions.PublishSnapshot(c);
        };
        d.PostToUi = [](std::function<void()> task) { task(); };
        discards = std::make_unique<QueuedRowDiscards>(std::move(d));
        deps.Discards = discards.get();
    }
    void RunHeld() {
        hold = false;
        std::vector<std::function<void()>> tasks;
        tasks.swap(held);
        for (const std::function<void()>& task : tasks) {
            task();
        }
    }
    std::uint64_t Discard(const std::vector<QueuedRowRef>& rows) {
        return discards->Discard(rows, [this](std::size_t n) { notDiscarded += n; });
    }
    void Undo(std::uint64_t batch) {
        discards->Undo(batch, [this](const QueuedRowUndoResult& r) { undone = r; });
    }
    void Commit(std::uint64_t batch) {
        discards->Commit(batch, [this](std::size_t n) { stillQueued += n; }, [this]() { ++deletedBatches; });
    }
    std::int64_t QueueEdit(const std::string& summary) {
        std::string err;
        return queue.QueueFieldEditOffline("ABC-1", "summary", "{\"summary\":\"" + summary + "\"}", err, std::string());
    }
    std::int64_t QueueComment(const std::string& body) {
        return cache->EnqueuePendingAction("Jira", "comment_add", "ABC-1",
                                           smatchet::pendingaction::BuildCommentActionPayload(body, 1000),
                                           PendingActionState::kPending);
    }
    std::vector<std::string> ReplayComments() {
        actions.RequestSnapshotRefresh();
        actions.RestartReplayTimersNow(std::chrono::steady_clock::now());
        actions.Tick();
        std::vector<std::string> bodies;
        for (const auto& call : deps.BackendImpl->AddCommentCalls()) {
            bodies.push_back(call.Body);
        }
        return bodies;
    }
};

IssueDraft Draft(const std::string& summary) {
    IssueDraft draft;
    draft.ProjectKey = "ABC";
    draft.IssueTypeId = "10001";
    draft.IssueTypeName = "Story";
    draft.FieldValues["summary"] = summary;
    return draft;
}

} // namespace

TEST_CASE("QueuedRowDiscards: a discarded action is not sent, and Undo sends it from its old place") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t first = rig.QueueComment("first");
    rig.QueueComment("second");
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Actions, first)});
    CHECK(rig.actions.Snapshot()->Pending.size() == 1);
    CHECK(rig.actions.Snapshot()->Dead.empty()); // an offered Undo is not a failure
    rig.Undo(batch);
    CHECK(rig.undone.Restored == 1);
    CHECK_FALSE(rig.discards->IsHeld(SyncQueue::Actions, first));
    CHECK(rig.ReplayComments() == std::vector<std::string>{"first", "second"});
}

TEST_CASE("QueuedRowDiscards: nothing in the Undo window is sent, and a commit deletes it") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t drop = rig.QueueComment("drop");
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Actions, drop)});
    CHECK(rig.ReplayComments().empty());
    rig.Commit(batch);
    CHECK(rig.ReplayComments().empty());
    CHECK(rig.cache->LoadDeadPendingActions().empty());
    rig.Undo(batch); // too late: the batch is settled
    CHECK(rig.cache->LoadPendingActions().empty());
}

TEST_CASE("QueuedRowDiscards: a row is held from the click, before the worker has moved it") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t drop = rig.QueueComment("drop");
    rig.hold = true;
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Actions, drop)});
    REQUIRE(batch != 0);
    CHECK(rig.cache->HasPendingRow(SyncQueue::Actions, drop));
    CHECK(rig.ReplayComments().empty());
    CHECK(rig.Discard({Ref(SyncQueue::Actions, drop)}) == 0); // a second click adds no second toast
    rig.RunHeld();
    CHECK_FALSE(rig.cache->HasPendingRow(SyncQueue::Actions, drop));
}

// The row that is not discarded starts the pass, and the pass then reads both from the database: only the check before
// each send can stop the other one.
TEST_CASE("QueuedRowDiscards: a pass that has read a discarded row does not send it") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.hold = true; // the worker has not moved the row yet
    SUBCASE("comments") {
        rig.QueueComment("keep");
        REQUIRE(rig.Discard({Ref(SyncQueue::Actions, rig.QueueComment("drop"))}) != 0);
        CHECK(rig.ReplayComments() == std::vector<std::string>{"keep"});
    }
    SUBCASE("field edits") {
        rig.deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
        rig.deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
        REQUIRE(rig.QueueEdit("keep") > 0);
        const std::int64_t drop =
            rig.cache->EnqueuePendingFieldEdit("Jira", "ABC-2", "summary", "{\"summary\":\"drop\"}");
        REQUIRE(rig.Discard({Ref(SyncQueue::FieldEdits, drop)}) != 0);
        rig.queue.RestartReplayTimersNow(std::chrono::steady_clock::now());
        rig.queue.TickOfflineFieldEdits();
        REQUIRE(rig.deps.BackendImpl->UpdateIssueFieldsCalls().size() == 1);
        CHECK(rig.deps.BackendImpl->UpdateIssueFieldsCalls()[0].IssueId == "ABC-1");
    }
    SUBCASE("creates") {
        rig.deps.BackendImpl->SetBuildCreatePayloadResult(true, nlohmann::json{{"fields", {{"summary", "X"}}}});
        rig.deps.BackendImpl->EnqueueCreateIssueSuccess("ABC-10");
        rig.deps.BackendImpl->EnqueueCreateIssueSuccess("ABC-11");
        REQUIRE(rig.queue.QueueCreateOffline(Draft("keep")) > 0);
        const std::int64_t drop = rig.queue.QueueCreateOffline(Draft("drop"));
        REQUIRE(rig.Discard({Ref(SyncQueue::Creates, drop)}) != 0);
        rig.queue.RestartReplayTimersNow(std::chrono::steady_clock::now());
        rig.queue.TickOfflineCreates();
        CHECK(rig.deps.BackendImpl->CreateIssueCallCount() == 1);
        CHECK(rig.cache->HasPendingRow(SyncQueue::Creates, drop));
    }
}

TEST_CASE("QueuedRowDiscards: a create discarded while its files are copied is not sent") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    rig.deps.BackendImpl->SetBuildCreatePayloadResult(true, nlohmann::json{{"fields", {{"summary", "X"}}}});
    rig.deps.BackendImpl->SetSupportsAttachments(true);
    rig.deps.BackendImpl->EnqueueCreateIssueSuccess("ABC-10");
    IssueDraft draft = Draft("drop");
    StagedAttachment file;
    file.AbsPath = "/home/me/c.txt";
    file.FileName = "c.txt";
    draft.StagedAttachments.push_back(file);
    const std::int64_t id = rig.queue.QueueCreateOffline(draft);
    REQUIRE(id > 0);
    rig.deps.NextStagedId = std::string(32, 'c');
    int copies = 0;
    rig.deps.OnStage = [&]() {
        ++copies;
        rig.Discard({Ref(SyncQueue::Creates, id)});
    };
    rig.queue.RestartReplayTimersNow(std::chrono::steady_clock::now());
    rig.queue.TickOfflineCreates();
    CHECK(copies == 1); // the row was read and its file copied before the discard
    CHECK(rig.deps.BackendImpl->CreateIssueCallCount() == 0);
    CHECK(rig.deps.RemovedStagedIds == std::vector<std::string>{rig.deps.NextStagedId}); // no copy left behind
}

TEST_CASE("QueuedRowDiscards: an edit discarded while its conflict check asks the tracker is not sent") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    SUBCASE("before the worker has moved the row") { rig.hold = true; }
    SUBCASE("after it") {}
    std::string err;
    const std::int64_t id = rig.queue.QueueFieldEditOffline("ABC-1", "summary", "{\"summary\":\"new\"}", err,
                                                            std::string(), std::string("old"), true);
    REQUIRE(id > 0);
    CachedTicket fresh;
    fresh.id = "ABC-1";
    fresh.fieldValues["summary"] = "old"; // unchanged on the tracker: no conflict, so the edit would go out
    rig.deps.BackendImpl->OnFetchIssuesForKeys = [&]() { rig.Discard({Ref(SyncQueue::FieldEdits, id)}); };
    rig.deps.BackendImpl->SetFetchIssuesForKeysResult(true, {fresh});
    rig.deps.BackendImpl->EnqueueUpdateIssueFieldsSuccess();
    rig.queue.RestartReplayTimersNow(std::chrono::steady_clock::now());
    rig.queue.TickOfflineFieldEdits();
    CHECK(rig.deps.BackendImpl->FetchIssuesForKeysCallCount() == 1); // the check did run
    CHECK(rig.cache->HasPendingRow(SyncQueue::FieldEdits, id) == rig.hold);
    CHECK(rig.deps.BackendImpl->UpdateIssueFieldsCalls().empty());
}

TEST_CASE("QueuedRowDiscards: a row sent while it was being discarded cannot come back") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("sent");
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Actions, id)});
    rig.cache->DeletePendingAction(id); // the send that was already under way landed
    rig.Undo(batch);
    CHECK(rig.undone.Restored == 0);
    CHECK(rig.undone.Gone == 1);
    CHECK(rig.ReplayComments().empty());
}

TEST_CASE("QueuedRowDiscards: a create that may have landed is kept as a failure, not undone into a second send") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.cache->EnqueuePendingCreate("Jira", "{}");
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Creates, id)});
    CHECK(rig.queue.Snapshot()->DeadCreates.empty());
    rig.cache->ArchivePendingCreate(id, "ambiguous_create", "response lost");
    rig.Undo(batch);
    CHECK(rig.undone.Gone == 1);
    CHECK(rig.cache->LoadPendingCreates().empty());
    REQUIRE(rig.queue.Snapshot()->DeadCreates.size() == 1);
    CHECK(rig.queue.Snapshot()->DeadCreates[0].TerminalReason == "ambiguous_create");
}

namespace {

// A tracker that runs a hook while a create is out, before it answers.
class HookedCreates : public smatchet_tests::FakeTrackerClient {
  public:
    std::function<void()> OnSend;
    Result<std::string, TrackerError> CreateIssue(const nlohmann::json& fields) override {
        if (OnSend) {
            OnSend();
        }
        return FakeTrackerClient::CreateIssue(fields);
    }
};

// A cache whose claim waits long enough for the user to act.
class SlowClaimCache : public smatchet_tests::FakeSyncCache {
  public:
    std::function<void()> OnClaim;
    bool ClaimPendingCreate(std::int64_t id) override {
        if (OnClaim) {
            OnClaim();
        }
        return FakeSyncCache::ClaimPendingCreate(id);
    }
};

void ReplayCreates(Rig& rig) {
    rig.queue.RestartReplayTimersNow(std::chrono::steady_clock::now());
    rig.queue.TickOfflineCreates();
}

std::shared_ptr<HookedCreates> UseHookedCreates(Rig& rig) {
    const std::shared_ptr<HookedCreates> tracker = std::make_shared<HookedCreates>();
    tracker->SetBuildCreatePayloadResult(true, nlohmann::json{{"fields", {{"summary", "X"}}}});
    rig.deps.BackendImpl = tracker;
    return tracker;
}

} // namespace

TEST_CASE("QueuedRowDiscards: a create discarded while it is claimed is not sent, and Undo sends it once (#2892)" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    auto owned = std::make_unique<SlowClaimCache>();
    SlowClaimCache* const cache = owned.get();
    rig.deps.CacheImpl = std::move(owned);
    rig.cache = std::shared_ptr<ISyncCache>(cache, [](ISyncCache*) {});
    const std::shared_ptr<HookedCreates> tracker = UseHookedCreates(rig);
    tracker->EnqueueCreateIssueSuccess("ABC-10");
    const std::int64_t id = rig.queue.QueueCreateOffline(Draft("drop"));
    REQUIRE(id > 0);
    std::uint64_t batch = 0;
    SUBCASE("before the discard reached the database") { rig.hold = true; }
    SUBCASE("after it") {}
    cache->OnClaim = [&]() { batch = rig.Discard({Ref(SyncQueue::Creates, id)}); };
    ReplayCreates(rig);
    cache->OnClaim = nullptr;
    REQUIRE(batch != 0);
    CHECK(tracker->CreateIssueCallCount() == 0);

    rig.RunHeld();
    rig.Undo(batch);
    CHECK(rig.undone.Restored == 1);
    REQUIRE(cache->LoadPendingCreates().size() == 1);
    CHECK(cache->LoadPendingCreates()[0].ClaimedAtEpochSec == 0);
    CHECK(cache->LoadPendingCreates()[0].Attempts == 0);
    ReplayCreates(rig);
    CHECK(tracker->CreateIssueCallCount() == 1);
    CHECK(cache->LoadPendingCreates().empty());
    CHECK(cache->LoadDeadPendingCreates().empty());
}

TEST_CASE("QueuedRowDiscards: a create discarded while it is being sent is never sent twice (#2892)" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::shared_ptr<HookedCreates> tracker = UseHookedCreates(rig);
    const std::int64_t id = rig.queue.QueueCreateOffline(Draft("drop"));
    REQUIRE(id > 0);
    std::uint64_t batch = 0;
    SUBCASE("it landed, and the Undo came later") {
        tracker->EnqueueCreateIssueSuccess("ABC-10");
        tracker->OnSend = [&]() { batch = rig.Discard({Ref(SyncQueue::Creates, id)}); };
        ReplayCreates(rig);
        rig.Undo(batch);
        CHECK(rig.undone.Gone == 1);
    }
    SUBCASE("it landed, and the Undo came first") {
        tracker->EnqueueCreateIssueSuccess("ABC-10");
        tracker->OnSend = [&]() {
            batch = rig.Discard({Ref(SyncQueue::Creates, id)});
            rig.Undo(batch);
            REQUIRE(rig.undone.Restored == 1);
            CHECK_FALSE(rig.cache->ClaimPendingCreate(id)); // no second Smatchet can take it now
        };
        ReplayCreates(rig);
    }
    SUBCASE("the app died during the send, and the user retried the row from the failed list") {
        rig.cache->ClaimPendingCreate(id);
        REQUIRE(rig.Discard({Ref(SyncQueue::Creates, id)}) != 0);
        REQUIRE(rig.queue.RestoreDeadPendingCreates({id}).Restored == 1);
        ReplayCreates(rig);
        CHECK(tracker->CreateIssueCallCount() == 0);
        CHECK(rig.cache->LoadPendingCreates().empty());
        REQUIRE(rig.cache->LoadDeadPendingCreates().size() == 1);
        CHECK(rig.cache->LoadDeadPendingCreates()[0].TerminalReason == "ambiguous_create");
        return;
    }
    CHECK(rig.cache->LoadPendingCreates().empty());
    CHECK(rig.cache->LoadDeadPendingCreates().empty());
    ReplayCreates(rig);
    CHECK(tracker->CreateIssueCallCount() == 1);
}

TEST_CASE("QueuedRowDiscards: a create whose send was refused during its discard is sent again after Undo (#2892)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::shared_ptr<HookedCreates> tracker = UseHookedCreates(rig);
    const std::int64_t id = rig.queue.QueueCreateOffline(Draft("drop"));
    REQUIRE(id > 0);
    tracker->EnqueueCreateIssueFailure("HTTP 422: summary is too short");
    std::uint64_t batch = 0;
    tracker->OnSend = [&]() { batch = rig.Discard({Ref(SyncQueue::Creates, id)}); };
    ReplayCreates(rig);
    tracker->OnSend = nullptr;
    rig.Undo(batch);
    CHECK(rig.undone.Restored == 1);
    REQUIRE(rig.cache->LoadPendingCreates().size() == 1);
    CHECK(rig.cache->LoadPendingCreates()[0].Attempts == 1); // the refused send is counted
    tracker->EnqueueCreateIssueSuccess("ABC-10");
    ReplayCreates(rig);
    CHECK(tracker->CreateIssueCallCount() == 2);
    CHECK(rig.cache->LoadPendingCreates().empty());
    CHECK(rig.cache->LoadDeadPendingCreates().empty());
}

TEST_CASE("QueuedRowDiscards: a failed row is hidden while the Undo is up, then deleted") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.cache->EnqueuePendingCreate("Jira", "{}");
    rig.cache->ArchivePendingCreate(id, "max_attempts", "boom");
    const std::int64_t deadId = rig.cache->LoadDeadPendingCreates()[0].DeadId;
    std::uint64_t batch = rig.Discard({Ref(SyncQueue::Creates, deadId, true)});
    CHECK(rig.queue.Snapshot()->DeadCreates.empty());
    CHECK(rig.cache->LoadDeadPendingCreates().size() == 1);
    rig.Undo(batch);
    CHECK(rig.undone.Restored == 1);
    CHECK(rig.queue.Snapshot()->DeadCreates.size() == 1);
    batch = rig.Discard({Ref(SyncQueue::Creates, deadId, true)});
    rig.Commit(batch);
    CHECK(rig.cache->LoadDeadPendingCreates().empty());
}

TEST_CASE("QueuedRowDiscards: a row the database would not discard is shown again and reported") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("stays");
    rig.deps.CacheImpl->DiscardPendingRowThrows = true;
    rig.Discard({Ref(SyncQueue::Actions, id)});
    CHECK(rig.notDiscarded == 1);
    CHECK_FALSE(rig.discards->IsHeld(SyncQueue::Actions, id));
    CHECK(rig.actions.Snapshot()->Pending.size() == 1);
    CHECK(rig.ReplayComments() == std::vector<std::string>{"stays"});
}

TEST_CASE("QueuedRowDiscards: a discard that failed leaves its row to the next one") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("only copy");
    rig.deps.CacheImpl->DiscardPendingRowThrows = true;
    const std::uint64_t failed = rig.Discard({Ref(SyncQueue::Actions, id)});
    rig.deps.CacheImpl->DiscardPendingRowThrows = false;
    const std::uint64_t second = rig.Discard({Ref(SyncQueue::Actions, id)});
    REQUIRE(second != 0);
    rig.Commit(failed); // the first toast goes while the second one still offers its Undo
    CHECK(rig.discards->IsHeld(SyncQueue::Actions, id));
    rig.Undo(second);
    CHECK(rig.undone.Restored == 1);
    CHECK(rig.ReplayComments() == std::vector<std::string>{"only copy"});
}

TEST_CASE("QueuedRowDiscards: two discards on offer at once are undone and committed each on its own") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t first = rig.QueueComment("first");
    const std::int64_t second = rig.QueueComment("second");
    const std::int64_t third = rig.QueueComment("third");
    const std::uint64_t older = rig.Discard({Ref(SyncQueue::Actions, first), Ref(SyncQueue::Actions, second)});
    // Discard all while the older Undo is still up: only the row it does not hold is new.
    const std::uint64_t newer = rig.Discard({Ref(SyncQueue::Actions, second), Ref(SyncQueue::Actions, third)});
    CHECK(rig.discards->RowsIn(older) == 2);
    CHECK(rig.discards->RowsIn(newer) == 1);
    rig.Undo(older); // the older toast first
    CHECK(rig.undone.Restored == 2);
    CHECK(rig.discards->RowsIn(older) == 0);
    CHECK(rig.discards->IsHeld(SyncQueue::Actions, third));
    rig.Commit(newer);
    CHECK(rig.ReplayComments() == std::vector<std::string>{"first", "second"});
    CHECK(rig.cache->LoadDeadPendingActions().empty());
}

TEST_CASE("QueuedRowDiscards: a conflicted edit keeps its conflict through Undo, and a commit deletes it") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t plain = rig.QueueEdit("plain");
    const std::int64_t conflicted = rig.cache->EnqueuePendingFieldEdit("Jira", "ABC-2", "summary", "{}");
    rig.cache->MarkFieldEditConflict(conflicted, "{\"kind\":\"text\"}");
    const std::vector<QueuedRowRef> both = {Ref(SyncQueue::FieldEdits, plain), Ref(SyncQueue::FieldEdits, conflicted)};
    std::uint64_t batch = rig.Discard(both);
    CHECK(rig.notDiscarded == 0);
    CHECK(rig.queue.Snapshot()->PendingEdits.empty());
    CHECK(rig.queue.Snapshot()->DeadEdits.empty());
    // Held in the live table, where a grid undo of the same field looks for an edit to queue behind.
    REQUIRE(rig.queue.GetPendingFieldEdits().size() == 1);
    CHECK(rig.queue.GetPendingFieldEdits()[0].Id == conflicted);
    rig.Undo(batch);
    CHECK(rig.undone.Restored == 2);
    REQUIRE(rig.queue.Snapshot()->PendingEdits.size() == 2);
    CHECK(rig.queue.Snapshot()->PendingEdits[1].HasMergeConflict);

    batch = rig.Discard(both);
    rig.deps.CacheImpl->DeletePendingFieldEditThrows = true;
    rig.Commit(batch);
    CHECK(rig.stillQueued == 1); // said so, and shown again
    CHECK(rig.deletedBatches == 0);
    REQUIRE(rig.queue.Snapshot()->PendingEdits.size() == 1);
    CHECK(rig.queue.Snapshot()->PendingEdits[0].Id == conflicted);
    rig.deps.CacheImpl->DeletePendingFieldEditThrows = false;
    rig.Commit(rig.Discard({Ref(SyncQueue::FieldEdits, conflicted)}));
    CHECK(rig.deletedBatches == 1);
    CHECK(rig.cache->LoadPendingFieldEdits().empty());
    CHECK(rig.cache->LoadDeadPendingFieldEdits().empty());
}

TEST_CASE("QueuedRowDiscards: what prune_dead reads leaves out a row whose Undo is on offer") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t create = rig.cache->EnqueuePendingCreate("Jira", "{}");
    const std::int64_t edit = rig.QueueEdit("x");
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Creates, create), Ref(SyncQueue::FieldEdits, edit)});
    CHECK(rig.cache->LoadDeadPendingCreates().size() == 1);
    CHECK(rig.queue.GetDeadPendingCreates().empty());
    CHECK(rig.queue.GetDeadPendingFieldEdits().empty());
    rig.Undo(batch);
    CHECK(rig.undone.Restored == 2);
}

TEST_CASE("QueuedRowDiscards: a batch never touches a cache that replaced its own") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t id = rig.QueueComment("old database");
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Actions, id)});
    const auto fresh = std::make_shared<smatchet_tests::FakeSyncCache>();
    const std::int64_t other = fresh->EnqueuePendingAction("Jira", "comment_add", "ABC-2", "{}", "pending");
    REQUIRE(other == id); // the recreated database numbers its rows from 1 again
    rig.cache = fresh;
    rig.deps.Current = fresh;
    rig.actions.PublishSnapshot(*fresh);
    CHECK(rig.actions.Snapshot()->Pending.empty()); // the new row has the held id
    rig.Commit(batch);
    CHECK(rig.deletedBatches == 0);
    CHECK(fresh->LoadPendingActions().size() == 1);
    CHECK_FALSE(rig.discards->IsHeld(SyncQueue::Actions, id));
    CHECK(rig.actions.Snapshot()->Pending.size() == 1); // shown and sent again
}

TEST_CASE("QueuedRowDiscards: a create that stayed queued never deletes the edit with the same id") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    const std::int64_t edit = rig.QueueEdit("keep me");
    const std::int64_t create = rig.queue.QueueCreateOffline(Draft("Printer"));
    REQUIRE(create == edit);
    rig.deps.CacheImpl->DiscardPendingRowRefuses = true;
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Creates, create)});
    CHECK(rig.notDiscarded == 1);
    CHECK_FALSE(rig.discards->IsHeld(SyncQueue::Creates, create));
    rig.Commit(batch);
    CHECK(rig.deletedBatches == 0);
    CHECK(rig.cache->HasPendingRow(SyncQueue::Creates, create));
    CHECK(rig.cache->HasPendingRow(SyncQueue::FieldEdits, edit));
}

// The row is open as a draft and is discarded in the queue panel. Once the draft reached the tracker, Undo must not
// queue the issue again.
TEST_CASE("QueuedRowDiscards: Undo does not bring back a create whose draft was filed meanwhile (#3256)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    REQUIRE(rig.queue.QueueCreateOffline(Draft("Printer")) > 0);
    const PendingCreate row = rig.queue.GetPendingCreates().at(0);
    IssueDraft opened = Draft("Printer, 2nd floor");
    opened.ReplacesPending = rig.queue.HoldPendingCreate(row);
    REQUIRE(opened.ReplacesPending);
    const auto file = [&](const std::string& site) {
        rig.queue.RunLiveCreate(*rig.deps.BackendImpl, rig.cache.get(), site, opened, RequiredFieldSet(),
                                std::vector<TrackerField>());
    };
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Creates, row.Id)});
    REQUIRE(rig.cache->LoadPendingCreates().empty());

    SUBCASE("created") {
        rig.deps.BackendImpl->EnqueueCreateIssueSuccess("ABC-7");
        file(row.BackendKey);
        rig.Undo(batch);
        CHECK(rig.undone.Gone == 1);
        CHECK(rig.cache->LoadPendingCreates().empty());
        CHECK(rig.cache->LoadDeadPendingCreates().empty());
    }
    SUBCASE("created, with the Undo landing between the two reads that look for the row") {
        struct UndoBetweenReads : smatchet_tests::FakeSyncCache {
            std::vector<DeadPendingCreate> LoadDeadPendingCreates() override {
                const std::vector<DeadPendingCreate> before = smatchet_tests::FakeSyncCache::LoadDeadPendingCreates();
                for (const DeadPendingCreate& row : before) {
                    UndoDiscardedRow(SyncQueue::Creates, row.OriginalId);
                }
                return smatchet_tests::FakeSyncCache::LoadDeadPendingCreates();
            }
        } cache;
        IssueDraft draft = Draft("Printer");
        REQUIRE(cache.EnqueuePendingCreate(row.BackendKey, row.Payload) > 0);
        const PendingCreate queued = cache.LoadPendingCreates().at(0);
        draft.ReplacesPending = rig.queue.HoldPendingCreate(queued);
        REQUIRE(draft.ReplacesPending);
        REQUIRE(cache.DiscardPendingRow(SyncQueue::Creates, queued.Id));
        rig.deps.BackendImpl->EnqueueCreateIssueSuccess("ABC-7");
        rig.queue.RunLiveCreate(*rig.deps.BackendImpl, &cache, row.BackendKey, draft, RequiredFieldSet(),
                                std::vector<TrackerField>());
        CHECK(cache.LoadPendingCreates().empty());
    }
    SUBCASE("maybe created: it waits in the failed list") {
        rig.deps.BackendImpl->EnqueueCreateIssueFailure(TrackerErrorServer("HTTP 500: internal error", 500));
        file(row.BackendKey);
        rig.Undo(batch);
        CHECK(rig.undone.Gone == 1);
        CHECK(rig.cache->LoadPendingCreates().empty());
        CHECK(rig.queue.GetDeadPendingCreates().size() == 1);
    }
    SUBCASE("created on another site: Undo brings the row back for its own") {
        rig.deps.BackendImpl->EnqueueCreateIssueSuccess("OTHER-1");
        file("Jira@another-site.example");
        rig.Undo(batch);
        CHECK(rig.undone.Restored == 1);
        CHECK(rig.cache->LoadPendingCreates().size() == 1);
    }
}

TEST_CASE("QueuedRowDiscards: a comment waits for a file whose discard can still be undone") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    Rig rig;
    smatchet::pendingaction::AttachmentActionPayload file;
    file.StagedId = std::string(32, 'a');
    file.FileName = "a.png";
    file.SizeBytes = 3;
    file.Sha256 = std::string(64, '0');
    const std::int64_t upload = rig.cache->EnqueuePendingAction(
        "Jira", "attachment_add", "ABC-1", smatchet::pendingaction::BuildAttachmentActionPayload(file), "pending");
    rig.cache->EnqueuePendingAction(
        "Jira", "comment_add", "ABC-1",
        smatchet::pendingaction::BuildCommentActionPayload("see a.png", 1000, {file.StagedId}), "pending");
    const std::uint64_t batch = rig.Discard({Ref(SyncQueue::Actions, upload)});
    CHECK(rig.ReplayComments().empty());
    rig.Commit(batch);
    CHECK(rig.ReplayComments() == std::vector<std::string>{"see a.png"});
}
