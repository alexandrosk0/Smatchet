// The startup cache open (AppController::LaunchStartupCacheOpen_): the open runs on a worker behind the cache gate,
// the controller reports Opening and refuses durable enqueues and a recreate meanwhile, publishes the cache from the UI
// thread when the worker is done, degrades to a memory-only cache when the file will not open, and can retry. Run
// against file databases in a temp directory with the test thread standing in for the frame loop. Linked into
// SmatchetCommandsTests with the real (headless) AppController.

#include <doctest/doctest.h>

#include "../support/FakeTicketSyncDeps.h"
#include "../support/LinearTestAccounts.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "AttachmentStagingStore.h"
#include "CommentDraftKeys.h"
#include "Commands/BuiltinCommands.h"
#include "Commands/CommandRegistry.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "DraftStore.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "LeftViewHistoryService.h"
#include "LocalCacheManager.h"
#include "LookupPayloadsPure.h"
#include "Persistence/LocalCacheDbPathPure.h"
#include "Persistence/LocalCacheStatusPure.h"
#include "Tracker/IssueDraft.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using smatchet::persistence::CacheEnqueueBlock;
using smatchet::persistence::LocalCacheState;

template <typename Pred> bool PumpUntil(AppController& app, Pred done, int seconds = 20) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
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
    explicit TempDb(const char* name) { Path = ConfigManager::GetUserDataDirectory() + name; }
    ~TempDb() {
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::remove((Path + suffix).c_str());
        }
    }
};

/// Another connection that creates the file in rollback-journal mode and holds its exclusive lock, so an open of
/// the same file has to wait.
struct HeldLock {
    SQLite::Database Holder;
    explicit HeldLock(const std::string& path) : Holder(path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE) {
        Holder.exec("CREATE TABLE held (a INTEGER)");
        Holder.exec("BEGIN EXCLUSIVE");
    }
    void Release() { Holder.exec("ROLLBACK"); }
};

constexpr const char* kKey = "Jira@test#1";

} // namespace

TEST_CASE("startup cache open: Opening refuses enqueues and a recreate, then publishes a Ready cache") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_open_contended.sqlite");
    HeldLock lock(db.Path);
    AppController app;
    app.StartStartupCacheOpenForTest(db.Path, kKey);

    CHECK(app.IsLocalCacheOpening());
    CHECK(app.LocalCacheEnqueueBlock() == CacheEnqueueBlock::Opening);
    CHECK(app.GetLocalCacheStatus().State == LocalCacheState::Opening);
    CHECK_FALSE(app.WaitForLocalCacheOpen(std::chrono::milliseconds(50))); // still waiting on the lock
    const VoidResult recreate = app.StartRecreateLocalCacheDatabase(nullptr);
    REQUIRE_FALSE(recreate.has_value());
    CHECK(recreate.error().find("still opening") != std::string::npos);
    CHECK(GridContextDepsAdapter(app).CacheShared() == nullptr);

    lock.Release();
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CHECK_FALSE(app.IsLocalCacheOpening());
    CHECK(app.GetLocalCacheStatus().State == LocalCacheState::Ready);
    CHECK(app.LocalCacheEnqueueBlock() == CacheEnqueueBlock::None);
    CHECK_FALSE(app.IsLocalCacheRecreating()); // the gate is down again
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(cache);
    CHECK(cache->EnqueuePendingCreate(kKey, "{}") > 0);
    CHECK(app.TakeLocalCacheStartupNotice().empty()); // a healthy open has nothing to say
}

TEST_CASE("startup cache open: a file that will not open degrades to a session-only cache, with a notice") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const std::string missingDir = ConfigManager::GetUserDataDirectory() + "no_such_dir_for_cache/";
    AppController app;
    app.StartStartupCacheOpenForTest(missingDir + "cache.sqlite", kKey);

    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    const smatchet::persistence::LocalCacheStatus status = app.GetLocalCacheStatus();
    CHECK(status.State == LocalCacheState::SessionOnly);
    CHECK_FALSE(status.LastError.empty());
    CHECK(app.LocalCacheEnqueueBlock() == CacheEnqueueBlock::SessionOnly);
    CHECK(GridContextDepsAdapter(app).CacheShared() != nullptr); // a memory-only cache serves reads for the session
    const std::string notice = app.TakeLocalCacheStartupNotice();
    CHECK_FALSE(notice.empty());
    CHECK(app.TakeLocalCacheStartupNotice().empty()); // one-shot
    const VoidResult recreate = app.StartRecreateLocalCacheDatabase(nullptr);
    REQUIRE_FALSE(recreate.has_value());
    CHECK(recreate.error().find("not open on its database file") != std::string::npos);
}

TEST_CASE("startup cache open: a retry after the cause is fixed reaches Ready and a full sync follows") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const std::string dir = ConfigManager::GetUserDataDirectory() + "retry_cache_dir/";
    TempDb db("retry_cache_dir/cache.sqlite");
    db.Path = dir + "cache.sqlite";
    AppController app;
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
    app.StartStartupCacheOpenForTest(db.Path, kKey);
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == LocalCacheState::SessionOnly);

    // Fix the cause: the directory now exists.
    ghc::filesystem::create_directories(dir);
    const VoidResult reopened = app.StartReopenLocalCache();
    REQUIRE(reopened.has_value());
    CHECK(app.IsLocalCacheOpening());
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CHECK(app.GetLocalCacheStatus().State == LocalCacheState::Ready);
    CHECK(app.LocalCacheEnqueueBlock() == CacheEnqueueBlock::None);
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(cache);
    CHECK(cache->EnqueuePendingCreate(kKey, "{}") > 0);

    // Open already: nothing to retry.
    const VoidResult again = app.StartReopenLocalCache();
    CHECK_FALSE(again.has_value());
    std::error_code ec;
    ghc::filesystem::remove_all(dir, ec);
}

TEST_CASE("startup cache open: destroying the controller during a contended open ends it promptly") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_open_destroy.sqlite");
    HeldLock lock(db.Path);
    const auto started = std::chrono::steady_clock::now();
    {
        AppController app;
        app.StartStartupCacheOpenForTest(db.Path, kKey);
        std::this_thread::sleep_for(std::chrono::milliseconds(100)); // the worker is waiting on the lock
        CHECK(app.IsLocalCacheOpening());
    } // ~AppController raises the abort flag and joins the worker
    const long long elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    CHECK(elapsedMs < 4000); // the busy timeout alone is 5000 ms
    lock.Release();
}

TEST_CASE("startup cache open: an older cache file is copied to the new location and its queue moves with it") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb legacy("startup_legacy_source.sqlite");
    TempDb target("startup_legacy_target.sqlite");
    {
        LocalCacheManager old(legacy.Path);
        IssueDraft draft;
        draft.ProjectKey = "PROJ"; // a draft with a project is left alone by the legacy-project sweep
        REQUIRE(old.EnqueuePendingCreate(kKey, IssueDraftHelpers::ToJson(draft)) > 0);
    }
    AppController app;
    std::vector<std::string> candidates;
    candidates.push_back(legacy.Path);
    app.StartStartupCacheOpenForTest(target.Path, kKey, candidates);

    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    const smatchet::persistence::LocalCacheStatus status = app.GetLocalCacheStatus();
    CHECK(status.State == LocalCacheState::Ready);
    CHECK_FALSE(status.UsingLegacyPath);
    CHECK(status.ImportedFrom == legacy.Path);
    CHECK(status.Path == target.Path);
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(cache);
    LocalCacheManager* const concrete = dynamic_cast<LocalCacheManager*>(cache.get());
    REQUIRE(concrete != nullptr);
    CHECK(concrete->LoadPendingCreates().size() == 1);
    CHECK(status.OlderQueues.empty());
    SQLite::Database older(legacy.Path, SQLite::OPEN_READONLY);
    CHECK(older.execAndGet("SELECT COUNT(*) FROM pending_creates").getInt() == 0); // an older version sends nothing
    CHECK(older.execAndGet("SELECT COUNT(*) FROM pending_creates_dead").getInt() == 1);
}

TEST_CASE("startup cache open: changes an older version queued later are announced and taken over on request (#3460)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    std::string focusedKey = kKey;
    std::string takenKey = kKey;
    SUBCASE("the focused site") {}
    SUBCASE("a known Linear user: whose changes they are is not known, so they do not get that user's key") {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "Linear";
        cfg.LinearTeamId = "team";
        cfg.LinearApiKey = "lin_api_first_user";
        ConfigManager::Save(cfg);
        smatchet_tests::RememberTwoLinearUsers();
        cfg = ConfigManager::Load();
        focusedKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
        takenKey = smatchet::cache_keys::CacheKeyForUnstampedRows(cfg, focusedKey);
        REQUIRE(takenKey != focusedKey);
    }
    TempDb legacy("startup_older_queue_source.sqlite");
    TempDb target("startup_older_queue_target.sqlite");
    { LocalCacheManager planned(target.Path); }
    {
        LocalCacheManager old(legacy.Path);
        IssueDraft draft;
        draft.ProjectKey = "PROJ";
        REQUIRE(old.EnqueuePendingCreate("", IssueDraftHelpers::ToJson(draft)) > 0);
    }
    { // a newer version had used that file as well, and an older one queued the row later, without a site
        SQLite::Database raw(legacy.Path, SQLite::OPEN_READWRITE);
        raw.exec("INSERT OR REPLACE INTO cache_meta (key, value) VALUES ('pending_queue_backend_key_stamp_v1', '1')");
        REQUIRE(raw.execAndGet("SELECT backend_key FROM pending_creates").getString().empty());
    }
    AppController app;
    app.StartStartupCacheOpenForTest(target.Path, focusedKey, {legacy.Path});
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().OlderQueues.size() == 1);
    CHECK(app.GetLocalCacheStatus().OlderQueues[0].Rows == 1);
    CHECK(app.TakeLocalCacheStartupNotice().find(legacy.Path) != std::string::npos);
    CHECK(app.TakeLocalCacheStartupNotice().empty());

    CHECK_FALSE(app.IsTakingOverOlderQueues());
    REQUIRE(app.StartTakeOverOlderQueues().has_value());
    CHECK(app.IsTakingOverOlderQueues());                    // the button is off for as long as this holds
    CHECK_FALSE(app.StartTakeOverOlderQueues().has_value()); // one at a time
    REQUIRE(PumpUntil(app, [&]() { return app.GetLocalCacheStatus().OlderQueues.empty(); }));
    CHECK_FALSE(app.IsTakingOverOlderQueues());
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(cache);
    CHECK(cache->LoadPendingCreates().size() == 1);
    CHECK_FALSE(app.StartTakeOverOlderQueues().has_value()); // nothing is left
    SQLite::Database taken(target.Path, SQLite::OPEN_READONLY);
    CHECK(taken.execAndGet("SELECT backend_key FROM pending_creates").getString() == takenKey); // or it is never sent
}

TEST_CASE("startup cache open: another process holding the import lock defers: session-only, nothing created") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb legacy("startup_legacy_deferred_source.sqlite");
    TempDb target("startup_legacy_deferred_target.sqlite");
    {
        LocalCacheManager old(legacy.Path);
        REQUIRE(old.EnqueuePendingCreate(kKey, "{}") > 0);
    }
    // Another process is importing right now: its lock is fresh. Borrowing the file it is copying would strand this
    // session's writes in a file the next start never reads, so this start runs memory-only and creates nothing.
    const std::string lockPath = target.Path + ".init-lock";
    {
        std::ofstream lock(lockPath);
        lock << "held";
    }
    AppController app;
    std::vector<std::string> candidates;
    candidates.push_back(legacy.Path);
    app.StartStartupCacheOpenForTest(target.Path, kKey, candidates);

    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(30)));
    const smatchet::persistence::LocalCacheStatus status = app.GetLocalCacheStatus();
    CHECK(status.State == LocalCacheState::SessionOnly);
    CHECK(status.LastError.find("another Smatchet process") != std::string::npos);
    CHECK_FALSE(ghc::filesystem::exists(target.Path)); // never created outside the lock
    CHECK(app.LocalCacheEnqueueBlock() == CacheEnqueueBlock::SessionOnly);
    std::remove(lockPath.c_str());
}

TEST_CASE("startup cache open: a recreate is refused while an older location's file is the open cache") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_legacy_borrowed.sqlite");
    AppController app;
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
    app.StartStartupCacheOpenForTest(db.Path, kKey);
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == LocalCacheState::Ready);

    smatchet::persistence::LocalCacheStatus borrowed = app.GetLocalCacheStatus();
    borrowed.UsingLegacyPath = true;
    borrowed.LegacyPath = db.Path;
    app.SetLocalCacheStatusForTest(borrowed);
    const VoidResult recreate = app.StartRecreateLocalCacheDatabase(nullptr);
    REQUIRE_FALSE(recreate.has_value());
    CHECK(recreate.error().find("older location") != std::string::npos);
    CHECK_FALSE(app.IsLocalCacheRecreating()); // the refusal lowered the gate again
}

TEST_CASE("startup cache open: a damaged file is rebuilt, and the user is told once where the damaged copy is") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_damaged.sqlite");
    {
        std::ofstream out(db.Path, std::ios::binary);
        out << std::string(8192, 'x'); // not a database
    }
    AppController app;
    app.StartStartupCacheOpenForTest(db.Path, kKey);
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));

    const smatchet::persistence::LocalCacheStatus status = app.GetLocalCacheStatus();
    CHECK(status.State == LocalCacheState::Ready);
    REQUIRE(status.LastRecovery.Rebuilt);
    CHECK(status.LastRecovery.FromThisLaunch);
    const std::string quarantined = status.LastRecovery.QuarantinedPath;
    CHECK(ghc::filesystem::exists(quarantined));
    const std::string notice = app.TakeLocalCacheStartupNotice();
    CHECK(notice.find(quarantined) != std::string::npos);
    CHECK(app.TakeLocalCacheStartupNotice().empty()); // once
    CHECK(app.LocalCacheEnqueueBlock() == CacheEnqueueBlock::None);
    std::remove(quarantined.c_str());
}

TEST_CASE("startup cache open: the left-view history saved by an earlier run shows after a normal launch") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_left_view.sqlite");
    {
        LocalCacheManager seed(db.Path);
        smatchet::LeftViewRecord row;
        row.backendKey = kKey;
        row.paneId = "pane";
        row.viewId = "view";
        row.viewName = "My view";
        row.issueKey = "ABC-1";
        row.summary = "left the view";
        row.leftAtUnixSec = 1700000000;
        std::vector<smatchet::LeftViewRecord> rows;
        rows.push_back(row);
        REQUIRE(seed.CommitLeftViewDepartures(rows, 100, kKey, "view", "[]", 1700000000));
    }
    AppController app;
    app.StartStartupCacheOpenForTest(db.Path, kKey); // the history's first load runs before the cache is published
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.LeftViewHistory() != nullptr);
    CHECK(PumpUntil(app, [&]() { return !app.LeftViewHistory()->Rows().empty(); }));
    REQUIRE(app.LeftViewHistory()->Rows().size() == 1);
    CHECK(app.LeftViewHistory()->Rows()[0].issueKey == "ABC-1");

    // A limit beyond int used to wrap: 2^32 arrived as 0, which returns no rows.
    smatchet::cmd::CommandRegistry reg;
    smatchet::cmd::RegisterBuiltinCommands(reg, app);
    smatchet::cmd::CommandContext ctx;
    ctx.Threading = &app;
    // From a worker, as MCP does: the command waits for the UI thread, which is this one.
    const auto rowsFor = [&](const nlohmann::json& limit) {
        std::future<smatchet::cmd::CommandResult> pending =
            std::async(std::launch::async, [&]() { return reg.Dispatch("left_view.list", {{"limit", limit}}, ctx); });
        CHECK(PumpUntil(app, [&]() { return pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }));
        const smatchet::cmd::CommandResult r = pending.get();
        REQUIRE(r.Ok);
        return (*r.Data)["rows"].size();
    };
    CHECK(rowsFor(4294967296LL) == 1);
    CHECK(rowsFor((std::numeric_limits<unsigned long long>::max)()) == 1);
    CHECK(rowsFor(1) == 1);
    CHECK(rowsFor(-1) == 1);
    CHECK(rowsFor(0) == 0);
}

TEST_CASE("startup cache open: the saved user roster is seeded once the cache is published") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_users.sqlite");
    {
        LocalCacheManager seed(db.Path);
        std::vector<TrackerUser> users(1);
        users[0].AccountId = "acc-1";
        users[0].DisplayName = "Ana";
        REQUIRE(seed.UpsertLookup(kKey, smatchet::lookup::kUsersKind, smatchet::lookup::kUsersKey,
                                  smatchet::lookup::SerializeUsers(users)));
    }
    AppController app;
    app.StartStartupCacheOpenForTest(db.Path, kKey); // the UI's first-draw seed would have found no cache yet
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CHECK(PumpUntil(app, [&]() { return !app.GetAvailableUsers().empty(); }));
    REQUIRE(app.GetAvailableUsers().size() == 1);
    CHECK(app.GetAvailableUsers()[0].DisplayName == "Ana");
}

TEST_CASE("startup cache open: a recreate refused while Opening can be started once the open ends, and runs once") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_refused_then_replayed.sqlite");
    HeldLock lock(db.Path);
    AppController app;
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
    app.StartStartupCacheOpenForTest(db.Path, kKey);

    int doneCalls = 0;
    const auto onDone = [&doneCalls](const smatchet::sync::CacheRecreateOutcome&) { ++doneCalls; };
    const VoidResult refused = app.StartRecreateLocalCacheDatabase(onDone);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().find("still opening") != std::string::npos);
    CHECK(doneCalls == 0); // a refusal never calls back, and nothing is queued to run later by itself

    lock.Release();
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CHECK(PumpUntil(app, []() { return false; }, 1) == false); // a second of frames: the refusal left nothing to fire
    CHECK(doneCalls == 0);

    REQUIRE(app.StartRecreateLocalCacheDatabase(onDone).has_value()); // the caller's retry
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK(PumpUntil(app, [&]() { return doneCalls > 1; }, 1) == false);
    CHECK(doneCalls == 1);
    CHECK_FALSE(app.IsLocalCacheRecreating());
}

TEST_CASE("startup cache open: the legacy-pending banner is produced by the open and read once after it") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_legacy_banner.sqlite");
    {
        // A file an older build left: a queued create already at its retry limit, and no one-time-drop flag yet.
        LocalCacheManager seed(db.Path);
        SQLite::Database raw(db.Path, SQLite::OPEN_READWRITE);
        raw.exec("INSERT INTO pending_creates (payload, backend_key, attempts, created_at) "
                 "VALUES ('{}', 'Jira@test#1', 1000, 0)");
    }
    AppController app;
    app.StartStartupCacheOpenForTest(db.Path, kKey);
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));

    const std::string banner = app.TakeLegacyPendingStartupBanner();
    CHECK(banner.find("dropped 1 legacy") != std::string::npos);
    CHECK(app.TakeLegacyPendingStartupBanner().empty()); // read once
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(cache);
    CHECK(cache->LoadPendingCreates().empty()); // the row went with the drop
}

TEST_CASE("startup cache open: a recreate right after the open wipes the opened file and leaves a usable cache") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_then_recreate.sqlite");
    AppController app;
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
    app.StartStartupCacheOpenForTest(db.Path, kKey);
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    {
        const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
        REQUIRE(cache);
        REQUIRE(cache->EnqueuePendingCreate(kKey, "{}") > 0);
    } // not held across the recreate: it waits for every holder to let go

    int doneCalls = 0;
    smatchet::sync::CacheRecreateOutcome outcome;
    REQUIRE(app.StartRecreateLocalCacheDatabase([&](const smatchet::sync::CacheRecreateOutcome& finished) {
                   ++doneCalls;
                   outcome = finished;
               })
                .has_value());
    REQUIRE(PumpUntil(app, [&]() { return doneCalls > 0; }));
    CHECK(outcome.Ok);
    CHECK(outcome.Wiped);
    CHECK(app.GetLocalCacheStatus().State == LocalCacheState::Ready);
    CHECK(app.LocalCacheEnqueueBlock() == CacheEnqueueBlock::None);
    const std::shared_ptr<ISyncCache> fresh = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(fresh);
    CHECK(fresh->LoadPendingCreates().empty()); // the queued row went with the file
    CHECK(fresh->EnqueuePendingCreate(kKey, "{}") > 0);
}

TEST_CASE("startup cache open: a second retry while the first retry's worker is still joinable reaches Ready") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const std::string dir = ConfigManager::GetUserDataDirectory() + "second_retry_dir/";
    TempDb db("second_retry_dir/cache.sqlite");
    db.Path = dir + "cache.sqlite";
    AppController app;
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
    app.StartStartupCacheOpenForTest(db.Path, kKey);
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == LocalCacheState::SessionOnly);

    // The first retry still finds the directory missing: it ends session-only again, its worker finished but not
    // joined (the next launch joins it).
    REQUIRE(app.StartReopenLocalCache().has_value());
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CHECK(app.GetLocalCacheStatus().State == LocalCacheState::SessionOnly);

    ghc::filesystem::create_directories(dir);
    REQUIRE(app.StartReopenLocalCache().has_value()); // joins the finished worker before it starts its own
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CHECK(app.GetLocalCacheStatus().State == LocalCacheState::Ready);
    CHECK(app.LocalCacheEnqueueBlock() == CacheEnqueueBlock::None);
    const std::shared_ptr<ISyncCache> cache = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(cache);
    CHECK(cache->EnqueuePendingCreate(kKey, "{}") > 0);
    std::error_code ec;
    ghc::filesystem::remove_all(dir, ec);
}

TEST_CASE("startup cache open: a retry keeps the rows every pane shows, whether it opens the file or not") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const std::string dir = ConfigManager::GetUserDataDirectory() + "retry_rows_dir/";
    TempDb db("retry_rows_dir/cache.sqlite");
    db.Path = dir + "cache.sqlite";
    AppController app;
    app.SetBackendFactory(std::make_unique<smatchet_tests::FakeTrackerBackendFactory>());
    const std::shared_ptr<std::atomic<std::uint32_t>> rereads = std::make_shared<std::atomic<std::uint32_t>>(0);
    app.SetLocalDataRefreshCounterForTest(rereads); // before any worker runs
    app.StartStartupCacheOpenForTest(db.Path, kKey);
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == LocalCacheState::SessionOnly);

    // The open itself re-reads the focused pane on a worker. That one must be over, or it takes the rows below away.
    GridLiveContext* const focused = app.EnsurePaneContextLive("main", "Jira");
    REQUIRE(focused != nullptr);
    REQUIRE(PumpUntil(app, [&]() { return focused->ActiveTicketsRevision.load() > 0; }));
    CHECK(rereads->exchange(0u) == 1u);

    // Rows a live sync put on screen in the focused pane and in a second one.
    GridLiveContext* const other = app.EnsurePaneContextLive("pane-2", "Jira");
    REQUIRE(other != nullptr);
    const auto show = [](GridLiveContext& ctx, const char* id) {
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        CachedTicket t;
        t.id = id;
        ctx.ActiveTickets.assign(1, t);
        ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx.ActiveTickets);
    };
    const auto shown = [](GridLiveContext& ctx) {
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        return ctx.ActiveTickets.empty() ? std::string() : ctx.ActiveTickets.front().id;
    };
    show(*focused, "A-1");
    show(*other, "B-1");
    other->SetCacheBackendKey(kKey);
    other->initialSyncKicked = true;
    other->lastSyncedJql = "project = B";
    const std::shared_ptr<ISyncCache> session = GridContextDepsAdapter(app).CacheShared();
    REQUIRE(session);
    REQUIRE(app.StartReopenLocalCache().has_value()); // the directory is still missing
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == LocalCacheState::SessionOnly);
    CHECK_FALSE(app.IsLocalCacheRecreating());
    CHECK(GridContextDepsAdapter(app).CacheShared().get() == session.get()); // the cache with the session's rows
    std::this_thread::sleep_for(std::chrono::milliseconds(200));             // a re-read would have run by now
    CHECK(rereads->load() == 0u);
    CHECK(shown(*focused) == "A-1");
    CHECK(shown(*other) == "B-1");
    CHECK(other->initialSyncKicked); // nothing changed for the pane, so nothing to sync again

    ghc::filesystem::create_directories(dir);
    REQUIRE(app.StartReopenLocalCache().has_value());
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == LocalCacheState::Ready);
    CHECK_FALSE(other->initialSyncKicked); // the pane syncs into the file on its next frame
    CHECK(other->lastSyncedJql.empty());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(shown(*other) == "B-1");
    std::error_code ec;
    ghc::filesystem::remove_all(dir, ec);
}

TEST_CASE("startup cache open: the one-time Plane view check is not used up by an unreadable views file (#2898)") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_plane_sweep.sqlite");
    const std::string viewsPath = ConfigManager::GetViewsPath();
    std::ofstream(viewsPath, std::ios::binary) << "{}";
    const auto openOnce = [&db]() {
        AppController app;
        app.StartStartupCacheOpenForTest(db.Path, "Plane@test#1");
        REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    };
    const auto checkUsedUp = [&db]() {
        return LocalCacheManager(db.Path).HasCacheMetaFlag("legacy_plane_view_swept_v1");
    };

    ghc::filesystem::resize_file(viewsPath, 64u * 1024u * 1024u + 1u); // over the read cap: unreadable everywhere
    openOnce();
    CHECK_FALSE(checkUsedUp());
    ghc::filesystem::resize_file(viewsPath, 2u);
    openOnce();
    CHECK(checkUsedUp());
}

TEST_CASE("startup cache open: the clean-up of old staged files keeps those a kept comment names") {
    namespace drafts = smatchet::drafts;
    namespace staging = smatchet::staging;
    smatchet_tests::OfflineQueueTestEnvGuard env;
    TempDb db("startup_open_staged.sqlite");
    drafts::Stop();
    drafts::ResetForTests();
    const std::string dataDir = ConfigManager::GetUserDataDirectory();
    staging::AttachmentStagingStore store(dataDir, 1000);
    store.SetOwner(smatchet::persistence::CacheFileOwnerId(db.Path, dataDir));
    const auto stageLongAgo = [&store]() {
        const staging::StageResult staged = store.StageFromBytes({1, 2, 3}, "a.png", staging::StageOrigin::Paste);
        REQUIRE(staged.Ok);
        const std::string metaPath =
            (ghc::filesystem::path(store.RootDir()) / staged.StagedId / "staged.json").string();
        staging::StagedMeta meta;
        {
            std::ifstream in(metaPath, std::ios::binary);
            REQUIRE(staging::ParseStagedMeta(std::string(std::istreambuf_iterator<char>(in), {}), meta));
        }
        meta.CreatedAtSec = 1000;
        std::ofstream(metaPath, std::ios::binary | std::ios::trunc) << staging::SerializeStagedMeta(meta);
        return staged.StagedId;
    };
    const auto isThere = [&store](const std::string& id) {
        std::string path;
        std::uint64_t bytes = 0;
        return store.Resolve(id, path, bytes);
    };
    const std::string inDraft = stageLongAgo();
    const std::string unused = stageLongAgo();
    IssueDraft files;
    files.StagedAttachments.resize(1);
    files.StagedAttachments[0].StagedId = inDraft;
    REQUIRE(drafts::Put(drafts::kCommentsAttachmentsSurface, "Jira@test#1|ABC-1", IssueDraftHelpers::ToJson(files)));
    {
        AppController app;
        app.StartStartupCacheOpenForTest(db.Path, kKey);
        REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CHECK(isThere(unused)); // nobody knows yet what the kept comments name
        drafts::Start(dataDir + "staged_drafts.json");
        CHECK(PumpUntil(app, [&]() { return !isThere(unused); }));
        CHECK(isThere(inDraft));
    }
    drafts::Stop();
    drafts::ResetForTests();
    store.Remove(inDraft);
    std::remove((dataDir + "staged_drafts.json").c_str());
}
