#pragma once

// ConnectivityMonitorService — owns the tracker connectivity-probe finite-state machine extracted
// verbatim from AppController per the god-object decomposition plan (Phase 3), mirroring the
// OfflineQueueService / TicketSyncService / EditMetaCacheService / FieldEditPipelineService
// template: the service holds an IConnectivityDeps& (backed by GridContextDepsAdapter) and reaches
// AppController-side state only through that interface. AppController's public connectivity surface
// keeps the same shape but its bodies are thin delegators forwarding into this service.
// GLOBAL singleton: today connectivity is a single global FSM (one nextProbeAt_, one lastState_,
// one ticket-sync warning) written by N per-pane adapters that all share one AppController. The
// service is one AppController-owned instance constructed eagerly in Initialize; every per-pane
// adapter (the default depsAdapter_ plus the paneAdapters_ map) forwards its connectivity writes
// into this one instance (N writers, one service) via the three re-pointed ITicketSyncDeps setters.
// Lifetime contract: AppController owns the service via std::unique_ptr and outlives it. The single
// std::future the FSM launches (the reachability probe) is drained by DrainProbeFuture, which
// ~AppController invokes after shuttingDown_.store(true) and before JoinBackgroundTasks while the
// deps adapter is still live.
// THREADING: the FSM state is UI-thread-only by contract (driven from the per-frame
// TickTrackerConnectivityMonitor). No mutex — the std::future is the only cross-thread handle and
// it stays owned by the single UI-thread FSM. The two std::atomic<bool> latches are read by UI
// consumers on any frame. lastState_ is atomic because workers and the command/MCP threads read it.
// probeAsked_ is atomic because any thread may ask for a probe; only the tick acts on it.
// lastTicketSyncWarning_ has a second writer (TicketSyncService, via the adapter's re-pointed
// SetLastTrackerTicketSyncWarning) but both writers run on the UI tick, so the string keeps a single
// logical owner. The catalog-warning reads/clears go through the deps adapter UNLOCKED, preserving
// the current UI-thread-only single-kick-time-latch discipline.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <future>
#include <mutex>
#include <string>

#include "ITrackerConnectivity.h"    // TrackerReachabilityProbeResult / TrackerReachabilityProbeKind
#include "StringUtil.h"              // TruncateUtf8WithEllipsis
#include "Sync/SyncTypes.h"          // TrackerConnectivityBannerForUi
#include "Types/ConnectivityTypes.h" // TrackerConnectivityState

class IConnectivityDeps;
struct TrackerConfig;

class ConnectivityMonitorService {
  public:
    explicit ConnectivityMonitorService(IConnectivityDeps& deps);

    /// Rate-limited background probe; updates connectivity state and recovery latch. Drives the
    /// FSM: collects a finished probe future, or launches a new probe once the next-probe-at
    /// deadline passes — unless the app is background-idle (AppActivity.h), in which case the
    /// launch waits for the first active frame. UI thread, called once per frame.
    void TickTrackerConnectivityMonitor(const TrackerConfig& cfg);

    /// Latest reachability from background probe (or after a successful live backend request).
    TrackerConnectivityState GetLastState() const { return lastState_.load(); }

    /// Set when a live JQL refresh failed with a transport-style error; UI may show cached
    /// tickets. A copy, taken under the lock: MCP workers read it too (`sync.tracker_status`).
    std::string LastTicketSyncWarning() const {
        std::lock_guard<std::mutex> lock(ticketSyncWarningMutex_);
        return lastTicketSyncWarning_;
    }

    /// Clears the live ticket-sync warning banner (e.g. before kicking off a background fetch).
    void ClearLastTicketSyncWarning() {
        std::lock_guard<std::mutex> lock(ticketSyncWarningMutex_);
        lastTicketSyncWarning_.clear();
        lastTicketSyncWarningTransient_ = false;
    }

    /// Any thread: probe on the next tick instead of waiting out the interval (a live request
    /// just failed at the transport level, or a test brought the network back). Goes through even
    /// while the app is background-idle.
    void RequestProbeNow() { probeAsked_ = true; }

    /// One consolidated banner for field-catalog error/warning, ticket-list cache warning, and an
    /// optional session note (e.g. Views dashboard users-fetch warning). Pure given the catalog /
    /// warning inputs the deps interface surfaces.
    TrackerConnectivityBannerForUi GetBannerForUi(const std::string* sessionCatalogNote = nullptr) const;

    /// One-shot: true when reachability improved to authenticated-reachable (including from
    /// transport-down, service-unavailable, or auth/config errors, and cold-start when a catalog
    /// offline banner is still set). Clears the field-catalog warning, and the ticket-sync one when the recovery ended
    /// a loss a probe had reported, and nudges offline replay timers. UI runs the catalog refetch on the same frame.
    bool ConsumeTrackerConnectivityRecovery();

    /// About the last recovery: true when a probe had found the tracker away (or it was the first contact), false when
    /// only a failed fetch had marked it so while every probe reached it. The second kind must not start a sync at
    /// once: a query that keeps timing out would be sent again without a pause (#2992). UI thread.
    bool RecoveryEndedProbedLoss() const { return recoveryEndedProbedLoss_; }
    /// Drops the ticket-sync warning of an outage that is over; a refusal's stays. UI thread.
    void ForgetTransientTicketSyncWarning();

    /// One-shot: true after a successful live SyncWithBackend issue fetch cleared a stale offline
    /// field-catalog banner. UI sets triggerCatalogRefetch (same as connectivity recovery).
    bool ConsumeFieldCatalogRefetchAfterLiveTicketSync();

    /// One-shot: applies a deferred live-tracker success notify if one is armed. True if applied.
    bool ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny();

    /// Arm the deferred live-tracker-backend success notify (a successful live backend request
    /// counts as a reachable-backend signal). const — the latch is a mutable atomic.
    void RequestDeferredLiveTrackerBackendSuccessNotify() const;

    /// Setters re-pointed from the adapter's ITicketSyncDeps overrides — TicketSyncService writes
    /// connectivity state through these (N per-pane adapters → this one global service).
    /// `transient` travels with the message from the fetch seam that classified it (N12 slice 1)
    /// so the degraded-probe-interval check never re-classifies the composed text.
    /// Kept short: the text can quote a tracker's answer of any size, and the banner redacts it again on every frame.
    void SetLastTicketSyncWarning(const std::string& message, bool transient) {
        std::lock_guard<std::mutex> lock(ticketSyncWarningMutex_);
        lastTicketSyncWarning_ = TruncateUtf8WithEllipsis(message, kMaxTicketSyncWarningBytes);
        lastTicketSyncWarningTransient_ = transient && !message.empty();
    }
    void SetLastState(TrackerConnectivityState state) { lastState_.store(state); }
    /// A deadline already due is an explicit "probe now" (TicketSyncService after a transport
    /// failure), so it also passes the background-idle gate like RequestProbeNow.
    void SetNextProbeAt(std::chrono::steady_clock::time_point at) {
        nextProbeAt_ = at;
        if (at <= std::chrono::steady_clock::now()) {
            probeRequested_ = true;
        }
    }
    std::chrono::steady_clock::time_point GetNextProbeAt() const { return nextProbeAt_; }

    /// Push replay timers forward while the transport is down (also called internally by
    /// ApplyProbeResult). Routed through the deps adapter so the null-queue guard lives there.
    void PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::time_point now);
    /// How long a tracker found down gets no replay pass.
    static constexpr std::chrono::seconds ReplayDelayWhileDown() { return std::chrono::seconds(25); }

    /// Block on the in-flight probe future during shutdown so no async worker outlives the service.
    /// Called from ~AppController after shuttingDown_.store(true), before JoinBackgroundTasks.
    void DrainProbeFuture();

  private:
    /// Pure mapping from probe kind to connectivity state — no default case so a new enumerator
    /// trips a compiler warning instead of a silent fallthrough.
    static TrackerConnectivityState MapReachabilityProbeKind(TrackerReachabilityProbeKind k);

    /// True when the next probe state (or the current ticket-sync / catalog warning) indicates a
    /// transport-style outage, which selects the aggressive probe interval.
    bool IsConnectivityDegradedForProbeInterval(TrackerConnectivityState nextProbeState) const;

    /// Apply a finished probe result: update state/diagnostic, arm the recovery latch on
    /// improvement, set the connectivity-loss warning on degradation, push replay timers, and
    /// schedule the next probe.
    void ApplyTrackerConnectivityProbeResult(std::chrono::steady_clock::time_point now,
                                             const TrackerReachabilityProbeResult& r);

    /// Promote the FSM to authenticated-reachable after a successful live backend request and clear
    /// a stale offline catalog banner (arming the refetch latch when it cleared one).
    void applyLiveTrackerReachabilityAfterSuccessfulBackendRequest_();

    IConnectivityDeps& deps_;

    std::chrono::steady_clock::time_point nextProbeAt_{};
    bool probeInFlight_ = false;
    /// Degraded probe results in a row — drives the outage backoff; reset by a healthy result.
    int consecutiveDegradedProbes_ = 0;
    /// True while new probes are held back because the app sits unfocused + idle (log-on-change).
    bool pausedForIdle_ = false;
    /// An explicit probe request pending; bypasses the background-idle gate once.
    bool probeRequested_ = false;
    /// RequestProbeNow was called; the next tick with no probe in flight turns it into probeRequested_.
    std::atomic<bool> probeAsked_{false};
    std::future<TrackerReachabilityProbeResult> probeFuture_;
    std::string probedSiteKey_; ///< the tracker the running probe asks; empty when that is not certain
    std::atomic<TrackerConnectivityState> lastState_{TrackerConnectivityState::Unknown};
    std::string lastDiagnostic_;
    bool recoveryPending_ = false;
    /// A probe found the tracker away since it was last known to answer; what RecoveryEndedProbedLoss reports is
    /// latched from it when the recovery is armed. UI thread only.
    bool probeReportedLoss_ = false;
    bool recoveryEndedProbedLoss_ = false;
    std::atomic<bool> fieldCatalogRefetchAfterLiveTicketSyncPending_{false};
    mutable std::atomic<bool> deferredLiveTrackerBackendSuccessNotify_{false};
    // Single owner of the live ticket-sync warning string (Phase 3 R2): moving it here makes any
    // un-repointed writer fail to compile. Second logical writer is TicketSyncService via the
    // adapter's re-pointed SetLastTicketSyncWarning; both run on the UI tick.
    /// Guards the text and its transient flag: written on the UI tick, read from any thread.
    mutable std::mutex ticketSyncWarningMutex_;
    std::string lastTicketSyncWarning_;
    /// Far above the 240 characters the redactor shows, so a token cut at the end is never visible.
    static constexpr std::size_t kMaxTicketSyncWarningBytes = 4096;
    /// Whether lastTicketSyncWarning_ stems from a transport-shaped failure — set with the
    /// message (same single-writer UI-tick discipline as the string; see the class comment).
    bool lastTicketSyncWarningTransient_ = false;
};
