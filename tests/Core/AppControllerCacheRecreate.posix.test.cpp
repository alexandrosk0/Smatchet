// AppController::StartRecreateLocalCacheDatabase: the refusals (no database path, one already running) and the real
// worker path - withdraw the cache on the UI thread, join the pane sync workers, wipe and reopen the file, finish on
// the UI thread - run against a file database in a temp directory (OpenLocalCacheFileForTest) with the test thread
// standing in for the frame loop (it drains the dispatcher the way a frame does). Linked into SmatchetCommandsTests
// with the real (headless) AppController. The cache.recreate command's own handling (waiting caller, no-frame-loop
// pump) is covered by the facet fake in tests/Commands/BuiltinFacetCommands.test.cpp.

#include <doctest/doctest.h>

#include <ghc/filesystem.hpp>

#include "../support/FakeTicketSyncDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/LinearTestAccounts.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridLiveContext.h"
#include "GridContextDepsAdapter.h"
#include "ITrackerBackendFactory.h"
#include "LocalCacheManager.h"
#include "../support/LocalCacheManagerTestAccess.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "Persistence/ISyncCache.h"
#include "Sync/TicketSyncService.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <future>
#include <functional>
#include <memory>
#include <sqlite3.h>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

/// A headless controller is never Initialize()d, so it has no tracker backend factory; the follow-up sync a recreate
/// starts would have none to build its backend with. Hand it the fake the TicketSyncService tests use.
void UseFakeBackends(AppController& app) {
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
}

/// Drains the dispatcher until `done` is true (the worker needs the UI thread to withdraw the cache and to finish).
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

/// A temp-directory database file the test removes on exit (SQLite side files included).
struct TempDb {
    std::string Path;
    TempDb() { Path = ConfigManager::GetUserDataDirectory() + "recreate_test.sqlite"; }
    ~TempDb() {
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::remove((Path + suffix).c_str());
        }
    }
};

} // namespace

TEST_CASE("AppController::StartRecreateLocalCacheDatabase refuses without a database path and keeps the gate down") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app; // never Initialize()d: no local cache database path is configured
    CHECK_FALSE(app.IsLocalCacheRecreating());

    bool called = false;
    const VoidResult started =
        app.StartRecreateLocalCacheDatabase([&called](const smatchet::sync::CacheRecreateOutcome&) { called = true; });
    REQUIRE_FALSE(started.has_value());
    CHECK(started.error() == "Local cache database path is not set.");
    CHECK_FALSE(app.IsLocalCacheRecreating()); // the refusal lowered the gate again
    CHECK_FALSE(called);                       // a refusal never calls back

    // A second refusal says the same: nothing latched.
    const VoidResult again = app.StartRecreateLocalCacheDatabase(nullptr);
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error() == "Local cache database path is not set.");
}

TEST_CASE("AppController cache recreate: withdraws, wipes the queued rows, reopens, and finishes on the UI thread") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app); // the deps seam that hands out the live cache
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    {
        const std::shared_ptr<ISyncCache> cache = adapter.CacheShared();
        REQUIRE(cache);
        cache->EnqueuePendingCreate("Jira", "{\"summary\":\"queued before the wipe\"}");
        REQUIRE(cache->LoadPendingCreates().size() == 1u);
    }

    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    const VoidResult started =
        app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
            ++doneCalls;
            outcome = finished;
        });
    REQUIRE(started.has_value());
    CHECK(app.IsLocalCacheRecreating()); // the gate is up from the start

    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK(doneCalls == 1);
    CHECK(outcome.Ok);
    CHECK(outcome.Wiped);
    CHECK_FALSE(app.IsLocalCacheRecreating()); // down again by the time onDone runs
    const std::shared_ptr<ISyncCache> fresh = adapter.CacheShared();
    REQUIRE(fresh);
    CHECK(fresh->LoadPendingCreates().empty()); // queued offline rows go with the file, by design

    // The gate is reusable: a second recreate runs and finishes the same way.
    doneCalls = 0;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome&) { ++doneCalls; })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK(doneCalls == 1);
}

TEST_CASE("AppController cache recreate: a holder that outlives the bounded wait keeps the file and the old cache") {
    // An off-pool holder (a chat persist write, a Lua / MCP bind) still holding the old cache after the bounded wait
    // must not have the file deleted under it: on POSIX the unlink succeeds under the open handle and its commits
    // would land in a file nothing reads again. The recreate fails with nothing wiped and puts the same cache back.
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    app.SetCacheRecreateHolderWaitForTest(std::chrono::milliseconds(200)); // the holder never lets go: keep it short
    const std::shared_ptr<ISyncCache> held = adapter.CacheShared();        // held across the whole recreate
    REQUIRE(held);
    // The frame loop's tick reads the queue view. This one never replays the create, and there are no edits to send.
    const auto pumpFrames = [&app](const std::function<bool()>& done) {
        return PumpUntil(app, [&]() {
            app.TickOfflineFieldEdits();
            return done();
        });
    };
    const std::shared_ptr<const OfflineQueueSnapshot> unread = app.GetOfflineQueueSnapshot();
    REQUIRE(pumpFrames([&]() { return app.GetOfflineQueueSnapshot() != unread; }));
    held->EnqueuePendingCreate("Jira", "{\"summary\":\"written by the holder\"}");
    REQUIRE(app.GetOfflineQueueSnapshot()->PendingCreates.empty()); // the view was read before the holder's write

    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                   ++doneCalls;
                   outcome = finished;
               })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK(doneCalls == 1);
    CHECK_FALSE(outcome.Ok);
    CHECK_FALSE(outcome.Wiped);
    CHECK(outcome.Error.find("still in use") != std::string::npos);
    CHECK_FALSE(app.IsLocalCacheRecreating());

    const std::shared_ptr<ISyncCache> after = adapter.CacheShared();
    REQUIRE(after);
    CHECK(after.get() == held.get());                // the same cache is back in place, not a reopened one
    CHECK(after->LoadPendingCreates().size() == 1u); // and the holder's write is still in it
    // The queue panel's view is read again too: a row whose Undo ended while no cache was open shows up there.
    CHECK(pumpFrames([&]() { return app.GetOfflineQueueSnapshot()->PendingCreates.size() == 1u; }));
    // ...and in the file on disk: a second connection reads it by path, which an unlinked file would fail.
    CHECK(std::ifstream(db.Path, std::ios::binary).good());
    LocalCacheManager secondConnection(db.Path);
    CHECK(secondConnection.LoadPendingCreates().size() == 1u);
}

TEST_CASE("AppController cache recreate: every live pane is emptied and re-armed to sync, not only the focused one") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    GridLiveContext* const other = app.EnsurePaneContextLive("second-pane", "Jira");
    REQUIRE(other != nullptr);
    {
        // The pane shows a row and has already made its first sync.
        std::lock_guard<std::mutex> lock(other->activeTicketsMutex_);
        CachedTicket stale;
        stale.id = "OLD-1";
        other->ActiveTickets.push_back(stale);
        other->syncAppliedIds_.insert("OLD-1"); // loaded by its last sync, and gone with the file all the same (#2987)
        other->activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(other->ActiveTickets);
    }
    other->initialSyncKicked = true;
    other->lastSyncedJql = "project = OLD";

    int doneCalls = 0;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome&) { ++doneCalls; })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));

    // The row came from the file that is gone: the pane is re-read from the new (empty) database on a worker.
    const auto paneEmpty = [&]() {
        std::lock_guard<std::mutex> lock(other->activeTicketsMutex_);
        return other->ActiveTickets.empty();
    };
    CHECK(PumpUntil(app, paneEmpty));
    // Its first-sync latch is re-armed, so the frame loop's EnsurePaneLiveSyncStarted syncs it again.
    CHECK_FALSE(other->initialSyncKicked);
    CHECK(other->lastSyncedJql.empty());
}

TEST_CASE("AppController cache recreate: a second recreate while one runs is refused and changes nothing") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);

    int doneCalls = 0;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome&) { ++doneCalls; })
                .has_value());
    bool secondCalled = false;
    const VoidResult second = app.StartRecreateLocalCacheDatabase(
        [&secondCalled](const smatchet::sync::CacheRecreateOutcome&) { secondCalled = true; });
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error().find("already being recreated") != std::string::npos);
    CHECK(app.IsLocalCacheRecreating()); // the refusal must not lower the running recreate's gate

    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK(doneCalls == 1);
    CHECK_FALSE(secondCalled);
}

TEST_CASE("AppController cache recreate: a pane opened mid-recreate starts blocked and is lifted when it finishes") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);

    int doneCalls = 0;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome&) { ++doneCalls; })
                .has_value());
    GridLiveContext* const pane = app.EnsurePaneContextLive("pane-opened-mid-recreate", "Jira");
    REQUIRE(pane != nullptr);
    REQUIRE(pane->ticketSync_ != nullptr);
    CHECK(pane->ticketSync_->IsCacheTeardownActive()); // no sync may start against the cache being replaced

    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK_FALSE(pane->ticketSync_->IsCacheTeardownActive()); // lifted with every other service
}

TEST_CASE("AppController cache recreate: shutting down mid-recreate stops the worker and never calls back") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    int doneCalls = 0;
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        UseFakeBackends(app);
        REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome&) { ++doneCalls; })
                    .has_value());
        // No pump: the worker is parked waiting for the UI thread to hand the cache over. Destroying the controller
        // must abort that wait and join the worker (a hang here fails the test by timeout).
    }
    CHECK(doneCalls == 0);
}

TEST_CASE(
    "AppController: the one-shot CLI marks itself frame-loop-less, and DrainMainThreadOnce runs the posted tasks") {
    // cache.recreate checks HasFrameLoop() to decide between "started" (a frame loop will finish it) and pumping the
    // queue itself (Source/Standalone/CliCommandRunner.cpp lowers it around the in-process dispatch).
    AppController app;
    CHECK(app.HasFrameLoop()); // the default: a running application draws frames
    app.SetNoFrameLoop(true);
    CHECK_FALSE(app.HasFrameLoop());

    int ran = 0;
    app.PostToMainThread([&ran]() { ++ran; });
    CHECK(ran == 0); // posted, not run: nothing drains it
    app.DrainMainThreadOnce();
    CHECK(ran == 1);

    app.SetNoFrameLoop(false);
    CHECK(app.HasFrameLoop());
}

namespace {
/// Pumps the dispatcher and ticks the service for `ms`, so every sync the UI thread would start or finish has.
void PumpFor(AppController& app, TicketSyncService& sync, int ms) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < until) {
        app.mainThreadDispatcher.Drain();
        sync.TickStreamingApply();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}
} // namespace

TEST_CASE("AppController cache recreate: the focused pane's held request rides on the one follow-up sync") {
    // FinishCacheRecreate_ itself starts the follow-up Full sync of the focused pane on success, and folds the pane's
    // held request into it: one session runs. (Replaying the held request first made the follow-up cancel and restart
    // it: two sessions.)
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    GridLiveContext* const pane = app.EnsurePaneContextLive("focused-pane", "Jira");
    REQUIRE(pane != nullptr);
    app.SetFocusedPane("focused-pane");
    TicketSyncService& sync = *pane->ticketSync_;
    const std::uint64_t epochBefore = sync.SessionEpoch();

    int doneCalls = 0;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome&) { ++doneCalls; })
                .has_value());
    sync.SyncWithBackend(nullptr, nullptr, smatchet::sync::SyncMode::Delta); // held by the gate
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    PumpFor(app, sync, 400); // the follow-up's views load lands, its session starts, any second one would too

    CHECK(sync.SessionEpoch() == epochBefore + 1); // exactly one session after the recreate
}

TEST_CASE("AppController cache repair: refused while no damage is reported, and nothing changes") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    REQUIRE(adapter.CacheShared()->EnqueuePendingCreate("Jira", "{\"summary\":\"queued\"}") > 0);
    CHECK_FALSE(app.GetLocalCacheStatus().RepairSuggested);

    int doneCalls = 0;
    const VoidResult started =
        app.StartRepairLocalCacheDatabase([&doneCalls](const smatchet::sync::CacheRecreateOutcome&) { ++doneCalls; });
    REQUIRE_FALSE(started.has_value());
    CHECK(started.error().find("nothing to repair") != std::string::npos);
    CHECK_FALSE(app.IsLocalCacheRecreating());
    CHECK(doneCalls == 0);
    CHECK(adapter.CacheShared()->LoadPendingCreates().size() == 1u);
}

TEST_CASE("AppController cache repair: a corruption error offers the repair, which keeps the queued rows") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    std::shared_ptr<ISyncCache> original = adapter.CacheShared();
    REQUIRE(original);
    REQUIRE(original->EnqueuePendingCreate("Jira", "{\"summary\":\"queued before the damage\"}") > 0);

    // A write fails with a corruption code: the latch rises, the status offers the repair, and the notice is one-shot.
    std::shared_ptr<LocalCacheManager> manager = std::dynamic_pointer_cast<LocalCacheManager>(original);
    REQUIRE(manager);
    CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(*manager, SQLITE_CORRUPT));
    CHECK(app.GetLocalCacheStatus().RepairSuggested);
    CHECK_FALSE(app.TakeLocalCacheRepairNotice().empty());
    CHECK(app.TakeLocalCacheRepairNotice().empty());
    // Nothing of the test may still hold the old cache: the repair, like a recreate, waits for every holder to let go.
    manager.reset();
    original.reset();

    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    REQUIRE(app.StartRepairLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                   ++doneCalls;
                   outcome = finished;
               })
                .has_value());
    CHECK(app.IsLocalCacheRecreating());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK(doneCalls == 1);
    CHECK_FALSE(app.IsLocalCacheRecreating());
    REQUIRE_MESSAGE(outcome.Ok, outcome.Error);
    CHECK(outcome.Repaired);
    CHECK(outcome.Wiped); // the damaged file was moved aside
    CHECK(outcome.RecoveredRows >= 1);
    CHECK(outcome.IncompleteTables.empty());
    CHECK(std::ifstream(outcome.QuarantinedPath, std::ios::binary).good()); // kept, not deleted
    std::remove(outcome.QuarantinedPath.c_str());
    for (const char* sidecar : {"-wal", "-shm"}) {
        std::remove((outcome.QuarantinedPath + sidecar).c_str());
    }

    // The new cache holds the queued row and starts with the latch down.
    const std::shared_ptr<ISyncCache> repaired = adapter.CacheShared();
    REQUIRE(repaired);
    CHECK(repaired->LoadPendingCreates().size() == 1u);
    const smatchet::persistence::LocalCacheStatus status = app.GetLocalCacheStatus();
    CHECK_FALSE(status.RepairSuggested);
    CHECK(status.LastRecovery.Rebuilt);
    CHECK(status.LastRecovery.SalvagedRows >= 1);

    // Damage on the repaired cache is announced again: the notice is per cache, not once per process.
    const std::shared_ptr<LocalCacheManager> repairedManager = std::dynamic_pointer_cast<LocalCacheManager>(repaired);
    REQUIRE(repairedManager);
    CHECK(app.TakeLocalCacheRepairNotice().empty()); // no damage reported on the new cache yet
    CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(*repairedManager, SQLITE_CORRUPT));
    CHECK(app.GetLocalCacheStatus().RepairSuggested);
    CHECK_FALSE(app.TakeLocalCacheRepairNotice().empty());
}

TEST_CASE("AppController cache repair: a repair that fails is still offered afterwards (#3011)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    {
        const std::shared_ptr<LocalCacheManager> manager =
            std::dynamic_pointer_cast<LocalCacheManager>(adapter.CacheShared());
        REQUIRE(manager);
        REQUIRE(manager->EnqueuePendingCreate("Jira", "{}") > 0);
        CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(*manager, SQLITE_CORRUPT));
    }
    {
        LocalCacheManager another(db.Path); // a second program that has the file open: it is not moved from under it
        int doneCalls = 0;
        smatchet::sync::CacheRecreateOutcome outcome;
        REQUIRE(app.StartRepairLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                       ++doneCalls;
                       outcome = finished;
                   })
                    .has_value());
        REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
        CHECK_FALSE(outcome.Ok);
        CHECK_FALSE(outcome.Wiped);
    }
    CHECK(app.GetLocalCacheStatus().RepairSuggested);
    REQUIRE(adapter.CacheShared());
    CHECK(adapter.CacheShared()->LoadPendingCreates().size() == 1u);
}

TEST_CASE("AppController cache recreate: a background task that does not use the cache is not waited for (#3012)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    std::promise<void> download;
    const std::shared_future<void> downloaded = download.get_future().share();
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    app.LaunchBackgroundTask([downloaded]() { (void)downloaded.wait_for(std::chrono::seconds(60)); });
    int doneCalls = 0;
    const VoidResult started = app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& o) {
        ++doneCalls;
        CHECK(o.Ok);
    });
    CHECK(started.has_value());
    CHECK(PumpUntil(app, [&]() { return doneCalls > 0; }));
    download.set_value(); // before ~AppController, which joins the task
}

TEST_CASE("AppController cache recreate: a prefetch waiting for the tracker does not hold the cache (#3012)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    std::promise<void> answer;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    const std::shared_future<void> answered = answer.get_future().share();
    const std::shared_ptr<std::atomic<int>> requests = std::make_shared<std::atomic<int>>(0);
    const std::shared_ptr<smatchet_tests::FakeTrackerClient> tracker =
        std::make_shared<smatchet_tests::FakeTrackerClient>();
    tracker->OnFetchIssuesForKeys = [answered, requests]() {
        requests->fetch_add(1);
        (void)answered.wait_for(std::chrono::seconds(60));
    };
    GridLiveContext* const pane = app.EnsurePaneContextLive("main", "Jira");
    REQUIRE(pane != nullptr);
    (void)pane->InstallBackend(tracker, "Jira@test#1");
    app.SetFocusedPane("main");
    app.PrefetchIssueTicketsForKeys({"PROJ-1"});
    REQUIRE(PumpUntil(app, [&]() { return requests->load() > 0; }));

    app.SetCacheRecreateHolderWaitForTest(std::chrono::milliseconds(300)); // shorter than the request
    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    CHECK(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                 ++doneCalls;
                 outcome = finished;
             })
              .has_value());
    CHECK(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK_MESSAGE(outcome.Ok, outcome.Error);
    answer.set_value(); // before ~AppController, which joins the task
}

TEST_CASE("AppController cache repair: a later plain recreate clears the repair's recovery record (#2592)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    {
        std::shared_ptr<LocalCacheManager> manager =
            std::dynamic_pointer_cast<LocalCacheManager>(adapter.CacheShared());
        REQUIRE(manager);
        CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(*manager, SQLITE_CORRUPT));
    } // the test lets go of the old cache: the repair waits for every holder

    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    const auto onDone = [&](const smatchet::sync::CacheRecreateOutcome& finished) {
        ++doneCalls;
        outcome = finished;
    };
    REQUIRE(app.StartRepairLocalCacheDatabase(onDone).has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    REQUIRE_MESSAGE(outcome.Ok, outcome.Error);
    REQUIRE(outcome.Repaired);
    const std::string quarantined = outcome.QuarantinedPath;
    CHECK(app.GetLocalCacheStatus().LastRecovery.Rebuilt); // shown in Preferences after the repair

    doneCalls = 0;
    REQUIRE(app.StartRecreateLocalCacheDatabase(onDone).has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    REQUIRE_MESSAGE(outcome.Ok, outcome.Error);
    CHECK_FALSE(outcome.Repaired);
    const smatchet::persistence::LocalCacheStatus status = app.GetLocalCacheStatus();
    CHECK_FALSE(status.LastRecovery.Rebuilt); // the recreated file has no recovery record
    CHECK(status.LastRecovery.QuarantinedPath.empty());

    std::remove(quarantined.c_str());
    for (const char* sidecar : {"-wal", "-shm"}) {
        std::remove((quarantined + sidecar).c_str());
    }
}

TEST_CASE("AppController cache repair: a failure after the damaged file moved is retried and still keeps the queue") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    {
        std::shared_ptr<ISyncCache> original = adapter.CacheShared();
        REQUIRE(original);
        REQUIRE(original->EnqueuePendingCreate("Jira", "{\"summary\":\"queued before the damage\"}") > 0);
        std::shared_ptr<LocalCacheManager> manager = std::dynamic_pointer_cast<LocalCacheManager>(original);
        REQUIRE(manager);
        CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(*manager, SQLITE_CORRUPT));
    } // the test lets go of the old cache: the repair waits for every holder
    app.SetRepairFailAfterQuarantineForTest(true);

    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    REQUIRE(app.StartRepairLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                   ++doneCalls;
                   outcome = finished;
               })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    REQUIRE_MESSAGE(outcome.Ok, outcome.Error);
    CHECK(outcome.Repaired);
    CHECK(outcome.RecoveredRows >= 1);
    CHECK(std::ifstream(outcome.QuarantinedPath, std::ios::binary).good());
    std::remove(outcome.QuarantinedPath.c_str());
    for (const char* sidecar : {"-wal", "-shm"}) {
        std::remove((outcome.QuarantinedPath + sidecar).c_str());
    }
    const std::shared_ptr<ISyncCache> repaired = adapter.CacheShared();
    REQUIRE(repaired);
    CHECK(repaired->LoadPendingCreates().size() == 1u); // the row was not stranded in the moved copy
    CHECK_FALSE(app.GetLocalCacheStatus().RepairSuggested);
}

TEST_CASE("AppController cache repair: a queued row still under an old site key is moved to the site's key (#3062)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.Domain = "https://team.example.test";
    cfg.Email = "user@example.test";
    ConfigManager::Save(cfg);
    const std::vector<std::pair<std::string, std::string>> rekeys =
        smatchet::cache_keys::LegacyCacheKeyRekeys(ConfigManager::Load());
    REQUIRE_FALSE(rekeys.empty());
    REQUIRE(rekeys.front().first == "Jira");
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    {
        std::shared_ptr<ISyncCache> original = adapter.CacheShared();
        REQUIRE(original);
        REQUIRE(original->EnqueuePendingCreate("Jira", "{\"summary\":\"queued by an older version\"}") > 0);
        std::shared_ptr<LocalCacheManager> manager = std::dynamic_pointer_cast<LocalCacheManager>(original);
        REQUIRE(manager);
        LocalCacheManagerTestAccess::WithGuard(*manager, [&](const LocalCacheManager::ConnGuard& guard) {
            LocalCacheManagerTestAccess::Conn(*manager, guard)
                .exec("DELETE FROM cache_meta WHERE key = 'cache_identity_rekey_v1'"); // that version had no such step
        });
        CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(*manager, SQLITE_CORRUPT));
    }
    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    REQUIRE(app.StartRepairLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                   ++doneCalls;
                   outcome = finished;
               })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    REQUIRE_MESSAGE(outcome.Ok, outcome.Error);
    std::remove(outcome.QuarantinedPath.c_str());
    const std::shared_ptr<ISyncCache> repaired = adapter.CacheShared();
    REQUIRE(repaired);
    const std::vector<PendingCreate> rows = repaired->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].BackendKey == rekeys.front().second);
}

TEST_CASE("AppController cache repair: a queued row without a key does not get a known Linear user's key") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamId = "team";
    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    smatchet_tests::RememberTwoLinearUsers();
    cfg = ConfigManager::Load();
    const std::string userKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const std::string expected = smatchet::cache_keys::CacheKeyForUnstampedRows(cfg, userKey);
    REQUIRE(expected != userKey);
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    adapter.SetCacheBackendKey(userKey);
    {
        const std::shared_ptr<LocalCacheManager> manager =
            std::dynamic_pointer_cast<LocalCacheManager>(adapter.CacheShared());
        REQUIRE(manager);
        REQUIRE(manager->EnqueuePendingCreate("", "{\"summary\":\"queued by an older version\"}") > 0);
        LocalCacheManagerTestAccess::WithGuard(*manager, [&](const LocalCacheManager::ConnGuard& guard) {
            LocalCacheManagerTestAccess::Conn(*manager, guard)
                .exec("DELETE FROM cache_meta WHERE key = 'pending_queue_backend_key_stamp_v1'");
        });
        CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(*manager, SQLITE_CORRUPT));
    }
    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    REQUIRE(app.StartRepairLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                   ++doneCalls;
                   outcome = finished;
               })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    REQUIRE_MESSAGE(outcome.Ok, outcome.Error);
    std::remove(outcome.QuarantinedPath.c_str());
    const std::shared_ptr<ISyncCache> repaired = adapter.CacheShared();
    REQUIRE(repaired);
    const std::vector<PendingCreate> rows = repaired->LoadPendingCreates();
    REQUIRE(rows.size() == 1u);
    CHECK(rows[0].BackendKey == expected);
}

TEST_CASE("AppController cache repair: refused for a session-only cache and for a borrowed older file") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    UseFakeBackends(app);
    const std::shared_ptr<LocalCacheManager> manager =
        std::dynamic_pointer_cast<LocalCacheManager>(adapter.CacheShared());
    REQUIRE(manager);
    CHECK_THROWS(LocalCacheManagerTestAccess::ThrowFromTxn(*manager, SQLITE_CORRUPT)); // damage reported, so only the
                                                                                       // state refuses below
    smatchet::persistence::LocalCacheStatus status = app.GetLocalCacheStatus();
    status.UsingLegacyPath = true;
    app.SetLocalCacheStatusForTest(status);
    CHECK(app.TakeLocalCacheRepairNotice().empty()); // a borrowed file cannot be repaired: no toast pointing at it
    const VoidResult borrowed = app.StartRepairLocalCacheDatabase(nullptr);
    REQUIRE_FALSE(borrowed.has_value());
    CHECK(borrowed.error().find("older location") != std::string::npos);
    CHECK_FALSE(app.IsLocalCacheRecreating());

    status.UsingLegacyPath = false;
    status.State = smatchet::persistence::LocalCacheState::SessionOnly;
    app.SetLocalCacheStatusForTest(status);
    const VoidResult sessionOnly = app.StartRepairLocalCacheDatabase(nullptr);
    REQUIRE_FALSE(sessionOnly.has_value());
    CHECK(sessionOnly.error().find("not open on its database file") != std::string::npos);
    CHECK_FALSE(app.IsLocalCacheRecreating());
    CHECK(manager->CorruptionSuspected()); // nothing touched the file or the cache object
}

namespace {

/// Every backend it creates is in a request that ignores cancellation for `PageDelay` per page (a real HTTP call runs
/// to its own timeout), so a cache gate has a sync thread to hand over that will not stop at once.
class InFlightBackendFactory : public ITrackerBackendFactory {
  public:
    explicit InFlightBackendFactory(std::chrono::milliseconds pageDelay) : PageDelay(pageDelay) {}
    std::unique_ptr<ITrackerBackend> Create(const std::string& /*trackerType*/, const TrackerConfig& /*cfg*/) override {
        std::unique_ptr<smatchet_tests::FakeTrackerClient> fake = std::make_unique<smatchet_tests::FakeTrackerClient>();
        fake->SetSlowStreamedPages(/*pageCount=*/30, PageDelay);
        fake->SetOnSlowPageStarted(PagesStarted);
        return std::unique_ptr<ITrackerBackend>(std::move(fake));
    }
    const std::chrono::milliseconds PageDelay;
    const std::shared_ptr<std::atomic<int>> PagesStarted = std::make_shared<std::atomic<int>>(0);
};

/// A pane whose sync is in flight in a request from InFlightBackendFactory.
GridLiveContext* StartInFlightPaneSync(AppController& app, const InFlightBackendFactory& factory, const char* paneId) {
    GridLiveContext* const pane = app.EnsurePaneContextLive(paneId, "Jira");
    REQUIRE(pane != nullptr);
    REQUIRE(pane->ticketSync_ != nullptr);
    pane->ticketSync_->SyncWithBackend(nullptr, nullptr, smatchet::sync::SyncMode::Full);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (factory.PagesStarted->load() < 1 && std::chrono::steady_clock::now() < deadline) {
        app.mainThreadDispatcher.Drain();
        pane->ticketSync_->TickStreamingApply();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    REQUIRE(factory.PagesStarted->load() >= 1);
    return pane;
}

/// The frame loop: ticks the controller (the parked-gate joiner retry) and drains its posts until `done`.
template <typename Pred> bool TickUntil(AppController& app, Pred done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        app.TickAllContexts();
        app.mainThreadDispatcher.Drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

constexpr std::chrono::milliseconds kInFlightPage(1500);

} // namespace

TEST_CASE("AppController cache retry: a retry that fails starts the syncs again that it cut off, and no other") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    std::unique_ptr<InFlightBackendFactory> owned =
        std::make_unique<InFlightBackendFactory>(std::chrono::milliseconds(300));
    const InFlightBackendFactory& factory = *owned;
    app.SetBackendFactory(std::move(owned));
    app.StartStartupCacheOpenForTest(ConfigManager::GetUserDataDirectory() + "no_such_dir_for_retry/cache.sqlite",
                                     "Jira@retry#1");
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::SessionOnly);
    GridLiveContext* const idle = app.EnsurePaneContextLive("pane-idle", "Jira");
    REQUIRE(idle != nullptr);
    GridLiveContext* const cutOff = StartInFlightPaneSync(app, factory, "pane-in-flight");
    SUBCASE("in a pane beside the focused one") {}
    SUBCASE("in the focused pane") { app.SetFocusedPane("pane-in-flight"); }
    for (GridLiveContext* pane : {idle, cutOff}) {
        pane->initialSyncKicked = true;
        pane->lastSyncedJql = "project = A";
    }

    REQUIRE(app.StartReopenLocalCache().has_value()); // the folder is still missing
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CHECK(app.GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::SessionOnly);
    CHECK_FALSE(app.GetLocalCacheStatus().LastError.empty());
    CHECK_FALSE(cutOff->initialSyncKicked); // syncs again on its next frame
    CHECK(cutOff->lastSyncedJql.empty());
    CHECK(idle->initialSyncKicked);
}

TEST_CASE("AppController cache recreate: a worker that cannot start never joins pane syncs on the UI thread (#2606)") {
    // No thread could be created (resource exhaustion). The UI thread must not wait for a sync request on the wire:
    // the gate stays up, a joiner started on a later frame waits for it, and only then is the gate undone.
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    std::unique_ptr<InFlightBackendFactory> owned = std::make_unique<InFlightBackendFactory>(kInFlightPage);
    const InFlightBackendFactory& factory = *owned;
    app.SetBackendFactory(std::move(owned));
    GridLiveContext* const pane = StartInFlightPaneSync(app, factory, "pane-in-flight");
    pane->initialSyncKicked = true;

    app.FailCacheGateThreadStartsForTest(2); // the recreate worker, then the first joiner attempt
    const auto start = std::chrono::steady_clock::now();
    const VoidResult r = app.StartRecreateLocalCacheDatabase(nullptr);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    REQUIRE_FALSE(r.has_value());
    CHECK(r.error().find("Could not start the cache recreate") != std::string::npos);
    CHECK(elapsed < kInFlightPage / 2); // returned without waiting for the request on the wire
    CHECK(app.IsCacheGateParkedForTest());
    CHECK(app.IsLocalCacheRecreating());               // the gate stays up until the old worker is gone
    CHECK(pane->ticketSync_->IsCacheTeardownActive()); // so no new sync starts beside it

    REQUIRE(TickUntil(app, [&]() { return !app.IsLocalCacheRecreating(); }));
    CHECK_FALSE(app.IsCacheGateParkedForTest());
    CHECK_FALSE(pane->ticketSync_->IsCacheTeardownActive());
    CHECK(app.GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::Ready); // nothing was replaced
    CHECK_FALSE(pane->initialSyncKicked); // the sync that was cut off starts again
}

TEST_CASE("AppController cache recreate: one that is refused starts the syncs again that it cut off, and no other") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    std::unique_ptr<InFlightBackendFactory> owned =
        std::make_unique<InFlightBackendFactory>(std::chrono::milliseconds(300));
    const InFlightBackendFactory& factory = *owned;
    app.SetBackendFactory(std::move(owned));
    GridLiveContext* const idle = app.EnsurePaneContextLive("pane-idle", "Jira");
    REQUIRE(idle != nullptr);
    GridLiveContext* const cutOff = StartInFlightPaneSync(app, factory, "pane-in-flight");
    idle->initialSyncKicked = true;
    cutOff->initialSyncKicked = true;

    app.SetCacheRecreateHolderWaitForTest(std::chrono::milliseconds(200));
    const std::shared_ptr<ISyncCache> held = GridContextDepsAdapter(app).CacheShared(); // so the file must stay
    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                   ++doneCalls;
                   outcome = finished;
               })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK_FALSE(outcome.Ok);
    CHECK_FALSE(outcome.Wiped);
    CHECK_FALSE(cutOff->initialSyncKicked);
    CHECK(idle->initialSyncKicked);
}

TEST_CASE("AppController cache reopen: a Retry whose worker cannot start publishes session-only once syncs stop") {
    // The Retry of a session-only start, with no thread to open the file on: the memory-only cache is published
    // again, but only after the pane sync it took over has stopped, and never by a join on the UI thread (#2606).
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const std::string missingDir = ConfigManager::GetUserDataDirectory() + "no_such_dir_for_reopen/";
    AppController app;
    std::unique_ptr<InFlightBackendFactory> owned = std::make_unique<InFlightBackendFactory>(kInFlightPage);
    const InFlightBackendFactory& factory = *owned;
    app.SetBackendFactory(std::move(owned));
    app.StartStartupCacheOpenForTest(missingDir + "cache.sqlite", "Jira@test#1");
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::SessionOnly);
    (void)app.TakeLocalCacheStartupNotice();
    GridLiveContext* const pane = StartInFlightPaneSync(app, factory, "pane-in-flight");

    app.FailCacheGateThreadStartsForTest(2); // the open worker, then the first joiner attempt
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(app.StartReopenLocalCache().has_value());
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed < kInFlightPage / 2);
    CHECK(app.IsCacheGateParkedForTest());
    CHECK(app.IsLocalCacheOpening()); // still Opening: nothing is published beside the running sync
    CHECK(pane->ticketSync_->IsCacheTeardownActive());
    const VoidResult again = app.StartReopenLocalCache();
    CHECK_FALSE(again.has_value()); // the gate refuses a second Retry meanwhile

    REQUIRE(TickUntil(app, [&]() { return !app.IsLocalCacheOpening(); }));
    CHECK(app.GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::SessionOnly);
    CHECK_FALSE(app.IsLocalCacheRecreating());
    CHECK_FALSE(app.IsCacheGateParkedForTest());
    CHECK_FALSE(pane->ticketSync_->IsCacheTeardownActive());
}

TEST_CASE("AppController cache reopen: the Retry reads the config on its worker, not in the button handler (#2986)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.GitHubOwner = "before";
    cfg.GitHubRepo = "r";
    ConfigManager::Save(cfg);
    const std::string dir = ConfigManager::GetUserDataDirectory() + "reopen_config_dir/";
    const std::string aside = ConfigManager::GetUserDataDirectory() + "reopen_config_aside/";
    ghc::filesystem::create_directories(aside);
    // A ticket under the old kind key: the open moves it to the key of the site the config names.
    CachedTicket ticket;
    ticket.id = "before/r#1";
    LocalCacheManager(aside + "cache.sqlite").SaveTicket("GitHub", ticket);
    AppController app;
    std::unique_ptr<InFlightBackendFactory> owned = std::make_unique<InFlightBackendFactory>(kInFlightPage);
    const InFlightBackendFactory& factory = *owned;
    app.SetBackendFactory(std::move(owned));
    app.StartStartupCacheOpenForTest(dir + "cache.sqlite", "Jira@test#1");
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::SessionOnly);
    ghc::filesystem::rename(aside, dir);
    (void)StartInFlightPaneSync(app, factory, "pane-in-flight");

    REQUIRE(app.StartReopenLocalCache().has_value());
    // The worker still waits for the request on the wire.
    cfg.GitHubOwner = "after";
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
    REQUIRE(app.IsLocalCacheOpening());

    REQUIRE(TickUntil(app, [&]() { return !app.IsLocalCacheOpening(); }));
    REQUIRE(app.GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::Ready);
    const std::string siteOfWorker = smatchet::cache_keys::ResolvePaneCacheKey(cfg, "GitHub");
    REQUIRE(siteOfWorker.find("/after/r") != std::string::npos);
    CHECK(GridContextDepsAdapter(app).CacheShared()->GetAllTickets(siteOfWorker).size() == 1u);
    std::error_code ec;
    ghc::filesystem::remove_all(dir, ec);
}

TEST_CASE("AppController cache recreate: shutting down with a parked gate joins its sync threads, no crash") {
    // ~AppController joins what a parked gate holds (a joinable std::thread destroyed would call std::terminate).
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    {
        AppController app;
        REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
        std::unique_ptr<InFlightBackendFactory> owned =
            std::make_unique<InFlightBackendFactory>(std::chrono::milliseconds(300));
        const InFlightBackendFactory& factory = *owned;
        app.SetBackendFactory(std::move(owned));
        (void)StartInFlightPaneSync(app, factory, "pane-in-flight");
        app.FailCacheGateThreadStartsForTest(2);
        REQUIRE_FALSE(app.StartRecreateLocalCacheDatabase(nullptr).has_value());
        REQUIRE(app.IsCacheGateParkedForTest());
    } // a hang or std::terminate here fails the test: the destructor joins the parked threads
}

TEST_CASE("AppController: an undo is told that an earlier edit may wait when the queue cannot be read") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db;
    AppController app;
    GridContextDepsAdapter adapter(app);
    REQUIRE(app.OpenLocalCacheFileForTest(db.Path));
    const std::shared_ptr<ISyncCache> cache = adapter.CacheShared();
    REQUIRE(cache);
    CHECK_FALSE(adapter.HasQueuedFieldEdit("Jira", "PROJ-1", "summary"));

    sqlite3* raw = nullptr;
    REQUIRE(sqlite3_open(db.Path.c_str(), &raw) == SQLITE_OK);
    const int dropped = sqlite3_exec(raw, "DROP TABLE pending_field_edits", nullptr, nullptr, nullptr);
    sqlite3_close(raw);
    REQUIRE(dropped == SQLITE_OK);
    CHECK(adapter.HasQueuedFieldEdit("Jira", "PROJ-1", "summary"));
}
