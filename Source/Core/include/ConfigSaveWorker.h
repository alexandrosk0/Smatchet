#ifndef SMATCHET_CONFIG_SAVE_WORKER_H
#define SMATCHET_CONFIG_SAVE_WORKER_H

#include "Config/ConfigManager.h" // TrackerConfig, AnnotateAnalysisConfig

#include <chrono>
#include <cstdint>
#include <string>

/// Single-thread coalescing config-save worker.
/// Replaces the per-save detached-thread shims (`ScheduleConfigSaveDetached` /
/// `ScheduleAnnotateConfigSaveDetached`) with one background thread that serializes + coalesces
/// config writes: the latest snapshot **per config-kind** wins (intermediate edits are dropped),
/// and each write goes through the atomic-RMW `ConfigManager::Save` / `SaveAnnotateAnalysis`
/// (serialized by `GetConfigRmwMutexRef`, so it can never lose-update against another writer).
/// Lifecycle: `Start()` once at `AppController` init; `Stop()` (write every queued snapshot, then
/// join; nothing is dropped) before the `ConfigManager` statics tear down at process exit. After
/// `Stop()`, `Enqueue*` falls back to a synchronous save so a write is never lost. No `MainThreadDispatcher` — config
/// saves carry no post-save UI callback (unlike `SmatchetChatPersistWorker`).
///
/// A failed write (#2641) is never dropped silently. A tracker snapshot or raw-key batch whose write
/// fails goes back into its slot (unless something newer was enqueued meanwhile: latest wins) and is
/// retried up to 3 times with a growing backoff (1 s, 4 s, 16 s); after that it stays queued, PARKED,
/// and the next enqueue, synchronous save or `Stop()` writes it. A write that fails once `Stop()` has
/// begun is logged and lost (never retried), so a failing disk cannot hold the shutdown open. A
/// raw-key batch whose write THREW (a bad value, not the disk) is dropped and logged. Any failed
/// write of the settings or views file also raises
/// `ConfigManager::TakeConfigWriteFailureNotice`, which the UI shows as a toast. The tracker hand-back
/// runs inside the config write lock (Config/TrackerConfigSaveQueue.h), so the retry can never land
/// after a newer write (#2191). Annotate and views snapshots are not retried yet (#2661): their
/// failure is shown, not kept.
namespace smatchet {
namespace config_save {

/// Start the worker. Idempotent — a second `Start()` while running is logged + ignored.
void Start();

/// Let the worker finish the write in flight and write every queued snapshot (latest per kind),
/// then join the thread. Nothing queued is dropped. The intake stays open while the slots drain,
/// so a concurrent `Enqueue*` still coalesces; it closes once the slots are empty (or after 2 s of
/// a caller that keeps enqueuing), leaving at most one more pass of at most one write per kind. A
/// stop slower than 250 ms is logged with `LOG_WARN`. Idempotent — safe when not running, and a
/// second `Stop()` while one is draining returns at once; `Start()` is refused until `Stop()`
/// returns. After return, `Enqueue*` save synchronously on the caller. A synchronous save made
/// while a `Stop()` is still in progress waits for the worker to exit, so it is written after
/// anything older the worker still holds.
void Stop();

/// Test seam: true from a Stop()'s entry until it has joined the worker.
bool StoppingForTest();

/// Test seam: how many `Enqueue*` callers are waiting for a stopping worker to exit before their
/// synchronous save.
int FallbackWaitersForTest();

/// Enqueue the latest `TrackerConfig` snapshot (coalesced; only the most recent is written when the
/// worker wakes). If the worker isn't running (tests / CLI / pre-init / post-shutdown), saves
/// synchronously on the caller so the write is never lost.
void EnqueueTrackerConfig(const TrackerConfig& cfg);

/// How many times `EnqueueTrackerConfig` has been called. A caller that changes one key in the file compares
/// it before and after to learn that a whole-config snapshot was queued meanwhile: the file alone does not
/// show that, because the snapshot may still be waiting or being written. Safe from any thread.
std::uint64_t TrackerConfigEnqueueCount();

/// Enqueue the latest `AnnotateAnalysisConfig` snapshot — see `EnqueueTrackerConfig`.
void EnqueueAnnotateConfig(const AnnotateAnalysisConfig& cfg);

/// Enqueue the latest whole-file `PersistentViewsFile` snapshot (`smatchet_views.json`) — the
/// third config-kind slot, added for #2026. The worker runs the same read-modify-write
/// `Views::Save` used to do inline on the UI thread (re-read, fold in out-of-band `ToolbarAppend`
/// writes via `smatchet::views_merge::MergePersistentViewsToolbarAppend`, write); moving that
/// re-read onto the worker is what clears the `LoadPersistentViewsFromDisk` + write violation
/// pair from the frame thread on every pane show/hide. Coalescing is safe: each snapshot is the
/// COMPLETE intended file image, so latest-wins loses nothing. Same not-running fallback as the
/// other kinds.
void EnqueuePersistentViews(const PersistentViewsFile& disk);

/// Enqueue one raw top-level key of the merged config JSON (a key TrackerConfig does not model,
/// e.g. a plugin's layout value). Keys coalesce per name, latest value wins; the worker writes them
/// through `ConfigManager::UpdateConfigJson`, so a frame-thread caller (a splitter drag) never waits
/// on the config write lock or the disk. Same not-running fallback as the other kinds.
void EnqueueConfigJsonKey(const std::string& key, const nlohmann::json& value);

/// Test-only: the base retry backoff after a failed write (default 1000 ms; later retries wait 4x and
/// 16x it). Pass 0 ms to restore the default. Production code never calls it.
void SetRetryBaseDelayForTest(std::chrono::milliseconds base);

// Persisted-field repair hooks (#2047) live in the Config layer, beside the writer they guard:
// see Config/TrackerConfigSaveRepair.h. `EnqueueTrackerConfig` applies them to the snapshot as it
// enters the coalescing slot, because that slot can be filled inside a scenario's pin window and
// drained after the owner has unregistered — by which point the `ConfigManager::Save` chokepoint
// would see no hooks left to apply.

} // namespace config_save
} // namespace smatchet

#endif // SMATCHET_CONFIG_SAVE_WORKER_H
