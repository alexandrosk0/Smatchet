#pragma once

// ITicketSyncDeps — interface bundle exposing every AppController-side dependency that
// TicketSyncService reaches into during streaming-sync, and batch apply.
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
#include "TrackerError.h"          // TrackerErrorKind (how a session failed)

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
    /// client with the other site's key (#2871). When the site changes, the pane's field catalog and users go with the
    /// old client.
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
    /// Record the ticket ids THIS pane's own sync just kept, in roster order (the next cache read lists the rows in
    /// it): the clean-up of old cached rows counts them as in use. Published once per completed full-sync session on
    /// the UI thread. Distinct from the context's in-memory `ActiveTickets` because that vector is swapped away when
    /// the hidden-pane LRU evicts a pane whose cache rows survive — the recorded set outlives the eviction and is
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
    /// A backend swap has just taken the previous site's rows out of the roster (rows of the same Linear user stay) and
    /// stamped the new site's key: show that site's saved rows while the first fetch runs, since offline that fetch
    /// brings none (Pillar 6). The rows of a sync that runs or ends meanwhile are newer and stay. UI thread, no lock
    /// held, before the session starts; an implementation reads the cache on a worker. Defaulted no-op for the test
    /// fakes.
    virtual void OnRosterClearedByBackendSwap() {}

    /// A sync of the view in `cfg` was asked for, and starts or is queued next: from here on the pane shows only rows
    /// of that view (Sync/PaneRowRule.h). UI thread, before OnRosterClearedByBackendSwap.
    virtual void OnViewAsked(const TrackerConfig& /*cfg*/) {}

    /// The tracker answered a view that names its issues, with rows; it does not have the issues in `absent`. `cfg` is
    /// the session's, valid for the call. UI thread, after PublishOwnedTicketIds.
    virtual void OnNamedIssuesAnswered(const TrackerConfig& /*cfg*/, const std::vector<std::string>& /*absent*/) {}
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
    /// service uses it for SQLite work that must not run on the UI thread (none does today). Defaulted to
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
    /// The pane's tracker is down: its queues get no pass for a while. The adapter hands this to
    /// `OfflineQueueService::PushReplayTimersForward`, so the two services don't need direct knowledge of each other.
    virtual void PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::time_point now) = 0;
    virtual void RequestDeferredLiveTrackerBackendSuccessNotify() = 0;
    /// Surface a transient user-facing sync notification (a toast in the GUI build; a no-op /
    /// recorded event in headless + test builds). Routed through the deps adapter so
    /// TicketSyncService carries no UI / ImGui dependency. `durationMs` is the on-screen dwell.
    virtual void NotifySyncStatus(const std::string& title, const std::string& message, SyncNotifyLevel level,
                                  int durationMs) = 0;
    /// Session-end notification (UI thread — fired once per streaming session from
    /// `FinalizeStreamingSessionIfDone`, after the error/warning classification).
    /// `errorKind` is None for a session that succeeded, else the kind of its fetch error (never None then).
    /// GridContextDepsAdapter uses a failed end to re-arm the context's initial-sync
    /// latch + drop its recorded JQL so the next pane focus switch retries instead of
    /// adopting the failed result forever (review MEDIUM-1). Defaulted no-op so test
    /// fixtures and future deps implementers without per-pane latches need no stub.
    virtual void OnStreamingSyncSessionFinished(TrackerErrorKind /*errorKind*/) {}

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

    // ---- Local edits made while a session runs -----------------------------------------
    /// A number that is lower than that of every local edit made from here on. Taken when a session starts: the tracker
    /// may answer it before such an edit was saved there. UI thread. Defaulted, like the others below, for the test
    /// fakes.
    virtual std::uint64_t MarkLocalEdits() { return 0; }
    /// Whether ticket `id` was edited in this pane after `mark` was taken, so a row the session fetched may be the one
    /// from before the edit. Any thread; the caller holds `ActiveTicketsMutex`.
    virtual bool LocallyEditedSince(const std::string& /*id*/, std::uint64_t /*mark*/) const { return false; }
    /// A sync session starts: forget the issues added to this pane before it, which its listing can name. UI thread,
    /// called without `ActiveTicketsMutex` held. Defaulted, like the one below, for the test fakes.
    virtual void ResetLocallyAddedIds() {}
    /// Whether the app added ticket `id` to this pane since `ResetLocallyAddedIds`, so the session may have listed the
    /// view before the issue existed. Any thread; the caller holds `ActiveTicketsMutex`.
    virtual bool LocallyAddedDuringSync(const std::string& /*id*/) const { return false; }
    /// Puts the fields edited in this pane shortly before back into each of `rows` that is still the version from
    /// before the edit: the tracker's search can lag behind a save (LocalRefreshGate::KeepRecentEdit). Any thread; the
    /// caller holds `ActiveTicketsMutex`.
    virtual void KeepRecentEdits(std::vector<CachedTicket>& /*rows*/) const {}
    /// Saves the pane's shown copies of `ids` to the cache again, after the local edits already queued there: the
    /// session may have stored an older copy over an edit. The rows lose their stored tracker version, so the next
    /// delta session reads them again. Any thread, called without `ActiveTicketsMutex` held; the write runs on a
    /// worker.
    virtual void ResaveShownRows(const std::vector<std::string>& /*ids*/) {}

    // ---- Edit-meta + Lua glue ---------------------------------------------------------
    virtual void PruneEditMetaCacheToActiveTickets() = 0;
    virtual void WarmIssueTypeEditMetaAtStartAsync(TrackerConfig cfg) = 0;
    virtual void NotifyLuaTicketDataChanged() = 0;
    /// Set / read the coalesced fetch-session window-dirty flag. TicketSyncService flips this
    /// across many ApplyIssueFetchPack + streaming-batch scopes, then fires
    /// `NotifyLuaTicketDataChanged` once at session end.
    virtual bool GetPendingLuaWindowBump() const = 0;
    virtual void SetPendingLuaWindowBump(bool value) = 0;
};
