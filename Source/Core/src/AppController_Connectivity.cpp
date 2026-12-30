#include "AppController.h"

#include "AppActivity.h"
#include "Config/CacheBackendKeyPure.h" // WaitsForWithheldToken, Queued*HoldReason
#include "ConnectivityMonitorService.h"
#include "EditMetaCacheService.h"
#include "GridContextDepsAdapter.h"
#include "IssueTransitionsCacheService.h"
#include "LabelListCacheService.h"
#include "Logger.h"
#include "OfflineFirstPure.h" // IsOfflineState
#include "OfflineQueueService.h"
#include "PendingActionPolicyPure.h" // QueuedAccountOf
#include "Tracker/IssueDraft.h"
#include "Tracker/QueuedDraftHoldPure.h"
#include "ProjectComponentsCacheService.h"
#include "Sync/QueuedRowDiscards.h"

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

OfflineReplayStart AppController::ReplayOfflineQueuesNow(bool dryRun) {
    OfflineReplayStart start;
    const auto refuse = [&start](const char* reason, const char* message) {
        start.Reason = reason;
        start.Message = message;
        return start;
    };
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (!cache) {
        return refuse("cache-unavailable", "The local database is not open.");
    }
    // One latch: the rows counted are the ones a pass started now would send (#2871).
    const LatchedBackend latched = focusedContext().LatchBackend();
    const TrackerConfig cfg = ConfigManager::Load();
    // The replay leaves a row of another site or account queued (Sync/AGENTS.md), so it is not one to send.
    namespace keys = smatchet::cache_keys;
    const auto createMayGo = [&cfg](const PendingCreate& row) {
        IssueDraft draft;
        std::string error;
        return !IssueDraftHelpers::FromJson(row.Payload, draft, error) || // the pass takes it out of the queue
               keys::DraftHoldReason(cfg, row.BackendKey, draft).empty();
    };
    const auto actionMayGo = [&cfg](const PendingActionRecord& row) {
        const std::string mark = keys::QueuedAccountMark(cfg, row.BackendKey).empty()
                                     ? std::string()
                                     : smatchet::pendingaction::QueuedAccountOf(row.PayloadJson);
        return keys::QueuedWriteHoldReason(cfg, row.BackendKey, mark).empty();
    };
    int held = 0;
    const smatchet::sync::QueuedRowDiscards* const discards = QueueDiscards();
    const auto count = [&latched, &held, discards](SyncQueue queue, std::int64_t id, const std::string& rowKey,
                                                   bool replayable, int& mine) {
        if (discards == nullptr || !discards->IsHeld(queue, id)) { // gone for the user, though its Undo is on offer
            ++(rowKey == latched.CacheKey && replayable ? mine : held);
        }
    };
    for (const PendingCreate& row : cache->LoadPendingCreates()) {
        const bool inDraft = offlineQueue_ && offlineQueue_->IsPendingCreateHeld(row.Id);
        count(SyncQueue::Creates, row.Id, row.BackendKey, !inDraft && createMayGo(row), start.Creates);
    }
    for (const PendingFieldEditRecord& row : cache->LoadPendingFieldEdits()) {
        const bool here = keys::QueuedWriteHoldReason(cfg, row.BackendKey, row.QueuedAccount, row.FieldId).empty();
        count(SyncQueue::FieldEdits, row.Id, row.BackendKey, !row.HasMergeConflict && here, start.FieldEdits);
    }
    for (const PendingActionRecord& row : cache->LoadPendingActions()) {
        const bool ready = row.State != PendingActionState::kNeedsReview && actionMayGo(row);
        count(SyncQueue::Actions, row.Id, row.BackendKey, ready, start.Actions);
    }
    if (!latched.Backend || latched.CacheKey.empty()) {
        return refuse("no-tracker", "No tracker is connected.");
    }
    if (cfg.ReadOnlyMode) {
        return refuse("read-only", "Read-only mode is enabled in Preferences.");
    }
    if (smatchet::cache_keys::WaitsForWithheldToken(cfg, latched.CacheKey)) {
        return refuse("token-withheld", "The tracker site changed: enter its token in Preferences first.");
    }
    if (start.Creates + start.FieldEdits + start.Actions == 0) {
        return held == 0 ? refuse("nothing-queued", "Nothing is queued.")
                         : refuse("held-rows",
                                  "The queued changes belong to another tracker or account, wait for your review in "
                                  "the Offline Queue panel, or are open as a new-issue draft.");
    }
    if (!HasFrameLoop()) {
        // The replay runs on the frame ticks, and a one-shot process ends before a pass could.
        return refuse("no-frame-loop", "A one-shot command cannot send queued changes. Start Smatchet: it sends them "
                                       "on its own, or run this command while it is running.");
    }
    if (smatchet::offline::IsOfflineState(GetLastTrackerConnectivityState())) {
        // The replay sends nothing to a tracker known to be down. Ask at once whether it is back; that starts a pass.
        if (!dryRun) {
            RequestTrackerProbeNow();
        }
        return refuse("tracker-offline", "The tracker cannot be reached. The changes are sent once it answers.");
    }
    start.Started = true;
    if (!dryRun) {
        PostCompletionToMainThread([this]() { RetryOfflineQueuesNow(); }); // the replay timers belong to that thread
    }
    return start;
}
