#pragma once

// PaneSyncKickPolicy — pure decision helpers for AppController::EnsurePaneLiveSyncStarted
// (issue #1081). Extracted as header-pure free functions (BackgroundWorkerReap.h precedent) so
// the kick/apply decisions are unit-testable without instantiating the heavy AppController:
//   * ShouldKickInitialSync — the storm-damping gate: a pane whose last streaming session
//     failed gets a 30 s retry window (GridLiveContext::syncRetryAfter) instead of re-kicking
//     a full sync every frame.
//   * PaneSyncKickStillCurrent — the capture-then-check apply gate for the kick's main-thread
//     post: a kick captured against backend generation G must be dropped when the context was
//     retired or its backend swapped (generation moved) while the kick's worker ran —
//     otherwise the queued pre-switch cfgCopy swaps the backend BACK (stale-cfg flip-flop)
//     and seeds the old backend's cache rows into the new backend's grid.

#include "TrackerError.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace smatchet {

/// How a pane's last finished sync failed. None once a sync succeeded or a new one was requested.
enum class PaneSyncFailure : std::uint8_t {
    None,
    MayPass, ///< can go away by itself: tried again after GridLiveContext::syncRetryAfter
    Refused, ///< the tracker refused the query or the account: tried again after kRefusedSyncRetry (#3008)
};

/// How long an unchanged request waits after a refusal. Not for ever: a backend can report a passing condition as a
/// refusal (a proxy's 408, a throttle answered with a 403), and then nothing else would wake the pane.
constexpr std::chrono::minutes kRefusedSyncRetry(15);

/// An outage, a throttle, an unusable answer and an unclassified failure may pass. A rejected query, a missing
/// project and a refused sign-in do not.
inline PaneSyncFailure ClassifyPaneSyncFailure(TrackerErrorKind kind) {
    switch (kind) {
    case TrackerErrorKind::None:
        return PaneSyncFailure::None;
    case TrackerErrorKind::Auth:
    case TrackerErrorKind::NotFound:
    case TrackerErrorKind::InvalidRequest:
        return PaneSyncFailure::Refused;
    case TrackerErrorKind::Transport:
    case TrackerErrorKind::RateLimited:
    case TrackerErrorKind::ServerError:
    case TrackerErrorKind::Parse:
    case TrackerErrorKind::Cancelled:
    case TrackerErrorKind::Unknown:
        break;
    }
    return PaneSyncFailure::MayPass;
}

/// What the last sync request for a pane asked, to tell a changed request from a repeated one.
struct PaneSyncRequestMark {
    std::size_t Connection = 0; ///< sync::TrackerConnectionFingerprint of its configuration
    std::string ViewId;
    std::string Query; ///< the query of the configuration it was given: the pane's own only while it has the focus
};

/// True when a pane whose last sync was refused should sync again at once: its tracker settings, its view or (for the
/// focused pane, whose configuration carries its own query) its query changed. Without a sign-in (`signInSet`,
/// sync::TrackerSignInSet) nothing is ever sent, so only the settings count: another query or view would just repeat
/// the same two notices. An explicit refresh never asks this.
inline bool RefusedSyncRequestChanged(const PaneSyncRequestMark& refused, std::size_t connection, bool signInSet,
                                      const std::string& viewId, const std::string& query, bool paneFocused) {
    if (refused.Connection != connection) {
        return true;
    }
    return signInSet && (refused.ViewId != viewId || (paneFocused && refused.Query != query));
}

/// What the focused pane does when the tracker is reachable again.
enum class RecoverySyncStep : std::uint8_t { Skip, Wait, SyncNow };

/// - A loss a probe had reported (`endedProbedLoss`) ended: sync now, the rows may be old.
/// - Otherwise only a failed fetch had marked the tracker as down, while its status address answered all along. A pane
///   whose own sync failed waits out its retry window (`retryDue`), or a query that keeps timing out would be sent
///   again without a pause (#2992); any other pane has nothing to catch up on.
inline RecoverySyncStep DecideRecoverySync(bool endedProbedLoss, PaneSyncFailure failure, bool retryDue) {
    if (endedProbedLoss) {
        return RecoverySyncStep::SyncNow;
    }
    if (failure != PaneSyncFailure::MayPass) {
        return RecoverySyncStep::Skip;
    }
    return retryDue ? RecoverySyncStep::SyncNow : RecoverySyncStep::Wait;
}

/// True when EnsurePaneLiveSyncStarted should kick the pane's initial sync: the one-shot
/// latch is not set AND the failure-backoff retry window (if any) has elapsed. The retry of a failed session is
/// periodic traffic while the tracker is down, so it waits while the app is idle in the background
/// (activity::IsBackgroundIdle) and runs on the first active frame; a first sync or a re-arm by the user does not.
inline bool ShouldKickInitialSync(std::chrono::steady_clock::time_point now, bool initialSyncKicked,
                                  std::chrono::steady_clock::time_point syncRetryAfter, bool backgroundIdle) {
    const bool retry = syncRetryAfter != std::chrono::steady_clock::time_point();
    return !initialSyncKicked && now >= syncRetryAfter && !(retry && backgroundIdle);
}

/// True when a pane catalog fetch for `requestKey` (TrackerCacheBackendKey of the request's configuration) must wait
/// instead of starting: the pane's installed backend still serves another site (`installedKey`, the pane's stamped
/// key), because the sync that moves it to the requested site is queued behind a running one. A fetch started now
/// would ask the old site. An empty key (not stamped yet) never parks.
inline bool PaneCatalogKickMustPark(const std::string& installedKey, const std::string& requestKey) {
    return !installedKey.empty() && !requestKey.empty() && installedKey != requestKey;
}

/// True when a sync kick's cache seed (rows saved for `seedKey`) may be published into the pane: the pane's installed
/// backend serves that site (`installedKey`). After a Jira site switch the kick's sync may only be queued behind the
/// previous site's running session, leaving the old backend installed; publishing the new site's rows then would show
/// them under the old site's backend. The new site's saved rows are
/// read when its own sync installs its backend (AppController::seedRosterAfterBackendSwap_). An empty key (not
/// stamped yet) publishes as before.
inline bool PaneSeedMatchesInstalledSite(const std::string& installedKey, const std::string& seedKey) {
    return !PaneCatalogKickMustPark(installedKey, seedKey);
}

/// True when a sync kick captured at `capturedEpoch` is still the pane's latest request. A site-switch re-arm advances
/// the pane's epoch, so a kick prepared for an earlier site (A -> B -> A before it lands) is dropped instead of
/// landing after the newer one: the backend generation alone does not catch it when the newer kick swapped nothing.
inline bool PaneSyncKickEpochCurrent(std::uint64_t capturedEpoch, std::uint64_t currentEpoch) {
    return capturedEpoch == currentEpoch;
}

/// True when a kick captured against `capturedGeneration` may still apply: the context is
/// still alive AND its backend generation has not moved since capture.
inline bool PaneSyncKickStillCurrent(bool contextAlive, std::uint64_t capturedGeneration,
                                     std::uint64_t currentGeneration) {
    return contextAlive && capturedGeneration == currentGeneration;
}

/// Re-fetches a pane catalog may make after a dropped apply before the pane is left to its next sync kick.
/// Each one needs a real backend swap or context revival between kick and apply, so the cap only bounds a
/// pane whose backend keeps being recreated.
constexpr unsigned kMaxPaneCatalogRefetches = 2;

/// True when a pane catalog fetched against (`capturedGeneration`, `capturedEpoch`) may still land: the pane's backend
/// was not swapped (GridLiveContext::backendGeneration_) and its catalog was not explicitly cleared, as a tracker
/// switch does first (GridContextFieldCatalog::CatalogEpoch), while the fetch ran.
inline bool PaneCatalogResultCurrent(std::uint64_t capturedGeneration, std::uint64_t currentGeneration,
                                     std::uint64_t capturedEpoch, std::uint64_t currentEpoch) {
    return capturedGeneration == currentGeneration && capturedEpoch == currentEpoch;
}

/// What AppController::applyPaneCatalogOnMainThread_ does with a catalog a worker fetched for a pane.
enum class PaneCatalogApplyVerdict : std::uint8_t {
    Apply,         ///< current, fetched for the pane's site, and the pane has no live catalog: write it in
    DropNotNeeded, ///< nothing is owed: the context is gone or already holds a live catalog for the request's scope
    DropRefetch,   ///< not usable and the pane has no catalog: fetch again with the pane's latest configuration
    DropOwed, ///< not usable, the pane has no catalog, and no re-fetch can run (another site, or the budget is spent)
};

/// Decides a pane-catalog apply (capture-then-check, issue #1081).
/// - `resultCurrent`: PaneCatalogResultCurrent.
/// - `liveCatalogCoversResult`: the context already holds a live catalog (fieldCatalogEverLoaded_) for the scope the
///   fetch was REQUESTED for (never the result's own, which a failed result does not carry): fetched for the same
///   project, or any live catalog when the request is unscoped. Another path (the focused grid fetch, a
///   RefreshFieldCatalog, the same-backend seed, an earlier pane fetch) filled it while this fetch ran, and that
///   catalog is never replaced by this one. A live catalog of another scope does not count: a project-scoped
///   result replaces an unscoped seed.
/// - `resultForPaneSite`: the configuration the fetch ran with names the site the context serves now (its cache key).
///   A result fetched for another site never lands, even when nothing else moved: it would put one tracker's catalog
///   into another's pane.
/// - `latestConfigForPaneSite`: the pane's latest configuration (the last sync kick's) names that site, so a re-fetch
///   with it cannot reach another tracker.
inline PaneCatalogApplyVerdict DecidePaneCatalogApply(bool contextAlive, bool resultCurrent,
                                                      bool liveCatalogCoversResult, bool resultForPaneSite,
                                                      bool latestConfigForPaneSite, unsigned refetchesSoFar) {
    if (!contextAlive || liveCatalogCoversResult) {
        return PaneCatalogApplyVerdict::DropNotNeeded;
    }
    if (resultCurrent && resultForPaneSite) {
        return PaneCatalogApplyVerdict::Apply;
    }
    if (!latestConfigForPaneSite || refetchesSoFar >= kMaxPaneCatalogRefetches) {
        return PaneCatalogApplyVerdict::DropOwed;
    }
    return PaneCatalogApplyVerdict::DropRefetch;
}

/// True when AppController::TickChangeMonitors should dispatch a change-probe for a pane
/// (ticket-change-monitor plan, § Approach #1). Every gate independently blocks: the feature
/// must be enabled, the backend reachable, the app window focused, the pane recently visible
/// (an LRU-evicted pane has an empty ActiveTickets baseline — § Grill outcomes #2 — so it is
/// skipped, never diffed against an empty set), no streaming sync already in flight for the
/// pane, and the per-pane poll interval must have elapsed. Pure so the truth-table is
/// unit-testable without instantiating AppController.
inline bool ShouldPollForChanges(std::chrono::steady_clock::time_point now, bool monitorEnabled, bool backendReachable,
                                 bool windowFocused, bool paneRecentlyVisible, bool syncActive,
                                 std::chrono::steady_clock::time_point nextChangePollAt) {
    return monitorEnabled && backendReachable && windowFocused && paneRecentlyVisible && !syncActive &&
           now >= nextChangePollAt;
}

/// True when a change-probe result captured at (`capturedGeneration`, `capturedEpoch`) may still be
/// applied to its pane. On top of the context/backend checks of `PaneSyncKickStillCurrent`, the
/// probe is dropped when the pane's sync session epoch moved (a streaming sync started after the
/// probe was issued, so the probe's rows are older than what that sync is writing) or a sync is
/// active right now (its batches own the roster until the session ends). The next poll re-checks.
inline bool ChangeProbeStillApplicable(bool contextAlive, std::uint64_t capturedGeneration,
                                       std::uint64_t currentGeneration, std::uint64_t capturedEpoch,
                                       std::uint64_t currentEpoch, bool syncActive) {
    return PaneSyncKickStillCurrent(contextAlive, capturedGeneration, currentGeneration) &&
           capturedEpoch == currentEpoch && !syncActive;
}

} // namespace smatchet
