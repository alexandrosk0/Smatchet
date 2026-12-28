#pragma once

// ITicketSyncDeps — interface bundle exposing every AppController-side dependency that
// TicketSyncService reaches into during streaming-sync, batch apply, and stale-deletion.
// Background: TicketSyncService was extracted from AppController via `friend` access during
// the item 11 migration (see TicketSyncService.h header comment). This interface removes the
// `friend` seam: AppController constructs `GridContextDepsAdapter` (which implements this
// interface alongside `IOfflineQueueDeps`) and hands it to `TicketSyncService`. The service no
// longer holds an `AppController&` reference and therefore no longer needs trusted-friendship
// access.
// Lifetime contract mirrors `IOfflineQueueDeps`: the implementer (GridContextDepsAdapter) is
// owned by AppController and outlives the TicketSyncService. The streaming-sync worker thread
// joins inside `TicketSyncService::CancelAndJoinActiveStreamingSync`, which `~AppController`
// invokes before the adapter is destroyed.
// Test fixtures implement this interface directly (see tests/support/FakeTicketSyncDeps.h) so
// unit tests can exercise TicketSyncService without constructing an AppController.

#include <chrono>
#include <functional>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

#include "CachedTicketTypes.h"     // for CachedTicket (in vector & shared_ptr returns)
#include "Sync/SyncSessionStats.h" // TrackerTrafficSample (per-session request/byte accounting)
#include "TimeNowPure.h"           // NowUnixSeconds (the default clock)

class ISyncCache;
struct TrackerConfig;

/// What one complete reload of a pane's view returned. The query and view are the ones the session itself ran:
/// the pane's other records of its query can lag behind a view switch or a focused sync.
struct ViewListingCompletion {
    const TrackerConfig* cfg = nullptr; ///< The session's config, valid for the call.
    std::string query;
    std::string viewId;
    std::string viewName;
    std::vector<std::string> listed;           ///< What the view's own query returned.
    std::unordered_set<std::string> stillHeld; ///< Everything the session kept, the hierarchy walk's rows included.
    std::vector<CachedTicket> droppedRows;     ///< Rows the session removed from the pane, as they last were.
};
class ITrackerBackend;
class ITrackerIssueReader;
class ITrackerConnectivity;
class ITrackerBackendFactory;
struct TrackerConfig;

class ITicketSyncDeps {
  public:
    /// Mirrors `AppController::TrackerConnectivityState`. Declared here so the deps interface
    /// does not pull AppController.h. The integer values must stay in lockstep with the
    /// AppController enum — `GridContextDepsAdapter::SetLastTrackerConnectivityState` casts
    /// between them. The corresponding doctest fixture exercises the same enum.
    enum class ConnectivityState {
        Unknown = 0,
        AuthenticatedReachable = 1,
        ReachableAuthOrConfigError = 2,
        TransportDown = 3,
        ServiceUnavailable = 4,
    };

    /// Severity of a user-facing sync notification. UI-free analogue of `ToastType` (the deps
    /// adapter maps it to a toast in the GUI build) so the interface does not pull `imgui.h`
    /// via `SmatchetToast.h`. Decouples TicketSyncService from the ImGui toast layer
    /// (debt 2026-06-07 — sync-imgui-coupling).
    enum class SyncNotifyLevel {
        Info,
        Success,
        Warning,
        Error,
    };

    virtual ~ITicketSyncDeps() = default;

    // ---- Cache + backend handles ------------------------------------------------------
    virtual ISyncCache* Cache() = 0;
    /// DR6 latched cache snapshot — strong handle over the same cache Cache() returns, so an
    /// off-thread caller holds it alive across its use while the UI thread swaps the cache in
    /// StartRecreateLocalCacheDatabase. Mirrors the ADR-0012 Backend atomic-swap pattern. May be null.
    virtual std::shared_ptr<ISyncCache> CacheShared() = 0;
    virtual ITrackerIssueReader* Backend() = 0;
    /// Narrow connectivity view of the same backend — used for tracker-type detection during
    /// backend-swap logic. Returns null when no backend is active.
    virtual ITrackerConnectivity* BackendConnectivity() = 0;
    /// Swap the active backend (e.g. when the user changes tracker type from Jira to Plane).
    /// Takes ownership; passing `nullptr` clears the backend. `cacheKey` names the site the client was built for and
    /// is published with it as one value, so a write latched on another thread during the swap never pairs one site's
    /// client with the other site's key (#2871).
    virtual void SetBackend(std::unique_ptr<ITrackerBackend> backend, const std::string& cacheKey) = 0;
    /// Factory for creating fresh `ITrackerBackend` instances when the tracker type changes.
    /// May be null if `Initialize` has not yet wired the default factory.
    virtual ITrackerBackendFactory* BackendFactory() = 0;
    /// Backend-key namespace for every LocalCacheManager ticket read/write (multi-grid Slice 1b,
    /// ADR-0018 decision 4). Returns a copy — callable from worker threads while the UI thread
    /// rewrites the key on a tracker swap. Shared (same override) with `IOfflineQueueDeps`.
    virtual std::string CacheBackendKey() const = 0;
    /// Stamp the namespace of a context whose backend stays (`SwapBackendIfTrackerChanged`); a swap passes its key to
    /// `SetBackend` instead. The value MUST be `TrackerCacheBackendKey` output (Config/CacheBackendKeyPure.h).
    virtual void SetCacheBackendKey(const std::string& key) = 0;
    /// Ticket ids currently held by the OTHER live grid panes sharing this cache namespace.
    /// A full sync marks every cache row its OWN query did not return as stale, which is only
    /// correct when that query covers the whole namespace. It does not: the SQLite cache is
    /// backend-scoped and shared (ADR-0018 decision 4) while each pane syncs its own JQL, so
    /// without this subtraction two differently-scoped panes delete each other's rows every
    /// cycle and both grids end up empty. Stale-deletion subtracts these ids before deleting.
    /// UI thread only, once per completed full-sync session — see the lock-order note at the
    /// call site. Defaulted empty so single-context deps implementations (the test fakes) keep
    /// the previous behaviour without a stub.
    virtual std::vector<std::string> TicketIdsRetainedByOtherContexts() const { return {}; }
    /// False while the owned id sets saved before the last restart have not been restored yet
    /// (cache-hardening RP-4): until then `TicketIdsRetainedByOtherContexts` is missing the rows a
    /// pane that has not synced this session still owns, so a full sync defers its stale delete to
    /// a later full sync instead of deleting them. Any thread. Defaulted true so the test fakes and
    /// single-context deps keep deleting as before.
    virtual bool StaleDeleteRetentionReady() const { return true; }
    /// Record the ticket ids THIS pane's own sync just kept, in roster order (the next cache read lists the rows in
    /// it), so a sibling's stale-deletion sweep can subtract them (see `TicketIdsRetainedByOtherContexts` above for why
    /// that subtraction exists). Published once per completed full-sync session on the UI thread. Distinct from the
    /// context's in-memory `ActiveTickets` because that vector is swapped away when the hidden-pane
    /// LRU evicts a pane whose cache rows survive — the recorded set outlives the eviction and is
    /// dropped only on 30 s retirement. Defaulted no-op so the test fakes need no stub.
    virtual void PublishOwnedTicketIds(const std::vector<std::string>& /*ids*/) {}
    /// A sync session starts: forget the ids the last one applied (`NoteSyncAppliedIds`). UI thread, called without
    /// `ActiveTicketsMutex` held. Defaulted no-op so the test fakes need no stub.
    virtual void ResetSyncAppliedIds() {}
    /// The ids this session is about to merge into the grid, noted BEFORE the merge. The owned set is only replaced
    /// when the session ends, so a refresh from the cache in between reads the previous session's ids; it keeps the
    /// grid rows noted here instead of dropping them (#2987). UI thread, called without `ActiveTicketsMutex` held.
    virtual void NoteSyncAppliedIds(const std::vector<std::string>& /*ids*/) {}
    /// The ids this pane's view query returned in a COMPLETE reload (a subset of the owned ids: the rest are the
    /// parents and children the hierarchy walk added). The change monitor uses it to tell a row that left the
    /// view from one the walk owns. UI thread, once per completed session. Defaulted no-op for the test fakes.
    virtual void PublishViewListedIds(const std::vector<std::string>& /*ids*/) {}
    /// A complete, non-empty reload of this pane finished: the history of issues that left a view diffs its listing
    /// against the view's saved one. UI thread, once per such session, after PublishViewListedIds. Defaulted no-op for
    /// the test fakes.
    virtual void OnViewListingCompleted(ViewListingCompletion /*completion*/) {}

    /// Tracker HTTP traffic counters right now (monotonic). A session reads it at its start and end
    /// to report requests and bytes in `SyncSessionStats`. Defaulted to zeros so test fakes need no
    /// stub; the production adapter reads `NetworkUsageTracker`. Any thread.
    virtual smatchet::sync::TrackerTrafficSample SampleTrackerTraffic() const { return {}; }

    /// Run `task` on a background worker (the production adapter forwards to `AppController::LaunchBackgroundTask`,
    /// which tracks the worker so `StartRecreateLocalCacheDatabase` can join it before swapping the cache). The sync
    /// service uses it for SQLite work that must not run on the UI thread (the stale-row delete). Defaulted to
    /// running inline so single-threaded test fakes need no stub.
    virtual void LaunchBackgroundTask(std::function<void()> task) {
        if (task) {
            task();
        }
    }

    /// Run `fn` on the UI thread (the production adapter forwards to `AppController::PostToMainThread`). Defaulted
    /// to running inline so single-threaded test fakes need no stub.
    virtual void PostToMainThread(std::function<void()> fn) {
        if (fn) {
            fn();
        }
    }

    /// Ask the tracker whose API key `cfg` holds, when the settings do not say (Sync/TrackerAccountService.h), and put
    /// the answer in `cfg.LinearAccounts`. Worker only: it may wait for the network. False when the tracker could not
    /// be reached, so that nobody knows yet; true when there is nothing left to ask. Defaulted to nothing so test
    /// fakes need no stub.
    virtual bool IdentifyTrackerAccount(TrackerConfig& /*cfg*/) { return true; }

    /// Move the queued writes that are proven to belong to the workspace `cfg` names to its cache key (they were
    /// written before it was known). Worker only: a database write. Defaulted to nothing so test fakes need no stub.
    virtual void AdoptProvenQueuedWrites(const TrackerConfig& /*cfg*/) {}

    // ---- Connectivity + sync-warning banner -------------------------------------------
    /// `transient` = the warning stems from a transport-shaped failure (offline / DNS / timeout /
    /// 5xx-style), classified at the fetch seam that composed it (N12 slice 1). Consumers (the
    /// connectivity monitor's degraded-probe-interval check) branch on the flag instead of
    /// re-classifying the composed message text.
    virtual void SetLastTrackerTicketSyncWarning(const std::string& message, bool transient) = 0;
    /// Tickets already on the grid whose tracker version moved in a sync: anything derived from the old
    /// version (the available transitions, the per-issue edit permissions) is stale. UI thread. Defaulted to
    /// nothing so test fakes need no stub.
    virtual void OnTicketsRemotelyChanged(const std::vector<std::string>& /*ids*/) {}
    virtual void SetLastTrackerConnectivityState(ConnectivityState state) = 0;
    virtual void SetNextTrackerConnectivityProbeAt(std::chrono::steady_clock::time_point at) = 0;
    /// Forward to `OfflineQueueService::PushReplayTimersForward`. AppController routes this so
    /// the two services don't need direct knowledge of each other.
    virtual void PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::time_point now) = 0;
    virtual void RequestDeferredLiveTrackerBackendSuccessNotify() = 0;
    /// Surface a transient user-facing sync notification (a toast in the GUI build; a no-op /
    /// recorded event in headless + test builds). Routed through the deps adapter so
    /// TicketSyncService carries no UI / ImGui dependency. `durationMs` is the on-screen dwell.
    virtual void NotifySyncStatus(const std::string& title, const std::string& message, SyncNotifyLevel level,
                                  int durationMs) = 0;
    /// Session-end notification (UI thread — fired once per streaming session from
    /// `FinalizeStreamingSessionIfDone`, after the error/warning classification).
    /// `fetchOk` is false when the session ended with a non-empty fetch error.
    /// GridContextDepsAdapter uses a failed end to re-arm the context's initial-sync
    /// latch + drop its recorded JQL so the next pane focus switch retries instead of
    /// adopting the failed result forever (review MEDIUM-1). Defaulted no-op so test
    /// fixtures and future deps implementers without per-pane latches need no stub.
    virtual void OnStreamingSyncSessionFinished(bool fetchOk) { (void)fetchOk; }

    /// The wall clock, in unix seconds, that a delta session ages cached rows and remembered refusals against. Any
    /// thread. A seam so a test moves time forward instead of sleeping; production keeps the system clock.
    virtual std::int64_t NowUnixSeconds() const { return TimeNowPure::NowUnixSeconds(); }

    // ---- Active-tickets cache ---------------------------------------------------------
    virtual std::mutex& ActiveTicketsMutex() = 0;
    virtual std::vector<CachedTicket>& ActiveTickets() = 0;
    /// Republish the cached `shared_ptr<const vector<CachedTicket>>` after `ActiveTickets`
    /// has been mutated under `ActiveTicketsMutex`. The caller already holds the mutex.
    virtual void SetActiveTicketsPublished(std::shared_ptr<const std::vector<CachedTicket>> snap) = 0;
    /// Bump `ActiveTicketsRevision.fetch_add(1)` — UI sort caches re-evaluate on bump.
    virtual void BumpActiveTicketsRevision() = 0;
    /// The current value of that revision. Read it under `ActiveTicketsMutex` together with the roster: the apply
    /// drain keeps its id -> index map across frames and trusts it only while this value is the one it recorded.
    virtual std::uint64_t ActiveTicketsRevisionNow() const = 0;

    // ---- Edit-meta + Lua glue ---------------------------------------------------------
    virtual void PruneEditMetaCacheToActiveTickets() = 0;
    virtual void WarmIssueTypeEditMetaAtStartAsync(TrackerConfig cfg) = 0;
    virtual void NotifyLuaTicketDataChanged() = 0;
    /// Set / read the coalesced fetch-session window-dirty flag. TicketSyncService flips this
    /// across many ApplyIssueFetchPack + stale-deletion + streaming-batch scopes, then fires
    /// `NotifyLuaTicketDataChanged` once at session end.
    virtual bool GetPendingLuaWindowBump() const = 0;
    virtual void SetPendingLuaWindowBump(bool value) = 0;

    /// Read the pane's saved rows of its present cache key from the local cache, on a worker. The rows of a
    /// sync that runs or ends meanwhile are newer and stay. UI thread. Defaulted to nothing so test fakes need no stub.
    virtual void RereadPaneRows() {}
};
