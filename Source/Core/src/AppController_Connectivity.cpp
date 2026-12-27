#include "AppController.h"

#include "Config/CacheBackendKeyPure.h" // WaitsForWithheldToken, Queued*HoldReason
#include "ConnectivityMonitorService.h"
#include "EditMetaCacheService.h"
#include "IssueTransitionsCacheService.h"
#include "LabelListCacheService.h"
#include "PendingActionPolicyPure.h" // QueuedAccountOf
#include "Sync/QueuedDraftHoldPure.h"
#include "Tracker/IssueDraft.h"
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

const std::string& AppController::GetLastTicketSyncWarning() const {
    static const std::string kEmpty;
    return connectivity_ ? connectivity_->LastTicketSyncWarning() : kEmpty;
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
               smatchet::sync::DraftHoldReason(cfg, row.BackendKey, draft).empty();
    };
    const auto actionMayGo = [&cfg](const PendingActionRecord& row) {
        const std::string mark = keys::QueuedAccountMark(cfg, row.BackendKey).empty()
                                     ? std::string()
                                     : smatchet::pendingaction::QueuedAccountOf(row.PayloadJson);
        return keys::QueuedWriteHoldReason(cfg, row.BackendKey, mark).empty();
    };
    int held = 0;
    const auto count = [&latched, &held](const std::string& rowKey, bool replayable, int& mine) {
        ++(rowKey == latched.CacheKey && replayable ? mine : held);
    };
    for (const PendingCreate& row : cache->LoadPendingCreates()) {
        count(row.BackendKey, createMayGo(row), start.Creates);
    }
    for (const PendingFieldEditRecord& row : cache->LoadPendingFieldEdits()) {
        const bool here = keys::QueuedWriteHoldReason(cfg, row.BackendKey, row.QueuedAccount, row.FieldId).empty();
        count(row.BackendKey, !row.HasMergeConflict && here, start.FieldEdits);
    }
    for (const PendingActionRecord& row : cache->LoadPendingActions()) {
        count(row.BackendKey, row.State != PendingActionState::kNeedsReview && actionMayGo(row), start.Actions);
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
                                  "The queued changes belong to another tracker or account, or wait for your review "
                                  "in the Offline Queue panel.");
    }
    if (!HasFrameLoop()) {
        // The replay runs on the frame ticks, and a one-shot process ends before a pass could.
        return refuse("no-frame-loop", "A one-shot command cannot send queued changes. Start Smatchet: it sends them "
                                       "on its own, or run this command while it is running.");
    }
    start.Started = true;
    if (!dryRun) {
        PostCompletionToMainThread([this]() { RetryOfflineQueuesNow(); }); // the replay timers belong to that thread
    }
    return start;
}
