#include "ConnectivityMonitorService.h"

#include "AppActivity.h"
#include "CatalogOfflinePolicyPure.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConnectivityProbeSchedule.h"
#include "OfflineFirstPure.h"
#include "IConnectivityDeps.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <future>
#include <memory>
#include <string>

#include "Config/ConfigManager.h" // TrackerConfig (by-value probe capture)
#include "ITrackerBackend.h"
#include "ITrackerConnectivity.h"
#include "StringUtil.h"
#include "Sync/TrackerAccountService.h"
#include "TrackerHttpPure.h" // RedactHttpBodyForLog (cpr-free). This TU links into the headless
                             // TSan subset (SmatchetTsanTests) where cpr is gated OFF (app-only),
                             // so TrackerHttpUtils.h would drag <cpr/cpr.h> into that target.
#include "Logger.h"

namespace {
// Ceiling for the degraded-probe streak counter; DegradedProbeInterval saturates long before it.
constexpr int kMaxCountedDegradedProbes = 16;
} // namespace

ConnectivityMonitorService::ConnectivityMonitorService(IConnectivityDeps& deps) : deps_(deps) {}

void ConnectivityMonitorService::DrainProbeFuture() {
    if (!probeInFlight_) {
        return;
    }
    try {
        if (probeFuture_.valid()) {
            probeFuture_.wait();
            (void)probeFuture_.get();
        }
    } catch (const std::exception& ex) {
        LOG_DEBUG("CancelTrackerConnectivityProbe: shutdown swallow: %s", ex.what());
    } catch (...) {
        // catch-all-ok: shutdown path — swallow probe failures.
        LOG_DEBUG("CancelTrackerConnectivityProbe: shutdown swallow: unknown exception");
    }
    probeInFlight_ = false;
}

TrackerConnectivityState ConnectivityMonitorService::MapReachabilityProbeKind(TrackerReachabilityProbeKind k) {
    switch (k) {
    case TrackerReachabilityProbeKind::AuthenticatedReachable:
        return TrackerConnectivityState::AuthenticatedReachable;
    case TrackerReachabilityProbeKind::ReachableAuthOrConfigError:
        return TrackerConnectivityState::ReachableAuthOrConfigError;
    case TrackerReachabilityProbeKind::TransportDown:
        return TrackerConnectivityState::TransportDown;
    case TrackerReachabilityProbeKind::ServiceUnavailable:
        return TrackerConnectivityState::ServiceUnavailable;
    }
    return TrackerConnectivityState::Unknown;
}

bool ConnectivityMonitorService::IsConnectivityDegradedForProbeInterval(TrackerConnectivityState nextProbeState) const {
    if (nextProbeState == TrackerConnectivityState::TransportDown ||
        nextProbeState == TrackerConnectivityState::ServiceUnavailable) {
        return true;
    }
    // The flag travels with the warning from the seam that classified it (N12 slice 1) — the old
    // substring sniff over the PREFIX-composed message only worked because the heuristic happens
    // to be substring-based.
    {
        std::lock_guard<std::mutex> lock(ticketSyncWarningMutex_);
        if (lastTicketSyncWarningTransient_) {
            return true;
        }
    }
    // N12 item 13b: the catalog error's transport-ness travels from the flatten seam.
    if (!deps_.FocusedFieldCatalogError().empty() && deps_.FocusedFieldCatalogErrorTransient()) {
        return true;
    }
    return false;
}

void ConnectivityMonitorService::PushOfflineReplayTimersDuringTransportOutage(
    std::chrono::steady_clock::time_point now) {
    const auto pushTo = now + ReplayDelayWhileDown();
    deps_.PushReplayTimers(pushTo);
}

void ConnectivityMonitorService::ApplyTrackerConnectivityProbeResult(const std::chrono::steady_clock::time_point now,
                                                                     const TrackerReachabilityProbeResult& r) {
    const TrackerConnectivityState prev = lastState_;
    const TrackerConnectivityState next = MapReachabilityProbeKind(r.Kind);
    lastState_ = next;
    // A fresh result answers any request that arrived while this probe was in flight.
    probeRequested_ = false;
    probeAsked_ = false;
    lastDiagnostic_ = r.Diagnostic;

    if (prev != next) {
        LOG_INFO("ConnectivityMonitor: Tracker connectivity probe state %d -> %d diag=%s", static_cast<int>(prev),
                 static_cast<int>(next), r.Diagnostic.c_str());
    }

    const bool nowAuthenticatedReachable = (next == TrackerConnectivityState::AuthenticatedReachable);
    const bool wasConnectivityDegraded =
        (prev == TrackerConnectivityState::TransportDown || prev == TrackerConnectivityState::ServiceUnavailable ||
         prev == TrackerConnectivityState::ReachableAuthOrConfigError);
    // First successful probe after startup can be Unknown -> AuthenticatedReachable while we still show
    // an offline/snapshot catalog banner from cache or a failed fetch; nudge a live catalog refresh.
    const bool coldStartCatalogBanner = (prev == TrackerConnectivityState::Unknown && nowAuthenticatedReachable &&
                                         !deps_.FocusedFieldCatalogWarning().empty());
    if (nowAuthenticatedReachable && (wasConnectivityDegraded || coldStartCatalogBanner)) {
        const bool endedProbedLoss = probeReportedLoss_ || coldStartCatalogBanner;
        recoveryEndedProbedLoss_ = endedProbedLoss || (recoveryPending_ && recoveryEndedProbedLoss_);
        if (!recoveryPending_) {
            recoveryPending_ = true;
            LOG_INFO("ConnectivityMonitor: Tracker authenticated reachability restored; UI recovery pending "
                     "(probed loss=%d).",
                     recoveryEndedProbedLoss_ ? 1 : 0);
        }
    }
    probeReportedLoss_ = !nowAuthenticatedReachable && next != TrackerConnectivityState::Unknown;

    if (prev == TrackerConnectivityState::AuthenticatedReachable &&
        (next == TrackerConnectivityState::TransportDown || next == TrackerConnectivityState::ServiceUnavailable)) {
        std::string diag = r.Diagnostic;
        constexpr std::size_t kMaxDiagChars = 200;
        if (diag.size() > kMaxDiagChars) {
            diag.resize(kMaxDiagChars);
        }
        // Transient by construction: written only on TransportDown/ServiceUnavailable.
        SetLastTicketSyncWarning("Showing cached issues — lost connection to tracker: " + diag, true);
        LOG_WARN("ConnectivityMonitor: Tracker probe reports connectivity loss: %s", diag.c_str());
    }

    if (next == TrackerConnectivityState::TransportDown || next == TrackerConnectivityState::ServiceUnavailable) {
        PushOfflineReplayTimersDuringTransportOutage(now);
    }

    // A down-probe streak backs off (20 s doubling to a 120 s cap) instead of probing a down tracker
    // every 20 s for the whole outage. The streak counts the probe's own result only: the
    // sync/catalog warning flags still pick the aggressive interval, but they are cleared later in
    // the frame (ConsumeTrackerConnectivityRecovery), so they must not keep a recovered streak alive.
    const bool probeDown =
        next == TrackerConnectivityState::TransportDown || next == TrackerConnectivityState::ServiceUnavailable;
    consecutiveDegradedProbes_ = probeDown ? (std::min)(consecutiveDegradedProbes_ + 1, kMaxCountedDegradedProbes) : 0;
    const std::chrono::seconds interval = IsConnectivityDegradedForProbeInterval(next)
                                              ? smatchet::DegradedProbeInterval(consecutiveDegradedProbes_)
                                              : smatchet::kProbeRelaxedInterval;
    if (probeDown) {
        LOG_DEBUG("ConnectivityMonitor: probe down %d time(s) in a row; next probe in %lld s",
                  consecutiveDegradedProbes_, static_cast<long long>(interval.count()));
    }
    nextProbeAt_ = now + interval;
}

void ConnectivityMonitorService::TickTrackerConnectivityMonitor(const TrackerConfig& cfg) {
    if (!deps_.FocusedBackendShared() || deps_.IsShuttingDown()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();

    if (probeInFlight_) {
        if (probeFuture_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            TrackerReachabilityProbeResult r;
            try {
                r = probeFuture_.get();
            } catch (const std::exception& ex) {
                r.Kind = TrackerReachabilityProbeKind::TransportDown;
                r.Diagnostic = std::string("probe future exception: ") + ex.what();
                LOG_WARN("TrackerConnectivityProbe: future get failed: %s", ex.what());
            } catch (...) {
                r.Kind = TrackerReachabilityProbeKind::TransportDown;
                r.Diagnostic = "probe future exception: unknown";
                LOG_WARN("TrackerConnectivityProbe: future get failed: unknown exception");
            }
            probeInFlight_ = false;
            if (!probedSiteKey_.empty()) {
                deps_.NoteProbedTracker(probedSiteKey_, IsTrackerDown(r.Kind));
            }
            ApplyTrackerConnectivityProbeResult(now, r);
        }
        return;
    }

    // Unfocused with no input for a while: nobody is looking, so no scheduled probe goes out. The
    // deadline keeps elapsing, so the first active frame probes immediately. An explicit request
    // (a live request just failed at the transport level) still goes through. While the tracker is down the
    // backed-off probes go on: queued offline work is sent only once a probe finds it back (#2977).
    const bool idle = smatchet::activity::IsBackgroundIdle(now) && !smatchet::offline::IsOfflineState(GetLastState());
    if (idle != pausedForIdle_) {
        pausedForIdle_ = idle;
        if (idle) {
            LOG_INFO("ConnectivityMonitor: app idle in the background; pausing tracker probes.");
        } else {
            LOG_INFO("ConnectivityMonitor: app active again; resuming tracker probes.");
        }
    }
    if (probeAsked_.exchange(false)) {
        nextProbeAt_ = now;
        probeRequested_ = true;
    }
    if ((idle && !probeRequested_) || now < nextProbeAt_) {
        return;
    }
    probeRequested_ = false;

    // No explicit auth check here; each backend handles its own config validation in ProbeReachability.

    try {
        // Latch a strong handle before dispatching: a live tracker swap (SetBackend) while the
        // probe runs would otherwise free the backend under the async worker (ADR 0012).
        const std::string siteKey = deps_.FocusedSiteKey();
        std::shared_ptr<ITrackerBackend> backend = deps_.FocusedBackendShared();
        // A swap in between, or settings that name another site than the pane's: the answer is not this pane's
        // tracker's.
        const bool sameSite = siteKey == deps_.FocusedSiteKey() && !smatchet::cache_keys::IsOffActiveSite(cfg, siteKey);
        probedSiteKey_ = sameSite ? siteKey : std::string();
        if (!backend) {
            nextProbeAt_ = now + smatchet::kProbeAggressiveInterval;
            return;
        }
        probeFuture_ = std::async(std::launch::async, [backend, cfg]() {
            TrackerReachabilityProbeResult r = backend->Connectivity().ProbeReachability(cfg);
            smatchet::sync::NoteProbedAccount(cfg, r.Account);
            return r;
        });
        probeInFlight_ = true;
    } catch (const std::exception& ex) {
        LOG_WARN("TrackerConnectivityProbe: failed to launch: %s", ex.what());
        nextProbeAt_ = now + smatchet::kProbeAggressiveInterval;
    } catch (...) {
        LOG_WARN("TrackerConnectivityProbe: failed to launch: unknown exception");
        nextProbeAt_ = now + smatchet::kProbeAggressiveInterval;
    }
}

bool ConnectivityMonitorService::ConsumeFieldCatalogRefetchAfterLiveTicketSync() {
    return fieldCatalogRefetchAfterLiveTicketSyncPending_.exchange(false, std::memory_order_acq_rel);
}

void ConnectivityMonitorService::RequestDeferredLiveTrackerBackendSuccessNotify() const {
    if (!deps_.FocusedBackendShared()) {
        return;
    }
    deferredLiveTrackerBackendSuccessNotify_.store(true, std::memory_order_release);
}

void ConnectivityMonitorService::applyLiveTrackerReachabilityAfterSuccessfulBackendRequest_() {
    if (!deps_.FocusedBackendShared()) {
        return;
    }
    // Real traffic just proved reachability: while already healthy, the probe has nothing to add
    // until a full relaxed interval passes without another success.
    const bool wasHealthy = lastState_.load() == TrackerConnectivityState::AuthenticatedReachable;
    nextProbeAt_ =
        smatchet::NextProbeAfterLiveSuccess(nextProbeAt_, std::chrono::steady_clock::now(), wasHealthy, probeInFlight_);
    consecutiveDegradedProbes_ = 0;
    probeReportedLoss_ = false; // the tracker answered a request
    lastState_ = TrackerConnectivityState::AuthenticatedReachable;
    ClearLastTicketSyncWarning();
    // Clear the LIVE-focus catalog warning once: the adapter latches the focused catalog so the
    // check/clear/bump stay on the SAME context even if focus moves between deps calls (Pillar 3).
    if (!deps_.FocusedFieldCatalogWarning().empty()) {
        deps_.ClearFocusedFieldCatalogWarning();
        deps_.BumpFocusedFieldCatalogRevision();
        fieldCatalogRefetchAfterLiveTicketSyncPending_.store(true, std::memory_order_release);
    }
}

bool ConnectivityMonitorService::ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny() {
    if (!deferredLiveTrackerBackendSuccessNotify_.exchange(false, std::memory_order_acq_rel)) {
        return false;
    }
    applyLiveTrackerReachabilityAfterSuccessfulBackendRequest_();
    return true;
}

namespace {

std::string TruncateTrackerBannerDetail(const std::string& s, std::size_t maxLen) {
    if (s.size() <= maxLen) {
        return s;
    }
    if (maxLen <= 3) {
        return "...";
    }
    return s.substr(0, maxLen - 3) + "...";
}

std::string CatalogOfflineTechnicalSuffix(const std::string& cw) {
    if (cw.empty()) {
        return std::string();
    }
    // Every AppController catalog warning embeds the raw fetch error after one shared marker
    // (CatalogOfflinePolicyPure.h), so match the marker rather than per-wording prefixes.
    const std::string detail = smatchet::catalogoffline::ExtractLastFetchFailedDetail(cw);
    if (!detail.empty()) {
        // The suffix embeds the raw fetch error (cpr transport / backend text) — scrub
        // secret-shaped tokens before it reaches the banner (reuses the AI-side redactor).
        return RedactHttpBodyForLog(detail);
    }
    if (smatchet::catalogoffline::IsStartupSnapshotWarning(cw)) {
        return std::string();
    }
    return TruncateTrackerBannerDetail(RedactHttpBodyForLog(cw), 100);
}

std::string TicketOfflineTechnicalSuffix(const std::string& tw) {
    if (tw.empty()) {
        return std::string();
    }
    static const char* prefixes[] = {
        "Showing cached issues — live refresh did not complete: ",
        "Showing cached issues — lost connection to tracker: ",
        // ASCII hyphen (some logs / older strings / copy-paste normalization).
        "Showing cached issues - live refresh did not complete: ",
        "Showing cached issues - lost connection to tracker: ",
    };
    for (const char* p : prefixes) {
        const size_t pl = std::strlen(p);
        if (tw.size() >= pl && tw.compare(0, pl, p) == 0) {
            return RedactHttpBodyForLog(tw.substr(pl));
        }
    }
    return TruncateTrackerBannerDetail(RedactHttpBodyForLog(tw), 100);
}

void AppendSessionCatalogNoteToBanner(std::string& out, const std::string* sessionNote) {
    if (!sessionNote || sessionNote->empty()) {
        return;
    }
    if (!out.empty()) {
        out += " ";
    }
    out += "(" + TruncateTrackerBannerDetail(*sessionNote, 90) + ")";
}

} // namespace

TrackerConnectivityBannerForUi ConnectivityMonitorService::GetBannerForUi(const std::string* sessionCatalogNote) const {
    TrackerConnectivityBannerForUi out;
    // LIVE-focus catalog reads through the deps adapter (the adapter latches the focused catalog so
    // both refs come from the SAME context — Pillar 3).
    const std::string ce = deps_.FocusedFieldCatalogError();
    const std::string cw = deps_.FocusedFieldCatalogWarning();
    const std::string tw = LastTicketSyncWarning();
    const bool haveSession = sessionCatalogNote && !sessionCatalogNote->empty();
    const bool haveCw = !cw.empty();
    const bool haveTw = !tw.empty();

    if (!ce.empty()) {
        out.Kind = TrackerConnectivityBannerForUi::Level::Error;
        out.Message = TruncateTrackerBannerDetail(ce, 240);
        if (haveTw) {
            const std::string ts = TicketOfflineTechnicalSuffix(tw);
            // The catalog and the issue search often fail for the same reason: say it once.
            if (!ts.empty() && !EqualsIgnoreCaseAscii(ts, ce)) {
                out.Message += " · Issues: ";
                out.Message += TruncateTrackerBannerDetail(ts, 100);
            }
        }
        AppendSessionCatalogNoteToBanner(out.Message, sessionCatalogNote);
        return out;
    }

    if (!haveCw && !haveTw && haveSession) {
        out.Kind = TrackerConnectivityBannerForUi::Level::Warning;
        out.Message = TruncateTrackerBannerDetail(*sessionCatalogNote, 220);
        return out;
    }

    if (!haveCw && !haveTw) {
        return out;
    }

    out.Kind = TrackerConnectivityBannerForUi::Level::Warning;
    const std::string catSuffix = CatalogOfflineTechnicalSuffix(cw);
    const std::string ticketSuffix = TicketOfflineTechnicalSuffix(tw);
    const bool snapshotCatalogOnly = haveCw && smatchet::catalogoffline::IsStartupSnapshotWarning(cw);

    std::string headline;
    if (haveCw && haveTw) {
        headline = "Offline: issue list and field catalog are not live with tracker.";
    } else if (haveCw) {
        headline = snapshotCatalogOnly ? "Offline: field catalog is a local snapshot until a live refresh succeeds."
                                       : "Offline: field catalog is from cache (not refreshed from tracker).";
    } else if (!lastTicketSyncWarningTransient_ && !smatchet::offline::IsOfflineState(lastState_) &&
               tw.find("Showing cached issues") == 0u) {
        // The tracker answered, but the refresh was refused or unusable: it is not offline.
        out.RefreshRefused = true;
        headline = "The refresh failed: the issue list is from cache.";
    } else {
        headline = "Offline: issue list is from cache (live refresh did not complete).";
    }

    std::string detail;
    if (!catSuffix.empty() && !ticketSuffix.empty()) {
        if (catSuffix == ticketSuffix) {
            detail = catSuffix;
        } else {
            detail = TruncateTrackerBannerDetail(catSuffix, 70) + " · " + TruncateTrackerBannerDetail(ticketSuffix, 70);
        }
    } else if (!catSuffix.empty()) {
        detail = catSuffix;
    } else if (!ticketSuffix.empty()) {
        detail = ticketSuffix;
    }

    out.Message = headline;
    if (!detail.empty()) {
        out.Message += " — ";
        out.Message += TruncateTrackerBannerDetail(detail, 130);
    }
    AppendSessionCatalogNoteToBanner(out.Message, sessionCatalogNote);
    return out;
}

void ConnectivityMonitorService::ForgetTransientTicketSyncWarning() {
    std::lock_guard<std::mutex> lock(ticketSyncWarningMutex_);
    if (lastTicketSyncWarningTransient_) {
        lastTicketSyncWarning_.clear();
        lastTicketSyncWarningTransient_ = false;
    }
}

bool ConnectivityMonitorService::ConsumeTrackerConnectivityRecovery() {
    if (!recoveryPending_) {
        return false;
    }
    recoveryPending_ = false;
    if (recoveryEndedProbedLoss_) {
        // The issues are synced again now. After any other recovery they are still the saved ones for a while, and the
        // banner keeps saying so until a sync succeeds.
        ClearLastTicketSyncWarning();
    }
    deps_.ClearFocusedFieldCatalogWarning();
    const auto now = std::chrono::steady_clock::now();
    deps_.RestartReplayTimers(now);
    LOG_INFO("ConnectivityMonitor: consumed tracker connectivity recovery latch.");
    return true;
}
