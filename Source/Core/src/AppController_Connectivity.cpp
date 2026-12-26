#include "AppController.h"

#include "AppActivity.h"
#include "ConnectivityMonitorService.h"
#include "EditMetaCacheService.h"
#include "IssueTransitionsCacheService.h"
#include "LabelListCacheService.h"
#include "ProjectComponentsCacheService.h"

#include <chrono>
#include <mutex>
#include <string>

// Tracker connectivity surface (god-object decomposition Phase 3): the probe FSM, recovery latch,
// live ticket-sync warning, and the per-frame offline banner were lifted into
// ConnectivityMonitorService. This TU keeps the public AppController methods as thin delegators
// forwarding into `connectivity_`, preserving every signature the UI consumers + the adapter's
// re-pointed ITicketSyncDeps setters depend on. `connectivity_` is constructed eagerly in
// Initialize before the first frame tick, so every delegator below has a live target.

void AppController::TickTrackerConnectivityMonitor(const TrackerConfig& cfg) {
    if (connectivity_) {
        connectivity_->TickTrackerConnectivityMonitor(cfg);
    }
}

TrackerConnectivityBannerForUi
AppController::GetTrackerConnectivityBannerForUi(const std::string* sessionCatalogNote) const {
    if (connectivity_) {
        return connectivity_->GetBannerForUi(sessionCatalogNote);
    }
    return TrackerConnectivityBannerForUi{};
}

bool AppController::ConsumeTrackerConnectivityRecovery() {
    const bool recovered = connectivity_ ? connectivity_->ConsumeTrackerConnectivityRecovery() : false;
    if (recovered) {
        // Pillar 6: clear every lookup's failure backoff so the next use retries live.
        if (transitions_) {
            transitions_->OnConnectivityRecovered();
        }
        if (components_) {
            components_->OnConnectivityRecovered();
        }
        if (labelLists_) {
            labelLists_->OnConnectivityRecovered();
        }
        if (editMeta_) {
            editMeta_->OnConnectivityRecovered();
        }
        {
            std::lock_guard<std::mutex> lock(bulkImportPrefetchKeysMutex_);
            bulkImportPrefetchRetryAfter_.clear();
        }
        // A live sync already refreshes the grid: another one after it would only repeat it.
        recoverySyncUndecided_ = !IsStreamingSyncActive();
        if (connectivity_->RecoveryEndedProbedLoss()) {
            releaseRefusedPanes_();
        }
    }
    return recovered;
}

// A sign-in page or gateway in front of the tracker can refuse every pane during the loss. The focused pane is synced
// by the recovery itself (TakeRecoveryResync); the others are kicked again when next drawn.
void AppController::releaseRefusedPanes_() {
    for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
         it != gridContexts_.end(); ++it) {
        if (it->first != focusedPaneId_ && it->second->lastSyncFailure == smatchet::PaneSyncFailure::Refused) {
            it->second->RearmFirstSync();
        }
    }
}

bool AppController::TakeRecoveryResync() {
    if (!recoverySyncUndecided_) {
        return false;
    }
    const smatchet::RecoverySyncStep step = nextRecoverySyncStep_();
    if (step == smatchet::RecoverySyncStep::Wait) {
        return false;
    }
    recoverySyncUndecided_ = false;
    if (step == smatchet::RecoverySyncStep::Skip &&
        focusedContext().lastSyncFailure == smatchet::PaneSyncFailure::None) {
        connectivity_->ForgetTransientTicketSyncWarning(); // another pane's: this one is not offline
    }
    return step == smatchet::RecoverySyncStep::SyncNow;
}

smatchet::RecoverySyncStep AppController::nextRecoverySyncStep_() const {
    const GridLiveContext& ctx = focusedContext();
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    const bool retryDue = smatchet::ShouldKickInitialSync(now, ctx.initialSyncKicked, ctx.syncRetryAfter,
                                                          smatchet::activity::IsBackgroundIdle(now));
    return smatchet::DecideRecoverySync(connectivity_ && connectivity_->RecoveryEndedProbedLoss(), ctx.lastSyncFailure,
                                        retryDue);
}

bool AppController::ConsumeFieldCatalogRefetchAfterLiveTicketSync() {
    return connectivity_ ? connectivity_->ConsumeFieldCatalogRefetchAfterLiveTicketSync() : false;
}

bool AppController::ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny() {
    return connectivity_ ? connectivity_->ConsumeDeferredLiveTrackerBackendSuccessNotifyIfAny() : false;
}

void AppController::requestDeferredLiveTrackerBackendSuccessNotify_() const {
    if (connectivity_) {
        connectivity_->RequestDeferredLiveTrackerBackendSuccessNotify();
    }
}

void AppController::PushOfflineReplayTimersDuringTransportOutage(std::chrono::steady_clock::time_point now) {
    if (connectivity_) {
        connectivity_->PushOfflineReplayTimersDuringTransportOutage(now);
    }
}

TrackerConnectivityState AppController::GetLastTrackerConnectivityState() const {
    return connectivity_ ? connectivity_->GetLastState() : TrackerConnectivityState::Unknown;
}

void AppController::RequestTrackerProbeNow() {
    if (connectivity_) {
        connectivity_->RequestProbeNow();
    }
}

const std::string& AppController::GetLastTicketSyncWarning() const {
    static const std::string kEmpty;
    return connectivity_ ? connectivity_->LastTicketSyncWarning() : kEmpty;
}
