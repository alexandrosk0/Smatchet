#ifndef SMATCHET_CONFIG_TRACKER_CONFIG_SAVE_QUEUE_H
#define SMATCHET_CONFIG_TRACKER_CONFIG_SAVE_QUEUE_H

#include <functional>

// The coalescing config-save worker's pending-`TrackerConfig` slot, exposed to the Config layer as
// a take-one hook (#2191).
//
// `ConfigManager::Save` is a WHOLE-IMAGE write: it re-reads the file and then rewrites every
// tracker key from the snapshot it was handed. Two writers holding different images therefore
// cannot be ordered by the read-modify-write mutex alone — it makes each write atomic, not
// correctly SEQUENCED. The losing interleaving was not narrow:
//
//   1. the UI enqueues snapshot S1, so the worker wakes and blocks on the RMW mutex
//   2. the UI then runs a synchronous `ConfigManager::Save(S2)` carrying a LATER change
//   3. the worker takes the lock the moment step 2 releases it and writes the stale S1,
//      silently reverting step 2 — visible to the user only on the next launch
//
// The fix is to give the queued snapshot exactly one place it can be written from: INSIDE the RMW
// critical section, immediately before the caller's own image. `ConfigManager::Save` (and
// `ConfigManager::Update`) drain the slot first, so a queued snapshot is always written BEFORE any
// write that was issued after it — never after. The worker no longer removes the snapshot from the
// slot itself; it only asks the Config layer to flush, which is what closes the window where a
// snapshot in a worker local could still land out of order.
//
// The hook indirection keeps the include DAG pointing the right way: the worker layer depends on
// Config, never the reverse (same rationale as `TrackerConfigSaveRepair.h`), so only a forward
// declaration of `TrackerConfig` is needed here.
struct TrackerConfig;

namespace smatchet {
namespace config_save_queue {

/// Move the queued snapshot (if any) into `out` and CLEAR the slot; returns false when the slot is
/// empty. Called with the config read-modify-write lock HELD, so an implementation must not block
/// on anything but its own short slot mutex and must never call back into `ConfigManager`.
using TakePendingFn = bool (*)(TrackerConfig& out);

/// Install (non-null) or clear (null) the take-one hook. The config-save worker installs it while
/// running; with no hook — tests, CLI, pre-init, post-shutdown — `TakePending` reports "nothing
/// queued", which is exactly true because those paths save synchronously.
void SetTakePendingHook(TakePendingFn fn);

/// Take the queued snapshot through the installed hook. False when no hook is installed.
bool TakePending(TrackerConfig& out);

// A snapshot whose write FAILED (#2641). Taking it emptied the slot, so without this the change was
// gone: the UI had already cleared its dirty flag at enqueue. The Config layer hands the snapshot
// back through this hook, still holding the read-modify-write lock, which is what keeps #2191
// closed: the snapshot goes back to "queued" in the same critical section that took it, so no other
// writer can run in between and the next one drains it first, exactly as if it had never been taken.
//
// When a snapshot is handed back (the policy, ConfigManager_Save.cpp):
//   - the worker's own flush: the failed snapshot.
//   - `Save(S2)`: S2 is the newer whole image of the same live object, so a failed queued snapshot is
//     dropped when S2 lands, and S2 itself is handed back when S2's own write fails.
//   - `Update`: the failed snapshot with the update's mutation applied, so its later write carries
//     both; with nothing queued, its own image when its own write fails.
//     Exception: the Lua consent fields. A consent change whose Update failed is dropped, not
//     retried, and a retried whole image leaves those fields as the file has them. Only "initialized"
//     is still stored, by the next write that holds consent keys (NoteLuaConsentInitialized,
//     ConfigManager_Internal.h).
//   - `UpdateConfigJson`: writes the snapshot and its own keys as ONE image, and hands the snapshot
//     back only when that single write fails, so a retry can never revert a key it set.
//   - the secret migration: the failed snapshot.
// When another instance keeps the file locked (ConfigFileTransaction), nothing was taken from the slot. `Save` then
// queues its image instead (ReplacePending). `Update` applies its mutation to a queued snapshot; with none it only
// reports: its image was read while the other instance was at work, and written later it would undo that.
// Never handed back, and dropped when taken: an image loaded while the config file could not be read
// (`TrackerConfig::FromUnreadableFile`, #2646). It holds defaults, so no retry may write it.
// The worker keeps it only if no newer snapshot was enqueued meanwhile (latest wins), and retries it
// a bounded number of times (ConfigSaveWorker.cpp). `newChange` is true when the image carries a
// change the slot's snapshot did not (Save's own image, Update's mutation): it gets a fresh budget.
//
// Called with the config read-modify-write lock HELD: an implementation may take only its own short
// slot mutex and must never call back into `ConfigManager`.
using RequeueFailedFn = void (*)(const TrackerConfig& failed, bool newChange);

/// Install (non-null) or clear (null) the requeue hook; installed and cleared with the take hook.
void SetRequeueFailedHook(RequeueFailedFn fn);

/// Hand a snapshot whose write failed back to the worker. A no-op when no hook is installed (no
/// worker: the write was synchronous and the visible failure cue is all there is).
void RequeueFailed(const TrackerConfig& failed, bool newChange);

/// Queue `newer`, an image `Save` could not write because another instance was using the file, in place of whatever is
/// queued: it is the newest image of the live config. Unlike the hooks around it, called without the write lock, which
/// `Save` did not get. False when it was not taken: nobody would write it.
using ReplacePendingFn = bool (*)(const TrackerConfig& newer);

/// Install (non-null) or clear (null) the replace hook; installed and cleared with the take hook.
void SetReplacePendingHook(ReplacePendingFn fn);

/// Queue `newer` through the installed hook. False when no hook is installed.
bool ReplacePending(const TrackerConfig& newer);

/// Change the queued snapshot in place, if one is waiting. `ConfigManager::ApplyKeyWrite` uses it: the snapshot was
/// copied from the live config before that took the new value. Same locking rule as above; keep `patch` to plain field
/// assignment.
using PatchPendingFn = void (*)(const std::function<void(TrackerConfig&)>& patch);

/// Install (non-null) or clear (null) the patch hook; installed and cleared with the take hook.
void SetPatchPendingHook(PatchPendingFn fn);

/// Patch the queued snapshot through the installed hook. A no-op when no hook is installed or nothing is queued.
void PatchPending(const std::function<void(TrackerConfig&)>& patch);

} // namespace config_save_queue
} // namespace smatchet

#endif // SMATCHET_CONFIG_TRACKER_CONFIG_SAVE_QUEUE_H
