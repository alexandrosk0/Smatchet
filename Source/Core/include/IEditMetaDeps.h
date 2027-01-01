#pragma once

// IEditMetaDeps — narrow interface bundle exposing every AppController-side dependency that
// EditMetaCacheService reaches into while loading / pruning / warming per-issue + per-issue-type
// tracker edit metadata. Mirrors the ITicketSyncDeps / IOfflineQueueDeps template: AppController
// constructs `GridContextDepsAdapter` (which implements this interface alongside the two existing
// ones) and hands it to `EditMetaCacheService`. The service holds an `IEditMetaDeps&` reference
// and never touches AppController internals directly.
// Lifetime contract mirrors `ITicketSyncDeps`: the implementer (GridContextDepsAdapter) is owned
// by AppController and outlives the EditMetaCacheService. Background warm workers launched via
// `LaunchBackgroundTask` join inside `BackgroundTaskPool::JoinAll` (called by
// ~AppController) before the adapter is destroyed.
// Test fixtures implement this interface directly (see tests/support/FakeEditMetaDeps.h) so unit
// tests can exercise EditMetaCacheService without constructing an AppController.

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "CachedTicketTypes.h"       // for CachedTicket (in the shared_ptr<vector<CachedTicket>> return)
#include "Types/ConnectivityTypes.h" // TrackerConnectivityState

class ITrackerBackend;
class ILookupCache;
struct TrackerField;

class IEditMetaDeps {
  public:
    virtual ~IEditMetaDeps() = default;

    /// Latched backend handle (aliasing shared_ptr onto the atomic_load'ed per-context backend) —
    /// off-thread warm workers capture this so a live backend swap / context retirement can never
    /// dangle the backend mid-fetch (ADR-0012). Returns null when no backend is active.
    virtual std::shared_ptr<ITrackerBackend> BackendShared() const = 0;

    /// Spawn `task` on a tracked background thread (never detached) — joined in
    /// `BackgroundTaskPool::JoinAll` before destruction. Same signature as `IOfflineQueueDeps`; the one
    /// adapter override satisfies both. The task may be destroyed unrun (shutdown) or the call may
    /// throw: own any in-flight latch through a `LaunchClaim` (LaunchClaim.h).
    virtual void LaunchBackgroundTask(std::function<void()> task) = 0;

    /// True once shutdown has begun — warm workers poll this to bail out of long loops.
    virtual bool IsShuttingDown() const = 0;

    /// Published active-tickets snapshot — used by `PruneEditMetaCacheToActiveTickets`,
    /// `ResolveIssueTypeKeyForIssue`, and the warm-start representative scan.
    virtual std::shared_ptr<const std::vector<CachedTicket>> GetActiveTicketsSnapshot() const = 0;

    /// Published roster snapshot of EVERY live grid pane. The editmeta cache is process-wide while
    /// `GetActiveTicketsSnapshot()` answers for one pane, so `PruneEditMetaCacheToActiveTickets`
    /// must retain the union — pruning to a single pane evicts entries another pane's open editor
    /// is still using, and every such miss costs a fresh editmeta round-trip. Defaulted to the
    /// single-pane snapshot so the test fakes and any single-context implementation keep working.
    virtual std::vector<std::shared_ptr<const std::vector<CachedTicket>>> GetActiveTicketsSnapshotsAllPanes() const {
        std::vector<std::shared_ptr<const std::vector<CachedTicket>>> one;
        one.push_back(GetActiveTicketsSnapshot());
        return one;
    }

    /// Catalog lookup for a field id (avoids re-scanning); used by `CanEditFieldForIssue` to
    /// detect sprint fields. Returns null when the field is unknown. The handle keeps the field
    /// readable while it is held, even after the catalog is replaced.
    virtual std::shared_ptr<const TrackerField> FindFieldSnapshotById(const std::string& fieldId) const = 0;

    /// Arm the deferred live-tracker-backend success notify (a successful editmeta fetch counts
    /// as a reachable-backend signal). CONST — a distinct overload from the existing non-const
    /// `RequestDeferredLiveTrackerBackendSuccessNotify()` on the adapter; both are needed.
    virtual void RequestDeferredLiveTrackerBackendSuccessNotify() const = 0;

    /// Last connectivity probe result (Pillar 6 offline gating). Safe on any thread.
    virtual TrackerConnectivityState TrackerConnectivity() const = 0;

    /// Latched strong handle to the lookup cache (Pillar 6 offline-first reads); null before the cache exists.
    virtual std::shared_ptr<ILookupCache> LookupCacheShared() = 0;

    /// Backend namespace key for cache operations (multi-grid ADR-0018).
    virtual std::string CacheBackendKey() const = 0;

    /// The steady clock the lookup caches stamp live values with and compare ages against (`KeyedLookupCache`
    /// admission). Defaulted so production adapters need no override; test fakes substitute a controllable one.
    virtual std::chrono::steady_clock::time_point SteadyNow() const { return std::chrono::steady_clock::now(); }
};
