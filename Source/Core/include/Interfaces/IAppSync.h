#ifndef SMATCHET_INTERFACES_IAPP_SYNC_H
#define SMATCHET_INTERFACES_IAPP_SYNC_H

// Narrow facet for the backend-sync / local-cache-recovery surface — AppController fan-in
// (docs/plans/appcontroller-clusters-followup.md). AppController implements it; the sync.*
// command TU (Commands/Builtin/BuiltinCommands_Sync.cpp) depends on this instead of the full
// AppController.h. Rank-0 leaf (Interfaces/): TrackerConnectivityState comes from the rank-0
// Types/ConnectivityTypes.h and TrackerIssueFetchPack from the rank-0 Sync/SyncTypes.h (no
// back-edge); TrackerConfig / ViewsStore are pointer params, so a forward declaration suffices.
//
// Pillar-1 note: GetLastTrackerConnectivityState and GetLastTicketSyncWarning have per-frame
// callers (SmatchetGridHeaderUi / SmatchetStatusBarUi) but are already OUT-OF-LINE accessors on
// AppController, so virtualizing them costs at most one vtable lookup/frame — the same trade-off
// IAppTicketData::GetActiveTicketsSnapshot documents, not the inlined-hot-getter case the
// Pillar-1 exclusion protects. GetFieldCatalogError is header-inlined but its only callers are
// command TUs (never a draw loop), so its vtable slot is likewise off the hot path.

#include "OfflineFirstPure.h"                 // IsOfflineState (rank-0)
#include "Persistence/LocalCacheStatusPure.h" // LocalCacheStatus (rank-0)
#include "SmatchetResult.h"                   // VoidResult (StartRecreateLocalCacheDatabase)
#include "Sync/CacheRecreateReportPure.h"     // CacheRecreateOutcome (rank-0)
#include "Sync/SyncMode.h"                    // SyncMode (rank-0)
#include "Sync/SyncSessionStats.h"            // SyncSessionStats (rank-0)
#include "Sync/SyncTypes.h"                   // TrackerIssueFetchPack (rank-0)
#include "Types/ConnectivityTypes.h"          // TrackerConnectivityState (rank-0)

#include <functional>
#include <string>

struct TrackerConfig; // pointer param — fwd-decl (concrete callers hold the full definition)
struct ViewsStore;    // pointer param — fwd-decl
namespace smatchet {
class LeftViewHistoryService;
}

class IAppSync {
  public:
    virtual ~IAppSync() = default;

    /// The history of issues that left a view; UI thread. Null where there is none (test fakes, before Initialize).
    virtual smatchet::LeftViewHistoryService* LeftViewHistory() { return nullptr; }

    virtual void SyncWithBackend(const TrackerConfig* configOverride = nullptr,
                                 const ViewsStore* viewsOverride = nullptr) = 0;
    /// SyncWithBackend with an explicit mode: `Delta` re-downloads only changed tickets, `Full` the whole view
    /// (`SyncWithBackend` itself means Delta). Non-pure; the default ignores the mode, so a facet fake that
    /// only counts syncs needs no stub.
    virtual void SyncWithBackendMode(const TrackerConfig* configOverride, const ViewsStore* viewsOverride,
                                     smatchet::sync::SyncMode mode) {
        (void)mode;
        SyncWithBackend(configOverride, viewsOverride);
    }
    /// UI thread. Wipes the local cache database and opens a fresh one on a worker, behind a "recreating" gate.
    /// What the gate covers, exactly: every pane's running sync is cancelled and joined off the UI thread, and a
    /// sync requested while the gate is up (a pane opened meanwhile, a views load that finished) is held back and
    /// runs when the recreate finishes, with its mode (Full stays Full). What it does NOT cover: the offline queues
    /// live in the cache database and are wiped with it (that is the purpose of the command), and from the moment
    /// the gate goes up (not only once the old database is withdrawn) an enqueue (field edit, action, create) fails
    /// at once, writing nothing, with a "being recreated, retry in a moment" message; it is never silently queued
    /// into the file about to be deleted. Other cache readers see no cache until the fresh one is published. Returns an
    /// error at once, with nothing changed, when it cannot start (no database path, shutting down, one already
    /// running). Otherwise `onDone` is called exactly once on the UI thread when the recreate has finished (never,
    /// if the application shuts down first), with whether the wipe happened: `Wiped` is true as soon as any cache
    /// file was deleted, so it can be true even when the recreate failed. On a failed recreate the focused pane and
    /// the queue snapshots are already refreshed, and the caller words the error with DescribeCacheRecreateOutcome.
    /// Follow-up sync: on success (`Ok`) the recreate itself starts one Full sync of the focused pane (configuration
    /// and views read from disk) before `onDone` runs; a sync the focused pane had requested during the recreate is
    /// folded into it (Full wins), so one session runs. `onDone` must NOT start a sync of its own: it would cancel
    /// that one. On a failed recreate no follow-up starts, but a sync the focused pane requested during the recreate
    /// is still replayed with its own mode. The gate is down again when `onDone` runs.
    virtual VoidResult
    StartRecreateLocalCacheDatabase(std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone) = 0;
    /// True from a successful StartRecreateLocalCacheDatabase until its `onDone` has run.
    virtual bool IsLocalCacheRecreating() const = 0;
    /// Absolute path of the local cache database, for display; the raw configured path when it
    /// cannot be resolved.
    virtual std::string GetResolvedLocalCacheDbPath() const = 0;
    /// The cache's state for the user: ready, or memory-only for this session after a failed open (with the reason),
    /// plus what a corrupt-file rebuild did. A copy; any thread. Non-pure: facet fakes report a default (Ready) status.
    /// UI thread: tries the cache's database file again after a session-only start (the Preferences "Retry"); a full
    /// sync follows on success. Non-pure: facet fakes report it unsupported.
    virtual VoidResult StartReopenLocalCache() { return VoidResult::Err("unsupported"); }
    /// UI thread: takes over the queued changes an older version left in its own cache file
    /// (`GetLocalCacheStatus().OlderQueues`), on a worker. They are sent like any other queued change afterwards, and
    /// the older version does not send them any more. Non-pure: facet fakes report it unsupported.
    virtual VoidResult StartTakeOverOlderQueues() { return VoidResult::Err("unsupported"); }
    /// UI thread: true from a successful StartTakeOverOlderQueues until its result has been published.
    virtual bool IsTakingOverOlderQueues() const { return false; }
    /// UI thread: repairs a cache file that reported corruption (`GetLocalCacheStatus().RepairSuggested`). Runs the
    /// recreate's worker and gate, but moves the damaged file aside (`<db>.corrupt-<ts>`) instead of deleting it and
    /// carries the offline queues over from the moved copy; a full sync follows on success. Refused while the cache is
    /// session-only, borrowed from an older location, still opening, recreating, or has reported no damage. `onDone`
    /// gets the outcome (`Repaired`, `RecoveredRows`, `IncompleteTables`). Non-pure: facet fakes report it unsupported.
    virtual VoidResult StartRepairLocalCacheDatabase(std::function<void(const smatchet::sync::CacheRecreateOutcome&)>) {
        return VoidResult::Err("unsupported");
    }
    virtual smatchet::persistence::LocalCacheStatus GetLocalCacheStatus() const {
        smatchet::persistence::LocalCacheStatus status;
        status.State = smatchet::persistence::LocalCacheState::Ready;
        return status;
    }
    virtual void RefreshLocalData() = 0;
    /// RefreshLocalData whose SQLite read runs on a background task: call on the UI thread, which
    /// resolves the focused context and latches its backend generation; the swap-in is generation
    /// gated. Non-pure; the default falls back to the synchronous refresh (facet fakes).
    virtual void RefreshLocalDataAsync() { RefreshLocalData(); }
    virtual TrackerIssueFetchPack FetchIssuesForActiveView(const TrackerConfig* configOverride = nullptr,
                                                           const ViewsStore* viewsOverride = nullptr) = 0;
    virtual TrackerConnectivityState GetLastTrackerConnectivityState() const = 0;
    /// Both texts are copies taken under their owner's lock: command handlers read them on a worker thread.
    virtual std::string GetLastTicketSyncWarning() const = 0;
    virtual std::string GetFieldCatalogError() const = 0;
    /// What the focused pane's most recently finished sync session cost (mode, bodies fetched,
    /// requests, bytes, fallback reason). `Valid` is false until a session has finished. Non-pure
    /// so facet fakes need no stub; AppController answers from the focused pane's TicketSyncService.
    virtual smatchet::sync::SyncSessionStats GetLastSyncSessionStats() const { return {}; }

    /// Pillar 6: true while the last probe says the tracker is unreachable. Non-virtual on purpose.
    bool IsTrackerOffline() const { return smatchet::offline::IsOfflineState(GetLastTrackerConnectivityState()); }
};

#endif // SMATCHET_INTERFACES_IAPP_SYNC_H
