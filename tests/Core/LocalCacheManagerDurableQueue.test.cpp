// The offline queue survives a power loss (audit finding DAT-01): every write of a queued row reaches the disk before
// the call returns. Without that, the last commits can be rolled back: a change the user was told is queued is gone,
// and a row already claimed and sent is sent again. The ticket cache stays without the flush, it can be fetched again.

#include "../support/TempDbFile.h"
#include "../support/WalSyncCounter.h"

#include "LocalCacheManager.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

using smatchet_tests::TempDbFile;
using smatchet_tests::WalSyncCounter;

namespace {

constexpr const char* kBk = "Jira@site.example#1";

/// Calls `write` and says whether the log was flushed before it returned.
bool ReachesTheDisk(const WalSyncCounter& log, const std::function<void()>& write) {
    const int before = log.Flushes();
    write();
    return log.Flushes() > before;
}

std::int64_t AddEdit(LocalCacheManager& cache, const std::string& backendKey) {
    PendingFieldEditRecord edit;
    edit.IssueKey = "P-1";
    edit.FieldId = "summary";
    edit.FieldsPayloadJson = "{\"summary\":\"x\"}";
    edit.BackendKey = backendKey;
    return cache.AddPendingFieldEdit(edit);
}

std::int64_t AddAction(LocalCacheManager& cache) {
    return cache.EnqueuePendingAction(kBk, "comment", "P-1", "{}", PendingActionState::kPending);
}

} // namespace

TEST_CASE("offline queue: every write of a queued row reaches the disk before the call returns (DAT-01)") {
    const WalSyncCounter log;
    const TempDbFile file("smatchet_durable_queue_");
    LocalCacheManager cache(file.Path());
    CachedTicket ticket;
    ticket.id = "P-1";
    ticket.fieldValues["summary"] = "s";
    cache.SaveTicket(kBk, ticket); // the first write to a new log flushes its header in any mode

    // A ticket is not a queued change: no flush, before and after a queue write.
    ticket.fieldValues["summary"] = "t";
    CHECK_FALSE(ReachesTheDisk(log, [&] { cache.SaveTicket(kBk, ticket); }));

    SUBCASE("creates") {
        std::int64_t id = 0;
        CHECK(ReachesTheDisk(log, [&] { id = cache.EnqueuePendingCreate(kBk, "{\"summary\":\"x\"}"); }));
        CHECK(ReachesTheDisk(log, [&] { cache.UpdatePendingCreatePayload(id, "{\"summary\":\"y\"}"); }));
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.ClaimPendingCreate(id)); }));
        CHECK(ReachesTheDisk(log, [&] { cache.ReleasePendingCreate(id, 1, "offline"); }));
        CHECK(ReachesTheDisk(log, [&] { cache.UpdatePendingCreate(id, 2, "again"); }));
        CHECK(ReachesTheDisk(log, [&] { cache.ArchivePendingCreate(id, "max_attempts", "no"); }));
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.RestoreDeadPendingCreate(id)); }));
        id = cache.LoadPendingCreates().at(0).Id;
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.DiscardPendingCreate(id)); }));
        id = cache.EnqueuePendingCreate(kBk, "{}");
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.DeletePendingCreate(id)); }));
        id = cache.EnqueuePendingCreate(kBk, "{}");
        cache.ArchivePendingCreate(id, "max_attempts", "no");
        const std::int64_t dead = cache.LoadDeadPendingCreates().at(0).DeadId;
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.DeleteDeadPendingCreates({dead}).size() == 1u); }));
    }
    SUBCASE("field edits") {
        std::int64_t id = 0;
        CHECK(ReachesTheDisk(log, [&] { id = AddEdit(cache, kBk); }));
        CHECK(ReachesTheDisk(log, [&] { cache.UpdatePendingFieldEdit(id, 1, "offline"); }));
        CHECK(ReachesTheDisk(log, [&] { cache.MarkFieldEditConflict(id, "{}"); }));
        CHECK(ReachesTheDisk(log, [&] { cache.ResolveFieldEditConflict(id, "{\"summary\":\"z\"}"); }));
        CHECK(ReachesTheDisk(log, [&] { cache.ArchivePendingFieldEdit(id, "replay_rejected", "no"); }));
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.RestoreDeadPendingFieldEdit(id)); }));
        id = cache.LoadPendingFieldEdits().at(0).Id;
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.DeletePendingFieldEdit(id)); }));
        id = AddEdit(cache, kBk);
        cache.ArchivePendingFieldEdit(id, "replay_rejected", "no");
        const std::int64_t dead = cache.LoadDeadPendingFieldEdits().at(0).DeadId;
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.DeleteDeadPendingFieldEdits({dead}).size() == 1u); }));
    }
    SUBCASE("actions") {
        std::int64_t id = 0;
        CHECK(ReachesTheDisk(log, [&] { id = AddAction(cache); }));
        CHECK(ReachesTheDisk(log, [&] {
            CHECK(cache.TransitionPendingAction(id, PendingActionState::kPending, PendingActionState::kSending, 1, ""));
        }));
        const std::int64_t claimedAt = cache.LoadPendingActions().at(0).ClaimedAtEpochSec;
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.TakeOverPendingActionClaim(id, claimedAt, 2, "late")); }));
        CHECK(ReachesTheDisk(log, [&] { cache.UpdatePendingAction(id, PendingActionState::kAmbiguous, 2, "cut"); }));
        CHECK(ReachesTheDisk(log, [&] { cache.ArchivePendingAction(id, "rejected", "no"); }));
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.RestoreDeadPendingAction(id)); }));
        id = cache.LoadPendingActions().at(0).Id;
        CHECK(ReachesTheDisk(log, [&] { cache.DeletePendingAction(id); }));
        id = AddAction(cache);
        cache.ArchivePendingAction(id, "rejected", "no");
        const std::int64_t dead = cache.LoadDeadPendingActions().at(0).DeadId;
        CHECK(ReachesTheDisk(log, [&] { cache.DeleteDeadPendingAction(dead); }));
    }
    SUBCASE("discard, Undo, and a row given to another account") {
        for (const SyncQueue queue : {SyncQueue::Creates, SyncQueue::FieldEdits, SyncQueue::Actions}) {
            CAPTURE(static_cast<int>(queue));
            const std::int64_t id = queue == SyncQueue::Creates      ? cache.EnqueuePendingCreate(kBk, "{}")
                                    : queue == SyncQueue::FieldEdits ? AddEdit(cache, kBk)
                                                                     : AddAction(cache);
            CHECK(ReachesTheDisk(log, [&] { CHECK(cache.DiscardPendingRow(queue, id)); }));
            CHECK(ReachesTheDisk(log, [&] { CHECK(cache.UndoDiscardedRow(queue, id)); }));
            PendingRowAccount from;
            from.BackendKey = kBk;
            from.Payload = queue == SyncQueue::FieldEdits ? "{\"summary\":\"x\"}" : "{}";
            PendingRowAccount to = from;
            to.BackendKey = "Jira@other.example#1";
            CHECK(ReachesTheDisk(log, [&] { CHECK(cache.ReassignPendingRow(queue, id, from, to)); }));
            REQUIRE(cache.DiscardPendingRow(queue, id));
            CHECK(ReachesTheDisk(log, [&] { CHECK(cache.DeleteDiscardedRow(queue, id)); }));
        }
    }
    SUBCASE("rows that move to another cache key") {
        cache.EnqueuePendingCreate(kBk, "{}");
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.MoveQueuedRows(kBk, "Jira@moved.example#1") == 1u); }));
        AddEdit(cache, "");
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.RunOneTimePendingQueueBackendKeyStamp(kBk) == 1u); }));
        CHECK(ReachesTheDisk(log,
                             [&] { CHECK(cache.RunOneTimeCacheIdentityRekey({{kBk, "Jira@again.example#1"}}) > 0u); }));
    }

    SUBCASE("edits proven to belong to an account") {
        const std::string from = "Linear@api.linear.app/unproven";
        ticket.fieldValues["url"] = "https://linear.app/acme/issue/P-1";
        cache.SaveTicket(from, ticket);
        PendingFieldEditRecord edit;
        edit.IssueKey = ticket.id;
        edit.FieldId = "summary";
        edit.FieldsPayloadJson = "{}";
        edit.OriginalValue = "s";
        edit.HasOriginalValue = true;
        edit.BackendKey = from;
        edit.QueuedAccount = "account-mark";
        cache.AddPendingFieldEdit(edit);
        CHECK(ReachesTheDisk(log, [&] {
            CHECK(cache.AdoptProvenFieldEdits(from, kBk, "https://linear.app/acme/", {"account-mark"}) == 1u);
        }));
    }
    SUBCASE("old creates at the retry cap") {
        cache.UpdatePendingCreate(cache.EnqueuePendingCreate(kBk, "{}"), 1000, "offline");
        CHECK(ReachesTheDisk(log, [&] { CHECK(cache.RunOneTimeLegacyDropPendingAtMaxAttempts() == 1u); }));
    }

    ticket.fieldValues["summary"] = "u";
    CHECK_FALSE(ReachesTheDisk(log, [&] { cache.SaveTicket(kBk, ticket); }));
}

// The table above cannot know a method added later. In the cache's sources, a function that takes the connection for
// itself (or a transaction on it) and writes a queue table does it through RunDurableTxn_. A helper that is handed the
// guard is its caller's business. Not scanned: the salvage and the carry-over, which run inside the open with a
// DurableCommits of their own.
TEST_CASE("offline queue: no source writes a queue table without RunDurableTxn_ (DAT-01)") {
    const auto hasOneOf = [](const std::string& text, const std::vector<const char*>& words) {
        return std::any_of(words.begin(), words.end(),
                           [&text](const char* word) { return text.find(word) != std::string::npos; });
    };
    const std::vector<const char*> queueTable = {"pending_", "TablesOf(", "kQueueTables", "RekeyQueues(",
                                                 "DeleteDeadRows("};
    const std::vector<const char*> write = {"INSERT ",      "UPDATE ",  "DELETE ",        "REPLACE ",
                                            "RekeyQueues(", "MoveSql(", "DeleteDeadRows("};
    const std::string sources = std::string(SMATCHET_TESTS_REPO_ROOT) + "/Source/Core/src/Persistence";
    std::size_t durable = 0;
    for (const auto& entry : ghc::filesystem::directory_iterator(sources)) {
        const std::string name = entry.path().filename().u8string();
        if (name.compare(0, 17, "LocalCacheManager") != 0 || entry.path().extension() != ".cpp" ||
            name == "LocalCacheManager_Salvage.cpp" || name == "LocalCacheManager_QueueCarryOver.cpp") {
            continue;
        }
        std::ifstream in(entry.path().u8string());
        REQUIRE(in.good());
        std::string text;
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            text += line + "\n";
        }
        // clang-format ends every function with a brace in the first column.
        std::size_t begin = 0;
        for (std::size_t end = text.find("\n}\n"); end != std::string::npos; end = text.find("\n}\n", begin)) {
            const std::string function = text.substr(begin, end - begin);
            begin = end + 3;
            if (!hasOneOf(function, queueTable) || !hasOneOf(function, write)) {
                continue;
            }
            const std::string place = name + ": " + function.substr(0, 400);
            CAPTURE(place);
            CHECK_FALSE(hasOneOf(function, {"RunTxn_(", "(*this, "}));
            durable += function.find("RunDurableTxn_(") != std::string::npos ? 1u : 0u;
        }
    }
    CHECK(durable >= 29u); // the scan found the writes at all
}
