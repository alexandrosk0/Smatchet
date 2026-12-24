// How a pane reads its roster from the local cache and what a single-ticket save does to it
// (docs/plans/cache-hardening.md RP-2): the refresh reads only the ids the pane's own sync recorded, a recorded
// empty set renders empty, and UpdateTicket applies the saved row to the pane in memory (admitting it into the pane's
// recorded set) instead of re-reading the namespace. Real headless AppController over a file database; the ordering
// of an in-flight read against a save is covered where it is decided, in ActiveRowMerge.test.cpp.

#include <doctest/doctest.h>

#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "LocalCacheManager.h"
#include "Persistence/ISyncCache.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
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
