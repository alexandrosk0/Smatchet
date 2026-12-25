// What becomes of a cached issue the pane's query no longer returns (#3169): a query change, a deleted issue, a queued
// offline edit, and the first read of a pane that has not synced yet. Real headless AppController over a file database.

#include <doctest/doctest.h>

#include "../support/FakeTicketSyncDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "LocalCacheManager.h"
#include "Sync/TicketSyncService.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using Ids = std::vector<std::string>;

struct TempDb {
    std::string Path;
    TempDb() { Path = ConfigManager::GetUserDataDirectory() + "cache_row_retention_test.sqlite"; }
    ~TempDb() {
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::remove((Path + suffix).c_str());
        }
    }
};

CachedTicket Row(const std::string& id) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = "summary of " + id;
    t.fieldValues["updated"] = "2026-01-02T03:04:05.000+0000";
    return t;
}

/// A Jira tracker on which an issue asked about by key alone no longer exists.
class DeletingTracker : public smatchet_tests::FakeTrackerClient {
  public:
    DeletingTracker() : smatchet_tests::FakeTrackerClient("Jira") {}
    Result<bool, TrackerError> ProbeIssueExists(const TrackerConfig&, const std::string&) override {
        return Result<bool, TrackerError>::Ok(false);
    }
};

/// One Jira pane over a file cache, with a scripted tracker.
struct Rig {
    smatchet_tests::OfflineQueueTestEnvGuard Env;
    TempDb Db;
    TrackerConfig Cfg = ConfigManager::Load();
    AppController App;
    GridLiveContext* Pane = nullptr;
    DeletingTracker* Tracker = nullptr; ///< owned by the pane
    std::shared_ptr<LocalCacheManager> Cache;
    std::string Key;

    Rig() {
        Cfg.TrackerType = "Jira";
        Cfg.Domain = "row-retention.example.atlassian.net";
        Key = smatchet::cache_keys::TrackerCacheBackendKey(Cfg);
        REQUIRE(App.OpenLocalCacheFileForTest(Db.Path));
        App.RestorePaneOwnedIdsForTest();
        App.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
        App.SetFocusedPane("pane-1");
        Pane = App.EnsurePaneContextLive("pane-1", "Jira", Cfg);
        REQUIRE(Pane != nullptr);
        std::unique_ptr<DeletingTracker> client = std::make_unique<DeletingTracker>();
        Tracker = client.get();
        GridContextDepsAdapter(App, *Pane).SetBackend(std::move(client), Key);
        REQUIRE(Pane->CacheBackendKeyCopy() == Key);
        Cache = std::dynamic_pointer_cast<LocalCacheManager>(GridContextDepsAdapter(App).CacheShared());
        REQUIRE(Cache);
    }

    template <typename Pred> bool PumpUntil(Pred done) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!done()) {
            if (std::chrono::steady_clock::now() > deadline) {
                return false;
            }
            App.mainThreadDispatcher.Drain();
            Pane->ticketSync_->TickStreamingApply();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return true;
    }

    /// Runs one complete sync of the pane with `query`, which the tracker answers with `rows`.
    void Sync(const std::string& query, const std::vector<CachedTicket>& rows) {
        Cfg.JqlQuery = query;
        Tracker->SetFetchIssuesResult(rows, /*fullSyncCompleted=*/true);
        const ViewsStore views;
        Pane->ticketSync_->SyncWithBackend(&Cfg, &views, smatchet::sync::SyncMode::Full);
        REQUIRE(PumpUntil([&]() { return !Pane->ticketSync_->IsActive(); }));
    }

    Ids Cached() const {
        Ids ids = Cache->GetAllTicketIds(Key);
        std::sort(ids.begin(), ids.end());
        return ids;
    }
    Ids Shown() const { return IdsOf(Pane->ActiveTicketsSnapshot()); }
    static Ids IdsOf(const std::shared_ptr<const std::vector<CachedTicket>>& rows) {
        Ids ids;
        if (rows) {
            std::transform(rows->begin(), rows->end(), std::back_inserter(ids),
                           [](const CachedTicket& t) { return t.id; });
        }
        std::sort(ids.begin(), ids.end());
        return ids;
    }

    /// One change-monitor cycle in which the tracker lists `listed` and answers that no other issue exists.
    void ProbeWithTheRestDeleted(const std::vector<CachedTicket>& listed) {
        Tracker->SetRosterSupported(true);
        TrackerRoster roster;
        for (const CachedTicket& row : listed) {
            TrackerRosterEntry entry;
            entry.Key = row.id;
            entry.Updated = row.GetFieldValue("updated");
            roster.Entries.push_back(entry);
        }
        roster.Complete = true;
        Tracker->SetRoster(roster);
        GridContextDepsAdapter(App, *Pane)
            .SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::AuthenticatedReachable);
        TrackerField status;
        status.Id = "status";
        status.Name = "Status";
        {
            std::lock_guard<std::mutex> lock(Pane->fieldCatalog.availableFieldsMutex_);
            Pane->fieldCatalog.AvailableFields =
                std::make_shared<const std::vector<TrackerField>>(std::vector<TrackerField>(1, status));
        }
        Cfg.TicketChangeMonitorEnabled = true;
        App.TickChangeMonitors(Cfg); // the first tick only sets the baseline
        Pane->nextChangePollAt = std::chrono::steady_clock::time_point();
        App.TickChangeMonitors(Cfg);
    }
};

} // namespace

TEST_CASE("cached rows (#3169): a complete sync deletes the rows its answer does not name, as after a query change") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1"), Row("A-2"), Row("BOTH-1")});
    REQUIRE(rig.Cached() == Ids({"A-1", "A-2", "BOTH-1"}));

    rig.Sync("project = B", {Row("B-1"), Row("BOTH-1")});
    CHECK(rig.Shown() == Ids({"B-1", "BOTH-1"}));
    CHECK(rig.Cached() == Ids({"B-1", "BOTH-1"}));
}

TEST_CASE("cached rows (#3169): a queued offline edit does not keep the row of an issue the query stops returning") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1"), Row("A-2")});
    rig.Cache->EnqueuePendingFieldEdit(rig.Key, "A-1", "summary", "{\"summary\":\"offline\"}");

    rig.Sync("project = B", {Row("B-1")});
    CHECK(rig.Cached() == Ids({"B-1"}));
    CHECK(rig.Cache->LoadPendingFieldEdits().size() == 1u); // the edit itself is never dropped
}

TEST_CASE("cached rows (#3169): an issue the tracker says is deleted leaves the cache at once") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1"), Row("A-2"), Row("A-3")});
    rig.Cache->EnqueuePendingFieldEdit(rig.Key, "A-3", "summary", "{\"summary\":\"offline\"}");

    rig.ProbeWithTheRestDeleted({Row("A-1")});
    REQUIRE(rig.PumpUntil([&]() { return rig.Shown() == Ids({"A-1"}); }));
    CHECK(rig.PumpUntil([&]() { return rig.Cached() == Ids({"A-1"}); })); // A-3 too, although an edit is queued
    CHECK(rig.Cache->LoadPendingFieldEdits().size() == 1u);
}

TEST_CASE("cached rows (#3169): a pane that has not synced yet starts from every cached row of its site") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1")});
    rig.Cache->SaveTickets(rig.Key, {Row("OLD-1")}); // no pane's query returned this one
    REQUIRE(rig.App.EnsurePaneContextLive("pane-2", "Jira", rig.Cfg) != nullptr);
    rig.App.SetFocusedPane("pane-2");
    rig.App.RefreshLocalData();
    CHECK(Rig::IdsOf(rig.App.GetActiveTicketsSnapshot()) == Ids({"A-1", "OLD-1"}));
}
