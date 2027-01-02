// How a pane reads its roster from the local cache and what a single-ticket save does to it
// (docs/plans/cache-hardening.md RP-2): the refresh reads only the ids the pane's own sync recorded, a recorded
// empty set renders empty, and UpdateTicket applies the saved row to the pane in memory (admitting it into the pane's
// recorded set) instead of re-reading the namespace. Real headless AppController over a file database; the ordering
// of an in-flight read against a save is covered where it is decided, in ActiveRowMerge.test.cpp. Also what a pane
// keeps of its tracker's group members.

#include <doctest/doctest.h>

#include "../support/SavedViews.h"
#include "../support/FakeTrackerClient.h"
#include "../support/LinearTestAccounts.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "LocalCacheManager.h"
#include "Persistence/ISyncCache.h"
#include "Sync/TicketSyncService.h"
#include "Tracker/NamedIssueView.h"
#include "TicketSyncMeta.h"
#include "Ui/GroupReloadMarks.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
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

namespace {

const char* const kStampHeld = "2026-01-02T03:04:05.000+0000";
const char* const kStampSaved = "2026-01-02T03:09:05.000+0000";

CachedTicket StatusRow(const std::string& id, const std::string& status, const char* updated) {
    CachedTicket t = Row(id, "summary of " + id);
    t.fieldValues["status"] = status;
    t.fieldValues["updated"] = updated;
    return t;
}

/// A tracker that keeps what is saved to it. HoldReads makes a read take its answer at once and return it only after
/// ReleaseReads: a request the tracker answered before a save and whose answer arrives after it.
class StoringTracker : public smatchet_tests::FakeTrackerClient {
  public:
    StoringTracker() : smatchet_tests::FakeTrackerClient("Jira") {}

    void Store(const CachedTicket& row) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (CachedTicket& held : rows_) {
            if (held.id == row.id) {
                held = row;
                return;
            }
        }
        rows_.push_back(row);
    }

    void HoldReads() {
        std::lock_guard<std::mutex> lock(mutex_);
        hold_ = true;
        answered_ = false;
    }
    bool ReadAnswered() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return answered_;
    }
    void ReleaseReads() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            hold_ = false;
        }
        released_.notify_all();
    }

    std::vector<CachedTicket> FetchIssues(bool* outFullSyncCompleted = nullptr, const TrackerConfig* = nullptr,
                                          const ViewsStore* = nullptr, std::string* = nullptr, std::string* = nullptr,
                                          TrackerError* = nullptr) override {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::vector<CachedTicket> answer = rows_;
        answered_ = true;
        // Bounded, so a test that fails before its release reports that and does not hang.
        released_.wait_for(lock, std::chrono::seconds(30), [this]() { return !hold_; });
        if (outFullSyncCompleted != nullptr) {
            *outFullSyncCompleted = true;
        }
        return answer;
    }

    Result<std::vector<CachedTicket>, TrackerError>
    FetchIssuesForKeys(const TrackerConfig&, const std::vector<std::string>& keys, const ViewsStore&) override {
        std::unique_lock<std::mutex> lock(mutex_);
        std::vector<CachedTicket> answer;
        std::copy_if(rows_.begin(), rows_.end(), std::back_inserter(answer), [&keys](const CachedTicket& row) {
            return std::find(keys.begin(), keys.end(), row.id) != keys.end();
        });
        answered_ = true;
        released_.wait_for(lock, std::chrono::seconds(30), [this]() { return !hold_; });
        return Result<std::vector<CachedTicket>, TrackerError>::Ok(std::move(answer));
    }

  private:
    mutable std::mutex mutex_;
    std::condition_variable released_;
    std::vector<CachedTicket> rows_;
    bool hold_ = false;
    bool answered_ = false;
};

/// A pane that has synced A-1 and A-2 (both "To Do") from a StoringTracker.
struct StoringRig {
    Rig Base;
    StoringTracker* Tracker = nullptr;
    GridLiveContext* Pane = nullptr;
    TrackerConfig Cfg;

    StoringRig() {
        std::unique_ptr<StoringTracker> client = std::make_unique<StoringTracker>();
        Tracker = client.get();
        Tracker->Store(StatusRow("A-1", "To Do", kStampHeld));
        Tracker->Store(StatusRow("A-2", "To Do", kStampHeld));
        Base.Adapter.SetBackend(std::move(client), kKey);
        Reachable();
        Base.Adapter.PublishOwnedTicketIds({"A-1", "A-2"});
        Pane = Base.App.EnsurePaneContextLive("main", "Jira");
        REQUIRE(Pane != nullptr);
        TrackerField status;
        status.Id = "status";
        status.Name = "Status";
        Pane->fieldCatalog.AvailableFields =
            std::make_shared<const std::vector<TrackerField>>(std::vector<TrackerField>(1, status));
        Cfg = ConfigManager::Load();
        Cfg.TrackerType = "Jira";
        Cfg.Domain = "pane-roster.example";
        Cfg.TicketChangeMonitorEnabled = true;
        Pane->ticketSync_ = std::make_unique<TicketSyncService>(Base.Adapter);
        Sync();
        REQUIRE(WaitUntil([this]() { return SyncDone(); }));
        REQUIRE(StatusOf("A-1") == "To Do");
        Reachable();
        Base.App.TickChangeMonitors(Cfg); // the silent baseline
    }
    ~StoringRig() {
        Tracker->ReleaseReads();
        Pane->ticketSync_.reset(); // before the adapter it reads
    }

    void Reachable() {
        Base.Adapter.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::AuthenticatedReachable);
    }
    void Sync(smatchet::sync::SyncMode mode = smatchet::sync::SyncMode::Delta) {
        const ViewsStore views;
        Base.App.SyncWithBackendMode(&Cfg, &views, mode);
    }
    bool SyncDone() {
        Pump();
        return !Base.App.IsSyncPendingOrActive();
    }
    void Pump() {
        Base.App.mainThreadDispatcher.Drain();
        Base.App.TickStreamingApply();
    }
    void Probe() {
        Pane->nextChangePollAt = std::chrono::steady_clock::time_point();
        Base.App.TickChangeMonitors(Cfg);
    }
    /// What a direct save does: the tracker takes the value, then the pane shows it. The pane's copy keeps the stamp it
    /// was read with, since the answer to a save carries no new one.
    void Save(const std::string& id, const std::string& status) {
        Tracker->Store(StatusRow(id, status, kStampSaved));
        Base.App.UpdateTicket(StatusRow(id, status, kStampHeld));
    }
    /// A save the tracker took but does not return from a read yet.
    void SaveNotYetSearchable(const std::string& id, const std::string& status) {
        Base.App.UpdateTicket(StatusRow(id, status, kStampHeld));
    }
    /// What an edit does that only went into the offline queue: the pane shows it, the tracker does not have it.
    void ShowQueued(const std::string& id, const std::string& status) {
        Base.Adapter.UpdateTicketFor(Base.Adapter.LatchFocusedPaneTarget(), StatusRow(id, status, kStampHeld), true);
    }
    std::string FieldOf(const std::string& id, const char* field) const {
        const std::shared_ptr<const std::vector<CachedTicket>> rows = Base.App.GetActiveTicketsSnapshot();
        for (const CachedTicket& t : *rows) {
            if (t.id == id) {
                return t.GetFieldValue(field);
            }
        }
        return std::string();
    }
    std::string StatusOf(const std::string& id) const { return FieldOf(id, "status"); }
    std::string CachedStatusOf(const std::string& id) {
        const std::vector<CachedTicket> rows = Base.Adapter.CacheShared()->GetTicketsByIds(kKey, {id});
        return rows.empty() ? std::string() : rows.front().GetFieldValue("status");
    }
};

} // namespace

TEST_CASE("pane roster: a change probe the tracker answered before a save does not put the old value back") {
    StoringRig rig;
    // The other ticket's change is how the test sees that the late answer has been applied.
    rig.Tracker->Store(StatusRow("A-2", "Done", kStampSaved));
    rig.Tracker->HoldReads();
    rig.Probe();
    REQUIRE(WaitUntil([&]() { return rig.Tracker->ReadAnswered(); }));
    rig.Save("A-1", "Done");
    REQUIRE(rig.StatusOf("A-1") == "Done");
    REQUIRE(WaitUntil([&]() { return rig.CachedStatusOf("A-1") == "Done"; })); // the local save has landed too
    REQUIRE(rig.StatusOf("A-2") == "To Do");
    rig.Tracker->ReleaseReads();

    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        CHECK(rig.StatusOf("A-1") == "Done"); // on no frame, not only at the end
        return rig.StatusOf("A-2") == "Done";
    }));
    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.CachedStatusOf("A-1") == "Done");

    // The next probe reads the ticket as the tracker stored it, and takes over its new stamp.
    rig.Probe();
    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        return rig.FieldOf("A-1", "updated") == kStampSaved;
    }));
    CHECK(rig.StatusOf("A-1") == "Done");
}

TEST_CASE("pane roster: a change probe that could not read a parent keeps the one on screen") {
    StoringRig rig;
    const auto probe = [&rig](const char* status, const char* updated,
                              const std::function<void(CachedTicket&)>& alter) {
        for (const char* const id : {"A-1", "A-2"}) {
            CachedTicket row = StatusRow(id, status, updated);
            alter(row);
            rig.Tracker->Store(row);
        }
        rig.Probe();
        REQUIRE(WaitUntil([&]() {
            rig.Pump();
            return rig.StatusOf("A-1") == status && rig.StatusOf("A-2") == status;
        }));
    };
    probe("In Progress", "2026-01-02T03:05:05.000+0000", [](CachedTicket& row) { row.fieldValues["parent"] = "B-7"; });
    REQUIRE(rig.FieldOf("A-1", "parent") == "B-7");
    REQUIRE(rig.FieldOf("A-2", "parent") == "B-7");

    probe("Done", kStampSaved, [](CachedTicket& row) { row.ParentNotRead = row.id == "A-1"; });
    CHECK(rig.FieldOf("A-1", "parent") == "B-7");
    CHECK(rig.FieldOf("A-2", "parent").empty()); // left out without the flag: Jira says so that there is none
}

TEST_CASE("pane roster: a sync the tracker answered before a save does not put the old value back") {
    smatchet::sync::SyncMode mode = smatchet::sync::SyncMode::Delta;
    SUBCASE("a refresh") {}
    SUBCASE("a full refresh") { mode = smatchet::sync::SyncMode::Full; }
    StoringRig rig;
    rig.Tracker->HoldReads();
    rig.Sync(mode);
    REQUIRE(WaitUntil([&]() { return rig.Tracker->ReadAnswered(); }));
    rig.Save("A-1", "Done");
    REQUIRE(rig.StatusOf("A-1") == "Done");
    REQUIRE(WaitUntil([&]() { return rig.CachedStatusOf("A-1") == "Done"; }));
    rig.Tracker->ReleaseReads();

    REQUIRE(WaitUntil([&]() { return rig.SyncDone(); }));
    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.CachedStatusOf("A-1") == "Done");

    rig.Sync(mode); // reads the ticket as the tracker stored it, and takes over its new stamp
    REQUIRE(WaitUntil([&]() { return rig.SyncDone(); }));
    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.FieldOf("A-1", "updated") == kStampSaved);
}

// The tracker took the save, but its search still answers with the row from before it, under the stamp from before it
// (#3497). Unlike above, the read starts after the save, so nothing says it was on its way.
TEST_CASE("pane roster: a change probe a lagging search answers does not put the old value back") {
    StoringRig rig;
    rig.Tracker->Store(StatusRow("A-2", "Done", kStampSaved)); // how the test sees that the answer has been applied
    rig.SaveNotYetSearchable("A-1", "Done");
    REQUIRE(WaitUntil([&]() { return rig.CachedStatusOf("A-1") == "Done"; }));
    REQUIRE(rig.StatusOf("A-2") == "To Do");
    const std::chrono::system_clock::time_point anchor = rig.Pane->changeSinceAnchor;
    rig.Probe();
    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        CHECK(rig.StatusOf("A-1") == "Done");
        return rig.StatusOf("A-2") == "Done";
    }));
    REQUIRE(WaitUntil([&]() { return rig.CachedStatusOf("A-2") == "Done"; })); // what the probe took is stored
    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.CachedStatusOf("A-1") == "Done");
    CHECK(rig.Pane->changeSinceAnchor == anchor); // the version with the edit is still to be read

    rig.Tracker->Store(StatusRow("A-1", "Done", kStampSaved)); // the search has caught up
    rig.Probe();
    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        return rig.FieldOf("A-1", "updated") == kStampSaved;
    }));
    CHECK(rig.StatusOf("A-1") == "Done");
}

TEST_CASE("pane roster: a sync a lagging search answers does not put the old value back") {
    smatchet::sync::SyncMode mode = smatchet::sync::SyncMode::Delta;
    SUBCASE("a refresh") {}
    SUBCASE("a full refresh") { mode = smatchet::sync::SyncMode::Full; }
    StoringRig rig;
    rig.SaveNotYetSearchable("A-1", "Done");
    REQUIRE(WaitUntil([&]() { return rig.CachedStatusOf("A-1") == "Done"; }));
    rig.Sync(mode);
    REQUIRE(WaitUntil([&]() { return rig.SyncDone(); }));
    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.CachedStatusOf("A-1") == "Done");

    rig.Tracker->Store(StatusRow("A-1", "In Review", "2026-01-02T03:10:05.000+0000")); // a colleague's later change
    rig.Sync(mode);
    REQUIRE(WaitUntil([&]() { return rig.SyncDone(); }));
    CHECK(rig.StatusOf("A-1") == "In Review");
    CHECK(rig.CachedStatusOf("A-1") == "In Review");
}

TEST_CASE("pane roster: storing the shown rows again does nothing once the pane or the database was replaced") {
    StoringRig rig;
    TempDb replacement;
    replacement.Path += ".new";
    const std::shared_ptr<ISyncCache> cache = rig.Base.Adapter.CacheShared();
    rig.Save("A-1", "Done");
    REQUIRE(WaitUntil([&]() { return rig.CachedStatusOf("A-1") == "Done"; }));
    smatchet::sync::SaveFetchedRows(*cache, kKey, {StatusRow("A-1", "To Do", kStampHeld)});
    {
        // The roster lock holds the first task (which stores nothing), and so the one behind it, until the pane or the
        // database has moved on.
        std::unique_lock<std::mutex> roster(rig.Pane->activeTicketsMutex_);
        rig.Base.Adapter.ResaveShownRows({"none"});
        rig.Base.Adapter.ResaveShownRows({"A-1"});
        SUBCASE("another tracker") { rig.Pane->backendGeneration_.fetch_add(1); }
        SUBCASE("a new database") { REQUIRE(rig.Base.App.OpenLocalCacheFileForTest(replacement.Path)); }
    }
    REQUIRE(rig.Base.App.FlushTicketSavesForTest(std::chrono::seconds(30)));
    const std::vector<CachedTicket> rows = cache->GetTicketsByIds(kKey, {"A-1"});
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().GetFieldValue("status") == "To Do");
}

TEST_CASE("pane roster: a comment thread read during a sync does not keep the sync's newer row out") {
    bool savedFirst = true;
    SUBCASE("its save lands before the sync's row") {}
    SUBCASE("its save lands after the sync's row") { savedFirst = false; }
    StoringRig rig;
    CachedTicket changed = StatusRow("A-1", "Done", kStampSaved); // a colleague's change
    changed.fieldValues["comments"] = "1";
    rig.Tracker->Store(changed);
    rig.Tracker->HoldReads();
    rig.Sync();
    REQUIRE(WaitUntil([&]() { return rig.Tracker->ReadAnswered(); }));
    std::promise<void> release;
    if (!savedFirst) {
        const std::shared_future<void> released = release.get_future().share();
        rig.Base.App.QueueAmongTicketSavesForTest([released]() { released.wait_for(std::chrono::seconds(30)); });
    }
    TrackerIssueComment comment;
    comment.Id = "1";
    comment.Body = "hello";
    rig.Base.App.UpdateCachedCommentsFromThread(kKey, "A-1", {comment});
    REQUIRE(rig.FieldOf("A-1", "comments") == "1");
    if (savedFirst) {
        REQUIRE(rig.Base.App.FlushTicketSavesForTest(std::chrono::seconds(30)));
    }
    rig.Tracker->ReleaseReads();
    REQUIRE(WaitUntil([&]() { return rig.SyncDone(); }));
    REQUIRE(rig.StatusOf("A-1") == "Done");
    release.set_value();
    REQUIRE(rig.Base.App.FlushTicketSavesForTest(std::chrono::seconds(30)));

    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.CachedStatusOf("A-1") == "Done");
    CHECK_FALSE(rig.FieldOf("A-1", "comment").empty());
}

TEST_CASE("pane roster: the late save of a comment thread does not bring back a row that left the pane") {
    StoringRig rig;
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    rig.Base.App.QueueAmongTicketSavesForTest([released]() { released.wait_for(std::chrono::seconds(30)); });
    TrackerIssueComment comment;
    comment.Id = "1";
    comment.Body = "hello";
    rig.Base.App.UpdateCachedCommentsFromThread(kKey, "A-1", {comment});
    {
        std::lock_guard<std::mutex> lock(rig.Pane->activeTicketsMutex_);
        std::vector<CachedTicket>& rows = rig.Pane->ActiveTickets;
        rows.erase(std::remove_if(rows.begin(), rows.end(), [](const CachedTicket& t) { return t.id == "A-1"; }),
                   rows.end());
        rig.Pane->activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(rows);
    }
    release.set_value();
    REQUIRE(rig.Base.App.FlushTicketSavesForTest(std::chrono::seconds(30)));
    CHECK(SortedIds(rig.Base.App.GetActiveTicketsSnapshot()) == std::vector<std::string>{"A-2"});
}

TEST_CASE("pane roster: a sync answered before the user's own comment does not take it away") {
    StoringRig rig;
    rig.Tracker->HoldReads();
    rig.Sync();
    REQUIRE(WaitUntil([&]() { return rig.Tracker->ReadAnswered(); }));
    TrackerIssueComment comment;
    comment.Id = "1";
    comment.Body = "hello";
    SUBCASE("the read after the post brings it") {}
    SUBCASE("an earlier read already brought it") {
        rig.Base.App.UpdateCachedCommentsFromThread(kKey, "A-1", {comment});
    }
    rig.Base.App.UpdateCachedCommentsFromThread(kKey, "A-1", {comment}, /*afterOwnPost=*/true);
    rig.Tracker->ReleaseReads();
    REQUIRE(WaitUntil([&]() { return rig.SyncDone(); }));
    CHECK(rig.FieldOf("A-1", "comments") == "1");
    CHECK_FALSE(rig.FieldOf("A-1", "comment").empty());
}

TEST_CASE("pane roster: a late comment thread is kept for the Linear user it was read for only") {
    Rig rig;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key-1";
    std::string askedFor;
    bool kept = true;
    SUBCASE("the pane still shows this user's rows") {
        cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key-1", "org-1", "user-1")};
        askedFor = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    }
    SUBCASE("this user became known since") {
        askedFor = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
        cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key-1", "org-1", "user-1")};
        REQUIRE(smatchet::cache_keys::TrackerCacheBackendKey(cfg) != askedFor);
    }
    SUBCASE("the pane shows another user's rows by now") {
        cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key-1", "org-1", "user-1"),
                              smatchet_tests::KnownLinearAccount("key-2", "org-1", "user-2")};
        askedFor = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
        cfg.LinearApiKey = "key-2";
        kept = false;
    }
    SUBCASE("another user's rows by now, and the first user was never known") {
        askedFor = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
        cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key-2", "org-1", "user-2")};
        cfg.LinearApiKey = "key-2";
        kept = false;
    }
    ConfigManager::Save(cfg);
    for (const smatchet::linear_account::LinearAccount& account : cfg.LinearAccounts) {
        REQUIRE(ConfigManager::RememberLinearAccount(account)); // Save leaves them out
    }
    const std::string shown = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const std::shared_ptr<ISyncCache> cache = rig.Adapter.CacheShared();
    cache->SaveTickets(shown, {Row("ENG-1", "one")});
    rig.Adapter.SetCacheBackendKey(shown);
    rig.Adapter.PublishOwnedTicketIds({"ENG-1"});
    rig.App.RefreshLocalData();
    REQUIRE(SortedIds(rig.App.GetActiveTicketsSnapshot()) == std::vector<std::string>{"ENG-1"});

    TrackerIssueComment comment;
    comment.Id = "1";
    comment.Body = "hello";
    rig.App.UpdateCachedCommentsFromThread(askedFor, "ENG-1", {comment});
    REQUIRE(rig.App.FlushTicketSavesForTest(std::chrono::seconds(30)));

    const std::string count = kept ? "1" : "";
    CHECK(rig.App.GetActiveTicketsSnapshot()->front().GetFieldValue("comments") == count);
    const std::vector<CachedTicket> stored = cache->GetTicketsByIds(shown, {"ENG-1"});
    REQUIRE(stored.size() == 1);
    CHECK(stored.front().GetFieldValue("comments") == count);
}

TEST_CASE("pane roster: no comment thread is stored among the rows of a user the settings no longer name") {
    Rig rig;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key-1";
    cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key-1", "org-1", "user-1"),
                          smatchet_tests::KnownLinearAccount("key-2", "org-1", "user-2")};
    const std::string first = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const std::shared_ptr<ISyncCache> cache = rig.Adapter.CacheShared();
    cache->SaveTickets(first, {Row("ENG-1", "one")});
    rig.Adapter.SetCacheBackendKey(first);
    rig.Adapter.PublishOwnedTicketIds({"ENG-1"});
    rig.App.RefreshLocalData();
    const PendingActionTarget pane = rig.App.LatchPendingActionTarget();
    TrackerIssueComment comment;
    comment.Id = "1";
    comment.Body = "hello";

    cfg.LinearApiKey = "key-2"; // saved in Preferences; the pane has not synced again yet
    rig.App.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(cfg));
    rig.App.UpdateCachedCommentsFromThread(pane, "ENG-1", {comment});
    REQUIRE(rig.App.FlushTicketSavesForTest(std::chrono::seconds(30)));
    CHECK(cache->GetTicketsByIds(first, {"ENG-1"}).at(0).GetFieldValue("comments").empty());

    cfg.LinearApiKey = "key-1";
    rig.App.ShowLinearRowsOf(smatchet::cache_keys::LinearRowsToShow(cfg));
    rig.App.UpdateCachedCommentsFromThread(pane, "ENG-1", {comment});
    REQUIRE(rig.App.FlushTicketSavesForTest(std::chrono::seconds(30)));
    CHECK(cache->GetTicketsByIds(first, {"ENG-1"}).at(0).GetFieldValue("comments") == "1");
}

TEST_CASE("pane roster: storing the shown rows again replaces an older copy and forgets its version") {
    StoringRig rig;
    rig.Save("A-1", "Done");
    REQUIRE(WaitUntil([&]() { return rig.CachedStatusOf("A-1") == "Done"; }));
    const std::shared_ptr<ISyncCache> cache = rig.Base.Adapter.CacheShared();
    // A sync's worker stores the copy from before the save on top of it.
    smatchet::sync::SaveFetchedRows(*cache, kKey, {StatusRow("A-1", "To Do", kStampHeld)});
    REQUIRE(rig.CachedStatusOf("A-1") == "To Do");

    rig.Base.Adapter.ResaveShownRows({"A-1"});
    REQUIRE(WaitUntil([&]() { return rig.CachedStatusOf("A-1") == "Done"; }));
    const std::unordered_map<std::string, TicketSyncMeta> versions = cache->GetTicketSyncMeta(kKey);
    CHECK(versions.count("A-1") == 0); // the next delta sync reads the ticket again
    CHECK(versions.count("A-2") == 1);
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
                                                                     const std::string& groupName,
                                                                     const std::function<bool()>& cancelled) override {
        ++Lookups;
        const std::function<void()> act = std::move(OnFetch);
        OnFetch = nullptr;
        if (act) {
            act();
        }
        if (Down) {
            return Result<std::vector<TrackerUser>, TrackerError>::Err(TrackerErrorTransport("unreachable"));
        }
        return FakeTrackerClient::FetchGroupMembers(cfg, groupName, cancelled);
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

TEST_CASE("group members: two Linear users of one workspace do not see each other's team lists") {
    Rig rig;
    GridLiveContext* const pane = rig.App.EnsurePaneContextLive("p", "Linear");
    REQUIRE(pane != nullptr);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "key-1";
    cfg.LinearAccounts = {smatchet_tests::KnownLinearAccount("key-1", "org-1", "user-1"),
                          smatchet_tests::KnownLinearAccount("key-2", "org-1", "user-2")};
    for (const smatchet::linear_account::LinearAccount& account : cfg.LinearAccounts) {
        REQUIRE(ConfigManager::RememberLinearAccount(account)); // Save leaves them out
    }
    const auto first = std::make_shared<GroupClient>("Ana");
    ConfigManager::Save(cfg);
    (void)pane->InstallBackend(first, smatchet::cache_keys::TrackerCacheBackendKey(cfg));
    REQUIRE(OnlyMember(rig.App.FetchPaneGroupMembers("p", "team")) == "Ana");

    const auto second = std::make_shared<GroupClient>("Bo");
    cfg.LinearApiKey = "key-2";
    ConfigManager::Save(cfg);
    // The pane still has the first user's client: it is not asked with the second user's settings.
    CHECK_FALSE(rig.App.FetchPaneGroupMembers("p", "other team").has_value());
    CHECK(first->Lookups == 1);
    (void)pane->InstallBackend(second, smatchet::cache_keys::TrackerCacheBackendKey(cfg));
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

namespace {

/// Keeps the ticket saves queued behind it from running until Release (or the end of the test).
class HeldSaves {
  public:
    explicit HeldSaves(AppController& app) {
        const std::shared_future<void> gate = go_.get_future().share();
        app.QueueAmongTicketSavesForTest([gate]() { (void)gate.wait_for(std::chrono::seconds(30)); });
    }
    ~HeldSaves() { Release(); }
    HeldSaves(const HeldSaves&) = delete;
    HeldSaves& operator=(const HeldSaves&) = delete;
    void Release() {
        if (!released_) {
            released_ = true;
            go_.set_value();
        }
    }

  private:
    std::promise<void> go_;
    bool released_ = false;
};

} // namespace

TEST_CASE("pane roster: a ticket re-read the tracker answered before a save does not put the old value back (#3485)") {
    StoringRig rig;
    AppController& app = rig.Base.App;
    // The other ticket's change is how the test sees that the late answer has been applied.
    rig.Tracker->Store(StatusRow("A-2", "Done", kStampSaved));
    rig.Tracker->HoldReads();
    app.PrefetchIssueTicketsForKeys({"A-1", "A-2"}, /*includeAlreadyActive=*/true);
    REQUIRE(WaitUntil([&]() { return rig.Tracker->ReadAnswered(); }));

    SUBCASE("the save has landed before the answer arrives") {
        rig.Save("A-1", "Done");
        REQUIRE(app.FlushTicketSavesForTest(std::chrono::seconds(30)));
        REQUIRE(rig.CachedStatusOf("A-1") == "Done");
        rig.Tracker->ReleaseReads();
    }
    SUBCASE("the edit is made while the answer waits to be stored") {
        HeldSaves saves(app);
        rig.Tracker->ReleaseReads();
        REQUIRE(WaitUntil([&]() { return app.PendingTicketSavesForTest() == 2; })); // the held one and the answer
        rig.Save("A-1", "Done");
        saves.Release();
    }

    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        CHECK(rig.StatusOf("A-1") == "Done"); // on no frame, not only at the end
        return rig.StatusOf("A-2") == "Done";
    }));
    REQUIRE(app.FlushTicketSavesForTest(std::chrono::seconds(30)));
    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.CachedStatusOf("A-1") == "Done");

    // A later re-read takes the ticket as the tracker stored it.
    app.PrefetchIssueTicketsForKeys({"A-1"}, /*includeAlreadyActive=*/true);
    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        return rig.FieldOf("A-1", "updated") == kStampSaved;
    }));
    CHECK(rig.StatusOf("A-1") == "Done");
}

TEST_CASE("pane roster: a ticket re-read a lagging search answers does not put the old value back (#3497)") {
    StoringRig rig;
    rig.Tracker->Store(StatusRow("A-2", "Done", kStampSaved)); // how the test sees that the answer has been applied
    rig.SaveNotYetSearchable("A-1", "Done");
    rig.Base.App.PrefetchIssueTicketsForKeys({"A-1", "A-2"}, /*includeAlreadyActive=*/true);
    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        return rig.StatusOf("A-2") == "Done";
    }));
    REQUIRE(rig.Base.App.FlushTicketSavesForTest(std::chrono::seconds(30)));
    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.CachedStatusOf("A-1") == "Done");
}

TEST_CASE("pane roster: a full refresh replaces the value of an edit the tracker does not have") {
    StoringRig rig;
    SUBCASE("the only edit") {}
    SUBCASE("made over a saved one") { rig.SaveNotYetSearchable("A-1", "In Review"); }
    rig.ShowQueued("A-1", "Done");
    REQUIRE(rig.StatusOf("A-1") == "Done");
    REQUIRE(rig.Base.App.FlushTicketSavesForTest(std::chrono::seconds(30)));
    rig.Sync(smatchet::sync::SyncMode::Full);
    REQUIRE(WaitUntil([&]() { return rig.SyncDone(); }));
    CHECK(rig.StatusOf("A-1") == "To Do");
    CHECK(rig.CachedStatusOf("A-1") == "To Do");
}

TEST_CASE("pane roster: a queued edit that was just sent is kept when a lagging search answers") {
    StoringRig rig;
    AppController& app = rig.Base.App;
    // Another pane of the site shows the ticket as it was: it must not protect that value.
    GridLiveContext* const second = app.EnsurePaneContextLive("pane-2", "Jira");
    REQUIRE(second != nullptr);
    (void)second->InstallBackend(std::make_shared<smatchet_tests::FakeTrackerClient>("Jira"), kKey);
    REQUIRE(second->CacheBackendKeyCopy() == kKey);
    {
        std::lock_guard<std::mutex> lock(second->activeTicketsMutex_);
        second->ActiveTickets = {StatusRow("A-1", "To Do", kStampHeld)};
        second->activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(second->ActiveTickets);
    }
    rig.ShowQueued("A-1", "Done");
    std::string error;
    REQUIRE(app.QueueFieldEditOffline("A-1", "status", R"({"status":"Done"})", error, std::string()) > 0);
    REQUIRE(app.FlushTicketSavesForTest(std::chrono::seconds(30)));
    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        app.TickOfflineFieldEdits();
        return rig.Base.Adapter.CacheShared()->LoadPendingFieldEdits().empty();
    }));
    REQUIRE(rig.Tracker->UpdateIssueFieldsCallCount() == 1);
    // The row leaves the queue a moment before the pane hears of it. The end of the pass publishes the emptied queue.
    REQUIRE(WaitUntil([&]() { return app.GetOfflineQueueSnapshot()->PendingEdits.empty(); }));
    SUBCASE("a full refresh") {
        rig.Sync(smatchet::sync::SyncMode::Full);
        REQUIRE(WaitUntil([&]() { return rig.SyncDone(); }));
    }
    SUBCASE("a re-read of the ticket") {
        rig.Tracker->Store(StatusRow("A-2", "Done", kStampSaved)); // how the test sees that the answer was applied
        app.PrefetchIssueTicketsForKeys({"A-1", "A-2"}, /*includeAlreadyActive=*/true);
        REQUIRE(WaitUntil([&]() {
            rig.Pump();
            return rig.StatusOf("A-2") == "Done";
        }));
    }
    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.CachedStatusOf("A-1") == "Done");
}

TEST_CASE("pane roster: the re-read after a dropped edit does not undo a newer edit of the ticket (#3485)") {
    StoringRig rig;
    AppController& app = rig.Base.App;
    rig.Tracker->HoldReads();
    app.RefetchIssueOfSite(kKey, "A-1", "summary");
    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        return rig.Tracker->ReadAnswered();
    }));
    rig.Save("A-1", "Done");
    REQUIRE(app.FlushTicketSavesForTest(std::chrono::seconds(30)));
    HeldSaves saves(app);
    rig.Tracker->ReleaseReads();
    REQUIRE(WaitUntil([&]() { return app.PendingTicketSavesForTest() == 2; })); // the held one and the answer
    saves.Release();
    REQUIRE(app.FlushTicketSavesForTest(std::chrono::seconds(30)));
    CHECK(rig.StatusOf("A-1") == "Done");
    CHECK(rig.CachedStatusOf("A-1") == "Done");
}

TEST_CASE("pane roster: a ticket re-read keeps an edit saved meanwhile in another pane of the site (#3485)") {
    StoringRig rig;
    AppController& app = rig.Base.App;
    const auto openSide = [&]() {
        GridLiveContext* const side = app.EnsurePaneContextLive("side", "Jira");
        REQUIRE(side != nullptr);
        (void)side->InstallBackend(std::make_shared<StoringTracker>(), kKey);
    };
    bool openedDuringRead = false;
    SUBCASE("open before the read") {}
    SUBCASE("opened during the read") { openedDuringRead = true; }
    if (!openedDuringRead) {
        openSide();
    }
    app.SetFocusedPane("main");
    rig.Tracker->Store(StatusRow("A-2", "Done", kStampSaved));
    rig.Tracker->HoldReads();
    app.PrefetchIssueTicketsForKeys({"A-1", "A-2"}, /*includeAlreadyActive=*/true);
    REQUIRE(WaitUntil([&]() { return rig.Tracker->ReadAnswered(); }));

    if (openedDuringRead) {
        openSide();
    }
    app.SetFocusedPane("side");
    rig.Save("A-1", "Done");
    REQUIRE(app.FlushTicketSavesForTest(std::chrono::seconds(30)));
    REQUIRE(rig.CachedStatusOf("A-1") == "Done");
    rig.Tracker->ReleaseReads();
    REQUIRE(WaitUntil([&]() { return rig.CachedStatusOf("A-2") == "Done"; })); // the answer is stored
    CHECK(rig.CachedStatusOf("A-1") == "Done");
}

TEST_CASE("pane roster: a pane gets the ticket it asked for although another pane edited it meanwhile (#3485)") {
    StoringRig rig;
    AppController& app = rig.Base.App;
    GridLiveContext* const side = app.EnsurePaneContextLive("side", "Jira");
    REQUIRE(side != nullptr);
    (void)side->InstallBackend(std::make_shared<StoringTracker>(), kKey);
    app.SetFocusedPane("main");
    rig.Tracker->Store(StatusRow("A-3", "To Do", kStampHeld)); // main does not show it
    REQUIRE(rig.StatusOf("A-3").empty());
    rig.Tracker->HoldReads();
    app.PrefetchIssueTicketsForKeys({"A-3"});
    REQUIRE(WaitUntil([&]() { return rig.Tracker->ReadAnswered(); }));

    app.SetFocusedPane("side");
    rig.Save("A-3", "Done");
    REQUIRE(app.FlushTicketSavesForTest(std::chrono::seconds(30)));
    app.SetFocusedPane("main");
    REQUIRE(rig.StatusOf("A-3").empty());
    rig.Tracker->ReleaseReads();
    REQUIRE(WaitUntil([&]() {
        rig.Pump();
        return !rig.StatusOf("A-3").empty();
    }));
    CHECK(rig.StatusOf("A-3") == "Done");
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

namespace {

/// The settings of a GitHub pane whose view has the query `query`.
TrackerConfig NamedViewConfig(const std::string& query) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubBaseUrl = "https://api.github.com";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    cfg.JqlQuery = query;
    return cfg;
}

std::string NamedIssues(const std::vector<std::string>& keys) {
    return smatchet::named_view::BuildNamedQuery("GitHub", keys, "github.com/o/r");
}

/// A GitHub pane that showed o/r#1 and o/r#7 for an ordinary view. o/r#8 is in the cache only.
struct NamedViewRig {
    Rig Base;
    std::string Key = smatchet::cache_keys::TrackerCacheBackendKey(NamedViewConfig(""));

    NamedViewRig() {
        Base.Adapter.SetCacheBackendKey(Key);
        Base.Adapter.CacheShared()->SaveTickets(Key, {Row("o/r#1", "one"), Row("o/r#7", "seven"), Row("o/r#8", "8")});
        Base.Adapter.PublishOwnedTicketIds({"o/r#1", "o/r#7"});
        Base.App.RefreshLocalData();
        REQUIRE(Shown() == std::vector<std::string>({"o/r#1", "o/r#7"}));
    }
    std::vector<std::string> Shown() { return SortedIds(Base.App.GetActiveTicketsSnapshot()); }
    void Ask(const std::string& query) { Base.Adapter.OnViewAsked(NamedViewConfig(query)); }
    std::vector<std::string> Recorded() {
        std::vector<std::string> ids;
        GridLiveContext* const pane = Base.App.EnsurePaneContextLive("main", "GitHub");
        REQUIRE(pane != nullptr);
        REQUIRE(Base.App.TryGetPaneOwnedTicketIdsForTest(Key, pane->PaneId, ids));
        std::sort(ids.begin(), ids.end());
        return ids;
    }
};

} // namespace

TEST_CASE("pane roster: a view that names its issues shows their saved rows and no others, offline too (#3518)") {
    NamedViewRig rig;
    rig.Ask(NamedIssues({"o/r#8", "o/r#7"}));
    // At once: the row of the view before is gone. The saved row the pane did not show follows from a worker.
    const std::vector<std::string> atOnce = rig.Shown();
    CHECK(std::count(atOnce.begin(), atOnce.end(), "o/r#1") == 0);
    CHECK(std::count(atOnce.begin(), atOnce.end(), "o/r#7") == 1);
    REQUIRE(WaitUntil([&]() { return rig.Shown() == std::vector<std::string>({"o/r#7", "o/r#8"}); }));
    rig.Base.App.RefreshLocalData();
    CHECK(rig.Shown() == std::vector<std::string>({"o/r#7", "o/r#8"}));

    // No sync answered, so going back finds the rows of the view before.
    CHECK(rig.Recorded() == std::vector<std::string>({"o/r#1", "o/r#7"}));
    rig.Ask("status = Open");
    REQUIRE(WaitUntil([&]() { return rig.Shown() == std::vector<std::string>({"o/r#1", "o/r#7"}); }));
}

TEST_CASE("pane roster: a view of another place or with a changed query shows no saved row (#3518)") {
    NamedViewRig rig;
    SUBCASE("a changed query") { rig.Ask(NamedIssues({"o/r#7"}) + " OR status = Open"); }
    SUBCASE("another server") {
        rig.Ask(smatchet::named_view::BuildNamedQuery("GitHub", {"o/r#7"}, "git.acme.com/o/r"));
    }
    CHECK(rig.Shown().empty());
    rig.Base.App.RefreshLocalData();
    CHECK(rig.Shown().empty());
}

TEST_CASE("pane roster: a sync that waits for the site before shows none of that site's rows (#3518)") {
    // Both workspaces have a WEB-7. The pane keeps the first one's key and rows until its sync ends.
    Rig rig;
    TrackerConfig cfg = NamedViewConfig("");
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "https://plane.acme.com";
    cfg.PlaneWorkspaceSlug = "first";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    rig.Adapter.SetCacheBackendKey(key);
    rig.Adapter.CacheShared()->SaveTickets(key, {Row("WEB-7", "of the first")});
    rig.Adapter.PublishOwnedTicketIds({"WEB-7"});
    rig.App.RefreshLocalData();
    REQUIRE(SortedIds(rig.App.GetActiveTicketsSnapshot()) == std::vector<std::string>({"WEB-7"}));
    cfg.PlaneWorkspaceSlug = "second";
    cfg.JqlQuery = smatchet::named_view::BuildNamedQuery("Plane", {"WEB-7"}, "plane.acme.com/second");
    rig.Adapter.OnViewAsked(cfg);
    CHECK(SortedIds(rig.App.GetActiveTicketsSnapshot()).empty());
    rig.App.RefreshLocalData();
    CHECK(SortedIds(rig.App.GetActiveTicketsSnapshot()).empty());
}

TEST_CASE("pane roster: rows of the view before do not come back while its sync ends (#3518)") {
    NamedViewRig rig;
    rig.Ask(NamedIssues({"o/r#7"}));
    // A batch the sync of the view before had noted, which a refresh otherwise keeps on screen.
    rig.Base.Adapter.NoteSyncAppliedIds({"o/r#1"});
    {
        std::lock_guard<std::mutex> lock(rig.Base.Adapter.ActiveTicketsMutex());
        rig.Base.Adapter.ActiveTickets().push_back(Row("o/r#1", "one"));
    }
    rig.Base.App.RefreshLocalData();
    CHECK(rig.Shown() == std::vector<std::string>({"o/r#7"}));
}

TEST_CASE("pane roster: an issue the tracker does not have stays away after a refresh (#3518)") {
    NamedViewRig rig;
    const std::string query = NamedIssues({"o/r#7", "o/r#8"});
    rig.Ask(query);
    REQUIRE(WaitUntil([&]() { return rig.Shown().size() == 2; }));
    SUBCASE("the answer of this view") {
        rig.Base.Adapter.OnNamedIssuesAnswered(NamedViewConfig(query), {"o/r#8"});
        rig.Ask(query); // the next sync of the same view
        rig.Base.App.RefreshLocalData();
        CHECK(rig.Shown() == std::vector<std::string>({"o/r#7"}));
    }
    SUBCASE("a late answer of another view") {
        rig.Base.Adapter.OnNamedIssuesAnswered(NamedViewConfig(NamedIssues({"o/r#8"})), {"o/r#8"});
        rig.Base.App.RefreshLocalData();
        CHECK(rig.Shown() == std::vector<std::string>({"o/r#7", "o/r#8"}));
    }
}

TEST_CASE("pane roster: a row saved while the pane shows named issues joins neither them nor the record (#3518)") {
    NamedViewRig rig;
    rig.Ask(NamedIssues({"o/r#7"}));
    rig.Base.App.UpdateTicket(Row("o/r#1", "one, edited")); // the edit was made in the view before
    rig.Base.App.UpdateTicket(Row("o/r#8", "8, edited"));
    rig.Base.App.UpdateTicket(Row("o/r#7", "seven, edited"));
    REQUIRE(rig.Base.App.FlushTicketSavesForTest(std::chrono::seconds(30)));
    rig.Base.App.RefreshLocalData();
    CHECK(rig.Shown() == std::vector<std::string>({"o/r#7"}));
    CHECK(SummaryOf(rig.Base.App.GetActiveTicketsSnapshot(), "o/r#7") == "seven, edited");
    CHECK(rig.Recorded() == std::vector<std::string>({"o/r#1", "o/r#7"}));
}

TEST_CASE("pane roster: an issue created while the pane shows named issues is not noted for the sync's end (#3566)") {
    NamedViewRig rig;
    GridLiveContext* const pane = rig.Base.App.EnsurePaneContextLive("main", "GitHub");
    REQUIRE(pane != nullptr);
    LatchedReplayBackend latched;
    latched.PaneId = pane->PaneId;
    latched.CacheKey = rig.Key;
    latched.Generation = pane->backendGeneration_.load();
    const auto noted = [pane](const std::string& id) {
        std::lock_guard<std::mutex> lock(pane->activeTicketsMutex_);
        return pane->addedDuringSync_.count(id) != 0;
    };
    rig.Base.Adapter.ShowCreatedIssues(latched, {"o/r#8"});
    CHECK(noted("o/r#8"));
    rig.Ask(NamedIssues({"o/r#7"}));
    rig.Base.Adapter.ShowCreatedIssues(latched, {"o/r#9"});
    CHECK_FALSE(noted("o/r#9"));
}

TEST_CASE("pane roster: after a start, before any sync, the pane reads the rows of its saved view (#3518)") {
    NamedViewRig rig;
    ConfigManager::Save(NamedViewConfig("status = Open"));
    ViewDefinition open;
    open.Id = "open";
    open.Name = "Open";
    open.Jql = "status = Open";
    ViewDefinition named;
    named.Id = "named";
    named.Name = "Links";
    named.Jql = NamedIssues({"o/r#8"});
    PersistentViewsFile views;
    ViewWorkspaceState& bucket = views.Backends[ConfigManager::NormalizeViewsBackendKey("GitHub")];
    bucket.Views = {open, named};
    bucket.ActiveViewId = open.Id;
    REQUIRE(smatchet_tests::StoreViewsFile(views));
    GridLiveContext* const pane = rig.Base.App.EnsurePaneContextLive("main", "GitHub");
    REQUIRE(pane != nullptr);
    pane->PaneId = "main";
    rig.Base.Adapter.PublishOwnedTicketIds({"o/r#1", "o/r#7"}); // the last view that was answered
    PersistentPanesFile panes;
    GridPaneDescriptor saved;
    saved.Id = "main";
    saved.BackendKey = "GitHub";
    std::vector<std::string> expected;
    SUBCASE("an ordinary view") {
        saved.ViewId = open.Id;
        expected = {"o/r#1", "o/r#7"};
    }
    SUBCASE("a view that names its issues") {
        saved.ViewId = named.Id;
        expected = {"o/r#8"};
    }
    panes.Panes.push_back(saved);
    REQUIRE(ConfigManager::SavePanesToDisk(panes));
    rig.Base.App.RefreshLocalData();
    CHECK(rig.Shown() == expected);
}

TEST_CASE("pane roster: refreshes and saves during view switches never leave a row of another view (#3518)") {
    NamedViewRig rig;
    std::atomic<bool> stop{false};
    std::thread refresher([&]() {
        while (!stop.load()) {
            rig.Base.App.RefreshLocalData();
        }
    });
    int strays = 0;
    for (int round = 0; round < 40; ++round) {
        const bool seven = round % 2 == 0;
        const std::string mine = seven ? "o/r#7" : "o/r#8";
        rig.Ask(NamedIssues({mine}));
        rig.Base.App.UpdateTicket(Row("o/r#1", "edit " + std::to_string(round)));
        for (int look = 0; look < 5; ++look) {
            for (const std::string& id : rig.Shown()) {
                strays += id == mine ? 0 : 1;
            }
            std::this_thread::yield();
        }
    }
    stop.store(true);
    refresher.join();
    REQUIRE(rig.Base.App.FlushTicketSavesForTest(std::chrono::seconds(30)));
    CHECK(strays == 0);
    REQUIRE(WaitUntil([&]() { return rig.Shown() == std::vector<std::string>({"o/r#8"}); }));
}
