// What becomes of a cached issue the pane's query no longer returns (#3169): a query change, a deleted issue, a queued
// offline edit, the 30-day clean-up, and the first read of a pane that has not synced yet. Real headless AppController
// over a file database.

#include <doctest/doctest.h>

#include "../support/FakeTicketSyncDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/LocalCacheManagerTestAccess.h"
#include "../support/NoThreadCanStart.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "LocalCacheManager.h"
#include "Persistence/CacheRetentionPolicyPure.h"
#include "Sync/TicketSyncService.h"
#include "TimeNowPure.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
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

constexpr std::int64_t kDay = 24 * 60 * 60;

/// Runs one due retention sweep to its end.
void RunSweep(AppController& app, LocalCacheManager& cache) {
    cache.SetCacheMetaValue("retention_sweep_last_at", "0");
    app.MakeCacheRetentionCheckDueForTest();
    app.TickAllContexts();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    std::string last = "0";
    while (last == "0" && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        REQUIRE(cache.TryGetCacheMetaValue("retention_sweep_last_at", last));
    }
    REQUIRE(last != "0");
    while (app.CacheRetentionSweepRunningForTest() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE_FALSE(app.CacheRetentionSweepRunningForTest());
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
        App.StartStartupCacheOpenForTest(Db.Path, Key); // as a real start: the left-view history is wired too
        REQUIRE(App.WaitForLocalCacheOpen(std::chrono::seconds(20)));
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
        ViewsStore views;
        ViewDefinition view;
        view.Id = "view-1";
        view.Name = "View";
        view.Jql = query;
        views.Views.push_back(view);
        views.ActiveViewId = view.Id;
        Pane->ticketSync_->SyncWithBackend(&Cfg, &views, smatchet::sync::SyncMode::Full);
        REQUIRE(PumpUntil([&]() { return !Pane->ticketSync_->IsActive(); }));
    }

    void Sweep() { RunSweep(App, *Cache); }
    /// The row was last fetched and last listed at `seenAt`.
    void SetSeen(const std::string& id, std::int64_t seenAt) {
        const std::string at = std::to_string(seenAt);
        const std::string where = " WHERE ticket_id = '" + id + "';";
        LocalCacheManagerTestAccess::Exec(*Cache, ("UPDATE ticket_last_seen SET seen_at = " + at + where +
                                                   "UPDATE ticket_sync_meta SET synced_at = " + at + where)
                                                      .c_str());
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
        ProbeAgain();
    }
    void ProbeAgain() {
        Pane->nextChangePollAt = std::chrono::steady_clock::time_point();
        App.TickChangeMonitors(Cfg);
    }
};

} // namespace

TEST_CASE("cached rows (#3169): a query change keeps the old query's rows in the cache and out of the view") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1"), Row("A-2"), Row("BOTH-1")});
    REQUIRE(rig.Cached() == Ids({"A-1", "A-2", "BOTH-1"}));

    rig.Sync("project = B", {Row("B-1"), Row("BOTH-1")});
    CHECK(rig.Shown() == Ids({"B-1", "BOTH-1"}));
    CHECK(rig.Cached() == Ids({"A-1", "A-2", "B-1", "BOTH-1"}));
    rig.App.RefreshLocalData(); // a read of the cache does not bring them back either
    CHECK(rig.Shown() == Ids({"B-1", "BOTH-1"}));
}

TEST_CASE("cached rows (#3169): the same query again drops a row that left the view, and keeps it cached") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1"), Row("A-2")});
    rig.Sync("project = A", {Row("A-1")});
    CHECK(rig.Shown() == Ids({"A-1"}));
    CHECK(rig.Cached() == Ids({"A-1", "A-2"}));
}

TEST_CASE("cached rows (#3169): an issue the tracker says is deleted leaves the cache at once") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1"), Row("A-2"), Row("A-3")});
    const std::int64_t edit =
        rig.Cache->EnqueuePendingFieldEdit(rig.Key, "A-3", "summary", "{\"summary\":\"offline\"}");

    rig.ProbeWithTheRestDeleted({Row("A-1")});
    REQUIRE(rig.PumpUntil([&]() { return rig.Shown() == Ids({"A-1"}); }));
    CHECK(rig.PumpUntil([&]() { return rig.Cached() == Ids({"A-1", "A-3"}); })); // an edit of A-3 is still queued
    CHECK(rig.Cache->LoadPendingFieldEdits().size() == 1u);

    rig.Sweep();
    CHECK(rig.Cached() == Ids({"A-1", "A-3"}));
    rig.Cache->DeletePendingFieldEdit(edit);
    rig.Sweep();
    CHECK(rig.Cached() == Ids({"A-1"})); // nothing is queued for it any more: gone without waiting 30 days
}

#if defined(__GLIBC__)
TEST_CASE("cached rows: a change check is skipped, or still shown, when no worker can start") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1"), Row("A-2")});
    CachedTicket changed = Row("A-1");
    changed.fieldValues["summary"] = "changed";
    changed.fieldValues["updated"] = "2026-01-02T03:09:05.000+0000";
    rig.Tracker->SetFetchIssuesForKeysResult(true, {changed});
    {
        const smatchet_tests::NoThreadCanStart none;
        CHECK_NOTHROW(rig.ProbeWithTheRestDeleted({changed})); // called from the frame: nothing may leave it
    }
    CHECK(rig.Tracker->FetchRosterCallCount() == 0u);
    CHECK(rig.Pane->nextChangePollAt > std::chrono::steady_clock::now()); // not asked for again on every frame

    const std::chrono::system_clock::time_point anchor = rig.Pane->changeSinceAnchor;
    rig.ProbeAgain();
    {
        // The answer is applied, but neither the deleted row nor the changed one can be written to the cache.
        const smatchet_tests::NoThreadCanStart none;
        REQUIRE(rig.PumpUntil([&]() { return rig.Shown() == Ids({"A-1"}); }));
    }
    const std::shared_ptr<const std::vector<CachedTicket>> shown = rig.Pane->ActiveTicketsSnapshot();
    CHECK(shown->front().GetFieldValue("summary") == "changed");
    CHECK(rig.Pane->changeSinceAnchor > anchor); // the apply ran to its end
    CHECK(rig.Cached() == Ids({"A-1", "A-2"}));
}
#endif

TEST_CASE("cached rows (#3169): a reload that finds an issue deleted drops its row at once") {
    Rig rig;
    GridContextDepsAdapter(rig.App, *rig.Pane)
        .SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::AuthenticatedReachable);
    rig.Sync("project = A", {Row("A-1"), Row("A-2")});
    rig.Sync("project = A", {Row("A-1")}); // the tracker answers that A-2 no longer exists
    CHECK(rig.Shown() == Ids({"A-1"}));
    CHECK(rig.PumpUntil([&]() { return rig.Cached() == Ids({"A-1"}); }));
}

TEST_CASE("cached rows (#3169): the left-view reload's 404 drops the row, unless a pane still shows it") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1"), Row("A-2")});
    rig.Cache->SaveTickets(rig.Key, {Row("GONE-1")});
    rig.App.DropGoneIssueRowForTest(rig.Key, "A-2");
    rig.App.DropGoneIssueRowForTest(rig.Key, "GONE-1");
    CHECK(rig.PumpUntil([&]() { return rig.Cached() == Ids({"A-1", "A-2"}); }));
}

TEST_CASE(
    "cached rows (#3169): the sweep removes rows unseen for 30 days that no pane holds and nothing is queued for") {
    Rig rig;
    rig.Sync("project = A", {Row("OLD-1"), Row("OLD-2"), Row("QUEUED-1"), Row("HELD-1")});
    rig.Sync("project = B", {Row("HELD-1"), Row("B-1")});
    rig.Cache->EnqueuePendingFieldEdit(rig.Key, "QUEUED-1", "summary", "{}");
    rig.Sweep();
    CHECK(rig.Cached().size() == 5u); // all seen just now

    // The pane has been offline for 31 days and still shows B-1 and HELD-1.
    const std::int64_t now = TimeNowPure::NowUnixSeconds();
    rig.SetSeen("OLD-1", now - 31 * kDay);
    rig.SetSeen("OLD-2", now - 29 * kDay);
    rig.SetSeen("QUEUED-1", now - 31 * kDay);
    rig.SetSeen("HELD-1", now - 31 * kDay);
    rig.SetSeen("B-1", now - 31 * kDay);
    rig.Sweep();
    CHECK(rig.Cached() == Ids({"B-1", "HELD-1", "OLD-2", "QUEUED-1"}));
}

TEST_CASE("cached rows (#3169): the sites share one sweep's row limit, and the next sweep removes the rest") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    PersistentPanesFile panes;
    GridPaneDescriptor open;
    open.Id = "pane-1";
    open.BackendKey = "Jira";
    panes.Panes.push_back(open);
    panes.FocusedPaneId = open.Id;
    REQUIRE(ConfigManager::SavePanesToDisk(panes));
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.RestorePaneOwnedIdsForTest();
    const std::shared_ptr<LocalCacheManager> cache =
        std::dynamic_pointer_cast<LocalCacheManager>(GridContextDepsAdapter(app).CacheShared());
    REQUIRE(cache);
    const std::vector<std::string> sites = {"Jira@x", "Jira@y"}; // no open tab uses either
    constexpr std::size_t kPerSite = smatchet::persistence::kExpiredRowsPerSweep / 2 + 10;
    std::vector<CachedTicket> rows(kPerSite);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].id = "OLD-" + std::to_string(i);
    }
    for (const std::string& site : sites) {
        cache->SaveTickets(site, rows);
    }
    cache->StampCacheNamespacesSeen(sites, TimeNowPure::NowUnixSeconds());
    LocalCacheManagerTestAccess::Exec(*cache, "UPDATE ticket_last_seen SET seen_at = 1");
    const auto left = [&]() {
        return cache->GetAllTicketIds(sites[0]).size() + cache->GetAllTicketIds(sites[1]).size();
    };
    RunSweep(app, *cache);
    CHECK(left() == 2 * kPerSite - smatchet::persistence::kExpiredRowsPerSweep);
    RunSweep(app, *cache);
    CHECK(left() == 0u);
}

TEST_CASE("cached rows (#3169): a closed tab holds no row, in the session or after a restart") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    const std::string key = "Jira@x";
    PersistentPanesFile panes;
    GridPaneDescriptor open;
    open.Id = "pane-1";
    open.BackendKey = "Jira";
    panes.Panes.push_back(open);
    panes.FocusedPaneId = open.Id;
    REQUIRE(ConfigManager::SavePanesToDisk(panes));
    const auto cacheOf = [](AppController& app) {
        return std::dynamic_pointer_cast<LocalCacheManager>(GridContextDepsAdapter(app).CacheShared());
    };
    const auto ageAll = [](LocalCacheManager& cache) {
        LocalCacheManagerTestAccess::Exec(cache, "UPDATE ticket_last_seen SET seen_at = 1");
    };
    // "main" is also the id of the default context, which exists without a tab.
    bool restarted = false;
    std::string closedPane = "pane-2";
    SUBCASE("the first tab, in the session") { closedPane = "main"; }
    SUBCASE("after a restart") { restarted = true; }
    SUBCASE("the first tab, after a restart") {
        restarted = true;
        closedPane = "main";
    }
    const std::string otherSite = "Jira@y"; // no open tab uses it
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        const std::shared_ptr<LocalCacheManager> cache = cacheOf(app);
        REQUIRE(cache);
        cache->SaveTickets(key, {Row("OPEN-1"), Row("CLOSED-1")});
        cache->SaveTickets(otherSite, {Row("OTHER-1")});
        app.SetPaneOwnedTicketIdsForTest(otherSite, "pane-3", {"OTHER-1"});
        cache->StampCacheNamespacesSeen({key, otherSite}, TimeNowPure::NowUnixSeconds());
        app.SetPaneOwnedTicketIdsForTest(key, "pane-1", {"OPEN-1"});
        app.SetPaneOwnedTicketIdsForTest(key, closedPane, {"CLOSED-1"}); // no longer in the panes file
        REQUIRE(app.FlushPaneOwnedPersistForTest(std::chrono::seconds(20)));
        if (!restarted) {
            // The closed tab was on screen before, with its rows.
            GridLiveContext* const drawn = app.EnsurePaneContextLive(closedPane, "Jira", TrackerConfig());
            REQUIRE(drawn != nullptr);
            GridContextDepsAdapter(app, *drawn).SetCacheBackendKey(key);
            {
                std::lock_guard<std::mutex> lock(drawn->activeTicketsMutex_);
                drawn->ActiveTickets = {Row("CLOSED-1")};
            }
            ageAll(*cache);
            RunSweep(app, *cache);
            CHECK(cache->GetAllTicketIds(key) == Ids({"OPEN-1"}));
            CHECK(cache->GetAllTicketIds(otherSite).empty());
            return;
        }
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.RestorePaneOwnedIdsForTest();
    std::vector<std::string> ids;
    CHECK(app.TryGetPaneOwnedTicketIdsForTest(key, "pane-1", ids));
    CHECK_FALSE(app.TryGetPaneOwnedTicketIdsForTest(key, closedPane, ids));
    const std::shared_ptr<LocalCacheManager> cache = cacheOf(app);
    REQUIRE(cache);
    {
        // The start-up refresh fills the default context although no tab shows it.
        GridContextDepsAdapter defaultPane(app);
        defaultPane.SetCacheBackendKey(key);
        std::lock_guard<std::mutex> lock(defaultPane.ActiveTicketsMutex());
        defaultPane.ActiveTickets().push_back(Row("CLOSED-1"));
    }
    app.DropGoneIssueRowForTest(key, "CLOSED-1"); // no open pane waits to learn that it is gone
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (cache->GetAllTicketIds(key).size() != 1u && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(cache->GetAllTicketIds(key) == Ids({"OPEN-1"}));
    REQUIRE(app.FlushPaneOwnedPersistForTest(std::chrono::seconds(20)));
    CHECK(cache->LoadLookupsAllBackends("pane_owned_ids").size() == 1u); // the closed tab's saved set is deleted
}

TEST_CASE("cached rows (#3169): no row ages out while it is unknown what the panes hold") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    const std::shared_ptr<LocalCacheManager> cache =
        std::dynamic_pointer_cast<LocalCacheManager>(GridContextDepsAdapter(app).CacheShared());
    REQUIRE(cache);
    cache->SaveTickets("Jira@x", {Row("A-1")});
    cache->StampCacheNamespacesSeen({"Jira@x"}, TimeNowPure::NowUnixSeconds());
    LocalCacheManagerTestAccess::Exec(*cache, "UPDATE ticket_last_seen SET seen_at = 1");
    RunSweep(app, *cache);
    CHECK(cache->GetAllTicketIds("Jira@x").size() == 1u); // no pane has recorded what it holds
}

TEST_CASE("cached rows (#3169): a pane that has not synced yet starts from what the panes of its site hold") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1")});
    rig.Cache->SaveTickets(rig.Key, {Row("OLD-1")}); // no pane's query returned this one
    REQUIRE(rig.App.EnsurePaneContextLive("pane-2", "Jira", rig.Cfg) != nullptr);
    rig.App.SetFocusedPane("pane-2");
    rig.App.RefreshLocalData();
    CHECK(Rig::IdsOf(rig.App.GetActiveTicketsSnapshot()) == Ids({"A-1"}));
}

TEST_CASE("cached rows (#3169): a row saved in a pane before its first answer stays, on refresh and in the sweep") {
    Rig rig;
    rig.Sync("project = A", {Row("A-1")});
    GridLiveContext* const second = rig.App.EnsurePaneContextLive("pane-2", "Jira", rig.Cfg);
    REQUIRE(second != nullptr);
    rig.App.SetFocusedPane("pane-2");
    rig.Cache->SaveTickets(rig.Key, {Row("NEW-1")});
    {
        std::lock_guard<std::mutex> lock(second->activeTicketsMutex_);
        second->ActiveTickets.push_back(Row("NEW-1"));
    }
    rig.App.RefreshLocalData();
    CHECK(Rig::IdsOf(rig.App.GetActiveTicketsSnapshot()) == Ids({"A-1", "NEW-1"}));
    rig.SetSeen("NEW-1", 1);
    rig.Sweep();
    CHECK(rig.Cached() == Ids({"A-1", "NEW-1"}));
}

TEST_CASE("cached rows (#3169): the rows of a site whose open tab has recorded nothing do not age out") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "row-retention.example.atlassian.net";
    ConfigManager::Save(cfg);
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(ConfigManager::Load());
    const std::string otherSite = "Jira@y";
    PersistentPanesFile panes;
    GridPaneDescriptor open;
    open.Id = "pane-1";
    open.BackendKey = "Jira";
    panes.Panes.push_back(open);
    panes.FocusedPaneId = open.Id;
    bool otherSiteUnknown = false;
    SUBCASE("every tab names its tracker") {}
    SUBCASE("a tab names no tracker, so it may be any site's") {
        otherSiteUnknown = true;
        GridPaneDescriptor unnamed;
        unnamed.Id = "pane-2";
        panes.Panes.push_back(unnamed);
    }
    REQUIRE(ConfigManager::SavePanesToDisk(panes));
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.RestorePaneOwnedIdsForTest();
    const std::shared_ptr<LocalCacheManager> cache =
        std::dynamic_pointer_cast<LocalCacheManager>(GridContextDepsAdapter(app).CacheShared());
    REQUIRE(cache);
    cache->SaveTickets(key, {Row("A-1")});
    cache->SaveTickets(otherSite, {Row("B-1")});
    cache->StampCacheNamespacesSeen({key, otherSite}, TimeNowPure::NowUnixSeconds());
    LocalCacheManagerTestAccess::Exec(*cache, "UPDATE ticket_last_seen SET seen_at = 1");
    RunSweep(app, *cache);
    CHECK(cache->GetAllTicketIds(key) == Ids({"A-1"}));
    CHECK(cache->GetAllTicketIds(otherSite).empty() == !otherSiteUnknown);
}
