#include "ConfigSaveWorker.h"

#include "Config/ConfigTempSweep.h"         // startup sweep of orphaned config temps
#include "Config/TrackerConfigSaveQueue.h"  // pending-snapshot take-one hook (#2191)
#include "Config/TrackerConfigSaveRepair.h" // persisted-field repair hooks (#2047)
#include "Logger.h"
// Pure `MergePersistentViewsToolbarAppend` (no ImGui, no UI state) — the views read-modify-write
// this worker took over from `Views::Save` must keep folding in out-of-band ToolbarAppend writes.
#include "Views.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace smatchet {
namespace config_save {
namespace {

// Stop() drain window: bounds how long we wait for *queued* (not-yet-started) writes before
// joining (mirrors SmatchetChatPersistWorker's stop budget). The subsequent join() still waits for
// an in-flight write to finish — by design: a tiny atomic temp-then-rename completes in ms, and
// joining (vs detaching) is the Pillar-3-safe choice, since a detached thread writing config as the
// process tears down would be a use-after-free risk against the ConfigManager statics. So we accept a
// bounded-in-practice (not hard-capped) join over a real shutdown-race. Config writes are tiny.
constexpr std::chrono::milliseconds kStopDrainBudget{250};

struct WorkerState {
    std::mutex mtx;
    std::condition_variable cv;
    std::thread thread;
    bool running = false;
    std::atomic<bool> shouldStop{false};

    // Coalescing slots: at most one pending snapshot per config-kind; latest wins.
    bool trackerDirty = false;
    TrackerConfig trackerPending;
    bool annotateDirty = false;
    AnnotateAnalysisConfig annotatePending;
    bool viewsDirty = false;
    PersistentViewsFile viewsPending;
    // Raw config-JSON keys, coalesced per key (latest value wins).
    std::map<std::string, nlohmann::json> rawKeysPending;
};

WorkerState& State() {
    static WorkerState s;
    return s;
}

bool HasPendingLocked(const WorkerState& s) {
    return s.trackerDirty || s.annotateDirty || s.viewsDirty || !s.rawKeysPending.empty();
}

void WriteConfigJsonKeys(const std::map<std::string, nlohmann::json>& keys) {
    ConfigManager::UpdateConfigJson([&keys](nlohmann::json& j) {
        for (const auto& kv : keys) {
            j[kv.first] = kv.second;
        }
    });
}

/// The `config_save_queue` take-one hook (#2191). Installed for the worker's whole lifetime and
/// called by `ConfigManager` with the config write lock HELD, so it only ever touches `s.mtx` —
/// never the other way round, which is what keeps the lock order (RMW -> slot) acyclic.
/// The worker deliberately does NOT empty the tracker slot itself. If it did, a snapshot could sit
/// in a worker local while a synchronous `ConfigManager::Save` ran to completion, and the worker's
/// later write of that older image would revert it — the exact race #2191 reports. Emptying the
/// slot only from inside the write lock makes "queued" and "written" the same instant.
bool TakePendingTracker(TrackerConfig& out) {
    auto& s = State();
    std::lock_guard<std::mutex> lk(s.mtx);
    if (!s.trackerDirty) {
        return false;
    }
    out = s.trackerPending;
    s.trackerPending = TrackerConfig();
    s.trackerDirty = false;
    return true;
}

/// The read-modify-write `Views::Save` used to run inline on the UI thread (#2026). Kept in one
/// place so the worker path and the worker-not-running fallback below cannot drift.
void WritePersistentViews(PersistentViewsFile disk) {
    // DR13a: re-read and fold in any out-of-band ToolbarAppend writes before rewriting the whole
    // file from the caller's snapshot, or the toolbar editor's tracker-scope buttons are reverted.
    const PersistentViewsFile fresh = ConfigManager::LoadPersistentViewsFromDisk();
    smatchet::views_merge::MergePersistentViewsToolbarAppend(disk, fresh);
    ConfigManager::SavePersistentViewsToDisk(disk);
}

// Snapshot whatever is dirty (under lock, clearing the dirty flags), then write outside the lock so
// file I/O never blocks an Enqueue. Both writes go through the atomic-RMW ConfigManager seam.
void DrainOnce(WorkerState& s) {
    bool doAnnotate = false;
    bool doViews = false;
    AnnotateAnalysisConfig acfg;
    PersistentViewsFile vfile;
    std::map<std::string, nlohmann::json> rawKeys;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        rawKeys.swap(s.rawKeysPending);
        if (s.annotateDirty) {
            doAnnotate = true;
            acfg = s.annotatePending;
            s.annotateDirty = false;
        }
        if (s.viewsDirty) {
            doViews = true;
            vfile = s.viewsPending;
            s.viewsDirty = false;
        }
    }
    // Tracker: ask the Config layer to drain the slot from inside its write lock (see
    // TakePendingTracker). Unconditional — cheap when the slot is already empty because a
    // synchronous save drained it, which is a normal outcome now, not a lost write.
    try {
        ConfigManager::FlushPendingTrackerSave();
    } catch (...) { // catch-all-ok: Save logs its own diagnostics; a worker-thread throw must not
                    // terminate the process.
    }
    if (doAnnotate) {
        try {
            ConfigManager::SaveAnnotateAnalysis(acfg);
        } catch (...) { // catch-all-ok: see above.
        }
    }
    if (doViews) {
        try {
            WritePersistentViews(vfile);
        } catch (...) { // catch-all-ok: see above.
        }
    }
    if (!rawKeys.empty()) {
        try {
            WriteConfigJsonKeys(rawKeys);
        } catch (const std::exception& ex) {
            // The batch is gone from the slot; a later enqueue of the same key writes it again.
            LOG_ERROR("config_save: writing %zu raw config key(s) failed, batch dropped: %s", rawKeys.size(),
                      ex.what());
        } catch (...) { // catch-all-ok: logged; a worker-thread throw must not terminate the process.
            LOG_ERROR("config_save: writing %zu raw config key(s) failed, batch dropped", rawKeys.size());
        }
    }
}

void SweepOrphanedConfigTemps() {
    /* PILLAR2_WORKER_ONLY */ // est-latency: ~1ms - one directory listing of the config folder, at worker start.
    try {
        (void)smatchet::config_temp_sweep::SweepConfigFolder();
    } catch (...) { // catch-all-ok: logged; a worker-thread throw must not terminate the process.
        LOG_WARN("config_save: the orphaned config temp sweep failed");
    }
}

void WorkerLoop() {
    auto& s = State();
    // Once per Start, before the first write: a crash can leave an owner-only copy of the config content (which can
    // hold secrets) in a temp sibling, and nothing else removes it. The grace age keeps another instance's live temp.
    SweepOrphanedConfigTemps();
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(s.mtx);
            s.cv.wait(lk, [&s]() { return s.shouldStop.load(std::memory_order_acquire) || HasPendingLocked(s); });
            if (s.shouldStop.load(std::memory_order_acquire) && !HasPendingLocked(s)) {
                return;
            }
        }
        DrainOnce(s);
    }
}

} // namespace

void Start() {
    auto& s = State();
    std::lock_guard<std::mutex> lk(s.mtx);
    if (s.running) {
        LOG_DEBUG("config_save: Start() ignored — worker already running");
        return;
    }
    s.shouldStop.store(false, std::memory_order_release);
    s.running = true;
    smatchet::config_save_queue::SetTakePendingHook(&TakePendingTracker);
    s.thread = std::thread(WorkerLoop);
}

void Stop() {
    auto& s = State();
    std::thread workerToJoin;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (!s.running) {
            return;
        }
        s.shouldStop.store(true, std::memory_order_release);
    }
    s.cv.notify_all();

    // Best-effort drain within budget. Poll-sleep rather than condvar-wait so the worker thread
    // retains exclusive control over the slots during drain.
    const auto deadline = std::chrono::steady_clock::now() + kStopDrainBudget;
    for (;;) {
        bool pending = false;
        {
            std::lock_guard<std::mutex> lk(s.mtx);
            pending = HasPendingLocked(s);
        }
        if (!pending || std::chrono::steady_clock::now() >= deadline) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (HasPendingLocked(s)) {
            LOG_WARN("config_save: drain budget exhausted; dropping pending config write(s)");
            s.trackerDirty = false;
            s.annotateDirty = false;
            s.viewsDirty = false;
            s.rawKeysPending.clear();
        }
        workerToJoin = std::move(s.thread);
        s.running = false;
    }
    s.cv.notify_all(); // wake the loop so it observes shouldStop && !pending and returns
    if (workerToJoin.joinable()) {
        workerToJoin.join();
    }
    // Uninstall last: while the thread was still joining, a concurrent ConfigManager::Save draining
    // the slot was the one thing that could still rescue a queued snapshot.
    smatchet::config_save_queue::SetTakePendingHook(nullptr);
}

void EnqueueTrackerConfig(const TrackerConfig& cfg) {
    auto& s = State();
    // Repair as the snapshot ENTERS the queue, not only at the ConfigManager::Save chokepoint that
    // the drain below eventually reaches. The slot can be filled inside a capture scenario's pin
    // window and drained after that scenario has unregistered its hook, at which point Save would
    // see an empty registry and happily persist the pinned (cleared) value (#2047).
    TrackerConfig outgoing = cfg;
    config_repair::ApplyTrackerConfigRepairs(outgoing);
    bool queued = false;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (s.running) {
            s.trackerPending = outgoing;
            s.trackerDirty = true;
            queued = true;
        }
    }
    if (queued) {
        s.cv.notify_one();
        return;
    }
    // Worker not running — save synchronously so the write is never lost. RMW-serialized, so safe
    // even if it races the worker on another path.
    try {
        ConfigManager::Save(outgoing);
    } catch (...) { // catch-all-ok: Save logs; never propagate from a fire-and-forget save.
    }
}

void EnqueueAnnotateConfig(const AnnotateAnalysisConfig& cfg) {
    auto& s = State();
    bool queued = false;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (s.running) {
            s.annotatePending = cfg;
            s.annotateDirty = true;
            queued = true;
        }
    }
    if (queued) {
        s.cv.notify_one();
        return;
    }
    try {
        ConfigManager::SaveAnnotateAnalysis(cfg);
    } catch (...) { // catch-all-ok: see above.
    }
}

void EnqueuePersistentViews(const PersistentViewsFile& disk) {
    auto& s = State();
    bool queued = false;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (s.running) {
            s.viewsPending = disk;
            s.viewsDirty = true;
            queued = true;
        }
    }
    if (queued) {
        s.cv.notify_one();
        return;
    }
    // Worker not running (tests / CLI / pre-init / post-shutdown) — do the read-modify-write on
    // the caller so the views write is never lost.
    try {
        WritePersistentViews(disk);
    } catch (...) { // catch-all-ok: see above.
    }
}

void EnqueueConfigJsonKey(const std::string& key, const nlohmann::json& value) {
    auto& s = State();
    bool queued = false;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (s.running) {
            s.rawKeysPending[key] = value;
            queued = true;
        }
    }
    if (queued) {
        s.cv.notify_one();
        return;
    }
    try {
        std::map<std::string, nlohmann::json> one;
        one[key] = value;
        WriteConfigJsonKeys(one);
    } catch (...) { // catch-all-ok: see above.
    }
}

} // namespace config_save
} // namespace smatchet
