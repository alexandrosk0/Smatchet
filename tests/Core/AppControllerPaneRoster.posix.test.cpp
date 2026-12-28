// How a pane reads its roster from the local cache and what a single-ticket save does to it
// (docs/plans/cache-hardening.md RP-2): the refresh reads only the ids the pane's own sync recorded, a recorded
// empty set renders empty, and UpdateTicket applies the saved row to the pane in memory (admitting it into the pane's
// recorded set) instead of re-reading the namespace. Real headless AppController over a file database; the ordering
// of an in-flight read against a save is covered where it is decided, in ActiveRowMerge.test.cpp. Also what a pane
// keeps of its tracker's group members.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "LocalCacheManager.h"
#include "Persistence/ISyncCache.h"
#include "Sync/TicketSyncService.h"
#include "Ui/GroupReloadMarks.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

const char* const kKey = "Jira@pane-roster.example";

struct TempDb {
    std::string Path;
    TempDb() { Path = ConfigManager::GetUserDataDirectory() + "pane_roster_test.sqlite"; }
    ~TempDb() {
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::remove((Path + suffix).c_str());
        }
    }
};

CachedTicket Row(const std::string& id, const std::string& summary) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = summary;
    return t;
}

std::vector<std::string> SortedIds(const std::shared_ptr<const std::vector<CachedTicket>>& rows) {
    std::vector<std::string> ids;
    if (rows) {
        for (const CachedTicket& t : *rows) {
            ids.push_back(t.id);
        }
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

/// The roster's ids in the order the grid shows them when no column is sorted.
std::vector<std::string> IdsInOrder(const std::shared_ptr<const std::vector<CachedTicket>>& rows) {
    std::vector<std::string> ids;
    if (rows) {
        for (const CachedTicket& t : *rows) {
            ids.push_back(t.id);
        }
    }
    return ids;
}

std::string SummaryOf(const std::shared_ptr<const std::vector<CachedTicket>>& rows, const std::string& id) {
    if (rows) {
        for (const CachedTicket& t : *rows) {
            if (t.id == id) {
                return t.GetFieldValue("summary");
            }
        }
    }
    return std::string();
}

template <typename Pred> bool WaitUntil(Pred done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

/// A controller on a file cache holding A-1, A-2 (this pane's) and B-1 (a sibling pane's) under one backend key.
struct Rig {
    smatchet_tests::OfflineQueueTestEnvGuard Env;
    TempDb Db;
    AppController App;
    GridContextDepsAdapter Adapter{App};

    Rig() {
        REQUIRE(App.OpenLocalCacheFileForTest(Db.Path));
        Adapter.SetCacheBackendKey(kKey);
        const std::shared_ptr<ISyncCache> cache = Adapter.CacheShared();
        REQUIRE(cache);
        cache->SaveTickets(kKey, {Row("A-1", "one"), Row("A-2", "two"), Row("B-1", "sibling")});
    }
};

} // namespace

TEST_CASE("pane roster: a refresh reads only the ids the pane's own sync recorded") {
    Rig rig;
    rig.Adapter.PublishOwnedTicketIds({"A-2", "A-1"});
    rig.App.RefreshLocalData();
    CHECK(SortedIds(rig.App.GetActiveTicketsSnapshot()) == std::vector<std::string>({"A-1", "A-2"}));
}

TEST_CASE("pane roster: a pane that never recorded a set starts from the whole namespace") {
    Rig rig;
    rig.App.RefreshLocalData();
    CHECK(SortedIds(rig.App.GetActiveTicketsSnapshot()) == std::vector<std::string>({"A-1", "A-2", "B-1"}));
}

TEST_CASE("pane roster: a recorded empty set renders empty and leaks no sibling row") {
    Rig rig;
    rig.Adapter.PublishOwnedTicketIds({"A-1"});
    rig.App.RefreshLocalData();
    REQUIRE(SortedIds(rig.App.GetActiveTicketsSnapshot()).size() == 1u);
    rig.Adapter.PublishOwnedTicketIds({}); // the tombstone of a retired pane
    rig.App.RefreshLocalData();
    CHECK(SortedIds(rig.App.GetActiveTicketsSnapshot()).empty());
}

TEST_CASE("pane roster: a saved row the pane did not show is admitted and stays after a refresh") {
    Rig rig;
    rig.Adapter.PublishOwnedTicketIds({"A-1"});
    rig.App.RefreshLocalData();
    REQUIRE(SortedIds(rig.App.GetActiveTicketsSnapshot()) == std::vector<std::string>({"A-1"}));

    rig.App.UpdateTicket(Row("A-2", "two, edited")); // not in the pane's set yet
    REQUIRE(WaitUntil([&]() { return SummaryOf(rig.App.GetActiveTicketsSnapshot(), "A-2") == "two, edited"; }));
    // The edit is in the cache, and the pane now owns the row: a later refresh keeps it and still leaks no sibling.
    CachedTicket stored;
    REQUIRE(rig.Adapter.CacheShared()->TryGetTicket(kKey, "A-2", stored));
    CHECK(stored.GetFieldValue("summary") == "two, edited");
    rig.App.RefreshLocalData();
    const auto rows = rig.App.GetActiveTicketsSnapshot();
    CHECK(SortedIds(rows) == std::vector<std::string>({"A-1", "A-2"}));
    CHECK(SummaryOf(rows, "A-2") == "two, edited");
}

TEST_CASE("pane roster: an edit of a shown row lands in the roster and in the cache, in call order") {
    Rig rig;
    rig.Adapter.PublishOwnedTicketIds({"A-1", "A-2"});
    rig.App.RefreshLocalData();
    rig.App.UpdateTicket(Row("A-1", "first edit"));
    rig.App.UpdateTicket(Row("A-1", "second edit"));
    const auto stored = [&]() {
        CachedTicket t;
        return rig.Adapter.CacheShared()->TryGetTicket(kKey, "A-1", t) ? t.GetFieldValue("summary") : std::string();
    };
    REQUIRE(WaitUntil([&]() { return stored() == "second edit"; }));
    // The saves are serial: once the second one is stored, give the apply that follows it a moment, then check.
    REQUIRE(WaitUntil([&]() { return SummaryOf(rig.App.GetActiveTicketsSnapshot(), "A-1") == "second edit"; }));
    CHECK(SortedIds(rig.App.GetActiveTicketsSnapshot()) == std::vector<std::string>({"A-1", "A-2"}));
}

// The save of the first edit lands while the second one is already on screen (#3294). The second save is made to fail,
// so whatever the first one did to the roster is still there to see at the end.
TEST_CASE("pane roster: the save of an earlier edit never replaces a later edit on screen") {
    Rig rig;
    const std::shared_ptr<std::atomic<std::uint32_t>> applied = std::make_shared<std::atomic<std::uint32_t>>(0);
    rig.App.SetLocalDataRefreshCounterForTest(applied);
    rig.Adapter.PublishOwnedTicketIds({"A-1", "A-2"});
    rig.App.RefreshLocalData();
    {
        SQLite::Database other(rig.Db.Path, SQLite::OPEN_READWRITE);
        other.setBusyTimeout(5000);
        other.exec("CREATE TRIGGER fail_second BEFORE INSERT ON ticket_field_values_v2 "
                   "WHEN NEW.field_value = 'second edit' BEGIN SELECT RAISE(ABORT, 'scripted'); END");
    }
    const std::uint32_t before = applied->load();
    rig.App.UpdateTicket(Row("A-1", "first edit"));
    rig.App.UpdateTicket(Row("A-1", "second edit"));
    rig.App.UpdateTicket(Row("A-2", "marker")); // the saves are serial: once this one is applied, both others are over
    const auto stored = [&](const char* id) {
        CachedTicket t;
        return rig.Adapter.CacheShared()->TryGetTicket(kKey, id, t) ? t.GetFieldValue("summary") : std::string();
    };
    REQUIRE(WaitUntil([&]() { return applied->load() == before + 2 && stored("A-2") == "marker"; }));
    REQUIRE(stored("A-1") == "first edit");
    CHECK(SummaryOf(rig.App.GetActiveTicketsSnapshot(), "A-1") == "second edit");
}

// A change probe reads the tracker, the user edits a ticket, and then the probe's older copy lands (#3151).
TEST_CASE("pane roster: a change probe issued before a local edit does not undo it") {
    Rig rig;
    const auto withStamp = [](const std::string& id, const std::string& summary, const std::string& status,
                              const char* updated) {
        CachedTicket t = Row(id, summary);
        t.fieldValues["status"] = status;
        t.fieldValues["updated"] = updated;
        return t;
    };
    const char* const kHeld = "2026-01-02T03:04:05.000+0000";
    const char* const kNewer = "2026-01-02T03:09:05.000+0000";
    rig.Adapter.CacheShared()->SaveTickets(
        kKey, {withStamp("A-1", "one", "To Do", kHeld), withStamp("A-2", "two", "To Do", kHeld)});
    std::unique_ptr<smatchet_tests::FakeTrackerClient> client =
        std::make_unique<smatchet_tests::FakeTrackerClient>("Jira");
    smatchet_tests::FakeTrackerClient* const tracker = client.get();
    tracker->SetFetchIssuesResult({withStamp("A-1", "one", "To Do", kHeld), withStamp("A-2", "two", "To Do", kHeld)});
    rig.Adapter.SetBackend(std::move(client), kKey);
    rig.Adapter.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::AuthenticatedReachable);
    rig.Adapter.PublishOwnedTicketIds({"A-1", "A-2"});
    rig.App.RefreshLocalData();
    GridLiveContext* const pane = rig.App.EnsurePaneContextLive("main", "Jira");
    REQUIRE(pane != nullptr);
    TrackerField status;
    status.Id = "status";
    status.Name = "Status";
    pane->fieldCatalog.AvailableFields =
        std::make_shared<const std::vector<TrackerField>>(std::vector<TrackerField>(1, status));

    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "pane-roster.example";
    cfg.TicketChangeMonitorEnabled = true;
    const ViewsStore views;
    pane->ticketSync_ = std::make_unique<TicketSyncService>(rig.Adapter);
    rig.App.SyncWithBackend(&cfg, &views); // only a pane that has synced is probed (#3023)
    REQUIRE(WaitUntil([&]() {
        rig.App.mainThreadDispatcher.Drain();
        rig.App.TickStreamingApply();
        return !rig.App.IsSyncPendingOrActive();
    }));
    rig.Adapter.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::AuthenticatedReachable);
    tracker->SetFetchIssuesResult({withStamp("A-1", "one", "To Do", kHeld), withStamp("A-2", "two", "Done", kNewer)});
    rig.App.TickChangeMonitors(cfg); // the silent baseline
    pane->nextChangePollAt = std::chrono::steady_clock::time_point();
    const std::chrono::system_clock::time_point anchor = pane->changeSinceAnchor;
    rig.App.TickChangeMonitors(cfg); // the probe
    rig.App.UpdateTicket(withStamp("A-1", "one", "Done", kHeld));

    const auto statusOf = [&](const std::string& id) {
        const std::shared_ptr<const std::vector<CachedTicket>> rows = rig.App.GetActiveTicketsSnapshot();
        for (const CachedTicket& t : *rows) {
            if (t.id == id) {
                return t.GetFieldValue("status");
            }
        }
        return std::string();
    };
    REQUIRE(WaitUntil([&]() {
        rig.App.mainThreadDispatcher.Drain();
        return statusOf("A-2") == "Done"; // the probe has landed: a colleague's change to the other ticket shows
    }));
    CHECK(statusOf("A-1") == "Done");
    CHECK(pane->changeSinceAnchor == anchor); // the skipped row is read again by the next probe
    pane->ticketSync_.reset();                // before the adapter it reads
}

TEST_CASE("pane roster: a refresh in the middle of a sync keeps the rows the sync just loaded (#2987)") {
    Rig rig;
    rig.Adapter.PublishOwnedTicketIds({"A-1"}); // what the sync before this one recorded
    SUBCASE("a pane that showed rows") {}
    SUBCASE("a pane that came back after 30 s hidden: its recorded set is empty") {
        rig.Adapter.PublishOwnedTicketIds({});
    }
    rig.App.RefreshLocalData();
    // A batch of the running sync: A-2 is new in the view, and B-1 is a sibling's row this sync did not list.
    rig.Adapter.ResetSyncAppliedIds();
    rig.Adapter.NoteSyncAppliedIds({"A-2"});
    {
        std::lock_guard<std::mutex> lock(rig.Adapter.ActiveTicketsMutex());
        rig.Adapter.ActiveTickets().push_back(Row("A-2", "two"));
        rig.Adapter.SetActiveTicketsPublished(
            std::make_shared<const std::vector<CachedTicket>>(rig.Adapter.ActiveTickets()));
    }

    rig.App.RefreshLocalData(); // an issue was created, or a queued edit was sent

    const std::vector<std::string> ids = SortedIds(rig.App.GetActiveTicketsSnapshot());
    CHECK(std::count(ids.begin(), ids.end(), "A-2") == 1);
    CHECK(std::count(ids.begin(), ids.end(), "B-1") == 0);

    // The next session starts from nothing: a row only the last one listed is not kept for ever.
    rig.Adapter.ResetSyncAppliedIds();
    rig.App.RefreshLocalData();
    const std::vector<std::string> later = SortedIds(rig.App.GetActiveTicketsSnapshot());
    CHECK(std::count(later.begin(), later.end(), "A-2") == 0);
}

TEST_CASE("field catalog: its error and warning are read off the UI thread while a worker replaces them (#2988)") {
    Rig rig;
    GridLiveContext& pane = *rig.App.EnsurePaneContextLive("p", "Jira");
    rig.App.SetFocusedPane("p");
    std::atomic<bool> stop{false};
    std::thread writer([&]() { // a catalog fetch that keeps failing
        for (int i = 0; !stop.load(); ++i) {
            std::lock_guard<std::mutex> lock(pane.fieldCatalog.availableFieldsMutex_);
            pane.fieldCatalog.LastTrackerFieldCatalogError.assign(i % 2 == 0 ? 100u : 900u, i % 2 == 0 ? 'a' : 'b');
            pane.fieldCatalog.LastTrackerFieldCatalogWarning = pane.fieldCatalog.LastTrackerFieldCatalogError;
        }
    });
    const auto whole = [](const std::string& text) {
        return text.empty() || text == std::string(100, 'a') || text == std::string(900, 'b');
    };
    REQUIRE(WaitUntil([&]() { return !rig.App.GetFieldCatalogError().empty(); })); // the writer is running
    int torn = 0;
    for (int i = 0; i < 5000; ++i) {
        torn += whole(rig.App.GetFieldCatalogError()) && whole(rig.App.GetFieldCatalogWarning()) &&
                        whole(rig.Adapter.FocusedFieldCatalogWarning())
                    ? 0
                    : 1;
    }
    stop.store(true);
    writer.join();
    CHECK(torn == 0);
}

TEST_CASE("pane roster: a refresh of an empty roster lists the owned rows in the order the sync recorded") {
    Rig rig;
    rig.Adapter.CacheShared()->SaveTickets(kKey, {Row("A-10", "ten")});
    rig.Adapter.PublishOwnedTicketIds({"A-2", "A-10", "A-1"}); // the order the pane's sync recorded
    rig.App.RefreshLocalData();
    CHECK(IdsInOrder(rig.App.GetActiveTicketsSnapshot()) == std::vector<std::string>({"A-2", "A-10", "A-1"}));
}

TEST_CASE("pane roster: a refresh that lands on shown rows keeps their order and puts new rows last") {
    Rig rig;
    rig.Adapter.CacheShared()->SaveTickets(kKey, {Row("A-10", "ten")});
    {
        std::lock_guard<std::mutex> lock(rig.Adapter.ActiveTicketsMutex());
        rig.Adapter.ActiveTickets() = {Row("A-1", "one"), Row("A-2", "two"), Row("A-10", "ten")};
    }
    rig.App.RefreshLocalData(); // no recorded set: the startup read of the whole namespace
    CHECK(IdsInOrder(rig.App.GetActiveTicketsSnapshot()) == std::vector<std::string>({"A-1", "A-2", "A-10", "B-1"}));
}

TEST_CASE("pane roster: rows a running sync loaded keep their place in the grid over a refresh (#2987)") {
    Rig rig;
    rig.Adapter.PublishOwnedTicketIds({"A-1"}); // what the sync before this one recorded
    rig.Adapter.ResetSyncAppliedIds();
    rig.Adapter.NoteSyncAppliedIds({"A-2", "A-1"}); // the tracker lists the new issue first
    {
        std::lock_guard<std::mutex> lock(rig.Adapter.ActiveTicketsMutex());
        rig.Adapter.ActiveTickets() = {Row("A-2", "two"), Row("A-1", "one")};
    }
    rig.App.RefreshLocalData();
    CHECK(IdsInOrder(rig.App.GetActiveTicketsSnapshot()) == std::vector<std::string>({"A-2", "A-1"}));
}

namespace {

TrackerUser Member(const std::string& name) {
    TrackerUser user;
    user.AccountId = name;
    user.DisplayName = name;
    return user;
}

/// Answers with one member and counts the lookups. `OnFetch` runs once, while a lookup is out.
class GroupClient : public smatchet_tests::FakeTrackerClient {
  public:
    int Lookups = 0;
    bool Down = false;
    std::function<void()> OnFetch;
    explicit GroupClient(const std::string& member) : FakeTrackerClient("Jira") {
        EnableActivity(true);
        SetGroupMembers("team", {Member(member)});
    }
    Result<std::vector<TrackerUser>, TrackerError> FetchGroupMembers(const TrackerConfig& cfg,
                                                                     const std::string& groupName) override {
        ++Lookups;
        const std::function<void()> act = std::move(OnFetch);
        OnFetch = nullptr;
        if (act) {
            act();
        }
        if (Down) {
            return Result<std::vector<TrackerUser>, TrackerError>::Err(TrackerErrorTransport("unreachable"));
        }
        return FakeTrackerClient::FetchGroupMembers(cfg, groupName);
    }
};

/// Makes `domain` the Jira site of the settings and returns its cache key.
std::string UseSite(const std::string& domain) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = domain;
    cfg.Email = "a@example.com";
    cfg.ApiToken = "token";
    ConfigManager::Save(cfg);
    return smatchet::cache_keys::TrackerCacheBackendKey(cfg);
}

std::string OnlyMember(const Result<std::vector<TrackerUser>>& r) {
    return r.has_value() && r.value().size() == 1u ? r.value().front().DisplayName : std::string();
}

} // namespace

TEST_CASE("group members: a pane asks its tracker once and keeps the answer for that site only (#2990)") {
    Rig rig;
    GridLiveContext* const pane = rig.App.EnsurePaneContextLive("p", "Jira");
    REQUIRE(pane != nullptr);
    const auto first = std::make_shared<GroupClient>("Ana");
    const std::string firstKey = UseSite("first.atlassian.net");
    (void)pane->InstallBackend(first, firstKey);
    CHECK(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Ana");
    CHECK(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Ana");
    CHECK(first->Lookups == 1);

    const auto second = std::make_shared<GroupClient>("Bo");
    const std::string secondKey = UseSite("second.atlassian.net");
    REQUIRE(secondKey != firstKey);
    // Preferences names the new site while the pane still shows the old one: neither may be asked for the other.
    CHECK_FALSE(rig.App.FetchPaneGroupMembers("p", "team", true).has_value());
    CHECK(first->Lookups == 1);
    (void)pane->InstallBackend(second, secondKey);
    REQUIRE(pane->LatchBackend().CacheKey == secondKey);
    CHECK(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Bo");
    CHECK(first->Lookups == 1);
    CHECK(second->Lookups == 1);
}

TEST_CASE("group members: a reload asks the tracker again and keeps the new answer (#2990)") {
    Rig rig;
    GridLiveContext* const pane = rig.App.EnsurePaneContextLive("p", "Jira");
    REQUIRE(pane != nullptr);
    const auto client = std::make_shared<GroupClient>("Ana");
    (void)pane->InstallBackend(client, UseSite("first.atlassian.net"));
    REQUIRE(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Ana");
    client->SetGroupMembers("team", {Member("Cy")});
    CHECK(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Ana");
    CHECK(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team", true)) == "Cy");
    CHECK(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Cy");
    CHECK(client->Lookups == 2);

    // A reload that fails keeps the last known names.
    client->Down = true;
    CHECK_FALSE(rig.App.FetchPaneGroupMembers("p", "team", true).has_value());
    CHECK(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Cy");
}

TEST_CASE("group members: an answer that arrives after a site switch is not kept for the new site (#2990)") {
    Rig rig;
    GridLiveContext* const pane = rig.App.EnsurePaneContextLive("p", "Jira");
    REQUIRE(pane != nullptr);
    const auto first = std::make_shared<GroupClient>("Ana");
    const auto second = std::make_shared<GroupClient>("Bo");
    (void)pane->InstallBackend(first, UseSite("first.atlassian.net"));
    first->OnFetch = [&]() { (void)pane->InstallBackend(second, UseSite("second.atlassian.net")); };
    (void)rig.App.FetchPaneGroupMembers("p", "team");
    REQUIRE(pane->LatchBackend().Backend == second);

    CHECK(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Bo");
    CHECK(first->Lookups == 1);
    CHECK(second->Lookups == 1);
}

TEST_CASE("group members: a failed lookup is reported and asked again") {
    Rig rig;
    GridLiveContext* const pane = rig.App.EnsurePaneContextLive("p", "Jira");
    REQUIRE(pane != nullptr);
    const auto client = std::make_shared<GroupClient>("Ana");
    client->Down = true;
    (void)pane->InstallBackend(client, UseSite("first.atlassian.net"));
    CHECK_FALSE(rig.App.FetchPaneGroupMembers("p", "team").has_value());
    client->Down = false;
    CHECK(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Ana");
    CHECK(client->Lookups == 2);
}

TEST_CASE("User Info: a member reload that the window's close cut short is asked for again") {
    smatchet::ui::GroupReloadMarks marks;
    CHECK_FALSE(marks.Begin("devs")); // the first read may use the names the pane knows
    marks.Finish();
    CHECK_FALSE(marks.IsAsked("devs"));

    marks.Ask("devs");
    CHECK(marks.IsAsked("devs"));
    CHECK(marks.Begin("devs"));
    CHECK_FALSE(marks.IsAsked("devs")); // one press, one read
    marks.CutShort();                   // the close drops the answer
    marks.Finish();
    CHECK(marks.IsAsked("devs"));
    CHECK(marks.Begin("devs")); // the next open asks the tracker
    marks.Finish();
    marks.CutShort(); // nothing was running
    CHECK_FALSE(marks.IsAsked("devs"));

    marks.Begin("devs");
    marks.Clear(); // another user: a read left over from the last one marks nothing
    marks.CutShort();
    CHECK_FALSE(marks.IsAsked("devs"));
}
