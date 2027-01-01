// Each pane's owned id set across restarts (docs/plans/cache-hardening.md RP-4): the ids a pane's own syncs
// admitted are saved as `pane_owned_ids` lookup rows, restored once per process before old rows may age out, and
// follow the store's changes: Set/Add/Drop rewrite them (keeping the last non-empty set, without the ids a Drop
// removed, under the key the pane last synced under), Forget (retirement) keeps them, Erase (a recycled pane id) and a
// skipped restore row delete them. Real headless AppController over a file
// database, two controller lifetimes on one file standing in for a restart.

#include <doctest/doctest.h>

#include "../support/FakeNetworkSwitch.h"
#include "../support/FakeTicketSyncDeps.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "DictationInsertionRouter.h"
#include "GridContextDepsAdapter.h"
#include "LocalCacheManager.h"
#include "Persistence/ISyncCache.h"
#include "Persistence/LocalCacheStatusPure.h"
#include "Sync/PaneOwnedIdsPayloadPure.h"
#include "Sync/TicketSyncService.h"
#include "Tracker/NamedIssueView.h"
#include "Ui/SmatchetGridPaneWindows.h"
#include "Ui/SmatchetUiSession.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

const char* const kJira = "Jira@pane-owned.example";
const char* const kPlane = "Plane@pane-owned.example/ws";
const char* const kKind = smatchet::paneowned::kPaneOwnedIdsKind;
const std::chrono::milliseconds kFlush(10000);

struct TempDb {
    std::string Path;
    TempDb() { Path = ConfigManager::GetUserDataDirectory() + "pane_owned_persist_test.sqlite"; }
    ~TempDb() {
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::remove((Path + suffix).c_str());
        }
    }
};

std::shared_ptr<LocalCacheManager> CacheOf(AppController& app) {
    GridContextDepsAdapter adapter(app);
    return std::dynamic_pointer_cast<LocalCacheManager>(adapter.CacheShared());
}

/// The saved rows, as "backend key|pane id" -> ids (an unreadable payload maps to {"<unreadable>"}).
std::map<std::string, std::vector<std::string>> SavedRows(AppController& app) {
    std::map<std::string, std::vector<std::string>> out;
    const std::shared_ptr<LocalCacheManager> cache = CacheOf(app);
    REQUIRE(cache);
    const std::vector<LocalCacheManager::BackendLookupRow> rows = cache->LoadLookupsAllBackends(kKind);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        std::vector<std::string> ids;
        if (!smatchet::paneowned::DecodePaneOwnedIds(rows[i].PayloadJson, ids)) {
            ids.assign(1, "<unreadable>");
        }
        out[rows[i].BackendKey + "|" + rows[i].CacheKey] = ids;
    }
    return out;
}

std::vector<std::string> Owned(const AppController& app, const std::string& key, const std::string& paneId,
                               bool& present) {
    std::vector<std::string> ids;
    present = app.TryGetPaneOwnedTicketIdsForTest(key, paneId, ids);
    std::sort(ids.begin(), ids.end());
    return ids;
}

using Ids = std::vector<std::string>;

/// Waits for `done`, draining the dispatcher the way a frame does (a cache open and a recreate finish there).
template <typename Pred> bool PumpUntil(AppController& app, Pred done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        app.mainThreadDispatcher.Drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

/// From a second connection: renames a table of the file, so the controller's next read or write of it fails the way
/// an unreadable table does, and renaming it back makes it readable again with every row intact.
void RenameTable(const std::string& path, const char* from, const char* to) {
    SQLite::Database other(path, SQLite::OPEN_READWRITE);
    other.setBusyTimeout(5000);
    other.exec(std::string("ALTER TABLE ") + from + " RENAME TO " + to);
}

void SeedSavedSet(const std::string& path, const std::string& backendKey, const std::string& paneId, const Ids& ids) {
    LocalCacheManager seed(path);
    std::string payload;
    REQUIRE(smatchet::paneowned::EncodePaneOwnedIds(ids, payload));
    REQUIRE(seed.UpsertLookup(backendKey, kKind, paneId, payload));
}

CachedTicket Row(const std::string& id) {
    CachedTicket t;
    t.id = id;
    t.fieldValues["summary"] = id;
    return t;
}

/// True when `paneId` has a saved row under kJira and it holds no ids.
bool SavedEmpty(AppController& app, const std::string& paneId) {
    const std::map<std::string, Ids> rows = SavedRows(app);
    const std::map<std::string, Ids>::const_iterator it = rows.find(std::string(kJira) + "|" + paneId);
    return it != rows.end() && it->second.empty();
}

} // namespace

TEST_CASE("pane-owned persistence: the saved sets survive a restart and are restored once, before rows age out") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        CHECK_FALSE(app.PaneOwnedIdsKnownForTest()); // nothing restored yet: no row ages out
        app.RestorePaneOwnedIdsForTest();
        CHECK(app.PaneOwnedIdsKnownForTest());

        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-2", "A-1"});
        CHECK(app.AddPaneOwnedTicketIdForTest(kJira, "pane-1", "A-3"));
        app.SetPaneOwnedTicketIdsForTest(kPlane, "pane-4", {"P-1"});
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-1", "B-2"});
        app.DropPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-2"});
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-3", {"C-1"});
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-3", {}); // emptied: the saved row keeps the last non-empty set
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));

        std::map<std::string, Ids> rows = SavedRows(app);
        REQUIRE(rows.size() == 4u);
        CHECK(rows[std::string(kJira) + "|pane-1"] == Ids({"A-2", "A-1", "A-3"}));
        CHECK(rows[std::string(kPlane) + "|pane-4"] == Ids({"P-1"}));
        CHECK(rows[std::string(kJira) + "|pane-2"] == Ids({"B-1"}));
        CHECK(rows[std::string(kJira) + "|pane-3"] == Ids({"C-1"}));
    }
    {
        AppController app; // the restart
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        bool present = true;
        CHECK(Owned(app, kJira, "pane-1", present).empty());
        CHECK_FALSE(present);
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-9"}); // synced before the restore ran: it wins
        app.RestorePaneOwnedIdsForTest();
        app.RestorePaneOwnedIdsForTest(); // one-shot: a second call changes nothing

        CHECK(Owned(app, kJira, "pane-1", present) == Ids({"A-1", "A-2", "A-3"}));
        CHECK(present);
        CHECK(Owned(app, kPlane, "pane-4", present) == Ids({"P-1"}));
        CHECK(Owned(app, kJira, "pane-2", present) == Ids({"B-9"}));
        CHECK(Owned(app, kJira, "pane-3", present) == Ids({"C-1"}));
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        CHECK(SavedRows(app)[std::string(kJira) + "|pane-2"] == Ids({"B-9"})); // the mark that waited is written now
    }
}

TEST_CASE("pane-owned persistence: retirement (Forget) keeps the saved set, so a retired pane restores its last set") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        app.ForgetPaneOwnedTicketIdsForTest("pane-1");
        bool present = false;
        CHECK(Owned(app, kJira, "pane-1", present).empty()); // in-session: a tombstone, renders empty
        CHECK(present);
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        CHECK(SavedRows(app)[std::string(kJira) + "|pane-1"] == Ids({"A-1"}));
    }
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        bool present = false;
        CHECK(Owned(app, kJira, "pane-1", present) == Ids({"A-1"})); // accepted by the plan owner (Q8)
    }
}

TEST_CASE("pane-owned persistence: Erase (a new pane on a recycled id) deletes the saved rows") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    // A pane holds rows under two keys only through a restore (a Set drops its other keys' saved sets).
    SeedSavedSet(db.Path, kJira, "pane-1", {"A-1"});
    SeedSavedSet(db.Path, kPlane, "pane-1", {"P-1"});
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        REQUIRE(SavedRows(app).size() == 3u);

        app.ErasePaneOwnedTicketIds("pane-1");
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        const std::map<std::string, Ids> rows = SavedRows(app);
        REQUIRE(rows.size() == 1u);
        CHECK(rows.begin()->first == std::string(kJira) + "|pane-2");

        // The new pane's own sync is saved from scratch, never merged with the old pane's sets.
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"N-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        std::map<std::string, Ids> after = SavedRows(app);
        CHECK(after.size() == 2u);
        CHECK(after[std::string(kJira) + "|pane-1"] == Ids({"N-1"}));
        CHECK(after.count(std::string(kPlane) + "|pane-1") == 0u);
    }
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        bool present = true;
        CHECK(Owned(app, kPlane, "pane-1", present).empty());
        CHECK_FALSE(present);
    }
}

TEST_CASE("pane-owned persistence: a skipped restore row (erased first, or unreadable) is not seeded and is deleted") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        const std::shared_ptr<LocalCacheManager> cache = CacheOf(app);
        REQUIRE(cache);
        REQUIRE(cache->UpsertLookup(kJira, kKind, "pane-3", "{\"v\":2,\"ids\":[\"C-1\"]}"));
    }
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.ErasePaneOwnedTicketIds("pane-1"); // a new pane took the id before the restore ran
        app.RestorePaneOwnedIdsForTest();
        bool present = true;
        CHECK(Owned(app, kJira, "pane-1", present).empty());
        CHECK_FALSE(present);
        CHECK(Owned(app, kJira, "pane-3", present).empty());
        CHECK_FALSE(present);
        CHECK(Owned(app, kJira, "pane-2", present) == Ids({"B-1"}));
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        const std::map<std::string, Ids> rows = SavedRows(app);
        REQUIRE(rows.size() == 1u);
        CHECK(rows.begin()->first == std::string(kJira) + "|pane-2");
    }
}

TEST_CASE("pane-owned persistence: MarkAll rewrites every saved set into a replaced file") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.RestorePaneOwnedIdsForTest();
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-1"});
    app.ForgetPaneOwnedTicketIdsForTest("pane-2"); // retired: its last non-empty set is still what the file must hold
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    const std::shared_ptr<LocalCacheManager> cache = CacheOf(app);
    REQUIRE(cache);
    // Stand-in for a recreated (empty) file.
    REQUIRE(cache->ReplaceLookupRowsForCacheKey(kKind, "pane-1", std::map<std::string, std::string>()));
    REQUIRE(cache->ReplaceLookupRowsForCacheKey(kKind, "pane-2", std::map<std::string, std::string>()));
    REQUIRE(SavedRows(app).empty());

    app.MarkAllPaneOwnedDirtyForTest();
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    std::map<std::string, Ids> rows = SavedRows(app);
    REQUIRE(rows.size() == 2u);
    CHECK(rows[std::string(kJira) + "|pane-1"] == Ids({"A-1"}));
    CHECK(rows[std::string(kJira) + "|pane-2"] == Ids({"B-1"}));
}

TEST_CASE("pane-owned persistence: a failed restore read is not settled: nothing is written, and a retry restores") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
        app.SetPaneOwnedTicketIdsForTest(kPlane, "pane-3", {"P-1"});
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    RenameTable(db.Path, "lookup_cache", "lookup_cache_away");
    app.RestorePaneOwnedIdsForTest(); // the read fails (SQLITE_BUSY, IOERR, a damaged page all end the same way)
    RenameTable(db.Path, "lookup_cache_away", "lookup_cache");
    CHECK_FALSE(app.PaneOwnedIdsKnownForTest()); // nothing was restored

    // Pane 1 syncs. Its write waits: it would replace rows the restore never read.
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-9"});
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    std::map<std::string, Ids> rows = SavedRows(app);
    REQUIRE(rows.size() == 3u);
    CHECK(rows[std::string(kPlane) + "|pane-3"] == Ids({"P-1"}));
    CHECK(rows[std::string(kJira) + "|pane-1"] == Ids({"A-1"}));

    // A finished sync tries the restore again, on a worker.
    app.SetFocusedPane("pane-1");
    REQUIRE(app.EnsurePaneContextLive("pane-1", "Jira", ConfigManager::Load()) != nullptr);
    CHECK_FALSE(app.PaneOwnedIdsKnownForTest());
    GridContextDepsAdapter adapter(app);
    adapter.SetCacheBackendKey(kJira);
    adapter.PublishOwnedTicketIds({"A-9"});
    REQUIRE(PumpUntil(app, [&]() { return app.PaneOwnedIdsKnownForTest(); }));
    bool present = false;
    CHECK(Owned(app, kPlane, "pane-3", present) == Ids({"P-1"}));
    CHECK(Owned(app, kJira, "pane-1", present) == Ids({"A-9"})); // synced this session: newer than the saved set
    CHECK(Owned(app, kJira, "pane-2", present) == Ids({"B-1"}));
    REQUIRE(PumpUntil(app, [&]() { return !app.PaneOwnedRestoreInFlightForTest(); }));
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    rows = SavedRows(app);
    REQUIRE(rows.size() == 3u);
    CHECK(rows[std::string(kJira) + "|pane-1"] == Ids({"A-9"}));
    CHECK(rows[std::string(kPlane) + "|pane-3"] == Ids({"P-1"}));
    CHECK(rows[std::string(kJira) + "|pane-2"] == Ids({"B-1"}));
}

TEST_CASE("pane-owned persistence: a failed write keeps its mark, so an erase still reaches the file") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.RestorePaneOwnedIdsForTest();
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-1"});
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    REQUIRE(SavedRows(app).size() == 2u);

    RenameTable(db.Path, "lookup_cache", "lookup_cache_away");
    app.ErasePaneOwnedTicketIds("pane-1");                      // a new pane on a recycled id
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-2"}); // and a change
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));          // both writes fail
    RenameTable(db.Path, "lookup_cache_away", "lookup_cache");
    std::map<std::string, Ids> rows = SavedRows(app);
    REQUIRE(rows.size() == 2u); // nothing reached the file yet

    // The marks were kept: the next flush (here the Android save-state one; shutdown does the same) writes them.
    REQUIRE(app.FlushPendingCacheWrites(kFlush));
    rows = SavedRows(app);
    REQUIRE(rows.size() == 1u);
    CHECK(rows[std::string(kJira) + "|pane-2"] == Ids({"B-2"}));
}

TEST_CASE("pane-owned persistence: marks kept while a recreate withdrew the cache are written when it fails") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
    app.RestorePaneOwnedIdsForTest();
    app.SetCacheRecreateHolderWaitForTest(std::chrono::milliseconds(1500)); // the holder below never lets go
    const std::shared_ptr<ISyncCache> held = adapter.CacheShared();
    REQUIRE(held);

    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                   ++doneCalls;
                   outcome = finished;
               })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0 || adapter.CacheShared() == nullptr; }));
    REQUIRE(doneCalls == 0);
    // The cache is withdrawn: the drain this mark posts finds none and keeps the mark.
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));

    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK_FALSE(outcome.Ok);
    CHECK_FALSE(outcome.Wiped);
    REQUIRE(adapter.CacheShared().get() == held.get()); // the same file is back
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    CHECK(SavedRows(app)[std::string(kJira) + "|pane-1"] == Ids({"A-1"}));
}

TEST_CASE("pane-owned persistence: a recreated file is given the owned id sets the panes still hold") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
    app.RestorePaneOwnedIdsForTest();
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-1"});
    app.ForgetPaneOwnedTicketIdsForTest("pane-2"); // retired: its last non-empty set still belongs in the file
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));

    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                   ++doneCalls;
                   outcome = finished;
               })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    REQUIRE(outcome.Ok);
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    std::map<std::string, Ids> rows = SavedRows(app);
    CHECK(rows[std::string(kJira) + "|pane-1"] == Ids({"A-1"}));
    CHECK(rows[std::string(kJira) + "|pane-2"] == Ids({"B-1"}));
}

TEST_CASE("pane-owned persistence: the startup open restores the saved sets and lets rows age out") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    SeedSavedSet(db.Path, kJira, "pane-1", {"A-1", "A-2"});
    AppController app;
    // The refresh worker the open starts next would settle the restore too: count the open's own launch (X3).
    const std::shared_ptr<std::atomic<std::uint32_t>> launches = std::make_shared<std::atomic<std::uint32_t>>(0);
    app.SetPaneOwnedRestoreLaunchCounterForTest(launches);
    app.StartStartupCacheOpenForTest(db.Path, kJira);
    CHECK_FALSE(app.PaneOwnedIdsKnownForTest()); // opening: nothing restored yet
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(PumpUntil(app, [&]() { return app.PaneOwnedIdsKnownForTest(); }));
    CHECK(launches->load() == 1u); // launched by the open itself, before anything asked for the saved sets
    bool present = false;
    CHECK(Owned(app, kJira, "pane-1", present) == Ids({"A-1", "A-2"}));
    REQUIRE(PumpUntil(app, [&]() { return !app.PaneOwnedRestoreInFlightForTest(); }));
}

TEST_CASE("pane-owned persistence: a pane sync's cache seed waits for the restore and reads only the saved ids") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "https://site-a.example.atlassian.net";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    REQUIRE_FALSE(key.empty());
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(key, {Row("MINE-1"), Row("SIB-1")}); // one namespace: this pane's row and a sibling's
    }
    SeedSavedSet(db.Path, key, "pane-9", {"MINE-1"});
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path)); // publishes the cache without launching the restore
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
    REQUIRE(app.EnsurePaneContextLive("pane-9", "Jira") != nullptr);
    CHECK_FALSE(app.PaneOwnedIdsKnownForTest());

    std::mutex seedMutex;
    std::vector<std::string> seedIds;
    std::atomic<bool> seedRead{false};
    app.SetPaneSeedReadHookForTest(
        [&seedMutex, &seedIds, &seedRead](const std::string& paneId, const std::vector<CachedTicket>& seed) {
            if (paneId != "pane-9") {
                return;
            }
            std::lock_guard<std::mutex> lock(seedMutex);
            for (std::size_t i = 0; i < seed.size(); ++i) {
                seedIds.push_back(seed[i].id);
            }
            seedRead.store(true);
        });
    app.EnsurePaneLiveSyncStarted("pane-9", cfg, std::string()); // its worker restores before it seeds the pane
    REQUIRE(PumpUntil(app, [&]() { return seedRead.load(); }));
    {
        std::lock_guard<std::mutex> lock(seedMutex);
        CHECK(seedIds == Ids({"MINE-1"})); // never a cold start over the namespace: the sibling's row stays out
    }
    CHECK(app.PaneOwnedIdsKnownForTest());
}

TEST_CASE("pane-owned persistence: a new pane seeded with ids reads only those cached rows, not the namespace") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "https://site-a.example.atlassian.net";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    REQUIRE_FALSE(key.empty());
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(key, {Row("LG-1"), Row("OTHER-1")}); // a row the pane asks for and one it does not
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());

    // The pane-creation order: erase a recycled id's history, then record what the new pane was opened for.
    app.ErasePaneOwnedTicketIds("pane-7");
    app.SeedNewPaneOwnedTicketIds("pane-7", cfg, "Jira", {"LG-1", "LG-404"}); // LG-404 is not cached
    bool present = false;
    CHECK(Owned(app, key, "pane-7", present) == Ids({"LG-1", "LG-404"})); // under the key the pane's sync stamps
    CHECK(present);
    app.SeedNewPaneOwnedTicketIds("pane-8", cfg, "Jira", Ids()); // nothing to record: the pane stays a cold start
    (void)Owned(app, key, "pane-8", present);
    CHECK_FALSE(present);

    REQUIRE(app.EnsurePaneContextLive("pane-7", "Jira") != nullptr);
    std::mutex seedMutex;
    std::vector<std::string> seedIds;
    std::atomic<bool> seedRead{false};
    app.SetPaneSeedReadHookForTest(
        [&seedMutex, &seedIds, &seedRead](const std::string& paneId, const std::vector<CachedTicket>& seed) {
            if (paneId != "pane-7") {
                return;
            }
            std::lock_guard<std::mutex> lock(seedMutex);
            for (std::size_t i = 0; i < seed.size(); ++i) {
                seedIds.push_back(seed[i].id);
            }
            seedRead.store(true);
        });
    app.EnsurePaneLiveSyncStarted("pane-7", cfg, std::string());
    REQUIRE(PumpUntil(app, [&]() { return seedRead.load(); }));
    std::lock_guard<std::mutex> lock(seedMutex);
    CHECK(seedIds == Ids({"LG-1"})); // the cached row asked for; never the rest of the site's cache
}

namespace {

/// A backend whose every network call fails while the global fake network is down.
struct OfflineAwareBackendFactory : ITrackerBackendFactory {
    std::unique_ptr<ITrackerBackend> Create(const std::string& /*trackerType*/, const TrackerConfig& /*cfg*/) override {
        std::unique_ptr<smatchet_tests::FakeTrackerClient> client(new smatchet_tests::FakeTrackerClient());
        client->AttachNetwork(&smatchet_tests::GlobalFakeNetwork());
        return std::unique_ptr<ITrackerBackend>(client.release());
    }
};

std::vector<std::string> PaneRowIds(AppController& app, const std::string& paneId) {
    std::vector<std::string> ids;
    const std::shared_ptr<const std::vector<CachedTicket>> rows = app.GetPaneTicketsSnapshot(paneId);
    if (rows) {
        for (const CachedTicket& t : *rows) {
            ids.push_back(t.id);
        }
    }
    return ids;
}

} // namespace

// The order of a pane that takes the focus the frame it is created (a pane the Jira link gesture opens): its sync
// kick is launched by the pane's draw, and the focus switch syncs the pane's view later in the same frame. That sync
// installs the pane's first backend, which moves the backend generation the kick captured.
TEST_CASE("pane-owned persistence: offline, a new pane's seed survives the focus-switch sync of the same site") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "seed-race.example.atlassian.net";
    cfg.Email = "seed-race@example.invalid";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    REQUIRE_FALSE(key.empty());
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(key,
                         {Row("LG-6"), Row("LG-7"), Row("LG-8")}); // the site's cache holds more than the pane asks
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);

    app.ErasePaneOwnedTicketIds("pane-9");
    app.SeedNewPaneOwnedTicketIds("pane-9", cfg, "Jira", {"LG-7"});
    app.SetFocusedPane("pane-9");
    REQUIRE(app.EnsurePaneContextLive("pane-9", "Jira") != nullptr);
    std::atomic<bool> kickLanded{false};
    app.SetPaneKickApplyHookForTest([&kickLanded](const std::string& paneId) {
        if (paneId == "pane-9") {
            kickLanded.store(true);
        }
    });
    TrackerConfig viewCfg = cfg;
    viewCfg.JqlQuery = "key in (\"LG-7\")";
    app.EnsurePaneLiveSyncStarted("pane-9", cfg, std::string());
    // The focus switch, before the kick's post lands: the pane's first backend is installed here.
    const ViewsStore views = ConfigManager::LoadViewsOrBootstrap(viewCfg);
    app.SyncWithBackend(&viewCfg, &views);
    app.RecordPaneSyncKick("pane-9", viewCfg.JqlQuery);

    // The kick's post lands and the offline session fails; the pane then holds the cached row it was opened for.
    REQUIRE(PumpUntil(app, [&]() {
        app.TickAllContexts();
        return kickLanded.load() && PaneRowIds(app, "pane-9") == Ids({"LG-7"});
    }));
    // It stays so once the failed session has settled: a failed fetch never wipes the roster.
    const auto settle = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    (void)PumpUntil(app, [&]() {
        app.TickAllContexts();
        return std::chrono::steady_clock::now() > settle;
    });
    CHECK(PaneRowIds(app, "pane-9") == Ids({"LG-7"}));
}

// Pane ids are recycled and a closed pane's context lives on for the hidden grace: a pane opened for known keys on
// that id must not start with the closed pane's rows.
TEST_CASE("pane-owned persistence: a pane seeded on a recycled id drops the closed pane's rows, then shows its own") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "recycled-pane.example.atlassian.net";
    cfg.Email = "recycled-pane@example.invalid";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    REQUIRE_FALSE(key.empty());
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(key, {Row("OLD-1"), Row("OLD-2"), Row("LG-7")});
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);

    // The first pane on this id: it shows OLD-1 and OLD-2, then it is closed. Its context stays.
    app.ErasePaneOwnedTicketIds("pane-2");
    app.SeedNewPaneOwnedTicketIds("pane-2", cfg, "Jira", {"OLD-1", "OLD-2"});
    REQUIRE(app.EnsurePaneContextLive("pane-2", "Jira") != nullptr);
    app.EnsurePaneLiveSyncStarted("pane-2", cfg, std::string());
    REQUIRE(PumpUntil(app, [&]() {
        app.TickAllContexts();
        return PaneRowIds(app, "pane-2") == Ids({"OLD-1", "OLD-2"});
    }));

    // The closed pane still has a row save queued (an edit of a row it did not show): it lands after the new pane
    // took the id, and must reach neither the new pane's roster nor its owned ids.
    app.SetFocusedPane("pane-2");
    app.UpdateTicket(Row("OLD-9"));

    // A new pane lands on the same id, opened for LG-7: the pane-creation order.
    app.ErasePaneOwnedTicketIds("pane-2");
    app.SeedNewPaneOwnedTicketIds("pane-2", cfg, "Jira", {"LG-7"});
    CHECK(PaneRowIds(app, "pane-2").empty());  // the closed pane's rows are gone before the new pane first draws
    CHECK_FALSE(app.IsPaneSyncLive("pane-2")); // and its sync kick is armed again

    REQUIRE(app.EnsurePaneContextLive("pane-2", "Jira") != nullptr);
    app.EnsurePaneLiveSyncStarted("pane-2", cfg, std::string());
    REQUIRE(PumpUntil(app, [&]() {
        app.TickAllContexts();
        return PaneRowIds(app, "pane-2") == Ids({"LG-7"});
    }));
    const auto settle = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    (void)PumpUntil(app, [&]() {
        app.TickAllContexts();
        return std::chrono::steady_clock::now() > settle;
    });
    CHECK(PaneRowIds(app, "pane-2") == Ids({"LG-7"}));
    // The closed pane's save reached the cache, and nothing of it reached the new pane.
    const std::shared_ptr<LocalCacheManager> cache = CacheOf(app);
    REQUIRE(cache);
    CachedTicket stored;
    REQUIRE(PumpUntil(app, [&]() { return cache->TryGetTicket(key, "OLD-9", stored); }));
    const auto settleSave = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    (void)PumpUntil(app, [&]() {
        app.TickAllContexts();
        return std::chrono::steady_clock::now() > settleSave;
    });
    CHECK(PaneRowIds(app, "pane-2") == Ids({"LG-7"}));
    bool present = false;
    CHECK(Owned(app, key, "pane-2", present) == Ids({"LG-7"}));
    CHECK(present);
}

// The "+" caret and pane.add (#2733): the pane-creation chokepoint itself, with no link gesture and no seeded ids.
TEST_CASE("pane-owned persistence: a pane added on a recycled id does not start with the closed pane's rows (#2733)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "added-pane.example.atlassian.net";
    cfg.Email = "added-pane@example.invalid";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    REQUIRE_FALSE(key.empty());
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(key, {Row("OLD-1"), Row("OLD-2")});
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);

    // pane-2 shows its two rows offline.
    app.ErasePaneOwnedTicketIds("pane-2");
    app.SeedNewPaneOwnedTicketIds("pane-2", cfg, "Jira", {"OLD-1", "OLD-2"});
    REQUIRE(app.EnsurePaneContextLive("pane-2", "Jira") != nullptr);
    app.EnsurePaneLiveSyncStarted("pane-2", cfg, std::string());
    REQUIRE(PumpUntil(app, [&]() {
        app.TickAllContexts();
        return PaneRowIds(app, "pane-2") == Ids({"OLD-1", "OLD-2"});
    }));

    // The failed session settles, then the pane records a kick, so the latch below is not a race with that session.
    const auto settle = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    (void)PumpUntil(app, [&]() {
        app.TickAllContexts();
        return std::chrono::steady_clock::now() > settle;
    });
    app.RecordPaneSyncKick("pane-2", "closed pane query");
    REQUIRE(app.IsPaneSyncLive("pane-2"));

    const std::unique_ptr<UiDrawSession> session = std::make_unique<UiDrawSession>();
    UiDrawSession& d = *session;
    d.cfg = cfg;
    d.gridPanes.assign(2, GridPane());
    d.gridPanes[0].id = "main";
    d.gridPanes[1].id = "pane-2";
    for (GridPane& pane : d.gridPanes) {
        pane.backendKey = "Jira";
        pane.viewId = "view-a";
    }
    d.focusedPaneId = "main";
    std::unordered_map<std::string, ViewWorkspaceState> buckets;
    ViewDefinition viewA;
    viewA.Id = "view-a";
    ViewDefinition viewB;
    viewB.Id = "view-b";
    buckets["Jira"].Views = {viewA, viewB};

    // The tab is closed, then a new one is opened on another view: it gets the same id.
    const std::size_t dictationTargets = g_dictationRouter.RegisteredCountForTest();
    const auto putCaretInSearch = [](GridPane& pane) {
        g_dictationRouter.RegisterInputText(pane.gridSearchBuf, sizeof(pane.gridSearchBuf), nullptr);
    };
    d.gridPanes[1].open = false;
    putCaretInSearch(d.gridPanes[1]);
    REQUIRE(SmatchetGridPaneWindows::ApplyPaneAddAndCloseRequests(app, d, buckets));
    REQUIRE(d.gridPanes.size() == 1u);
    CHECK(g_dictationRouter.RegisteredCountForTest() == dictationTargets); // the search text moved in memory
    d.paneAddRequest.sourceId = "main";
    d.paneAddRequest.targetViewId = "view-b";
    putCaretInSearch(d.gridPanes[0]);
    REQUIRE(SmatchetGridPaneWindows::ApplyPaneAddAndCloseRequests(app, d, buckets));
    CHECK(g_dictationRouter.RegisteredCountForTest() == dictationTargets);
    REQUIRE(d.lastPaneAddCreatedId == "pane-2");
    REQUIRE(d.gridPanes.back().viewId == "view-b");

    CHECK(PaneRowIds(app, "pane-2").empty());  // the closed pane's rows are gone before the new pane first draws
    CHECK_FALSE(app.IsPaneSyncLive("pane-2")); // and its own sync kick is armed
    CHECK(app.GetPaneLastSyncedJql("pane-2").empty());
    bool present = false;
    CHECK(Owned(app, key, "pane-2", present).empty());
    CHECK_FALSE(present); // no history: neither the closed pane's ids nor its tombstone
}

// The closed pane had synced cleanly on another site. The new pane's focus-switch sync then swaps the backend (the
// generation moves, the kick is dropped), and the closed pane's clean session must not make the dropped kick lose
// its seed: only a session that finishes cleanly after the kick was launched is newer than the cache.
TEST_CASE(
    "pane-owned persistence: a seed on a recycled id survives a backend swap after the closed pane's clean sync") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    TrackerConfig siteA = ConfigManager::Load();
    siteA.TrackerType = "Jira";
    siteA.Domain = "closed-pane.example.atlassian.net";
    siteA.Email = "swap@example.invalid";
    TrackerConfig siteB = siteA;
    siteB.Domain = "new-pane.example.atlassian.net";
    const std::string keyB = smatchet::cache_keys::TrackerCacheBackendKey(siteB);
    REQUIRE(keyB != smatchet::cache_keys::TrackerCacheBackendKey(siteA));
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(keyB, {Row("LG-6"), Row("LG-7")});
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));

    // The closed pane: one clean sync on site A while the network is up.
    REQUIRE(app.EnsurePaneContextLive("pane-2", "Jira") != nullptr);
    app.EnsurePaneLiveSyncStarted("pane-2", siteA, std::string());
    REQUIRE(PumpUntil(app, [&]() {
        app.TickAllContexts();
        const smatchet::sync::SyncSessionStats stats = app.GetPaneLastSyncSessionStats("pane-2");
        return stats.Valid && stats.Error.empty();
    }));

    // The new pane on the same id, opened offline for LG-7 on site B.
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    app.ErasePaneOwnedTicketIds("pane-2");
    app.SeedNewPaneOwnedTicketIds("pane-2", siteB, "Jira", {"LG-7"});
    app.SetFocusedPane("pane-2");
    REQUIRE(app.EnsurePaneContextLive("pane-2", "Jira") != nullptr);
    TrackerConfig viewCfg = siteB;
    viewCfg.JqlQuery = "key in (\"LG-7\")";
    app.EnsurePaneLiveSyncStarted("pane-2", siteB, std::string());
    const ViewsStore views = ConfigManager::LoadViewsOrBootstrap(viewCfg);
    app.SyncWithBackend(&viewCfg, &views); // the focus switch: installs site B's backend before the kick lands
    app.RecordPaneSyncKick("pane-2", viewCfg.JqlQuery);

    REQUIRE(PumpUntil(app, [&]() {
        app.TickAllContexts();
        return PaneRowIds(app, "pane-2") == Ids({"LG-7"});
    }));
}

TEST_CASE("pane-owned persistence: a refresh worker that runs before any restore waits for the saved set") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(kJira, {Row("MINE-1"), Row("SIB-1")}); // one namespace: this pane's row and a sibling's
    }
    SeedSavedSet(db.Path, kJira, "main", {"MINE-1"}); // the focused pane's saved set
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path)); // publishes the cache without launching the restore
    GridContextDepsAdapter adapter(app);
    adapter.SetCacheBackendKey(kJira);
    CHECK_FALSE(app.PaneOwnedIdsKnownForTest());
    app.RefreshLocalDataAsync(); // a worker: it restores before it decides between the pane's ids and the namespace
    REQUIRE(PumpUntil(app, [&]() {
        const std::shared_ptr<const std::vector<CachedTicket>> rows = app.GetActiveTicketsSnapshot();
        return rows && !rows->empty();
    }));
    const std::shared_ptr<const std::vector<CachedTicket>> rows = app.GetActiveTicketsSnapshot();
    REQUIRE(rows->size() == 1u); // the sibling's row never leaks in
    CHECK((*rows)[0].id == "MINE-1");
    CHECK(app.PaneOwnedIdsKnownForTest());
}

TEST_CASE("pane-owned persistence: a session-only cache has nothing to restore") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app; // no cache yet: nothing restored
    CHECK_FALSE(app.PaneOwnedIdsKnownForTest());
    smatchet::persistence::LocalCacheStatus status;
    status.State = smatchet::persistence::LocalCacheState::SessionOnly;
    app.SetLocalCacheStatusForTest(status);
    CHECK(app.PaneOwnedIdsKnownForTest()); // memory only: nothing was saved there before this launch
    app.RestorePaneOwnedIdsForTest();
    status.State = smatchet::persistence::LocalCacheState::Ready;
    app.SetLocalCacheStatusForTest(status);
    CHECK_FALSE(app.PaneOwnedIdsKnownForTest()); // the session-only restore did not settle for the file
}

TEST_CASE("pane-owned persistence: a set emptied by retirement before any drain is still saved; a drop's ids never") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    // Before the restore settles no drain runs, so the store's set is gone before any drain could read it.
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
    app.ForgetPaneOwnedTicketIdsForTest("pane-1");
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-1", "B-2"});
    app.DropPaneOwnedTicketIdsForTest(kJira, "pane-2", {"B-1", "B-2"}); // ids the pane must stop claiming
    app.RestorePaneOwnedIdsForTest();
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    std::map<std::string, Ids> rows = SavedRows(app);
    CHECK(rows[std::string(kJira) + "|pane-1"] == Ids({"A-1"}));
    CHECK(SavedEmpty(app, "pane-2")); // saved as a pane that shows nothing (#3153), without the dropped ids
    CHECK(rows.size() == 2u);
}

TEST_CASE("pane-owned persistence: a worker's change racing the erase of a recycled pane id never saves the old set") {
    // A queued save for the retired pane admits an id into its tombstone on a worker while the UI thread erases the
    // pane id for a new pane. Whatever the order, the new pane owns nothing, so no row may be left for it. The order
    // where the erase overtakes a drain's copy is pinned deterministically by the drain-hook case below; these rounds
    // only cover the orders a thread start leaves (in practice the erase first).
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.RestorePaneOwnedIdsForTest();
    for (int round = 0; round < 10; ++round) {
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"OLD-1"});
        app.ForgetPaneOwnedTicketIdsForTest("pane-2"); // retired: a tombstone, which Add extends
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        std::thread worker(
            [&app, round]() { (void)app.AddPaneOwnedTicketIdForTest(kJira, "pane-2", "X-" + std::to_string(round)); });
        app.ErasePaneOwnedTicketIds("pane-2");
        worker.join();
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        bool present = true;
        REQUIRE(Owned(app, kJira, "pane-2", present).empty());
        REQUIRE_FALSE(present);
        INFO("round " << round);
        REQUIRE(SavedRows(app).count(std::string(kJira) + "|pane-2") == 0u);
    }
}

TEST_CASE("pane-owned persistence: an erase landing between a drain's copy and its write leaves no row") {
    // The drain copied the tombstone an Add extended; the pane id is then recycled for a new pane. Merging that copy
    // after the erase cleared the saved sets would save the old pane's id for the new one.
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.RestorePaneOwnedIdsForTest();
    app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
    app.ForgetPaneOwnedTicketIdsForTest("pane-1"); // retired: a tombstone, which Add extends
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    REQUIRE(SavedRows(app).count(std::string(kJira) + "|pane-1") == 1u);
    bool fired = false;
    app.SetPaneOwnedDrainAfterSnapshotHookForTest([&app, &fired](const std::string& paneId) {
        if (fired || paneId != "pane-1") {
            return;
        }
        fired = true; // the drain copied {X-1}
        app.ErasePaneOwnedTicketIds("pane-1");
    });
    REQUIRE(app.AddPaneOwnedTicketIdForTest(kJira, "pane-1", "X-1"));
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    REQUIRE(fired);
    app.SetPaneOwnedDrainAfterSnapshotHookForTest(std::function<void(const std::string&)>());
    REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    bool present = true;
    CHECK(Owned(app, kJira, "pane-1", present).empty());
    CHECK_FALSE(present);
    CHECK(SavedRows(app).count(std::string(kJira) + "|pane-1") == 0u);
}

TEST_CASE(
    "pane-owned persistence: a drop that empties a set no drain merged yet saves an empty set, not an older one") {
    // The pane's latest Set replaced the saved set; a drop then empties it before any drain read it. Whether a drain
    // ran in between must not matter: the pane is saved as one that shows nothing.
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"X-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        REQUIRE(SavedRows(app)[std::string(kJira) + "|pane-1"] == Ids({"X-1"}));

        // After the restore: the drain copied {X-1}; a sync then publishes {X-2} and a drop empties it at once.
        bool fired = false;
        app.SetPaneOwnedDrainAfterSnapshotHookForTest([&app, &fired](const std::string& paneId) {
            if (fired || paneId != "pane-1") {
                return;
            }
            fired = true;
            app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"X-2"});
            app.DropPaneOwnedTicketIdsForTest(kJira, "pane-1", {"X-2"});
        });
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"X-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        REQUIRE(fired);
        app.SetPaneOwnedDrainAfterSnapshotHookForTest(std::function<void(const std::string&)>());
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        CHECK(SavedEmpty(app, "pane-1"));

        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"X-3"}); // saved again for the next launch
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        REQUIRE(SavedRows(app)[std::string(kJira) + "|pane-1"] == Ids({"X-3"}));
    }
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        // Before the restore: no drain runs, so the restore finds no saved entry for the key the drop emptied.
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"X-4"});
        app.DropPaneOwnedTicketIdsForTest(kJira, "pane-1", {"X-4"});
        app.RestorePaneOwnedIdsForTest();
        bool present = false;
        CHECK(Owned(app, kJira, "pane-1", present).empty()); // the tombstone wins over the file's {X-3}
        CHECK(present);
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        CHECK(SavedEmpty(app, "pane-1"));
    }
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        bool present = false;
        CHECK(Owned(app, kJira, "pane-1", present).empty());
        CHECK(present); // X-3, an id the pane's own sync replaced, is neither rendered nor pinned
    }
}

TEST_CASE("pane-owned persistence: a drop removes its ids from the saved set, so a restart never brings them back") {
    // Drop's callers (an issue that left the pane's view, a 404 purge) exist to stop the pane claiming those ids.
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"X-1"});
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {"Y-1", "Y-2"});
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-2", {}); // emptied: the saved row keeps {Y-1, Y-2}
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        REQUIRE(SavedRows(app).size() == 2u);

        app.DropPaneOwnedTicketIdsForTest(kJira, "pane-1", {"X-1"}); // empties the set
        app.DropPaneOwnedTicketIdsForTest(kJira, "pane-2", {"Y-1"}); // the set is already empty; the saved one is not
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        std::map<std::string, Ids> rows = SavedRows(app);
        CHECK(SavedEmpty(app, "pane-1"));
        CHECK(rows[std::string(kJira) + "|pane-2"] == Ids({"Y-2"}));
    }
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        bool present = false;
        CHECK(Owned(app, kJira, "pane-1", present).empty());
        CHECK(present); // an empty set: X-1 is neither rendered nor kept from ageing out
        CHECK(Owned(app, kJira, "pane-2", present) == Ids({"Y-2"}));
    }
}

TEST_CASE("pane-owned persistence: a pane whose last issue left its view stays empty after a restart") {
    // With no saved set the pane would read as "never synced" and show the other pane's rows of the site (#3153).
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "https://empty-pane.example.invalid";
    cfg.Email = "empty-pane@example.invalid";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    REQUIRE_FALSE(key.empty());
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(key, {Row("A-1"), Row("A-2")});
    }
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        app.SetPaneOwnedTicketIdsForTest(key, "pane-1", {"A-1", "A-2"});
        app.SetPaneOwnedTicketIdsForTest(key, "pane-2", {"A-2"});
        app.DropPaneOwnedTicketIdsForTest(key, "pane-2", {"A-2"}); // the monitor saw it leave the view
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    REQUIRE(app.EnsurePaneContextLive("pane-1", "Jira") != nullptr);
    REQUIRE(app.EnsurePaneContextLive("pane-2", "Jira") != nullptr);
    app.EnsurePaneLiveSyncStarted("pane-2", cfg, std::string());
    app.EnsurePaneLiveSyncStarted("pane-1", cfg, std::string());
    REQUIRE(PumpUntil(app, [&]() {
        app.TickAllContexts();
        return PaneRowIds(app, "pane-1") == Ids({"A-1", "A-2"});
    }));
    const auto settle = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    (void)PumpUntil(app, [&]() {
        app.TickAllContexts();
        return std::chrono::steady_clock::now() > settle;
    });
    CHECK(PaneRowIds(app, "pane-2").empty());
}

TEST_CASE("pane-owned persistence: a pane that syncs under a new backend key stops saving and restoring the old one") {
    // The old key's set would otherwise pin a sibling's rows on that site on every launch, with nothing to clear it.
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    SeedSavedSet(db.Path, kJira, "pane-2", {"OLD-1"}); // saved by an earlier launch, when pane 2 was on that site
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.SetPaneOwnedTicketIdsForTest(kPlane, "pane-2", {"N-1"}); // synced on its new site before the restore ran
        app.RestorePaneOwnedIdsForTest();
        bool present = true;
        CHECK(Owned(app, kJira, "pane-2", present).empty());
        CHECK_FALSE(present); // the orphan is not seeded

        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        CHECK(SavedRows(app)[std::string(kJira) + "|pane-1"] == Ids({"A-1"}));
        app.SetPaneOwnedTicketIdsForTest(kPlane, "pane-1", {"P-1"}); // the user moved pane 1 to the other site
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        app.ForgetPaneOwnedTicketIdsForTest("pane-1"); // and a retirement does not bring the old key back
        app.MarkAllPaneOwnedDirtyForTest();
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        const std::map<std::string, Ids> rows = SavedRows(app);
        REQUIRE(rows.size() == 2u);
        CHECK(rows.at(std::string(kPlane) + "|pane-1") == Ids({"P-1"}));
        CHECK(rows.at(std::string(kPlane) + "|pane-2") == Ids({"N-1"}));
    }
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        bool present = true;
        CHECK(Owned(app, kJira, "pane-1", present).empty());
        CHECK_FALSE(present);
        CHECK(Owned(app, kPlane, "pane-1", present) == Ids({"P-1"}));
    }
}

TEST_CASE("pane-owned persistence: a change landing between a drain's copy and its write is never overwritten") {
    // The drain copies a pane under the store's lock, then takes the dirty lock. A change in between that moves the
    // newest non-empty set out of the store (an emptying Set, a retirement) must win over the drain's older copy.
    smatchet_tests::OfflineQueueTestEnvGuard env;
    for (int variant = 0; variant < 2; ++variant) {
        INFO("variant " << variant);
        TempDb db;
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        bool fired = false;
        app.SetPaneOwnedDrainAfterSnapshotHookForTest([&app, &fired, variant](const std::string& paneId) {
            if (fired || paneId != "pane-1") {
                return;
            }
            fired = true; // the drain copied {A-1}; a sync then publishes {A-1, C-1}, which is emptied at once
            app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1", "C-1"});
            if (variant == 0) {
                app.ForgetPaneOwnedTicketIdsForTest("pane-1");
            } else {
                app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {});
            }
        });
        app.SetPaneOwnedTicketIdsForTest(kJira, "pane-1", {"A-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        REQUIRE(fired);
        app.SetPaneOwnedDrainAfterSnapshotHookForTest(std::function<void(const std::string&)>());
        CHECK(SavedRows(app)[std::string(kJira) + "|pane-1"] == Ids({"A-1", "C-1"}));
    }
}

TEST_CASE("pane-owned persistence: a cache published while the state still reads Opening does not settle the restore") {
    // FinishStartupCacheOpen_ publishes Cache a few lines before it sets the status. A worker restoring in that window
    // must not settle on that cache (it may be the session-only :memory: one); Finish launches the restore again.
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    SeedSavedSet(db.Path, kJira, "pane-1", {"A-1"});
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    smatchet::persistence::LocalCacheStatus status;
    status.State = smatchet::persistence::LocalCacheState::Opening;
    app.SetLocalCacheStatusForTest(status);

    app.RestorePaneOwnedIdsForTest();
    bool present = true;
    CHECK(Owned(app, kJira, "pane-1", present).empty());
    CHECK_FALSE(present);
    CHECK_FALSE(app.PaneOwnedIdsKnownForTest()); // still held: nothing was restored

    status.State = smatchet::persistence::LocalCacheState::Ready;
    app.SetLocalCacheStatusForTest(status);
    app.RestorePaneOwnedIdsForTest();
    CHECK(Owned(app, kJira, "pane-1", present) == Ids({"A-1"}));
    CHECK(app.PaneOwnedIdsKnownForTest());
}

TEST_CASE("Jira site switch: a kick whose sync waits behind the old site's session does not publish its seed") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    TrackerConfig siteA = ConfigManager::Load();
    siteA.TrackerType = "Jira";
    siteA.Domain = "https://site-a.example.atlassian.net";
    TrackerConfig siteB = siteA;
    siteB.Domain = "https://site-b.example.atlassian.net";
    const std::string keyA = smatchet::cache_keys::TrackerCacheBackendKey(siteA);
    const std::string keyB = smatchet::cache_keys::TrackerCacheBackendKey(siteB);
    REQUIRE(keyA != keyB);
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(keyB, {Row("B-1")}); // site B's saved rows for this pane; site A has none
    }
    SeedSavedSet(db.Path, keyB, "pane-9", {"B-1"});
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    GridLiveContext* pane = app.EnsurePaneContextLive("pane-9", "Jira");
    REQUIRE(pane != nullptr);
    int applies = 0;
    app.SetPaneKickApplyHookForTest([&applies](const std::string& paneId) {
        if (paneId == "pane-9") {
            ++applies; // runs on the UI thread, which is the test thread here
        }
    });
    std::atomic<bool> siteBSeedRead{false};
    app.SetPaneSeedReadHookForTest([&siteBSeedRead](const std::string& paneId, const std::vector<CachedTicket>& seed) {
        if (paneId == "pane-9" && !seed.empty()) {
            siteBSeedRead.store(true); // only site B has saved rows
        }
    });

    app.EnsurePaneLiveSyncStarted("pane-9", siteA, std::string());
    REQUIRE(PumpUntil(app, [&]() { return applies == 1; }));
    REQUIRE(pane->CacheBackendKeyCopy() == keyA);

    // The switch to site B re-arms the pane; B's kick reads B's saved rows, but A's session is still running, so
    // B's sync only queues and A's backend stays installed.
    app.ResyncPanesOffActiveSite(siteB, /*skipFocused=*/true);
    app.EnsurePaneLiveSyncStarted("pane-9", siteB, std::string());
    REQUIRE(PumpUntil(app, [&]() { return applies == 2; }));
    REQUIRE(siteBSeedRead.load());
    REQUIRE(pane->CacheBackendKeyCopy() == keyA);
    const std::shared_ptr<const std::vector<CachedTicket>> rows = app.GetPaneTicketsSnapshot("pane-9");
    const bool siteBRowShown =
        rows && std::any_of(rows->begin(), rows->end(), [](const CachedTicket& t) { return t.id == "B-1"; });
    CHECK_FALSE(siteBRowShown); // never site B's rows under site A's backend

    // #2899: once A's session ends, B's queued sync starts and the pane shows B's saved rows, offline too.
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    CHECK(PumpUntil(app, [&]() {
        app.TickAllContexts();
        return pane->CacheBackendKeyCopy() == keyB && PaneRowIds(app, "pane-9") == Ids({"B-1"});
    }));
}

TEST_CASE("Jira site switch (#3311): offline, the focused pane shows the new site's saved rows") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    TrackerConfig siteA = ConfigManager::Load();
    siteA.TrackerType = "Jira";
    siteA.Domain = "https://site-a.example.atlassian.net";
    TrackerConfig siteB = siteA;
    siteB.Domain = "https://site-b.example.atlassian.net";
    const std::string keyA = smatchet::cache_keys::TrackerCacheBackendKey(siteA);
    const std::string keyB = smatchet::cache_keys::TrackerCacheBackendKey(siteB);
    REQUIRE(keyA != keyB);
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(keyA, {Row("A-1")});
        seed.SaveTickets(keyB, {Row("B-1"), Row("B-2")});
    }
    Ids expected;
    SUBCASE("the pane synced there before: only the rows it held") {
        SeedSavedSet(db.Path, keyB, "pane-9", {"B-1"});
        expected = {"B-1"};
    }
    SUBCASE("the pane never synced there: every saved row of the site, the cold-start seed") {
        expected = {"B-1", "B-2"};
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    app.SetFocusedPane("pane-9");
    GridLiveContext* const pane = app.EnsurePaneContextLive("pane-9", "Jira");
    REQUIRE(pane != nullptr);
    const ViewsStore views;
    const auto pumpUntilRows = [&app, pane](const Ids& ids) {
        return PumpUntil(app, [&]() {
            app.TickAllContexts();
            return PaneRowIds(app, "pane-9") == ids && !pane->ticketSync_->IsActive();
        });
    };
    app.SyncWithBackend(&siteA, &views);
    REQUIRE(pumpUntilRows({"A-1"}));

    app.SyncWithBackend(&siteB, &views); // the switch: what the grid held belongs to site A
    CHECK(pumpUntilRows(expected));

    app.SyncWithBackend(&siteA, &views); // and back
    CHECK(pumpUntilRows({"A-1"}));
}

namespace {

/// The settings of a GitHub pane of repository o/`repo`, with a view that names `keys`, or an ordinary one without.
TrackerConfig LinksConfig(const std::string& repo, const Ids& keys) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubBaseUrl = "https://api.github.com";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = repo;
    cfg.JqlQuery =
        keys.empty() ? "is:open" : smatchet::named_view::BuildNamedQuery("GitHub", keys, "github.com/o/" + repo);
    return cfg;
}

} // namespace

TEST_CASE("pane-owned ids: offline, a new pane of a view that names its issues starts with those (#3518)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    const TrackerConfig cfg = LinksConfig("r", {"o/r#7"});
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(key, {Row("o/r#1"), Row("o/r#7"), Row("o/r#8")});
    }
    SeedSavedSet(db.Path, key, "pane-9", {"o/r#1"}); // the last view of this pane that was answered
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    REQUIRE(app.EnsurePaneContextLive("pane-9", "GitHub", cfg) != nullptr);
    std::mutex seedMutex;
    Ids seedIds;
    std::atomic<bool> seedRead{false};
    app.SetPaneSeedReadHookForTest([&](const std::string& /*paneId*/, const std::vector<CachedTicket>& seed) {
        std::lock_guard<std::mutex> lock(seedMutex);
        for (const CachedTicket& row : seed) {
            seedIds.push_back(row.id);
        }
        seedRead.store(true);
    });
    app.EnsurePaneLiveSyncStarted("pane-9", cfg, std::string());
    REQUIRE(PumpUntil(app, [&]() { return seedRead.load(); }));
    {
        std::lock_guard<std::mutex> lock(seedMutex);
        CHECK(seedIds == Ids({"o/r#7"}));
    }
    CHECK(PumpUntil(app, [&]() { return PaneRowIds(app, "pane-9") == Ids({"o/r#7"}); }));
}

TEST_CASE("Site switch: offline, a view that names its issues shows their saved rows at the new site (#3518)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    const TrackerConfig before = LinksConfig("a", Ids());
    const TrackerConfig named = LinksConfig("b", {"o/b#7"});
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(smatchet::cache_keys::TrackerCacheBackendKey(before), {Row("o/a#1")});
        seed.SaveTickets(smatchet::cache_keys::TrackerCacheBackendKey(named), {Row("o/b#1"), Row("o/b#7")});
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    app.SetFocusedPane("pane-9");
    GridLiveContext* const pane = app.EnsurePaneContextLive("pane-9", "GitHub", before);
    REQUIRE(pane != nullptr);
    const ViewsStore views;
    bool strays = false;
    const auto pumpUntilRows = [&](const Ids& ids) {
        return PumpUntil(app, [&]() {
            app.TickAllContexts();
            const Ids shown = PaneRowIds(app, "pane-9");
            strays = strays || std::count(shown.begin(), shown.end(), "o/b#1") != 0;
            return shown == ids && !pane->ticketSync_->IsActive();
        });
    };
    app.SyncWithBackend(&before, &views);
    REQUIRE(pumpUntilRows({"o/a#1"}));
    app.SyncWithBackend(&named, &views);
    CHECK(pumpUntilRows({"o/b#7"}));
    // The same site, another view: only the request itself tells the pane which rows are its own now.
    const TrackerConfig other = LinksConfig("b", {"o/b#1"});
    const TrackerConfig damaged = [&named] {
        TrackerConfig cfg = named;
        cfg.JqlQuery += " AND is:open";
        return cfg;
    }();
    app.SyncWithBackend(&damaged, &views);
    CHECK(pumpUntilRows({}));
    CHECK_FALSE(strays);
    app.SyncWithBackend(&other, &views);
    CHECK(pumpUntilRows({"o/b#1"}));
}

TEST_CASE("pane-owned ids: offline, a pane hidden past the grace window shows its rows when it returns (#2980)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "hide-show.example.atlassian.net";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    {
        LocalCacheManager seed(db.Path);
        seed.SaveTickets(key, {Row("A-1"), Row("A-2"), Row("B-1")}); // B-1 belongs to another pane
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    app.RestorePaneOwnedIdsForTest();
    app.SetPaneOwnedTicketIdsForTest(key, "pane-9", {"A-1", "A-2"});
    app.ForgetPaneOwnedTicketIdsForTest("pane-9"); // what the retirement of a hidden pane does

    REQUIRE(app.EnsurePaneContextLive("pane-9", "Jira", cfg) != nullptr);
    app.EnsurePaneLiveSyncStarted("pane-9", cfg, std::string());
    CHECK(PumpUntil(app, [&]() { return PaneRowIds(app, "pane-9") == Ids({"A-1", "A-2"}); }));
}

// At start the cache opens on a worker: a pane's first kick can read it before it is there and bring no rows.
TEST_CASE("pane-owned ids: offline, a pane whose kick read the cache too early still shows its saved rows") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::ScopedFakeNetworkReset network;
    TempDb db;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "early-kick.example.atlassian.net";
    const std::string key = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetBackendFactory(std::unique_ptr<ITrackerBackendFactory>(new OfflineAwareBackendFactory()));
    smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
    GridLiveContext* const pane = app.EnsurePaneContextLive("pane-9", "Jira", cfg);
    REQUIRE(pane != nullptr);
    std::atomic<int> seedRows{-1};
    app.SetPaneSeedReadHookForTest([&seedRows](const std::string& /*paneId*/, const std::vector<CachedTicket>& seed) {
        seedRows.store(static_cast<int>(seed.size()));
    });
    // Between the kick's read and the sync that installs the pane's first client, the rows become readable.
    app.SetPaneKickApplyHookForTest([&](const std::string& /*paneId*/) {
        LocalCacheManager late(db.Path);
        late.SaveTickets(key, {Row("A-1"), Row("A-2")});
    });
    app.EnsurePaneLiveSyncStarted("pane-9", cfg, std::string());
    // PumpUntil gives up before the retry half a minute later could bring them.
    CHECK(PumpUntil(app, [&]() { return PaneRowIds(app, "pane-9") == Ids({"A-1", "A-2"}); }));
    CHECK(seedRows.load() == 0);
}

TEST_CASE("EnsurePaneContextLive (#3094): a new pane's site comes from the given settings, not from the disk") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Jira";
    cfg.Domain = "in-memory.example.atlassian.net"; // never saved
    const std::string expected = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Jira");
    REQUIRE(expected != smatchet::cache_keys::ResolvePaneCacheKey(ConfigManager::Load(), "Jira"));
    AppController app;
    GridLiveContext* const pane = app.EnsurePaneContextLive("pane-1", "Jira", cfg);
    REQUIRE(pane != nullptr);
    CHECK(pane->CacheBackendKeyCopy() == expected);
}

/// Remembers the view columns the last read by key asked for.
class FieldRecordingClient : public smatchet_tests::FakeTrackerClient {
  public:
    Result<std::vector<CachedTicket>, TrackerError> FetchIssuesForKeys(const TrackerConfig& cfg,
                                                                       const std::vector<std::string>& issueKeys,
                                                                       const ViewsStore& views) override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            lastFields_ = views.Views.empty() ? std::vector<std::string>() : views.Views[0].Fields;
        }
        return smatchet_tests::FakeTrackerClient::FetchIssuesForKeys(cfg, issueKeys, views);
    }
    std::vector<std::string> LastFields() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return lastFields_;
    }

  private:
    mutable std::mutex mutex_;
    std::vector<std::string> lastFields_; // guarded by mutex_
};

// "Use Theirs" and "Discard my edit" drop the queued edit and then ask for this read: the row still holds the value
// the edit had put on it, under a tracker version that says it is current.
TEST_CASE("RefetchIssueOfSite (#3181): the row a dropped edit changed is read again for every pane of its site") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    const std::string site = smatchet::cache_keys::ResolvePaneCacheKey(ConfigManager::Load(), "Jira");
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.SetFocusedPane("pane-other");
    GridLiveContext* const other = app.EnsurePaneContextLive("pane-other", "GitHub"); // the focused pane: another site
    GridLiveContext* const pane = app.EnsurePaneContextLive("pane-1", "Jira");
    REQUIRE(other != nullptr);
    REQUIRE(pane != nullptr);
    pane->SetCacheBackendKey(site);

    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(cache);
    CachedTicket mine = Row("A-1");
    const char* const kVersion = "2026-01-02T03:04:05.000+0000";
    mine.fieldValues["summary"] = "mine";
    mine.fieldValues["updated"] = kVersion;
    mine.fieldValues["team"] = "blue";
    mine.fieldValues["comments"] = "2";
    mine.fieldRichValues[kCommentThreadRichKey] = "[thread]";
    TicketSyncMeta version;
    version.RemoteUpdated = kVersion;
    cache->SaveTicketsWithSyncMeta(site, {mine}, {version});
    REQUIRE(cache->GetTicketSyncMeta(site).count("A-1") == 1u);

    SUBCASE("a pane of the site is live: it shows the tracker's value though another pane has the focus") {
        const std::shared_ptr<FieldRecordingClient> client = std::make_shared<FieldRecordingClient>();
        CachedTicket theirs = Row("A-1");
        theirs.fieldValues["summary"] = "theirs";
        theirs.fieldValues["updated"] = kVersion;
        theirs.fieldValues["comments"] = "2";
        client->SetFetchIssuesForKeysResult(true, {theirs});
        std::atomic_store(&pane->Backend, std::shared_ptr<ITrackerBackend>(client));
        {
            // Mid-sync: both rows are on screen, but no finished sync has recorded that the pane owns them.
            std::lock_guard<std::mutex> lk(pane->activeTicketsMutex_);
            pane->ActiveTickets = {mine, Row("A-2")};
        }
        app.SetPaneOwnedTicketIdsForTest(site, "pane-1", {});

        app.RefetchIssueOfSite(site, "A-1", "summary");
        CHECK(PumpUntil(app, [&]() {
            const std::shared_ptr<const std::vector<CachedTicket>> rows = app.GetPaneTicketsSnapshot("pane-1");
            return rows && rows->size() == 2u && rows->front().GetFieldValue("summary") == "theirs";
        }));
        CachedTicket saved;
        REQUIRE(cache->TryGetTicket(site, "A-1", saved));
        CHECK(saved.GetFieldValue("summary") == "theirs");
        CHECK(saved.GetFieldValue("team") == "blue");                      // a column only another view asks for
        CHECK(saved.fieldRichValues[kCommentThreadRichKey] == "[thread]"); // readable offline (Pillar 6)
        CHECK(client->UpdateIssueFieldsCalls().empty());                   // nothing is written to the tracker
        // Every column a pane of the site shows is asked for, and the edited one, though the active view has neither.
        const std::vector<std::string> asked = client->LastFields();
        CHECK(std::count(asked.begin(), asked.end(), "team") == 1);
        CHECK(std::count(asked.begin(), asked.end(), "summary") == 1);
    }
    SUBCASE("the tracker cannot be reached: the row stays on screen and in the cache, without its version") {
        const std::shared_ptr<smatchet_tests::FakeTrackerClient> client =
            std::make_shared<smatchet_tests::FakeTrackerClient>();
        const smatchet_tests::ScopedFakeNetworkReset networkReset;
        client->AttachNetwork(&smatchet_tests::GlobalFakeNetwork());
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        std::atomic_store(&pane->Backend, std::shared_ptr<ITrackerBackend>(client));
        {
            std::lock_guard<std::mutex> lk(pane->activeTicketsMutex_);
            pane->ActiveTickets = {mine};
        }
        app.SetFocusedPane("pane-1"); // the in-flight question below is answered for the focused pane's site
        app.RefetchIssueOfSite(site, "A-1", "summary");
        CHECK(PumpUntil(app, [&]() { return smatchet_tests::GlobalFakeNetwork().CallsWhileDown() >= 1; }));
        CHECK(PumpUntil(app, [&]() { return !app.IsBulkImportPrefetchInFlight("A-1"); }));
        CHECK(cache->GetTicketSyncMeta(site).count("A-1") == 0u);
        CachedTicket saved;
        REQUIRE(cache->TryGetTicket(site, "A-1", saved));
        CHECK(saved.GetFieldValue("summary") == "mine");
        std::lock_guard<std::mutex> lk(pane->activeTicketsMutex_);
        REQUIRE(pane->ActiveTickets.size() == 1u);
        CHECK(pane->ActiveTickets.front().GetFieldValue("summary") == "mine");
    }
    SUBCASE("no pane can read it now: the row stays, and the next delta sync will download the issue") {
        app.RefetchIssueOfSite(site, "A-1", "summary");
        CHECK(PumpUntil(app, [&]() { return cache->GetTicketSyncMeta(site).count("A-1") == 0u; }));
        CachedTicket saved;
        REQUIRE(cache->TryGetTicket(site, "A-1", saved)); // Pillar 6: never wiped
        CHECK(saved.GetFieldValue("summary") == "mine");
    }
}

TEST_CASE("pane-owned persistence: a pane whose view became empty stays empty after a restart (#3006)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        app.RestorePaneOwnedIdsForTest();
        GridLiveContext* const pane = app.EnsurePaneContextLive("pane-1", "Jira");
        REQUIRE(pane != nullptr);
        pane->SetCacheBackendKey(kJira);
        GridContextDepsAdapter adapter(app, *pane);
        adapter.PublishOwnedTicketIds({"A-1"});
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        adapter.PublishOwnedTicketIds({}); // the sync accepted the tracker's empty answer
        REQUIRE(app.FlushPaneOwnedPersistForTest(kFlush));
        CHECK(SavedEmpty(app, "pane-1"));
    }
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    app.RestorePaneOwnedIdsForTest();
    bool present = false;
    CHECK(Owned(app, kJira, "pane-1", present).empty());
    CHECK(present); // recorded empty, not "never synced"
}
