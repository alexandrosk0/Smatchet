#include "AppController.h"

#include "ConnectivityMonitorService.h"
#include "EditMetaCacheService.h"
#include "GridContextDepsAdapter.h"
#include "IssueTransitionsCacheService.h"
#include "LabelListCacheService.h"
#include "Logger.h"
#include "OfflineQueueService.h"
#include "ProjectComponentsCacheService.h"

#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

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
        std::lock_guard<std::mutex> lock(bulkImportPrefetchKeysMutex_);
        bulkImportPrefetchRetryAfter_.clear();
    }
    return recovered;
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

std::string AppController::GetLastTicketSyncWarning() const {
    return connectivity_ ? connectivity_->LastTicketSyncWarning() : std::string();
}

bool AppController::HasOpenViewOf(const std::string& backendKey) const {
    return depsAdapter_ && depsAdapter_->TrackerForQueuedRow(backendKey).Fields != nullptr;
}

template <typename Answer>
void AppController::RunOfflineQueueWork_(const char* what, Answer failed, std::function<Answer()> work,
                                         std::function<void(const Answer&)> onDone) {
    if (offlineQueue_) {
        try {
            LaunchBackgroundTask([this, what, failed, work, onDone]() {
                Answer answer = failed;
                try {
                    answer = work();
                } catch (const std::exception& ex) {
                    LOG_ERROR("AppController: the offline queue %s failed: %s", what, ex.what());
                } catch (...) { // the answer still goes out: the panel waits for it
                    LOG_ERROR("AppController: the offline queue %s failed with a non-std exception", what);
                }
                // Never dropped from a full queue: the panel refuses the next action until this arrives.
                PostCompletionToMainThread([onDone, answer]() { onDone(answer); });
            });
            return;
        } catch (const std::exception& ex) {
            LOG_WARN("AppController: the offline queue %s did not run, no worker could start: %s", what, ex.what());
        }
    }
    onDone(failed);
}

void AppController::RunOfflineRowActionAsync(OfflineRowActionRequest request,
                                             std::function<void(const OfflineRowActionResult&)> onDone) {
    OfflineRowActionResult failed;
    failed.Failed = static_cast<int>(request.Size());
    if (request.Size() == 0) {
        onDone(failed);
        return;
    }
    const auto rows = std::make_shared<const OfflineRowActionRequest>(std::move(request));
    const std::weak_ptr<const void> database = SyncCacheShared();
    RunOfflineQueueWork_<OfflineRowActionResult>(
        "row action", failed, [this, rows, database]() { return offlineQueue_->RunRowActionIn(database, *rows); },
        std::move(onDone));
}

void AppController::ResolveFieldEditConflictAsync(FieldEditResolution resolution, std::function<void(bool)> onDone) {
    const auto chosen = std::make_shared<const FieldEditResolution>(std::move(resolution));
    const std::weak_ptr<const void> database = SyncCacheShared();
    RunOfflineQueueWork_<bool>(
        "conflict resolution", false,
        [this, chosen, database]() {
            if (!offlineQueue_->ResolveFieldEditConflictIn(database, *chosen)) {
                return false;
            }
            offlineQueue_->RestartReplayTimersNow(std::chrono::steady_clock::now());
            return true;
        },
        std::move(onDone));
}

void AppController::DiscardFieldEditAsync(std::int64_t id, std::weak_ptr<const void> database,
                                          std::function<void(FieldEditDiscardOutcome)> onDone) {
    if (IsShuttingDown()) {
        // The undo window that closes with the app: a worker started now can be skipped, and the discarded edit would
        // be back at the next start.
        onDone(offlineQueue_ ? offlineQueue_->DiscardFieldEditIn(database, id) : FieldEditDiscardOutcome::Failed);
        return;
    }
    RunOfflineQueueWork_<FieldEditDiscardOutcome>(
        "discard", FieldEditDiscardOutcome::Failed,
        [this, database, id]() { return offlineQueue_->DiscardFieldEditIn(database, id); }, std::move(onDone));
}
