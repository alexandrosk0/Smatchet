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

// Stop() never drops a queued snapshot (#2529). It waits for the worker to empty the slots with the
// intake still OPEN, so a concurrent Enqueue* coalesces latest-wins into its slot instead of saving
// synchronously beside an older snapshot of the same kind that the worker would then write over it.
// Once the slots are empty it closes the intake (`running = false`, from then on Enqueue* saves on
// its caller) and joins, so what is left is the pass already in flight. The worker also closes the
// intake itself, under the same lock as its last empty-slots check, before it exits: an enqueue
// after that check can never land in a slot nobody will drain. A synchronous save made while a
// Stop() is in progress waits for the worker to exit first (WaitForStoppingWorkerToExit), so it is
// written after any older snapshot the worker still holds, never before it. The wait is bounded by work,
// not by a clock: at most the pass in flight plus one pass over the slots, one write per kind.
// kStopCloseIntakeAfter only stops a caller that keeps enqueuing from holding the intake open; it
// closes the intake and the worker still writes what is queued. Joining (never detaching) is the
// Pillar-3 choice: a detached thread writing config while the process tears down would race the
// ConfigManager statics. A stop slower than kStopSlowWarn is logged, so a slow disk, antivirus scan
// or DPAPI call at shutdown can be attributed.
constexpr std::chrono::milliseconds kStopSlowWarn{250};
constexpr std::chrono::milliseconds kStopCloseIntakeAfter{2000};

struct WorkerState {
    std::mutex mtx;
    std::condition_variable cv;
    std::thread thread;
    bool running = false;
    // True from Stop() entry until its join has finished and the take-pending hook is uninstalled.
    // Start() refuses while it is set: resetting shouldStop under a stopping worker would leave that
    // worker running (the join would never return), and Stop()'s trailing hook uninstall would
    // remove the new worker's hook.
    bool stopping = false;
    std::atomic<bool> shouldStop{false};
    // Set by the worker, under mtx, as it exits; reset by Start(). exitCv is notified then and when a
    // Stop() finishes. The worker keeps `cv` to itself.
    bool workerExited = false;
    std::condition_variable exitCv;
    std::thread::id workerId;
    int fallbackWaiters = 0; // callers blocked in WaitForStoppingWorkerToExit (test seam)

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
                // Close the intake under the same lock as this check: an Enqueue* after it saves on
                // its caller instead of filling a slot that nothing would drain.
                s.running = false;
                s.workerExited = true;
                s.exitCv.notify_all();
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
    if (s.stopping) {
        LOG_WARN("config_save: Start() ignored — the worker is still stopping");
        return;
    }
    s.shouldStop.store(false, std::memory_order_release);
    s.running = true;
    s.workerExited = false;
    smatchet::config_save_queue::SetTakePendingHook(&TakePendingTracker);
    s.thread = std::thread(WorkerLoop);
    s.workerId = s.thread.get_id();
}

bool StoppingForTest() {
    auto& s = State();
    std::lock_guard<std::mutex> lk(s.mtx);
    return s.stopping;
}

int FallbackWaitersForTest() {
    auto& s = State();
    std::lock_guard<std::mutex> lk(s.mtx);
    return s.fallbackWaiters;
}

void Stop() {
    auto& s = State();
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (!s.running || s.stopping) {
            return; // not running, or another Stop() is already draining
        }
        s.stopping = true;
        s.shouldStop.store(true, std::memory_order_release);
    }
    s.cv.notify_all();

    // Wait, intake open, until the worker has taken every slot (see kStopSlowWarn). Poll-sleep
    // rather than condvar-wait so the worker keeps the condvar to itself.
    const auto start = std::chrono::steady_clock::now();
    bool intakeClosedByCap = false;
    for (;;) {
        bool pending = false;
        {
            std::lock_guard<std::mutex> lk(s.mtx);
            pending = HasPendingLocked(s);
        }
        if (!pending) {
            break;
        }
        if (std::chrono::steady_clock::now() - start >= kStopCloseIntakeAfter) {
            intakeClosedByCap = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    std::thread workerToJoin;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        workerToJoin = std::move(s.thread);
        s.running = false; // close the intake; the worker writes anything still queued before it exits
    }
    s.cv.notify_all();
    if (workerToJoin.joinable()) {
        workerToJoin.join();
    }
    // Uninstall after the join: while the worker was finishing, a concurrent ConfigManager::Save had
    // to drain the tracker slot first, in order (#2191).
    smatchet::config_save_queue::SetTakePendingHook(nullptr);
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        s.stopping = false;
    }
    s.exitCv.notify_all();

    const long long waitedMs = static_cast<long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    if (waitedMs > kStopSlowWarn.count()) {
        LOG_WARN("config_save: shutdown waited %lld ms for queued config writes to finish%s", waitedMs,
                 intakeClosedByCap ? " (closed the intake early: a caller kept enqueuing)" : "");
    }
}

namespace {
// A synchronous fallback save made while a Stop() is in progress: the intake is closed but the worker
// may still be writing a snapshot it already took (the 2 s cap, or its last pass). Wait for it to
// exit so this newer write lands after that older one. Bounded by the worker's remaining work. The
// worker thread itself never waits here.
void WaitForStoppingWorkerToExit(WorkerState& s) {
    std::unique_lock<std::mutex> lk(s.mtx);
    if (std::this_thread::get_id() == s.workerId) {
        return;
    }
    // Keep the ++/-- pair around the wait together: no early return or timeout may sit between them.
    ++s.fallbackWaiters;
    s.exitCv.wait(lk, [&s]() { return !s.stopping || s.workerExited; });
    --s.fallbackWaiters;
}
} // namespace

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
    // Worker not running — save synchronously so the write is never lost, after a stopping worker's
    // last write (WaitForStoppingWorkerToExit).
    WaitForStoppingWorkerToExit(s);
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
    WaitForStoppingWorkerToExit(s);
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
    WaitForStoppingWorkerToExit(s);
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
    WaitForStoppingWorkerToExit(s);
    try {
        std::map<std::string, nlohmann::json> one;
        one[key] = value;
        WriteConfigJsonKeys(one);
    } catch (...) { // catch-all-ok: see above.
    }
}

} // namespace config_save
} // namespace smatchet
