#include "ConfigSaveWorker.h"

#include "Config/ConfigFileWait.h"
#include "Config/SavedViewsSession.h"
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
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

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

// How long all writes of one pass together wait for another instance that uses the files. The last pass at a stop waits
// longer: what it cannot write is lost.
constexpr std::chrono::milliseconds kPassFileWait{2000};
constexpr std::chrono::milliseconds kLastPassFileWait{5000};

// #2641 / #2661 retry policy for a failed write. A snapshot (tracker, annotate or views) or raw-key
// batch whose write failed goes back into its slot (unless something newer was enqueued meanwhile: latest
// wins) and is retried after a backoff of base, 4 x base, 16 x base. A new enqueue of any kind is
// written at once and takes whatever is waiting with it, unless a write of another slot is failing at
// that moment: the deadline is shared, so the new change then waits for that slot's retry. A pass that also writes raw
// keys folds a waiting tracker snapshot into that write, so a failing disk can spend two attempts per pass. After
// kMaxWriteRetries failed retries the content is PARKED: kept in the slot, no longer retried on a
// timer. Parked content is still written by the next pass (an enqueue of any kind) and by the last pass
// at Stop; a synchronous settings save also writes a parked tracker snapshot (it drains that slot first). The UI shows
// the failure through the ConfigManager write-failure notice, so it is never log-only.
constexpr int kMaxWriteRetries = 3;
constexpr std::chrono::milliseconds kDefaultRetryBaseDelay{1000};
std::atomic<long long> g_retryBaseDelayMs{kDefaultRetryBaseDelay.count()};

std::chrono::milliseconds RetryDelayForAttempt(int attempt) {
    long long ms = g_retryBaseDelayMs.load(std::memory_order_relaxed);
    for (int i = 1; i < attempt; ++i) {
        ms *= 4;
    }
    return std::chrono::milliseconds(ms);
}

// A coalescing slot for one config-kind the worker takes and writes itself: at most one pending
// snapshot, latest wins. `attempts` counts failed writes of what is in the slot; an enqueue resets it.
template <class Snapshot> struct SnapshotSlot {
    bool dirty = false;
    bool parked = false;
    int attempts = 0;
    Snapshot pending;
};

struct ToolbarEdit {
    std::vector<ToolbarButton> Buttons;
    std::uint64_t Revision = 0;
};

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
    // Set by the worker, under mtx, when a pass that began after Stop() starts: a write that fails from then on is not
    // kept for another try. One that fails in the pass before it is.
    bool lastPass = false;
    // Set by the worker, under mtx, as it exits; reset by Start(). exitCv is notified then and when a
    // Stop() finishes. The worker keeps `cv` to itself.
    bool workerExited = false;
    std::condition_variable exitCv;
    std::thread::id workerId;
    int fallbackWaiters = 0; // callers blocked in WaitForStoppingWorkerToExit (test seam)

    // Coalescing slots: at most one pending snapshot per config-kind; latest wins. The tracker slot is
    // not a SnapshotSlot: only the Config layer may empty it, under its write lock (TakePendingTracker).
    bool trackerDirty = false;
    TrackerConfig trackerPending;
    SnapshotSlot<AnnotateAnalysisConfig> annotate;
    SnapshotSlot<PersistentViewsFile> views;
    SnapshotSlot<PersistentPanesFile> panes;
    // The toolbar editor's buttons per backend. Unlike the slots above an entry stays until it is written, so that
    // PendingToolbarAppend always knows what the file will hold.
    std::map<std::string, ToolbarEdit> toolbar;
    std::uint64_t toolbarRevision = 0;
    int toolbarAttempts = 0;
    bool toolbarParked = false;
    // Raw config-JSON keys, coalesced per key (latest value wins).
    std::map<std::string, nlohmann::json> rawKeysPending;

    // Retry state for #2641, per the policy note at the top of this file. Attempts count failed writes of
    // what is in the slot; an enqueue of that kind resets them. `retryNotBefore` holds every write back after a
    // failure.
    int trackerRetryAttempts = 0;
    bool trackerParked = false;
    int rawRetryAttempts = 0;
    bool rawParked = false;
    std::chrono::steady_clock::time_point retryNotBefore{};
};

WorkerState& State() {
    static WorkerState s;
    return s;
}

bool HasPendingLocked(const WorkerState& s) {
    return s.trackerDirty || s.annotate.dirty || s.views.dirty || s.panes.dirty || !s.toolbar.empty() ||
           !s.rawKeysPending.empty();
}

// Pending work the loop should wake for: a parked slot waits for the next enqueue, save or Stop().
bool HasWorkLocked(const WorkerState& s) {
    return (s.trackerDirty && !s.trackerParked) || (s.annotate.dirty && !s.annotate.parked) ||
           (s.views.dirty && !s.views.parked) || (s.panes.dirty && !s.panes.parked) ||
           (!s.toolbar.empty() && !s.toolbarParked) || (!s.rawKeysPending.empty() && !s.rawParked);
}

void ResetRetryStateLocked(WorkerState& s) {
    s.trackerRetryAttempts = 0;
    s.trackerParked = false;
    s.rawRetryAttempts = 0;
    s.rawParked = false;
    s.annotate.attempts = 0;
    s.annotate.parked = false;
    s.views.attempts = 0;
    s.views.parked = false;
    s.panes.attempts = 0;
    s.panes.parked = false;
    s.toolbarAttempts = 0;
    s.toolbarParked = false;
    s.lastPass = false;
    s.retryNotBefore = std::chrono::steady_clock::time_point();
}

// One more failed write of a slot's content: schedule the retry, or park it once retries are spent.
// Returns true when it parked. Caller holds s.mtx.
bool NoteFailedAttemptLocked(WorkerState& s, int& attempts, bool& parked) {
    ++attempts;
    if (attempts > kMaxWriteRetries) {
        parked = true;
        return true;
    }
    s.retryNotBefore = std::chrono::steady_clock::now() + RetryDelayForAttempt(attempts);
    return false;
}

bool WriteConfigJsonKeys(const std::map<std::string, nlohmann::json>& keys) {
    return ConfigManager::UpdateConfigJson([&keys](nlohmann::json& j) {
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
    s.trackerParked = false; // the attempt count stays: a failed write hands it back (RequeueFailedTracker)
    return true;
}

/// Whether the worker still makes a pass after this one, so that a failed write can go back into its slot. Not the same
/// as `running`: Stop() closes the intake while a pass that began before it may still be waiting for a file.
bool WillTryAgainLocked(const WorkerState& s) { return !s.lastPass && (s.running || (s.stopping && !s.workerExited)); }

/// The `config_save_queue` requeue hook (#2641): the Config layer hands back a snapshot whose write
/// failed, with the config write lock HELD, so this too only touches `s.mtx`. Putting it back in the
/// slot inside that same critical section is what keeps #2191 closed: to every other writer the
/// snapshot simply never left the queue, so the next one drains it before writing its own image.
void RequeueFailedTracker(const TrackerConfig& failed, bool newChange) {
    auto& s = State();
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (!WillTryAgainLocked(s)) {
            LOG_ERROR("config_save: a settings change could not be written and the save worker is stopping; the "
                      "change is lost");
            return;
        }
        if (s.trackerDirty) {
            // A newer snapshot of the same live config arrived meanwhile: it carries this change too.
            LOG_WARN("config_save: a settings write failed; a newer queued snapshot replaces it");
            return;
        }
        s.trackerPending = failed;
        s.trackerDirty = true;
        if (newChange) {
            s.trackerRetryAttempts = 0; // it carries a change the earlier attempts never tried to write
        }
        if (NoteFailedAttemptLocked(s, s.trackerRetryAttempts, s.trackerParked)) {
            LOG_ERROR("config_save: settings still not written after %d retries; the change is kept and written by "
                      "the next save or at exit",
                      kMaxWriteRetries);
        } else {
            LOG_WARN("config_save: a settings write failed; retry %d of %d in %lld ms", s.trackerRetryAttempts,
                     kMaxWriteRetries, static_cast<long long>(RetryDelayForAttempt(s.trackerRetryAttempts).count()));
        }
    }
    s.cv.notify_one(); // a caller other than the worker: let the loop re-arm its retry deadline
}

/// The `config_save_queue` replace hook: `newer` could not be written while another instance used the file.
bool ReplacePendingTracker(const TrackerConfig& newer) {
    auto& s = State();
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (!WillTryAgainLocked(s)) {
            return false;
        }
        s.trackerPending = newer;
        s.trackerDirty = true;
        s.trackerRetryAttempts = 0;
        s.trackerParked = false;
    }
    s.cv.notify_one();
    return true;
}

/// The `config_save_queue` patch hook, called with the config write lock HELD: so this too only touches `s.mtx`.
void PatchPendingTracker(const std::function<void(TrackerConfig&)>& patch) {
    auto& s = State();
    std::lock_guard<std::mutex> lk(s.mtx);
    if (s.trackerDirty) {
        patch(s.trackerPending);
    }
}

/// A raw-key batch whose write failed goes back into the slot, key by key, unless a newer value of
/// that key was enqueued meanwhile (latest wins). Raw keys are merged into the file, never written as
/// a whole image, so there is no ordering hazard to guard here.
void RequeueFailedRawKeys(WorkerState& s, std::map<std::string, nlohmann::json>& batch) {
    std::lock_guard<std::mutex> lk(s.mtx);
    if (s.lastPass) {
        LOG_ERROR("config_save: %zu raw config key(s) could not be written and the save worker is stopping; "
                  "they are lost",
                  batch.size());
        return;
    }
    for (auto& kv : batch) {
        // emplace keeps a newer value already queued for the same key.
        s.rawKeysPending.emplace(kv.first, std::move(kv.second));
    }
    if (NoteFailedAttemptLocked(s, s.rawRetryAttempts, s.rawParked)) {
        LOG_ERROR("config_save: raw config key(s) still not written after %d retries; kept for the next write or "
                  "exit",
                  kMaxWriteRetries);
    } else {
        LOG_WARN("config_save: writing %zu raw config key(s) failed; retry %d of %d in %lld ms", batch.size(),
                 s.rawRetryAttempts, kMaxWriteRetries,
                 static_cast<long long>(RetryDelayForAttempt(s.rawRetryAttempts).count()));
    }
}

/// True the first time views from the unreadable file `path` are refused in this process. They are refused every time
/// (#2898), and a view switch saves too: a notice for each would repeat what the user was already told.
bool FirstRefusalOf(const std::string& path) {
    static std::mutex mutex;
    static std::set<std::string> refused;
    std::lock_guard<std::mutex> lock(mutex);
    return refused.insert(path).second;
}

/// The read-modify-write `Views::Save` used to run inline on the UI thread (#2026). Kept in one
/// place so the worker path and the worker-not-running fallback below cannot drift.
/// The caller's snapshot stays as it was enqueued: each retry after a failed write re-reads
/// the file and folds in the ToolbarAppend it holds then. False when the write failed and a retry may succeed.
bool WritePersistentViews(const PersistentViewsFile& queued) {
    if (queued.FromUnreadableFile) {
        if (FirstRefusalOf(ConfigManager::GetViewsPath())) {
            // Refused like any image of defaults, which logs it and raises the notice.
            (void)ConfigManager::UpdatePersistentViews([](PersistentViewsFile& stored) {
                stored.FromUnreadableFile = true;
                return true;
            });
        }
        return true; // a retry would be refused as well
    }
    // DR13a: re-read and fold in any out-of-band ToolbarAppend writes before rewriting the whole
    // file from the caller's snapshot, or the toolbar editor's tracker-scope buttons are reverted.
    // Without that re-read the toolbar buttons in the file are unknown: it fails now and is tried again later (#2898).
    static std::mutex writerMutex; // after Stop() the callers save on their own threads
    std::lock_guard<std::mutex> lock(writerMutex);
    const ConfigManager::ViewsUpdate outcome =
        ConfigManager::UpdatePersistentViews([&queued](PersistentViewsFile& stored) {
            PersistentViewsFile next = queued.Session != nullptr ? queued.Session->Merge(queued, stored) : queued;
            smatchet::views_merge::MergePersistentViewsToolbarAppend(next, stored);
            stored = std::move(next);
            return true;
        });
    if (outcome == ConfigManager::ViewsUpdate::Failed) {
        return false;
    }
    if (queued.Session != nullptr) {
        queued.Session->NoteStored(queued);
    }
    return true;
}

bool WriteToolbarEdits(const std::map<std::string, ToolbarEdit>& edits) {
    return ConfigManager::UpdatePersistentViews([&edits](PersistentViewsFile& stored) {
               for (const auto& kv : edits) {
                   stored.Backends[kv.first].ToolbarAppend = kv.second.Buttons;
               }
               return true;
           }) != ConfigManager::ViewsUpdate::Failed;
}

/// After the views slot, so that a new backend's views are in the file before its buttons.
void DrainToolbarEdits(WorkerState& s) {
    std::map<std::string, ToolbarEdit> edits;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        edits = s.toolbar;
    }
    if (edits.empty()) {
        return;
    }
    bool ok = false;
    bool drop = false; // a throw is the content itself: a retry would fail the same way
    try {
        ok = WriteToolbarEdits(edits);
    } catch (const std::exception& ex) {
        LOG_ERROR("config_save: writing the toolbar buttons failed and the change is dropped: %s", ex.what());
        drop = true;
    } catch (...) { // catch-all-ok: logged; a worker-thread throw must not terminate the process.
        LOG_ERROR("config_save: writing the toolbar buttons failed and the change is dropped");
        drop = true;
    }
    std::lock_guard<std::mutex> lk(s.mtx);
    if (!ok && !drop && s.lastPass) {
        LOG_ERROR("config_save: the toolbar buttons could not be written and the save worker is stopping; the change "
                  "is lost");
        drop = true;
    }
    if (ok || drop) {
        for (const auto& kv : edits) {
            const auto it = s.toolbar.find(kv.first);
            if (it != s.toolbar.end() && it->second.Revision == kv.second.Revision) { // else edited again meanwhile
                s.toolbar.erase(it);
            }
        }
        s.toolbarAttempts = 0;
        s.toolbarParked = false;
    } else if (NoteFailedAttemptLocked(s, s.toolbarAttempts, s.toolbarParked)) {
        LOG_ERROR("config_save: the toolbar buttons still not written after %d retries; kept for the next write or "
                  "exit",
                  kMaxWriteRetries);
    } else {
        LOG_WARN("config_save: writing the toolbar buttons failed; retry %d of %d", s.toolbarAttempts,
                 kMaxWriteRetries);
    }
}

/// Put a snapshot in its slot as a new change: tried at once, with its own retry budget. Caller holds s.mtx.
template <class Snapshot> void FillSlotLocked(WorkerState& s, SnapshotSlot<Snapshot>& slot, const Snapshot& snapshot) {
    slot.pending = snapshot;
    slot.dirty = true;
    slot.attempts = 0;
    slot.parked = false;
    s.retryNotBefore = std::chrono::steady_clock::time_point(); // write it now, whatever backoff is running
}

/// Move a slot's snapshot out, parked or not. False when it is empty. The attempt count stays, for a
/// failed write that hands the snapshot back.
template <class Snapshot> bool TakeSlot(WorkerState& s, SnapshotSlot<Snapshot>& slot, Snapshot& out) {
    std::lock_guard<std::mutex> lk(s.mtx);
    if (!slot.dirty) {
        return false;
    }
    out = std::move(slot.pending);
    slot.pending = Snapshot();
    slot.dirty = false;
    slot.parked = false;
    return true;
}

/// A snapshot whose write failed goes back into its slot, unless a newer one was enqueued meanwhile
/// (it carries this change too). The worker is the only writer of these two kinds from a queue, and
/// each write is a read-modify-write, so there is no #2191 ordering hazard to guard here.
template <class Snapshot>
void RequeueFailedSnapshot(WorkerState& s, SnapshotSlot<Snapshot>& slot, Snapshot& failed, const char* what) {
    std::lock_guard<std::mutex> lk(s.mtx);
    if (slot.dirty) {
        LOG_WARN("config_save: writing the %s failed; a newer queued snapshot replaces it", what);
        return;
    }
    if (s.lastPass) {
        LOG_ERROR("config_save: the %s could not be written and the save worker is stopping; the change is lost", what);
        return;
    }
    slot.pending = std::move(failed);
    slot.dirty = true;
    if (NoteFailedAttemptLocked(s, slot.attempts, slot.parked)) {
        LOG_ERROR("config_save: the %s still not written after %d retries; kept for the next write or exit", what,
                  kMaxWriteRetries);
    } else {
        LOG_WARN("config_save: writing the %s failed; retry %d of %d in %lld ms", what, slot.attempts, kMaxWriteRetries,
                 static_cast<long long>(RetryDelayForAttempt(slot.attempts).count()));
    }
}

/// Write what a slot holds, outside the lock. `write` returns false when the disk refused it.
template <class Snapshot, class Write>
void DrainSlot(WorkerState& s, SnapshotSlot<Snapshot>& slot, const char* what, Write write) {
    Snapshot snapshot;
    if (!TakeSlot(s, slot, snapshot)) {
        return;
    }
    bool ok = false;
    try {
        ok = write(snapshot);
    } catch (const std::exception& ex) {
        // A throw is the snapshot itself (e.g. text that is not valid UTF-8 fails the dump), not the
        // disk: a retry would fail the same way.
        LOG_ERROR("config_save: writing the %s failed and the change is dropped: %s", what, ex.what());
        return;
    } catch (...) { // catch-all-ok: logged; a worker-thread throw must not terminate the process.
        LOG_ERROR("config_save: writing the %s failed and the change is dropped", what);
        return;
    }
    if (!ok) {
        RequeueFailedSnapshot(s, slot, snapshot, what);
    }
}

// Snapshot whatever is dirty (under lock, clearing the dirty flags), then write outside the lock so
// file I/O never blocks an Enqueue. Both writes go through the atomic-RMW ConfigManager seam.
void DrainOnce(WorkerState& s) {
    std::map<std::string, nlohmann::json> rawKeys;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        rawKeys.swap(s.rawKeysPending);
        s.rawParked = false;
    }
    // Tracker: ask the Config layer to drain the slot from inside its write lock (see
    // TakePendingTracker). Unconditional — cheap when the slot is already empty because a
    // synchronous save drained it, which is a normal outcome now, not a lost write. A failed write
    // comes back through RequeueFailedTracker before this returns (#2641).
    try {
        ConfigManager::FlushPendingTrackerSave();
    } catch (const std::exception& ex) {
        // A throw (the snapshot itself cannot be serialized) is not retried: it would fail the same way.
        LOG_ERROR("config_save: writing the queued settings snapshot failed and it is dropped: %s", ex.what());
    } catch (...) { // catch-all-ok: logged; a worker-thread throw must not terminate the process.
        LOG_ERROR("config_save: writing the queued settings snapshot failed and it is dropped");
    }
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (!s.trackerDirty) {
            s.trackerRetryAttempts = 0; // written (or taken by a synchronous save): the budget is spent on nothing
        }
    }
    DrainSlot(s, s.annotate, "annotate settings", [](const AnnotateAnalysisConfig& cfg) {
        const bool saved = ConfigManager::SaveAnnotateAnalysis(cfg);
        // Defaults from an unreadable config are refused every time (#2646): a retry would only repeat
        // the notice.
        return saved || cfg.FromUnreadableFile;
    });
    DrainSlot(s, s.views, "views file", [](const PersistentViewsFile& file) { return WritePersistentViews(file); });
    DrainToolbarEdits(s);
    DrainSlot(s, s.panes, "panes file", [](const PersistentPanesFile& file) {
        // Defaults from an unreadable file are refused every time (#2898): no retry.
        return ConfigManager::SavePanesToDisk(file) || file.FromUnreadableFile;
    });
    if (!rawKeys.empty()) {
        bool ok = false;
        try {
            ok = WriteConfigJsonKeys(rawKeys);
        } catch (const std::exception& ex) {
            // A throw is not a disk failure: it is the batch itself (e.g. a value that is not valid
            // UTF-8 makes the dump throw), so a retry would fail the same way and hold back every key
            // merged into it later. Dropped, as before #2641.
            LOG_ERROR("config_save: writing %zu raw config key(s) failed, batch dropped: %s", rawKeys.size(),
                      ex.what());
            return;
        } catch (...) { // catch-all-ok: logged; a worker-thread throw must not terminate the process.
            LOG_ERROR("config_save: writing %zu raw config key(s) failed, batch dropped", rawKeys.size());
            return;
        }
        if (ok) {
            std::lock_guard<std::mutex> lk(s.mtx);
            s.rawRetryAttempts = 0;
        } else {
            RequeueFailedRawKeys(s, rawKeys); // #2641: a failed write (disk, lock) keeps the batch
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
    std::chrono::steady_clock::time_point stopDeadline{};
    for (;;) {
        bool lastPass = false;
        {
            std::unique_lock<std::mutex> lk(s.mtx);
            for (;;) {
                if (s.shouldStop.load(std::memory_order_acquire)) {
                    if (!HasPendingLocked(s)) {
                        // Close the intake under the same lock as this check: an Enqueue* after it saves on
                        // its caller instead of filling a slot that nothing would drain.
                        s.running = false;
                        s.workerExited = true;
                        s.exitCv.notify_all();
                        return;
                    }
                    // The last pass writes parked content too and ignores the retry backoff.
                    lastPass = true;
                    s.lastPass = true;
                    break;
                }
                if (!HasWorkLocked(s)) {
                    s.cv.wait(lk);
                    continue;
                }
                if (std::chrono::steady_clock::now() >= s.retryNotBefore) {
                    break;
                }
                // Backoff after a failed write (#2641); an enqueue or Stop() notifies, the loop re-checks.
                s.cv.wait_until(lk, s.retryNotBefore);
            }
        }
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        if (lastPass && stopDeadline == std::chrono::steady_clock::time_point()) {
            stopDeadline = now + kLastPassFileWait; // one for the whole stop, however many passes it takes
        }
        const config_file_wait::ScopedDeadline wait(lastPass ? stopDeadline : now + kPassFileWait);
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
    ResetRetryStateLocked(s);
    s.workerExited = false;
    smatchet::config_save_queue::SetTakePendingHook(&TakePendingTracker);
    smatchet::config_save_queue::SetRequeueFailedHook(&RequeueFailedTracker);
    smatchet::config_save_queue::SetReplacePendingHook(&ReplacePendingTracker);
    smatchet::config_save_queue::SetPatchPendingHook(&PatchPendingTracker);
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
    smatchet::config_save_queue::SetRequeueFailedHook(nullptr);
    smatchet::config_save_queue::SetReplacePendingHook(nullptr);
    smatchet::config_save_queue::SetPatchPendingHook(nullptr);
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        ResetRetryStateLocked(s);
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

void SetRetryBaseDelayForTest(std::chrono::milliseconds base) {
    g_retryBaseDelayMs.store(base.count() > 0 ? base.count() : kDefaultRetryBaseDelay.count(),
                             std::memory_order_relaxed);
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
            s.trackerRetryAttempts = 0; // a new snapshot: its own retry budget (#2641)
            s.trackerParked = false;
            s.retryNotBefore = std::chrono::steady_clock::time_point(); // a new change is tried now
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
            FillSlotLocked(s, s.annotate, cfg);
            queued = true;
        }
    }
    if (queued) {
        s.cv.notify_one();
        return;
    }
    WaitForStoppingWorkerToExit(s);
    try {
        (void)ConfigManager::SaveAnnotateAnalysis(cfg); // a failure raises the UI's write-failure notice
    } catch (...) {                                     // catch-all-ok: see above.
    }
}

void EnqueuePersistentViews(const PersistentViewsFile& disk) {
    auto& s = State();
    bool queued = false;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (s.running) {
            FillSlotLocked(s, s.views, disk);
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
        (void)WritePersistentViews(disk); // a failure raises the UI's write-failure notice
    } catch (...) {                       // catch-all-ok: see above.
    }
}

void EnqueueToolbarAppend(const std::string& backendKey, const std::vector<ToolbarButton>& buttons) {
    auto& s = State();
    bool queued = false;
    ToolbarEdit edit;
    edit.Buttons = buttons;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (s.running) {
            edit.Revision = ++s.toolbarRevision;
            s.toolbar[backendKey] = edit;
            s.toolbarAttempts = 0;
            s.toolbarParked = false;
            s.retryNotBefore = std::chrono::steady_clock::time_point();
            queued = true;
        }
    }
    if (queued) {
        s.cv.notify_one();
        return;
    }
    WaitForStoppingWorkerToExit(s);
    try {
        std::map<std::string, ToolbarEdit> one;
        one[backendKey] = std::move(edit);
        (void)WriteToolbarEdits(one); // a failure raises the UI's write-failure notice
    } catch (...) {                   // catch-all-ok: see above.
    }
}

bool PendingToolbarAppend(const std::string& backendKey, std::vector<ToolbarButton>& out) {
    auto& s = State();
    std::lock_guard<std::mutex> lk(s.mtx);
    const auto it = s.toolbar.find(backendKey);
    if (it == s.toolbar.end()) {
        return false;
    }
    out = it->second.Buttons;
    return true;
}

void EnqueuePersistentPanes(const PersistentPanesFile& disk) {
    auto& s = State();
    bool queued = false;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (s.running) {
            FillSlotLocked(s, s.panes, disk);
            queued = true;
        }
    }
    if (queued) {
        s.cv.notify_one();
        return;
    }
    WaitForStoppingWorkerToExit(s);
    try {
        (void)ConfigManager::SavePanesToDisk(disk); // a failure raises the UI's write-failure notice
    } catch (...) {                                 // catch-all-ok: see above.
    }
}

void EnqueueConfigJsonKey(const std::string& key, const nlohmann::json& value) {
    auto& s = State();
    bool queued = false;
    {
        std::lock_guard<std::mutex> lk(s.mtx);
        if (s.running) {
            s.rawKeysPending[key] = value;
            s.rawRetryAttempts = 0; // a new value: the batch gets a fresh retry budget (#2641)
            s.rawParked = false;
            s.retryNotBefore = std::chrono::steady_clock::time_point();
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
        (void)WriteConfigJsonKeys(one); // a failure raises the UI's write-failure notice (#2641)
    } catch (...) {                     // catch-all-ok: see above.
    }
}

} // namespace config_save
} // namespace smatchet
