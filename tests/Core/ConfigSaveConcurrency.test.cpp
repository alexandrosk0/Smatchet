// ConfigSaveConcurrency tests — the config-io-safe-coalesced-writes work.
//
// Item 1 (RMW atomicity): GetConfigRmwMutexRef serializes the whole
// LoadMergedConfigJson -> modify -> WriteConfigJson transaction across the two
// smatchet_config.json writers (Save / SaveAnnotateAnalysis), so concurrent writers
// can't tear the file or deadlock (the RMW mutex is distinct from the IO mutex that
// WriteConfigJson holds internally).
//
// Item 2 (coalescing worker): smatchet::config_save Start/Enqueue*/Stop runs writes on a
// single background thread, coalescing per kind; Stop() joins after a best-effort,
// budget-bounded drain, so a test that needs a queued write on disk waits for it first.
//
// Driven through TestEnvGuard which redirects ConfigManager at a private temp config dir.

#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "Config/TrackerConfigSaveQueue.h"
#include "Config/TrackerConfigSaveRepair.h"
#include "FileIo.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
// Stop()'s drain is best-effort: it waits at most kStopDrainBudget (ConfigSaveWorker.cpp), counted
// from Stop() entry and including a write already in flight, then drops what is still queued. A
// test that needs a queued write on disk waits for it here instead of relying on Stop().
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
    constexpr int kThreads = 12;
    auto hammer = [kThreads]() {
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

    // Wait for the worker to land both writes: Stop()'s drain is bounded, and under coverage
    // instrumentation one tracker write can outlast the whole budget.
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
    // Wait for the keys on disk before Stop(): its drain is bounded and drops what is still queued.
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

    // Wait for the worker to write the views file before Stop(): its drain is bounded and drops what
    // is still queued.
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
    const TrackerConfig written = ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; });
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
    const TrackerConfig same = ConfigManager::Update(nullptr);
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

// Forces every Durable write to fail while alive; restores normal writes on every way out.
struct DataSyncFaultScope {
    DataSyncFaultScope() { smatchet::fileio::SetDataSyncFaultForTest(smatchet::fileio::DataSyncFaultForTest::IoError); }
    DataSyncFaultScope(const DataSyncFaultScope&) = delete;
    DataSyncFaultScope& operator=(const DataSyncFaultScope&) = delete;
    ~DataSyncFaultScope() { Clear(); }
    void Clear() { smatchet::fileio::SetDataSyncFaultForTest(smatchet::fileio::DataSyncFaultForTest::None); }
};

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
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = true; }); // nothing queued; fails
        CHECK(ConfigManager::TakeConfigWriteFailureNotice());
        fault.Clear();
        CHECK(WaitForConfigOnDisk([]() {
            const TrackerConfig c = ConfigManager::Load();
            return c.ReadOnlyMode && c.Domain == "before";
        }));
    }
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
