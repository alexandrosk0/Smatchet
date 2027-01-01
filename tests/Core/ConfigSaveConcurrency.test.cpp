// ConfigSaveConcurrency tests — the config-io-safe-coalesced-writes work.
//
// Item 1 (RMW atomicity): GetConfigRmwMutexRef serializes the whole
// LoadMergedConfigJson -> modify -> WriteConfigJson transaction across the two
// smatchet_config.json writers (Save / SaveAnnotateAnalysis), so concurrent writers
// can't tear the file or deadlock (the RMW mutex is distinct from the IO mutex that
// WriteConfigJson holds internally).
//
// Item 2 (coalescing worker): smatchet::config_save Start/Enqueue*/Stop runs writes on a
// single background thread, coalescing per kind; Stop() writes every queued snapshot, then
// joins (nothing is dropped, Issue #2529).
//
// Driven through TestEnvGuard which redirects ConfigManager at a private temp config dir.

#include "../support/DataSyncFaultScope.h"
#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"
#include "ConfigSaveWorker.h"
#include "Config/TrackerConfigSaveQueue.h"
#include "Config/TrackerConfigSaveRepair.h"
#include "FileIo.h"
#include "ScopeExit.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
// Polls `probe` (re-reading the config each time) until it holds or 30 s pass. Stop() itself writes
// every queued snapshot; the cases below that wait before Stop() do so to check the worker writes
// without being stopped, and the #2529 cases use it as a plain poll.
template <class Probe> bool WaitForConfigOnDisk(Probe probe) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (;;) {
        ConfigManager::InvalidateCache();
        if (probe()) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// Stops the worker on every way out of a test case, so a failed REQUIRE does not leave it running
// into the next case. Stop() returns at once when the worker is already stopped.
struct StopWorkerOnExit {
    StopWorkerOnExit() = default;
    StopWorkerOnExit(const StopWorkerOnExit&) = delete;
    StopWorkerOnExit& operator=(const StopWorkerOnExit&) = delete;
    ~StopWorkerOnExit() { smatchet::config_save::Stop(); }
};
} // namespace

TEST_CASE("concurrent mixed config saves stay valid + terminate (no tear, no deadlock)" *
          doctest::test_suite("[high-risk]")) {
    smatchet_tests::TestEnvGuard env;

    // Seed both sections so the file carries tracker + annotate data from the start.
    {
        TrackerConfig seed;
        seed.TrackerType = "Jira";
        ConfigManager::Save(seed);
        AnnotateAnalysisConfig aseed;
        aseed.ChangelistCacheMaxEntries = 512;
        ConfigManager::SaveAnnotateAnalysis(aseed);
    }

    // Hammer both writers concurrently. Each is a full read-modify-write of the SAME file but a
    // DIFFERENT section — exactly the cross-section lost-update / tear scenario the RMW mutex guards.
    // Run on a worker thread with a generous deadline so a deadlock (e.g. RMW re-locking the IO mutex)
    // would surface as a timeout rather than hanging the suite.
    static constexpr int kThreads = 12;
    auto hammer = []() {
        std::vector<std::thread> ts;
        ts.reserve(kThreads);
        for (int i = 0; i < kThreads; ++i) {
            ts.emplace_back([i]() {
                if (i % 2 == 0) {
                    TrackerConfig c;
                    c.TrackerType = "Jira";
                    c.Domain = "d" + std::to_string(100 + i);
                    ConfigManager::Save(c);
                } else {
                    AnnotateAnalysisConfig a;
                    a.ChangelistCacheMaxEntries = 100 + i; // in-range
                    ConfigManager::SaveAnnotateAnalysis(a);
                }
            });
        }
        for (auto& t : ts) {
            t.join();
        }
    };
    // Bounded deadlock guard: run on a detached thread that flips `done` when finished, then poll with
    // a deadline. If the RMW path deadlocked (e.g. re-locking the IO mutex) `done` never flips and the
    // test FAILS rather than hanging the whole suite. The shared_ptr keeps `done` alive past a
    // timeout-failure return, since the (leaked) detached thread may still hold it.
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread([hammer, done]() {
        hammer();
        done->store(true, std::memory_order_release);
    }).detach();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!done->load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(done->load(std::memory_order_acquire)); // all writers completed → RMW path is deadlock-free

    ConfigManager::InvalidateCache();
    // No tear (both load paths parse) AND no lost section: each section reflects a WRITER-generated
    // value, not the pre-seed — proving the concurrent RMW preserved both sections.
    const TrackerConfig tc = ConfigManager::Load();
    CHECK(tc.TrackerType == "Jira");
    CHECK(tc.Domain.size() == 4); // "dNNN" from a tracker writer (even i: 100..110), not the empty seed
    CHECK(tc.Domain[0] == 'd');
    const AnnotateAnalysisConfig ac = ConfigManager::LoadAnnotateAnalysis();
    CHECK(ac.ChangelistCacheMaxEntries % 2 == 1); // odd writer value (101..111), not the even 512 seed
    CHECK(ac.ChangelistCacheMaxEntries >= 101);
    CHECK(ac.ChangelistCacheMaxEntries <= 111);
}

TEST_CASE("config_save worker persists both config kinds and joins on Stop") {
    smatchet_tests::TestEnvGuard env;

    smatchet::config_save::Start();
    StopWorkerOnExit stopGuard;

    TrackerConfig tc;
    tc.TrackerType = "Plane";
    tc.Domain = "worker-domain";
    smatchet::config_save::EnqueueTrackerConfig(tc);

    AnnotateAnalysisConfig ac;
    ac.ChangelistCacheMaxEntries = 256;
    smatchet::config_save::EnqueueAnnotateConfig(ac);

    // Wait for the worker to land both writes on its own, without a Stop() to flush them.
    REQUIRE(WaitForConfigOnDisk([]() {
        return ConfigManager::Load().TrackerType == "Plane" &&
               ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries == 256;
    }));
    smatchet::config_save::Stop(); // nothing pending: joins the idle worker
    ConfigManager::InvalidateCache();

    CHECK(ConfigManager::Load().TrackerType == "Plane");
    CHECK(ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries == 256);

    // After Stop, Enqueue falls back to a synchronous save (never lost).
    AnnotateAnalysisConfig ac2;
    ac2.ChangelistCacheMaxEntries = 1024;
    smatchet::config_save::EnqueueAnnotateConfig(ac2);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries == 1024);
}

namespace {
// Holds the worker's first tracker write until Release() (or a 10 s safety limit, so a failed case
// cannot hang the suite; hitting the limit sets `expired`, which every case checks as a failure), so a test can queue
// snapshots behind a write that is still in flight. The repair hook runs inside WriteTrackerConfigLocked on the worker,
// with the config RMW lock held, so sleeping there is exactly "another config write is slow" (a slow disk, an antivirus
// scan, a DPAPI call). THIS HOOK BREAKS THE HOOK CONTRACT ON PURPOSE: TrackerConfigSaveRepair.h says a repair hook must
// not block. Only this test rig may sleep in one; never copy the pattern into product code. Calls on the test thread
// (the enqueue-time repair in EnqueueTrackerConfig) are skipped.
struct SlowFirstWorkerTrackerWrite {
    std::atomic<bool> armed{false};
    std::atomic<bool> entered{false};
    std::atomic<bool> released{false};
    std::atomic<bool> expired{false};
    int token = 0;

    SlowFirstWorkerTrackerWrite() {
        const std::thread::id testThread = std::this_thread::get_id();
        token = smatchet::config_repair::RegisterTrackerConfigRepair([this, testThread](TrackerConfig&) {
            if (std::this_thread::get_id() == testThread || !armed.exchange(false)) {
                return;
            }
            entered.store(true);
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            while (!released.load()) {
                if (std::chrono::steady_clock::now() >= limit) {
                    expired.store(true); // the case never released the write: a test failure, not a pass
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1)); // breaks "must not block"
            }
        });
        armed.store(true);
    }
    void Release() { released.store(true); }
    ~SlowFirstWorkerTrackerWrite() {
        Release();
        smatchet::config_repair::UnregisterTrackerConfigRepair(token);
    }
    SlowFirstWorkerTrackerWrite(const SlowFirstWorkerTrackerWrite&) = delete;
    SlowFirstWorkerTrackerWrite& operator=(const SlowFirstWorkerTrackerWrite&) = delete;
};
} // namespace

// Issue #2529: Stop() used to give queued snapshots 250 ms counted from its own entry (a write
// already in flight included) and then drop whatever was still queued. A slow in-flight write now
// only makes Stop() slower; every queued snapshot still reaches the disk.
TEST_CASE("Stop() writes every snapshot queued behind a slow in-flight write (Issue #2529)") {
    smatchet_tests::TestEnvGuard env;
    // Declared before the stop guard, so the worker is joined before the hook is unregistered.
    SlowFirstWorkerTrackerWrite slow;

    smatchet::config_save::Start();
    StopWorkerOnExit stopGuard;
    TrackerConfig first;
    first.TrackerType = "Jira";
    first.Domain = "in-flight";
    smatchet::config_save::EnqueueTrackerConfig(first);
    REQUIRE(WaitForConfigOnDisk([&slow]() { return slow.entered.load(); })); // the worker is mid-write

    TrackerConfig newer;
    newer.TrackerType = "Jira";
    newer.Domain = "queued-newer";
    smatchet::config_save::EnqueueTrackerConfig(newer); // queued behind the slow write
    AnnotateAnalysisConfig ac;
    ac.ChangelistCacheMaxEntries = 256; // the default is 512
    smatchet::config_save::EnqueueAnnotateConfig(ac);
    smatchet::config_save::EnqueueConfigJsonKey("issue2529_probe", 7);

    // No wait for the disk first: Stop() itself must not drop anything. Hold the in-flight write
    // until Stop() has been waiting well past the old 250 ms budget, then let it go.
    std::thread stopper([]() { smatchet::config_save::Stop(); });
    const bool stopStarted = WaitForConfigOnDisk([]() { return smatchet::config_save::StoppingForTest(); });
    if (stopStarted) {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
    }
    slow.Release();
    stopper.join();
    REQUIRE(stopStarted);
    REQUIRE_FALSE(slow.expired.load());
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().Domain == "queued-newer");
    CHECK(ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries == 256);
    CHECK(ConfigManager::LoadMergedConfigJson().value("issue2529_probe", 0) == 7);
}

// Issue #2529, the intake: while Stop() waits for the slots to drain, an Enqueue* from another
// thread must still coalesce into its slot (latest wins). If Stop() closed the intake at entry, that
// enqueue would save synchronously and the worker would then write the older snapshot still in the
// slot over it. The views kind makes that revert deterministic: its synchronous write takes no
// config RMW lock, so it lands while the worker is still stalled inside the tracker write, and the
// worker's next pass then writes the older image.
TEST_CASE("an enqueue made while Stop() drains wins over the older queued snapshot (Issue #2529)") {
    smatchet_tests::TestEnvGuard env;
    SlowFirstWorkerTrackerWrite slow;

    smatchet::config_save::Start();
    StopWorkerOnExit stopGuard;
    TrackerConfig first;
    first.TrackerType = "Jira";
    first.Domain = "in-flight";
    smatchet::config_save::EnqueueTrackerConfig(first);
    REQUIRE(WaitForConfigOnDisk([&slow]() { return slow.entered.load(); })); // the worker is mid-write

    PersistentViewsFile older;
    older.Version = 2;
    older.Backends["Jira"].ActiveViewId = "older";
    smatchet::config_save::EnqueuePersistentViews(older); // queued behind the slow write

    std::thread stopper([]() { smatchet::config_save::Stop(); });
    // The worker stays held until Release(), so Stop() is still waiting on the queued views here.
    const bool stopStarted = WaitForConfigOnDisk([]() { return smatchet::config_save::StoppingForTest(); });
    // On its own thread: if this thread stalled past the 2 s cap, the enqueue would take the fallback
    // and wait for the worker, which only Release() below frees.
    std::atomic<bool> enqueued{false};
    std::thread enqueuer([stopStarted, &enqueued]() {
        if (!stopStarted) {
            return;
        }
        PersistentViewsFile newer;
        newer.Version = 2;
        newer.Backends["Jira"].ActiveViewId = "newer";
        smatchet::config_save::EnqueuePersistentViews(newer); // coalesces into the slot and returns
        enqueued.store(true);
    });
    // Release only once the enqueue has returned, so it provably ran while the write was held.
    const bool enqueueDone =
        stopStarted && WaitForConfigOnDisk([&]() { return enqueued.load() || slow.expired.load(); }) && enqueued.load();
    slow.Release();
    enqueuer.join();
    stopper.join();
    REQUIRE(stopStarted);
    REQUIRE(enqueueDone);
    REQUIRE_FALSE(slow.expired.load());

    const PersistentViewsFile onDisk = ConfigManager::LoadPersistentViewsFromDisk();
    REQUIRE(onDisk.Backends.count("Jira") == 1);
    CHECK(onDisk.Backends.at("Jira").ActiveViewId == "newer");
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().Domain == "in-flight");
}

// Issue #2529, the 2 s cap: a caller that enqueues after Stop() has closed the intake early saves on
// its own thread, while the worker still holds an older snapshot of the same kind. That synchronous
// save must wait for the worker, or the worker's later write of the older image reverts it.
// The held tracker write keeps only the config RMW mutex, and the views path takes only the IO
// mutex, so without the fix the late save lands at once and the worker then writes the older views
// over it (this case failed 3 of 3 runs against that code).
TEST_CASE("a save made after Stop() closed the intake early is written after the worker's older one") {
    smatchet_tests::TestEnvGuard env;
    SlowFirstWorkerTrackerWrite slow;

    smatchet::config_save::Start();
    StopWorkerOnExit stopGuard;
    TrackerConfig first;
    first.TrackerType = "Jira";
    first.Domain = "in-flight";
    smatchet::config_save::EnqueueTrackerConfig(first);
    REQUIRE(WaitForConfigOnDisk([&slow]() { return slow.entered.load(); })); // the worker is mid-write

    PersistentViewsFile older;
    older.Version = 2;
    older.Backends["Jira"].ActiveViewId = "older";
    smatchet::config_save::EnqueuePersistentViews(older); // queued behind the held write

    std::thread stopper([]() { smatchet::config_save::Stop(); });
    const bool stopStarted = WaitForConfigOnDisk([]() { return smatchet::config_save::StoppingForTest(); });
    // Past the 2 s cap the intake is closed with the older views still queued.
    std::this_thread::sleep_for(std::chrono::milliseconds(2300));
    // The enqueue below runs on its own thread: it may wait for the worker, which waits for Release().
    std::thread late([]() {
        PersistentViewsFile newer;
        newer.Version = 2;
        newer.Backends["Jira"].ActiveViewId = "newer";
        smatchet::config_save::EnqueuePersistentViews(newer);
    });
    // Release only once `late` is waiting for the worker, so its save provably took that path.
    const bool lateWaiting = WaitForConfigOnDisk([&slow]() {
                                 return slow.expired.load() || smatchet::config_save::FallbackWaitersForTest() == 1;
                             }) &&
                             !slow.expired.load();
    slow.Release();
    late.join();
    stopper.join();
    REQUIRE(stopStarted);
    REQUIRE(lateWaiting);
    REQUIRE_FALSE(slow.expired.load());

    const PersistentViewsFile onDisk = ConfigManager::LoadPersistentViewsFromDisk();
    REQUIRE(onDisk.Backends.count("Jira") == 1);
    CHECK(onDisk.Backends.at("Jira").ActiveViewId == "newer");
}

// The raw config-JSON key slot: a frame-thread caller (the Lua splitter drag) queues a key the
// TrackerConfig image does not model; the worker writes it through UpdateConfigJson. The latest
// value per key wins, other keys in the file survive, and after Stop the write is synchronous.
TEST_CASE("config_save worker writes queued raw config keys, latest value per key") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig seed;
    seed.TrackerType = "Jira";
    ConfigManager::Save(seed);

    smatchet::config_save::Start();
    StopWorkerOnExit stopGuard;
    smatchet::config_save::EnqueueConfigJsonKey("lua_scripts_panel_height_px", 120.0);
    smatchet::config_save::EnqueueConfigJsonKey("lua_scripts_panel_height_px", 240.0);
    smatchet::config_save::EnqueueConfigJsonKey("selftest_raw_key", "kept");
    // Wait for the worker to write the keys on its own, before Stop().
    REQUIRE(WaitForConfigOnDisk([]() {
        const nlohmann::json j = ConfigManager::LoadMergedConfigJson();
        return j.value("lua_scripts_panel_height_px", 0.0) == 240.0 &&
               j.value("selftest_raw_key", std::string()) == "kept";
    }));
    smatchet::config_save::Stop();
    ConfigManager::InvalidateCache();

    const nlohmann::json j = ConfigManager::LoadMergedConfigJson();
    CHECK(j.value("lua_scripts_panel_height_px", 0.0) == doctest::Approx(240.0));
    CHECK(j.value("selftest_raw_key", std::string()) == "kept");
    CHECK(ConfigManager::Load().TrackerType == "Jira");

    smatchet::config_save::EnqueueConfigJsonKey("lua_scripts_panel_height_px", 300.0);
    CHECK(ConfigManager::LoadMergedConfigJson().value("lua_scripts_panel_height_px", 0.0) == doctest::Approx(300.0));
}

// #2026 — the persistent-views slot. Views::Save used to do this whole read-merge-write inline on
// the UI thread on every view activation (i.e. every pane show/hide); it now enqueues here. Two
// properties matter and both are asserted through the production symbol:
//   1. the snapshot reaches disk through the worker (the test waits for it, then stops the worker), and
//   2. the DR13a out-of-band ToolbarAppend merge still happens — it moved onto the worker with
//      the write, so a toolbar button written straight to disk must survive the rewrite.
TEST_CASE("config_save worker persists the views file and keeps the out-of-band ToolbarAppend") {
    smatchet_tests::TestEnvGuard env;

    // Out-of-band writer (the toolbar editor's tracker-scope save): ToolbarAppend only.
    {
        PersistentViewsFile onDisk;
        onDisk.Version = 2;
        ToolbarButton btn;
        btn.CommandId = "view.refresh";
        onDisk.Backends["Jira"].ToolbarAppend.push_back(btn);
        ConfigManager::SavePersistentViewsToDisk(onDisk);
    }

    smatchet::config_save::Start();
    StopWorkerOnExit stopGuard;

    // The Views wrapper's snapshot: owns Views / ActiveViewId, and knows nothing about the
    // toolbar write above (its in-memory Disk predates it).
    PersistentViewsFile snapshot;
    snapshot.Version = 2;
    ViewDefinition v;
    v.Id = "worker-view";
    v.Name = "Worker View";
    v.Jql = "project = W";
    snapshot.Backends["Jira"].ActiveViewId = "worker-view";
    snapshot.Backends["Jira"].Views.push_back(v);
    smatchet::config_save::EnqueuePersistentViews(snapshot);

    // Wait for the worker to write the views file on its own, before Stop().
    REQUIRE(WaitForConfigOnDisk([]() {
        const PersistentViewsFile f = ConfigManager::LoadPersistentViewsFromDisk();
        return f.Backends.count("Jira") == 1 && f.Backends.at("Jira").ActiveViewId == "worker-view";
    }));
    smatchet::config_save::Stop(); // nothing pending: joins the idle worker

    const PersistentViewsFile reloaded = ConfigManager::LoadPersistentViewsFromDisk();
    REQUIRE(reloaded.Backends.count("Jira") == 1);
    const ViewWorkspaceState& jira = reloaded.Backends.at("Jira");
    CHECK(jira.ActiveViewId == "worker-view");
    REQUIRE(jira.Views.size() == 1);
    CHECK(jira.Views[0].Id == "worker-view");
    // DR13a: the out-of-band toolbar button was folded back in by the worker's re-read.
    REQUIRE(jira.ToolbarAppend.size() == 1);
    CHECK(jira.ToolbarAppend[0].CommandId == "view.refresh");
}

TEST_CASE("EnqueuePersistentViews falls back to a synchronous write when the worker is stopped") {
    smatchet_tests::TestEnvGuard env;

    // Worker never started (tests / CLI / pre-init / post-shutdown): the write must still land,
    // otherwise a views change made during teardown would be silently dropped.
    PersistentViewsFile snapshot;
    snapshot.Version = 2;
    ViewDefinition v;
    v.Id = "sync-view";
    v.Name = "Sync View";
    snapshot.Backends["Jira"].ActiveViewId = "sync-view";
    snapshot.Backends["Jira"].Views.push_back(v);
    smatchet::config_save::EnqueuePersistentViews(snapshot);

    const PersistentViewsFile reloaded = ConfigManager::LoadPersistentViewsFromDisk();
    REQUIRE(reloaded.Backends.count("Jira") == 1);
    CHECK(reloaded.Backends.at("Jira").ActiveViewId == "sync-view");
    REQUIRE(reloaded.Backends.at("Jira").Views.size() == 1);
    CHECK(reloaded.Backends.at("Jira").Views[0].Id == "sync-view");
}

// --- Persisted-field repair hooks (Issue #2047) -------------------------------------------------
//
// A screenshot-capture scenario clears persisted TrackerConfig fields (GitHubPat above all) for the
// duration of a capture and unwinds them a frame LATER, so a config save landing inside that window
// — or a process exiting with the unwind still queued — used to write the cleared credential to the
// user's real config. The repair hook makes that write unissuable at ConfigManager::Save, the seam
// every TrackerConfig write in the process funnels through.

TEST_CASE("repair hook rewrites a DIRECT ConfigManager::Save — not just the worker's enqueue") {
    smatchet_tests::TestEnvGuard env;

    // This is the path that matters most and the one a worker-only repair misses entirely: the UI
    // has dozens of direct `ConfigManager::Save(g_ui.cfg)` call sites (the update modal's "Skip This
    // Version", the layout-schema migration, the preferences debounce, ...) and any of them firing
    // inside a capture window would otherwise persist the scenario's cleared PAT.
    const int token = smatchet::config_repair::RegisterTrackerConfigRepair(
        [](TrackerConfig& cfg) { cfg.GitHubPat = "user-real-pat"; });
    REQUIRE(token != 0);

    TrackerConfig cleared; // what a capture scenario leaves on the live config
    cleared.TrackerType = "Jira";
    cleared.Domain = "direct-save-domain";
    cleared.GitHubPat.clear();
    ConfigManager::Save(cleared);

    ConfigManager::InvalidateCache();
    const TrackerConfig onDisk = ConfigManager::Load();
    // The pinned credential survives...
    CHECK(onDisk.GitHubPat == "user-real-pat");
    // ...while every other edit in the same save is written normally.
    CHECK(onDisk.Domain == "direct-save-domain");

    smatchet::config_repair::UnregisterTrackerConfigRepair(token);

    // Once unregistered the caller's value is authoritative again — the repair never outlives the
    // window, so a user who really does clear their PAT can still do so.
    TrackerConfig later;
    later.TrackerType = "Jira";
    later.GitHubPat = "pat-the-user-typed";
    ConfigManager::Save(later);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().GitHubPat == "pat-the-user-typed");
}

TEST_CASE("repair hook also rewrites the coalescing worker's outgoing snapshot") {
    smatchet_tests::TestEnvGuard env;

    // Worker not running -> EnqueueTrackerConfig saves synchronously on this thread, which is the
    // path a process tearing down actually takes.
    const int token = smatchet::config_repair::RegisterTrackerConfigRepair(
        [](TrackerConfig& cfg) { cfg.GitHubPat = "user-real-pat"; });
    REQUIRE(token != 0);

    TrackerConfig cleared;
    cleared.TrackerType = "Jira";
    cleared.Domain = "repair-domain";
    cleared.GitHubPat.clear();
    smatchet::config_save::EnqueueTrackerConfig(cleared);

    ConfigManager::InvalidateCache();
    const TrackerConfig onDisk = ConfigManager::Load();
    CHECK(onDisk.GitHubPat == "user-real-pat");
    CHECK(onDisk.Domain == "repair-domain");

    smatchet::config_repair::UnregisterTrackerConfigRepair(token);
}

TEST_CASE("enqueue-time repair survives an owner that unregisters before the queue drains") {
    // The reason EnqueueTrackerConfig repairs on the way IN rather than relying on the Save
    // chokepoint alone: the coalescing slot can be filled inside the pin window and drained after
    // the scenario has unwound, by which point Save would see an empty registry.
    const int token = smatchet::config_repair::RegisterTrackerConfigRepair(
        [](TrackerConfig& cfg) { cfg.GitHubPat = "user-real-pat"; });

    TrackerConfig cleared;
    cleared.GitHubPat.clear();
    smatchet::config_repair::ApplyTrackerConfigRepairs(cleared); // what enqueue does to the snapshot

    smatchet::config_repair::UnregisterTrackerConfigRepair(token); // scenario unwinds

    // The snapshot already carries the user's value, so the later (hook-free) write is harmless.
    CHECK(cleared.GitHubPat == "user-real-pat");
}

TEST_CASE("ApplyTrackerConfigRepairs is a no-op with no hooks and stacks independent owners") {
    TrackerConfig cfg;
    cfg.GitHubPat = "untouched";
    smatchet::config_repair::ApplyTrackerConfigRepairs(cfg);
    CHECK(cfg.GitHubPat == "untouched");

    // Two independent owners (a capture scenario + the shared capture-quiesce) pin disjoint fields
    // over overlapping windows, so both hooks must survive and both must run.
    const int a =
        smatchet::config_repair::RegisterTrackerConfigRepair([](TrackerConfig& c) { c.GitHubPat = "from-a"; });
    const int b =
        smatchet::config_repair::RegisterTrackerConfigRepair([](TrackerConfig& c) { c.UpdateCheckEnabled = true; });

    TrackerConfig both;
    both.GitHubPat.clear();
    both.UpdateCheckEnabled = false;
    smatchet::config_repair::ApplyTrackerConfigRepairs(both);
    CHECK(both.GitHubPat == "from-a");
    CHECK(both.UpdateCheckEnabled == true);

    // Dropping one leaves the other armed — the two owners unwind independently.
    smatchet::config_repair::UnregisterTrackerConfigRepair(a);
    TrackerConfig onlyB;
    onlyB.GitHubPat.clear();
    onlyB.UpdateCheckEnabled = false;
    smatchet::config_repair::ApplyTrackerConfigRepairs(onlyB);
    CHECK(onlyB.GitHubPat.empty());
    CHECK(onlyB.UpdateCheckEnabled == true);

    smatchet::config_repair::UnregisterTrackerConfigRepair(b);
    // Idempotent: an already-dropped token (and token 0) is a no-op, so an owner can unregister
    // unconditionally from its unwind path.
    smatchet::config_repair::UnregisterTrackerConfigRepair(b);
    smatchet::config_repair::UnregisterTrackerConfigRepair(0);
    // An empty std::function registers nothing and yields the no-op token.
    CHECK(smatchet::config_repair::RegisterTrackerConfigRepair(nullptr) == 0);

    TrackerConfig after;
    after.GitHubPat = "still-mine";
    smatchet::config_repair::ApplyTrackerConfigRepairs(after);
    CHECK(after.GitHubPat == "still-mine");
}

TEST_CASE("a hook that unregisters itself from inside a save neither deadlocks nor corrupts") {
    smatchet_tests::TestEnvGuard env;

    // The capture unwind can race a save: ApplyTrackerConfigRepairs must therefore run hooks with
    // the registry lock released, and must not be iterating the live vector while a hook mutates it.
    static int selfToken = 0;
    selfToken = smatchet::config_repair::RegisterTrackerConfigRepair([](TrackerConfig& cfg) {
        cfg.GitHubPat = "user-real-pat";
        smatchet::config_repair::UnregisterTrackerConfigRepair(selfToken);
    });
    REQUIRE(selfToken != 0);

    TrackerConfig cleared;
    cleared.TrackerType = "Jira";
    cleared.GitHubPat.clear();
    ConfigManager::Save(cleared);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().GitHubPat == "user-real-pat");

    // The hook dropped itself, so the next save is unrepaired.
    TrackerConfig second;
    second.TrackerType = "Jira";
    second.GitHubPat = "second-write";
    ConfigManager::Save(second);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().GitHubPat == "second-write");
}

// --- Queued-snapshot ordering (Issue #2191) -----------------------------------------------------
//
// `ConfigManager::Save` is a WHOLE-IMAGE write, so the RMW mutex alone makes each write atomic but
// not correctly SEQUENCED: the worker used to lift a snapshot out of its slot and then block on the
// lock, so a synchronous `Save` issued AFTER the enqueue could complete first and be silently
// reverted by the older snapshot landing behind it. The fix gives the queued snapshot exactly one
// place it can be written from — inside the write lock, immediately before the caller's own image.

TEST_CASE("a queued snapshot is written BEFORE a later synchronous Save, never after") {
    smatchet_tests::TestEnvGuard env;

    // Drive the seam directly (worker not running) so the interleaving is exercised deterministically
    // rather than hoped for: the hook stands in for a slot filled the instant before this Save.
    static TrackerConfig queued;
    static int takes = 0;
    queued = TrackerConfig();
    takes = 0;
    queued.TrackerType = "Jira";
    queued.Domain = "queued-older";
    smatchet::config_save_queue::SetTakePendingHook([](TrackerConfig& out) {
        if (takes++ != 0) {
            return false; // one snapshot, taken once — a second take would be a re-write of stale data
        }
        out = queued;
        return true;
    });

    TrackerConfig newer;
    newer.TrackerType = "Jira";
    newer.Domain = "synchronous-newer";
    ConfigManager::Save(newer);

    smatchet::config_save_queue::SetTakePendingHook(nullptr);

    ConfigManager::InvalidateCache();
    CHECK(takes == 1);                                          // the slot was drained, not ignored
    CHECK(ConfigManager::Load().Domain == "synchronous-newer"); // ...and drained FIRST, so it lost
}

TEST_CASE("a worker-queued snapshot cannot revert a synchronous Save that follows it") {
    smatchet_tests::TestEnvGuard env;

    smatchet::config_save::Start();
    StopWorkerOnExit stopGuard;

    // Repeat: the two writers genuinely race for the write lock, and the assertion has to hold for
    // BOTH orders (worker first, then the sync save; or the sync save draining the slot itself).
    for (int i = 0; i < 50; ++i) {
        TrackerConfig queued; // what the UI enqueued a moment ago
        queued.TrackerType = "Jira";
        queued.Domain = "queued-" + std::to_string(i);
        smatchet::config_save::EnqueueTrackerConfig(queued);

        TrackerConfig newer; // the same live config, one user action later
        newer.TrackerType = "Jira";
        newer.Domain = "newer-" + std::to_string(i);
        ConfigManager::Save(newer);

        ConfigManager::InvalidateCache();
        const std::string onDisk = ConfigManager::Load().Domain;
        // Not "eventually" — by construction. Either the worker wrote the snapshot before the save
        // took the lock, or the save drained the slot itself; the snapshot can no longer be sitting
        // in a worker local waiting to land on top.
        REQUIRE(onDisk == "newer-" + std::to_string(i));
    }

    smatchet::config_save::Stop();
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().Domain == "newer-49");
}

// --- ConfigManager::Update (Issue #2191) --------------------------------------------------------
//
// The writers that do NOT own the live config (`app.set_readonly`, the Lua consent gate, the
// local-cache-db test hook) used to do Load() -> tweak one field -> Save(), which reverts anything
// written between their read and their write. Update collapses that into one critical section.

TEST_CASE("Update folds a queued snapshot in rather than clobbering it") {
    smatchet_tests::TestEnvGuard env;

    smatchet::config_save::Start();
    StopWorkerOnExit stopGuard;

    TrackerConfig fromUi;
    fromUi.TrackerType = "Jira";
    fromUi.Domain = "ui-edit";
    smatchet::config_save::EnqueueTrackerConfig(fromUi);

    // A Load()-modify-Save() here would read the pre-enqueue file and revert `Domain`. Update reads
    // INSIDE the write lock, after the queued snapshot has been flushed.
    bool stored = false;
    const TrackerConfig written = ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; }, &stored);
    CHECK(stored);
    CHECK(written.Domain == "ui-edit");
    CHECK(written.ReadOnlyMode == true);

    smatchet::config_save::Stop();
    ConfigManager::InvalidateCache();
    const TrackerConfig onDisk = ConfigManager::Load();
    CHECK(onDisk.Domain == "ui-edit");  // the UI's edit survived the one-field write...
    CHECK(onDisk.ReadOnlyMode == true); // ...and the one-field write survived too
}

TEST_CASE("Update persists its mutation with no worker running, and an empty mutation is a no-op") {
    smatchet_tests::TestEnvGuard env;

    TrackerConfig seed;
    seed.TrackerType = "Jira";
    seed.Domain = "seed-domain";
    ConfigManager::Save(seed);

    ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; });
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().Domain == "seed-domain"); // untouched fields round-trip
    CHECK(ConfigManager::Load().ReadOnlyMode == true);

    // An empty std::function writes nothing and just reports the current config — callers built on
    // a maybe-null mutation must not be able to trigger a spurious whole-image rewrite.
    bool stored = true;
    const TrackerConfig same = ConfigManager::Update(nullptr, &stored);
    CHECK_FALSE(stored); // nothing was written
    CHECK(same.Domain == "seed-domain");
    CHECK(same.ReadOnlyMode == true);
}

TEST_CASE("Update repairs pinned fields on the way to disk, like every other TrackerConfig write") {
    smatchet_tests::TestEnvGuard env;

    // Update funnels through the same locked writer as Save, so the #2047 capture-scenario guard
    // covers it too — a one-field command firing inside a capture window must not persist the
    // scenario's cleared credential.
    TrackerConfig seed;
    seed.TrackerType = "Jira";
    seed.GitHubPat = "user-real-pat";
    ConfigManager::Save(seed);

    const int token = smatchet::config_repair::RegisterTrackerConfigRepair(
        [](TrackerConfig& cfg) { cfg.GitHubPat = "user-real-pat"; });
    REQUIRE(token != 0);
    ConfigManager::Update([](TrackerConfig& cfg) {
        cfg.GitHubPat.clear(); // what a capture scenario left on the image this write started from
        cfg.ReadOnlyMode = true;
    });
    smatchet::config_repair::UnregisterTrackerConfigRepair(token);

    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().GitHubPat == "user-real-pat");
    CHECK(ConfigManager::Load().ReadOnlyMode == true);
}

// --- #2641: a failed config write keeps the change and retries it --------------------------------
//
// The data-sync fault seam (FileIo.h, #2631) makes every Durable write fail its file data sync, so
// WriteConfigJson fails and leaves the file as it was: the disk-full / I/O-error path a user hits.
namespace {

// Short retry backoff for the test (20 / 80 / 320 ms instead of 1 / 4 / 16 s), restored on exit.
struct FastRetryScope {
    FastRetryScope() { smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(20)); }
    FastRetryScope(const FastRetryScope&) = delete;
    FastRetryScope& operator=(const FastRetryScope&) = delete;
    ~FastRetryScope() { smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(0)); }
};

bool WaitForWriteFailureNotice() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline) {
        if (ConfigManager::TakeConfigWriteFailureNotice()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

std::string DomainOnDisk() {
    ConfigManager::InvalidateCache();
    return ConfigManager::Load().Domain;
}

void SeedDomain(const char* domain) {
    TrackerConfig seed;
    seed.TrackerType = "Jira";
    seed.Domain = domain;
    ConfigManager::Save(seed);
    (void)ConfigManager::TakeConfigWriteFailureNotice(); // start each case with no notice pending
}

using smatchet_tests::DataSyncFaultScope;

} // namespace

TEST_CASE("a failed queued settings write raises the notice and is retried, not dropped (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    TrackerConfig edited;
    edited.TrackerType = "Jira";
    edited.Domain = "after";
    smatchet::config_save::EnqueueTrackerConfig(edited); // the UI clears prefsDirty right here

    REQUIRE(WaitForWriteFailureNotice());                       // the user is told, not just the log
    CHECK(DomainOnDisk() == "before");                          // the failed write left the file as it was
    CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice()); // one notice per episode, not per retry

    fault.Clear();
    CHECK(WaitForConfigOnDisk([]() { return ConfigManager::Load().Domain == "after"; }));
}

TEST_CASE("a retried snapshot never lands after a later synchronous Save (#2641 keeps #2191 closed)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    TrackerConfig older;
    older.TrackerType = "Jira";
    older.Domain = "older";
    smatchet::config_save::EnqueueTrackerConfig(older);
    REQUIRE(WaitForWriteFailureNotice());

    fault.Clear();
    TrackerConfig newer;
    newer.TrackerType = "Jira";
    newer.Domain = "newer";
    ConfigManager::Save(newer); // drains the requeued snapshot first, then writes its own image

    // Well past every retry deadline: nothing may write "older" over "newer".
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(DomainOnDisk() == "newer");
}

TEST_CASE("a newer enqueue replaces a failed snapshot waiting for its retry (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    TrackerConfig first;
    first.TrackerType = "Jira";
    first.Domain = "first";
    smatchet::config_save::EnqueueTrackerConfig(first);
    REQUIRE(WaitForWriteFailureNotice());

    TrackerConfig second;
    second.TrackerType = "Jira";
    second.Domain = "second";
    smatchet::config_save::EnqueueTrackerConfig(second);
    fault.Clear();

    CHECK(WaitForConfigOnDisk([]() { return ConfigManager::Load().Domain == "second"; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(DomainOnDisk() == "second");
}

TEST_CASE("a parked snapshot (retries spent) is still written by Stop() (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    {
        DataSyncFaultScope fault;
        TrackerConfig edited;
        edited.TrackerType = "Jira";
        edited.Domain = "parked";
        smatchet::config_save::EnqueueTrackerConfig(edited);
        REQUIRE(WaitForWriteFailureNotice());
        // First try + 3 retries at 20 / 80 / 320 ms: all spent well inside this wait, even under load.
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
        CHECK(DomainOnDisk() == "before");
    }
    // Parked, not merely late: with the disk healthy again, no timer retries it.
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(DomainOnDisk() == "before");
    smatchet::config_save::Stop(); // the last pass writes the parked snapshot
    CHECK(DomainOnDisk() == "parked");
}

TEST_CASE("Stop() returns while the disk is still failing: a failed last pass is dropped, not retried (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    TrackerConfig edited;
    edited.TrackerType = "Jira";
    edited.Domain = "never-written";
    smatchet::config_save::EnqueueTrackerConfig(edited);
    smatchet::config_save::EnqueueConfigJsonKey("test_issue_2641_stop_key", nlohmann::json(3));
    REQUIRE(WaitForWriteFailureNotice());
    // Retries spent (20 / 80 / 320 ms): both slots are parked when Stop() starts.
    std::this_thread::sleep_for(std::chrono::milliseconds(2500));

    const auto stopStart = std::chrono::steady_clock::now();
    smatchet::config_save::Stop(); // the last pass fails too; its hand-back must not refill a slot
    const auto stopTook = std::chrono::steady_clock::now() - stopStart;
    // Under the 2 s intake cap: a hand-back that refilled a slot would hold Stop() open until the cap.
    CHECK(stopTook < std::chrono::milliseconds(1500));
    CHECK_FALSE(smatchet::config_save::StoppingForTest());

    // The slots were left empty: a restarted worker on a healthy disk has nothing old to write.
    fault.Clear();
    smatchet::config_save::Start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(DomainOnDisk() == "before");
    ConfigManager::InvalidateCache();
    CHECK_FALSE(ConfigManager::LoadMergedConfigJson().contains("test_issue_2641_stop_key"));
}

TEST_CASE("Update folds its mutation into a failed queued snapshot it hands back (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    TrackerConfig edited;
    edited.TrackerType = "Jira";
    edited.Domain = "queued";
    smatchet::config_save::EnqueueTrackerConfig(edited);
    REQUIRE(WaitForWriteFailureNotice());

    ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; }); // fails too
    fault.Clear();

    CHECK(WaitForConfigOnDisk([]() {
        const TrackerConfig c = ConfigManager::Load();
        return c.Domain == "queued" && c.ReadOnlyMode;
    }));
}

TEST_CASE("a failed raw config key batch is retried, not dropped (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    smatchet::config_save::EnqueueConfigJsonKey("test_issue_2641_raw_key", nlohmann::json(7));
    REQUIRE(WaitForWriteFailureNotice());
    ConfigManager::InvalidateCache();
    CHECK_FALSE(ConfigManager::LoadMergedConfigJson().contains("test_issue_2641_raw_key"));

    fault.Clear();
    CHECK(WaitForConfigOnDisk([]() {
        const nlohmann::json j = ConfigManager::LoadMergedConfigJson();
        return j.contains("test_issue_2641_raw_key") && j["test_issue_2641_raw_key"] == 7;
    }));
}

TEST_CASE("a secret migration that cannot write the file does not count as a change of the settings") {
    smatchet_tests::TestEnvGuard env;
    SeedDomain("before");
    const TrackerConfig loaded = ConfigManager::Load();
    const nlohmann::json onDisk = ConfigManager::LoadMergedConfigJson();
    const std::uint64_t count = ConfigManager::ChangeCount();
    {
        DataSyncFaultScope fault;
        CHECK_FALSE(smatchet::config_detail::SaveSecretMigration(loaded, onDisk));
        CHECK(ConfigManager::ChangeCount() == count); // it runs at every load until the file can be written
    }
    TrackerConfig migrated = loaded;
    migrated.Domain = "migrated";
    CHECK(smatchet::config_detail::SaveSecretMigration(migrated, onDisk));
    CHECK(ConfigManager::ChangeCount() != count);
    CHECK(DomainOnDisk() == "migrated"); // a write that works also ends the failure episode
}

TEST_CASE("a secret migration with nothing to write is not done, writes nothing and does not count as a change") {
    smatchet_tests::TestEnvGuard env;
    SeedDomain("same");
    ConfigManager::Save(ConfigManager::Load()); // a load fills in values that a default-built image lacks
    const TrackerConfig loaded = ConfigManager::Load();
    const nlohmann::json onDisk = ConfigManager::LoadMergedConfigJson();
    const std::uint64_t count = ConfigManager::ChangeCount();
    DataSyncFaultScope fault; // a write would fail and raise the notice: none is tried
    CHECK_FALSE(smatchet::config_detail::SaveSecretMigration(loaded, onDisk));
    CHECK(ConfigManager::ChangeCount() == count);
    CHECK_FALSE(ConfigManager::TakeConfigWriteFailureNotice());
}

TEST_CASE("a secret migration that cannot write a queued snapshot keeps it, and does not count as a change") {
    smatchet_tests::TestEnvGuard env;
    SeedDomain("before");
    const TrackerConfig loaded = ConfigManager::Load();
    const nlohmann::json onDisk = ConfigManager::LoadMergedConfigJson();
    // A one-slot queue in place of the worker, whose own retries would also move the count.
    static std::unique_ptr<TrackerConfig> slot;
    slot = std::make_unique<TrackerConfig>(loaded);
    slot->Domain = "queued";
    const smatchet::ScopeExit clearHooks([]() {
        smatchet::config_save_queue::SetTakePendingHook(nullptr);
        smatchet::config_save_queue::SetRequeueFailedHook(nullptr);
        slot.reset();
    });
    smatchet::config_save_queue::SetTakePendingHook([](TrackerConfig& out) {
        if (!slot) {
            return false;
        }
        out = std::move(*slot);
        slot.reset();
        return true;
    });
    smatchet::config_save_queue::SetRequeueFailedHook(
        [](const TrackerConfig& failed, bool) { slot = std::make_unique<TrackerConfig>(failed); });

    const std::uint64_t count = ConfigManager::ChangeCount();
    {
        DataSyncFaultScope fault;
        for (int load = 0; load < 2; ++load) {
            CHECK_FALSE(smatchet::config_detail::SaveSecretMigration(loaded, onDisk));
            CHECK(ConfigManager::ChangeCount() == count);
            REQUIRE(slot);
            CHECK(slot->Domain == "queued");
        }
    }
    CHECK_FALSE(smatchet::config_detail::SaveSecretMigration(loaded, onDisk)); // the file holds the snapshot instead
    CHECK(ConfigManager::ChangeCount() != count);
    CHECK_FALSE(slot);
    CHECK(DomainOnDisk() == "queued");
    (void)ConfigManager::TakeConfigWriteFailureNotice();
}

TEST_CASE("UpdateConfigJson writes a failed queued snapshot and its keys as one image (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    TrackerConfig edited;
    edited.TrackerType = "Jira";
    edited.Domain = "queued";
    smatchet::config_save::EnqueueTrackerConfig(edited);
    REQUIRE(WaitForWriteFailureNotice());

    // Still failing: the call reports it, and the snapshot stays queued.
    CHECK_FALSE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["show_performance_window"] = true; }));

    fault.Clear();
    // A tracker-owned key set by a raw write (what config.set does) must survive the queued
    // snapshot: both reach the disk, and no later retry reverts the key.
    CHECK(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["show_performance_window"] = true; }));
    CHECK(DomainOnDisk() == "queued");
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    ConfigManager::InvalidateCache();
    const nlohmann::json j = ConfigManager::LoadMergedConfigJson();
    CHECK(DomainOnDisk() == "queued");
    CHECK(j.value("show_performance_window", false) == true);
}

TEST_CASE("a raw write that throws still writes the queued settings snapshot it took (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    {
        DataSyncFaultScope fault;
        TrackerConfig edited;
        edited.TrackerType = "Jira";
        edited.Domain = "queued";
        smatchet::config_save::EnqueueTrackerConfig(edited);
        REQUIRE(WaitForWriteFailureNotice());
    }
    // A value that is not valid UTF-8 makes the dump throw. The call fails, the snapshot does not.
    CHECK_THROWS(ConfigManager::UpdateConfigJson(
        [](nlohmann::json& j) { j["test_issue_2641_bad_utf8"] = std::string("\xff\xfe"); }));
    CHECK(WaitForConfigOnDisk([]() { return ConfigManager::Load().Domain == "queued"; }));
    ConfigManager::InvalidateCache();
    CHECK_FALSE(ConfigManager::LoadMergedConfigJson().contains("test_issue_2641_bad_utf8"));
}

TEST_CASE("a failed synchronous Save or Update is handed to the worker and retried (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    SUBCASE("Save") {
        DataSyncFaultScope fault;
        TrackerConfig edited;
        edited.TrackerType = "Jira";
        edited.Domain = "saved";
        ConfigManager::Save(edited); // nothing queued; its own write fails
        CHECK(ConfigManager::TakeConfigWriteFailureNotice());
        fault.Clear();
        CHECK(WaitForConfigOnDisk([]() { return ConfigManager::Load().Domain == "saved"; }));
    }
    SUBCASE("Update") {
        DataSyncFaultScope fault;
        bool stored = true;
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; }, &stored); // nothing queued; fails
        CHECK_FALSE(stored);
        CHECK(ConfigManager::TakeConfigWriteFailureNotice());
        fault.Clear();
        CHECK(WaitForConfigOnDisk([]() {
            const TrackerConfig c = ConfigManager::Load();
            return c.ReadOnlyMode && c.Domain == "before";
        }));
    }
}

TEST_CASE("a consent change whose Update failed is not stored by the retry") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    // A file without the consent keys takes them from the retried image.
    REQUIRE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) {
        j.erase("approved_lua_scripts");
        j.erase("lua_script_consent_initialized");
        j.erase("lua_script_consent_enforced");
    }));
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();
    DataSyncFaultScope fault;

    const char* expectedDomain = "before";
    bool snapshotHasConsent = false;
    SUBCASE("nothing queued") {}
    SUBCASE("a queued snapshot failed too") {
        TrackerConfig edited;
        edited.TrackerType = "Jira";
        edited.Domain = "queued";
        // The retry must keep the snapshot's own approvals, not the empty list of a file without the keys.
        edited.ApprovedLuaScripts = {{"C:/Scripts/own.lua", "own-sha"}};
        edited.LuaScriptConsentInitialized = true;
        snapshotHasConsent = true;
        smatchet::config_save::EnqueueTrackerConfig(edited);
        REQUIRE(WaitForWriteFailureNotice());
        expectedDomain = "queued";
    }
    SUBCASE("a queued snapshot without a consent decision failed too") {
        TrackerConfig edited;
        edited.TrackerType = "Jira";
        edited.Domain = "queued";
        smatchet::config_save::EnqueueTrackerConfig(edited);
        REQUIRE(WaitForWriteFailureNotice());
        expectedDomain = "queued";
    }

    bool stored = true;
    const TrackerConfig returned = ConfigManager::Update(
        [](TrackerConfig& cfg) {
            cfg.ApprovedLuaScripts = {{"C:/Scripts/a.lua", "sha"}};
            cfg.LuaScriptConsentInitialized = true;
            cfg.LuaScriptConsentEnforced = false;
            cfg.ReadOnlyMode = true;
        },
        &stored);
    REQUIRE_FALSE(stored);
    const auto onlyTheSnapshotsApprovals = [snapshotHasConsent](const TrackerConfig& c) {
        const bool listOk = snapshotHasConsent ? (c.ApprovedLuaScripts.size() == 1u &&
                                                  c.ApprovedLuaScripts[0].Path == "C:/Scripts/own.lua")
                                               : c.ApprovedLuaScripts.empty();
        return listOk && c.LuaScriptConsentEnforced;
    };
    CHECK(onlyTheSnapshotsApprovals(returned));
    fault.Clear();

    // The rest of the change is retried as usual.
    REQUIRE(WaitForConfigOnDisk([expectedDomain]() {
        const TrackerConfig c = ConfigManager::Load();
        return c.ReadOnlyMode && c.Domain == expectedDomain;
    }));
    CHECK(onlyTheSnapshotsApprovals(ConfigManager::Load()));
    // Stored as not initialized, the next launch would approve every script present, the one whose
    // approval just failed included.
    CHECK(ConfigManager::Load().LuaScriptConsentInitialized);
}

TEST_CASE("after a failed consent change, whichever write lands next stores consent as initialized") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before"); // writes the consent keys, "not initialized", as the first launch's layout migration does
    const TrackerConfig uiImage = ConfigManager::Load();
    REQUIRE_FALSE(uiImage.LuaScriptConsentInitialized);
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();
    DataSyncFaultScope fault;

    bool stored = true;
    ConfigManager::Update(
        [](TrackerConfig& cfg) {
            cfg.ApprovedLuaScripts = {{"C:/Scripts/a.lua", "sha"}};
            cfg.LuaScriptConsentInitialized = true;
        },
        &stored);
    REQUIRE_FALSE(stored);

    SUBCASE("the worker's retry") { fault.Clear(); }
    SUBCASE("a newer UI snapshot that replaced the retry") {
        smatchet::config_save::EnqueueTrackerConfig(uiImage);
        fault.Clear();
    }
    SUBCASE("a UI save") {
        fault.Clear();
        ConfigManager::Save(uiImage);
    }
    SUBCASE("an update of another field") {
        fault.Clear();
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; });
    }
    SUBCASE("a raw key write") {
        fault.Clear();
        REQUIRE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["some_key"] = 1; }));
    }
    REQUIRE(WaitForConfigOnDisk([]() { return ConfigManager::Load().LuaScriptConsentInitialized; }));
    CHECK(ConfigManager::Load().ApprovedLuaScripts.empty());
}

TEST_CASE("a raw write that recreates a lost config file does not cost the next save its Lua approvals") {
    smatchet_tests::TestEnvGuard env;
    SeedDomain("before");
    bool stored = false;
    ConfigManager::Update(
        [](TrackerConfig& cfg) {
            cfg.ApprovedLuaScripts = {{"C:/Scripts/a.lua", "sha"}};
            cfg.LuaScriptConsentInitialized = true;
            cfg.LuaScriptConsentEnforced = false;
        },
        &stored);
    REQUIRE(stored);
    const TrackerConfig uiImage = ConfigManager::Load();

    REQUIRE(std::remove(ConfigManager::GetConfigPath().c_str()) == 0);
    REQUIRE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["some_key"] = 1; }));
    // No consent decision without the approvals that belong to it: if the app exits here, the next
    // launch seeds the existing scripts, as for any config file that was deleted.
    CHECK_FALSE(ConfigManager::Load().LuaScriptConsentInitialized);
    ConfigManager::Save(uiImage);

    const TrackerConfig after = ConfigManager::Load();
    CHECK(after.LuaScriptConsentInitialized);
    CHECK_FALSE(after.LuaScriptConsentEnforced);
    REQUIRE(after.ApprovedLuaScripts.size() == 1u);
    CHECK(after.ApprovedLuaScripts[0].Path == "C:/Scripts/a.lua");
}

TEST_CASE("after a failed consent change, a raw write to a lost config file stores no consent") {
    smatchet_tests::TestEnvGuard env; // no worker: nothing retries the failed change
    SeedDomain("before");
    TrackerConfig uiImage = ConfigManager::Load();
    uiImage.ApprovedLuaScripts = {{"C:/Scripts/a.lua", "sha"}};
    {
        DataSyncFaultScope fault;
        bool stored = true;
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.LuaScriptConsentInitialized = true; }, &stored);
        REQUIRE_FALSE(stored);
    }
    REQUIRE(std::remove(ConfigManager::GetConfigPath().c_str()) == 0);
    ConfigManager::InvalidateCache();

    REQUIRE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["some_key"] = 1; }));
    CHECK_FALSE(ConfigManager::Load().LuaScriptConsentInitialized);

    ConfigManager::Save(uiImage);
    const TrackerConfig after = ConfigManager::Load();
    CHECK(after.LuaScriptConsentInitialized);
    REQUIRE(after.ApprovedLuaScripts.size() == 1);
    CHECK(after.ApprovedLuaScripts[0].Path == "C:/Scripts/a.lua");
}

TEST_CASE("a consent change whose Update threw still settles consent with the next write") {
    smatchet_tests::TestEnvGuard env;
    SeedDomain("before");
    CHECK_THROWS(ConfigManager::Update([](TrackerConfig& cfg) {
        cfg.LuaScriptConsentInitialized = true;
        throw std::runtime_error("after the decision");
    }));
    REQUIRE_FALSE(ConfigManager::Load().LuaScriptConsentInitialized);

    bool clearInMutate = false;
    SUBCASE("an unrelated update") {}
    SUBCASE("an update that clears it") { clearInMutate = true; }
    const TrackerConfig written = ConfigManager::Update([clearInMutate](TrackerConfig& cfg) {
        cfg.ReadOnlyMode = true;
        if (clearInMutate) {
            cfg.LuaScriptConsentInitialized = false;
        }
    });
    CHECK(written.LuaScriptConsentInitialized); // the returned image is what was written
    CHECK(ConfigManager::Load().LuaScriptConsentInitialized);
}

TEST_CASE("an update that recreates a lost config file does not store consent as settled") {
    smatchet_tests::TestEnvGuard env;
    SeedDomain("before");
    const auto approve = []() {
        bool stored = false;
        ConfigManager::Update(
            [](TrackerConfig& cfg) {
                cfg.ApprovedLuaScripts = {{"C:/Scripts/a.lua", "sha"}};
                cfg.LuaScriptConsentInitialized = true;
            },
            &stored);
        return stored;
    };
    SUBCASE("after a consent change that was stored") {}
    SUBCASE("after a failed consent change that was stored later") {
        DataSyncFaultScope fault;
        REQUIRE_FALSE(approve());
    }
    REQUIRE(approve());
    SUBCASE("then an unrelated update failed") {
        DataSyncFaultScope fault;
        bool stored = true;
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; }, &stored);
        REQUIRE_FALSE(stored);
    }
    SUBCASE("then an unrelated update threw") {
        CHECK_THROWS(ConfigManager::Update([](TrackerConfig&) { throw std::runtime_error("unrelated"); }));
    }

    REQUIRE(std::remove(ConfigManager::GetConfigPath().c_str()) == 0);
    ConfigManager::InvalidateCache();
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; });

    // The approvals are gone with the file, so the next launch must seed the existing scripts again.
    CHECK(ConfigManager::Load().ReadOnlyMode);
    CHECK_FALSE(ConfigManager::Load().LuaScriptConsentInitialized);
}

TEST_CASE("a whole-image save never overrides consent keys in a file without an approval list") {
    smatchet_tests::TestEnvGuard env;
    SeedDomain("before");
    ConfigManager::Update([](TrackerConfig& cfg) {
        cfg.ApprovedLuaScripts = {{"C:/Scripts/revoked.lua", "sha"}};
        cfg.LuaScriptConsentInitialized = true;
        cfg.LuaScriptConsentEnforced = false;
    });
    const TrackerConfig staleUiImage = ConfigManager::Load();
    REQUIRE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) {
        j.erase("approved_lua_scripts");
        j["lua_script_consent_enforced"] = true;
    }));

    ConfigManager::Save(staleUiImage);

    const TrackerConfig after = ConfigManager::Load();
    CHECK(after.ApprovedLuaScripts.empty());
    CHECK(after.LuaScriptConsentEnforced);
    CHECK(after.LuaScriptConsentInitialized);
}

TEST_CASE("Load never leaves an image from before a write in the cache") {
    smatchet_tests::TestEnvGuard env;
    std::atomic<bool> stop{false};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&stop]() {
            while (!stop.load()) {
                (void)ConfigManager::Load();
            }
        });
    }
    int landed = 0;
    int stale = 0;
    for (int i = 0; i < 60; ++i) {
        const std::string domain = "write-" + std::to_string(i);
        bool stored = false;
        ConfigManager::Update([&domain](TrackerConfig& cfg) { cfg.Domain = domain; }, &stored);
        if (!stored) {
            continue; // under this load Windows sometimes refuses to replace the file; not what is tested
        }
        ++landed;
        // Long enough for a reader that began before the write to store what it read.
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
        stale += ConfigManager::Load().Domain == domain ? 0 : 1;
    }
    stop.store(true);
    for (std::thread& t : readers) {
        t.join();
    }
    CHECK(landed > 0);
    CHECK(stale == 0);
    (void)ConfigManager::TakeConfigWriteFailureNotice(); // a refused write above may have raised it
}

TEST_CASE("a Save or Update that throws still keeps the failed queued snapshot (#2641)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    TrackerConfig edited;
    edited.TrackerType = "Jira";
    edited.Domain = "queued";
    smatchet::config_save::EnqueueTrackerConfig(edited);
    REQUIRE(WaitForWriteFailureNotice());

    SUBCASE("Update") {
        // Its own work throws after it took the failed snapshot.
        CHECK_THROWS(ConfigManager::Update([](TrackerConfig&) { throw std::runtime_error("mutate failed"); }));
    }
    SUBCASE("Save") {
        // Its own image cannot be serialized: a value that is not valid UTF-8 fails the dump.
        TrackerConfig bad = edited;
        bad.MobileHomePage = std::string("\xff\xfe");
        CHECK_THROWS(ConfigManager::Save(bad));
    }
    fault.Clear();
    CHECK(WaitForConfigOnDisk([]() { return ConfigManager::Load().Domain == "queued"; }));
}

// --- #2661: the annotate and views slots -----------------------------------------------------------
namespace {

std::string AnnotateExeOnDisk() {
    ConfigManager::InvalidateCache();
    return ConfigManager::LoadAnnotateAnalysis().P4Executable;
}

AnnotateAnalysisConfig MakeAnnotate(const char* p4Exe) {
    AnnotateAnalysisConfig cfg;
    cfg.P4Executable = p4Exe;
    return cfg;
}

void SeedAnnotate(const char* p4Exe) {
    ConfigManager::SaveAnnotateAnalysis(MakeAnnotate(p4Exe));
    (void)ConfigManager::TakeConfigWriteFailureNotice();
}

PersistentViewsFile MakeViews(const char* viewId) {
    PersistentViewsFile file;
    file.Version = 2;
    ViewDefinition v;
    v.Id = viewId;
    v.Name = viewId;
    file.Backends["Jira"].ActiveViewId = viewId;
    file.Backends["Jira"].Views.push_back(v);
    return file;
}

std::string ActiveViewOnDisk() {
    const PersistentViewsFile f = ConfigManager::LoadPersistentViewsFromDisk();
    const auto it = f.Backends.find("Jira");
    return it == f.Backends.end() ? std::string() : it->second.ActiveViewId;
}

void SeedViews(const char* viewId) {
    SeedDomain("before"); // only a settings write ends a failure episode left open by an earlier case
    ConfigManager::SavePersistentViewsToDisk(MakeViews(viewId));
    (void)ConfigManager::TakeConfigWriteFailureNotice();
}

} // namespace

TEST_CASE("a failed annotate write raises the notice, keeps the file, and a later enqueue lands (#2661)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    SeedAnnotate("p4-before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    smatchet::config_save::EnqueueAnnotateConfig(MakeAnnotate("p4-first"));
    REQUIRE(WaitForWriteFailureNotice());
    CHECK(AnnotateExeOnDisk() == "p4-before");

    fault.Clear();
    smatchet::config_save::EnqueueAnnotateConfig(MakeAnnotate("p4-second"));
    CHECK(WaitForConfigOnDisk([]() { return AnnotateExeOnDisk() == "p4-second"; }));
    CHECK(DomainOnDisk() == "before"); // the other keys of the file are untouched
}

TEST_CASE("a failed views write raises the notice, keeps the file, and a later enqueue lands (#2661)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedViews("view-before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    smatchet::config_save::EnqueuePersistentViews(MakeViews("view-first"));
    REQUIRE(WaitForWriteFailureNotice());
    CHECK(ActiveViewOnDisk() == "view-before");

    fault.Clear();
    smatchet::config_save::EnqueuePersistentViews(MakeViews("view-second"));
    CHECK(WaitForConfigOnDisk([]() { return ActiveViewOnDisk() == "view-second"; }));
}

TEST_CASE("a failed annotate or views write is retried, not dropped (#2661)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedDomain("before");
    SeedAnnotate("p4-before");
    SeedViews("view-before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    smatchet::config_save::EnqueueAnnotateConfig(MakeAnnotate("p4-after"));
    smatchet::config_save::EnqueuePersistentViews(MakeViews("view-after"));
    REQUIRE(WaitForWriteFailureNotice());
    CHECK(AnnotateExeOnDisk() == "p4-before");
    CHECK(ActiveViewOnDisk() == "view-before");

    fault.Clear(); // no further enqueue: only the retry can write them
    CHECK(WaitForConfigOnDisk([]() { return AnnotateExeOnDisk() == "p4-after"; }));
    CHECK(WaitForConfigOnDisk([]() { return ActiveViewOnDisk() == "view-after"; }));
    CHECK(DomainOnDisk() == "before");
}

TEST_CASE("a newer annotate or views enqueue replaces the failed one waiting for its retry (#2661)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedAnnotate("p4-before");
    SeedViews("view-before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    smatchet::config_save::EnqueueAnnotateConfig(MakeAnnotate("p4-first"));
    smatchet::config_save::EnqueuePersistentViews(MakeViews("view-first"));
    REQUIRE(WaitForWriteFailureNotice());
    smatchet::config_save::EnqueueAnnotateConfig(MakeAnnotate("p4-second"));
    smatchet::config_save::EnqueuePersistentViews(MakeViews("view-second"));
    fault.Clear();

    CHECK(WaitForConfigOnDisk([]() { return AnnotateExeOnDisk() == "p4-second"; }));
    CHECK(WaitForConfigOnDisk([]() { return ActiveViewOnDisk() == "view-second"; }));
    // Past every retry deadline: nothing may write the first ones over the second.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK(AnnotateExeOnDisk() == "p4-second");
    CHECK(ActiveViewOnDisk() == "view-second");
}

TEST_CASE("a retried views write keeps a toolbar button saved while it waited (#2661)") {
    smatchet_tests::TestEnvGuard env;
    SeedViews("view-before");
    StopWorkerOnExit stopWorker;
    FastRetryScope restoreDefaultOnExit;
    // A backoff long enough to save the button between the failed write and its retry.
    smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(1500));
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    smatchet::config_save::EnqueuePersistentViews(MakeViews("view-after"));
    REQUIRE(WaitForWriteFailureNotice());
    fault.Clear();

    // The toolbar editor's tracker-scope save: straight to the file, bypassing the worker.
    PersistentViewsFile onDisk = ConfigManager::LoadPersistentViewsFromDisk();
    ToolbarButton btn;
    btn.CommandId = "view.refresh";
    onDisk.Backends["Jira"].ToolbarAppend.push_back(btn);
    REQUIRE(ConfigManager::SavePersistentViewsToDisk(onDisk));

    REQUIRE(WaitForConfigOnDisk([]() { return ActiveViewOnDisk() == "view-after"; }));
    const PersistentViewsFile reloaded = ConfigManager::LoadPersistentViewsFromDisk();
    REQUIRE(reloaded.Backends.at("Jira").ToolbarAppend.size() == 1);
    CHECK(reloaded.Backends.at("Jira").ToolbarAppend[0].CommandId == "view.refresh");
}

TEST_CASE("parked annotate and views snapshots are written by Stop(), not by a timer (#2661)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedAnnotate("p4-before");
    SeedViews("view-before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    {
        DataSyncFaultScope fault;
        smatchet::config_save::EnqueueAnnotateConfig(MakeAnnotate("p4-parked"));
        smatchet::config_save::EnqueuePersistentViews(MakeViews("view-parked"));
        REQUIRE(WaitForWriteFailureNotice());
        // First try + 3 retries at 20 / 80 / 320 ms: all spent well inside this wait, even under load.
        std::this_thread::sleep_for(std::chrono::milliseconds(2500));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(AnnotateExeOnDisk() == "p4-before");
    CHECK(ActiveViewOnDisk() == "view-before");
    smatchet::config_save::Stop();
    CHECK(AnnotateExeOnDisk() == "p4-parked");
    CHECK(ActiveViewOnDisk() == "view-parked");
}

TEST_CASE("Stop() returns while annotate and views writes still fail, and drops them (#2661)") {
    smatchet_tests::TestEnvGuard env;
    FastRetryScope fastRetry;
    SeedAnnotate("p4-before");
    SeedViews("view-before");
    StopWorkerOnExit stopWorker;
    smatchet::config_save::Start();

    DataSyncFaultScope fault;
    smatchet::config_save::EnqueueAnnotateConfig(MakeAnnotate("p4-never"));
    smatchet::config_save::EnqueuePersistentViews(MakeViews("view-never"));
    REQUIRE(WaitForWriteFailureNotice());

    const auto stopStart = std::chrono::steady_clock::now();
    smatchet::config_save::Stop();
    // Under the 2 s intake cap: a hand-back that refilled a slot would hold Stop() open until the cap.
    CHECK(std::chrono::steady_clock::now() - stopStart < std::chrono::milliseconds(1500));

    fault.Clear();
    smatchet::config_save::Start(); // the slots were left empty: nothing old to write
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(AnnotateExeOnDisk() == "p4-before");
    CHECK(ActiveViewOnDisk() == "view-before");
}

TEST_CASE("SaveAnnotateAnalysis and SavePersistentViewsToDisk report whether the write landed (#2661)") {
    smatchet_tests::TestEnvGuard env;
    CHECK(ConfigManager::SaveAnnotateAnalysis(MakeAnnotate("p4-ok")));
    CHECK(ConfigManager::SavePersistentViewsToDisk(MakeViews("view-ok")));
    DataSyncFaultScope fault;
    CHECK_FALSE(ConfigManager::SaveAnnotateAnalysis(MakeAnnotate("p4-bad")));
    CHECK_FALSE(ConfigManager::SavePersistentViewsToDisk(MakeViews("view-bad")));
}
