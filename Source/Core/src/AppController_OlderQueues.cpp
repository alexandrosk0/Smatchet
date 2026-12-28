// AppController_OlderQueues.cpp — the user asked to take over the queued changes that an older version left in its own
// cache file. LocalCacheManager::TakeOverOlderQueues does the work, on a worker.
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=a companion TU defining AppController methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
// clang-format on

#include "Config/CacheBackendKeyPure.h" // LegacyCacheKeyRekeys
#include "ConfigManager.h"
#include "LocalCacheManager.h"
#include "Logger.h"
#include "OfflineQueueService.h"
#include "Persistence/LocalCacheQueueCopy.h"
#include "SmatchetLocalization.h"
#include "Sync/PendingActionQueueService.h"
#include "Ui/SmatchetToast.h" // the result (it has no other UI)

#include <algorithm>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

VoidResult AppController::StartTakeOverOlderQueues() {
    // UI thread.
    const smatchet::persistence::LocalCacheStatus status = GetLocalCacheStatus();
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (IsShuttingDown() || takingOverOlderQueues_ || cacheRecreating_.load() || !cache ||
        status.State != smatchet::persistence::LocalCacheState::Ready || status.UsingLegacyPath ||
        status.RepairSuggested) {
        LOG_TRACE("cache.db: take-over of older queues refused");
        return VoidResult::Err(
            SmatchetLocalization::T("cache.take_over.busy", "The local cache is busy; try again in a moment."));
    }
    std::vector<std::string> paths;
    for (const smatchet::persistence::OlderQueue& queue : status.OlderQueues) {
        if (queue.Rows > 0) {
            paths.push_back(queue.Path);
        }
    }
    if (paths.empty()) {
        return VoidResult::Err(SmatchetLocalization::T("cache.take_over.none", "There are no changes to take over."));
    }
    const std::string note = SmatchetLocalization::T("cache.handed_over_note", smatchet::persistence::kHandedOverNote);
    const std::string focusedKey = focusedContext().CacheBackendKeyCopy();
    const std::string trackerType = focusedKey.substr(0, focusedKey.find('@'));
    const std::weak_ptr<LocalCacheManager> weakCache = cache;
    takingOverOlderQueues_ = true;
    try {
        LaunchBackgroundTask([this, weakCache, paths, note, focusedKey, trackerType]() {
            /* PILLAR2_WORKER_ONLY */ // est-latency: 50-2000 ms (a copy of each older file, waits for its locks)
            OlderQueueTakeOver outcome;
            try {
                const std::shared_ptr<LocalCacheManager> open = weakCache.lock();
                if (!open) {
                    throw std::runtime_error("the local cache was replaced");
                }
                outcome.Result = open->TakeOverOlderQueues(paths, note, &shuttingDown_);
                // The rows carry the older version's keys, so nothing sends them before the last step here is done.
                if (offlineQueue_) {
                    (void)offlineQueue_->RunLegacyProjectSweepOn(*open, trackerType);
                }
                RunOneTimeCacheMigrations_(*open, focusedKey,
                                           smatchet::cache_keys::LegacyCacheKeyRekeys(ConfigManager::Load()));
                outcome.Left = open->FindOlderQueues(paths, &shuttingDown_);
            } catch (const std::exception& ex) {
                LOG_ERROR("AppController: taking over an older version's queue failed: %s", ex.what());
                outcome.Error = ex.what();
            }
            mainThreadDispatcher.PostCompletionToMainThread([this, outcome]() { FinishTakeOverOlderQueues_(outcome); });
        });
    } catch (const std::exception& ex) {
        takingOverOlderQueues_ = false;
        return VoidResult::Err(ex.what());
    }
    return VoidOk();
}

namespace {

void ToastTakeOver(const std::string& text, ToastType type) {
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.local_cache", "Local database"), text, type,
                                          type == ToastType::Success ? 6000 : 15000);
}

/// One toast per result: what was taken over, and every file that is not done.
void ToastTakeOverResult(const LocalCacheManager::TakeOverResult& result) {
    if (result.Rows > 0) {
        ToastTakeOver(SmatchetLocalization::Format("cache.take_over.done",
                                                   "%lld unsent change(s) are in the offline queue now.",
                                                   static_cast<long long>(result.Rows)),
                      ToastType::Success);
    }
    if (result.Parked > 0) {
        ToastTakeOver(SmatchetLocalization::Format("cache.take_over.parked",
                                                   "%lld change(s) may have been sent already. They are in the failed "
                                                   "list; check the tracker before you restore them.",
                                                   static_cast<long long>(result.Parked)),
                      ToastType::Warning);
    }
    for (const std::string& path : result.InUse) {
        ToastTakeOver(SmatchetLocalization::Format("cache.take_over.in_use",
                                                   "The older cache file %s is in use or cannot be read right now. "
                                                   "Close the older version of Smatchet and try again.",
                                                   path.c_str()),
                      ToastType::Warning);
    }
    for (const std::string& path : result.Unreadable) {
        ToastTakeOver(SmatchetLocalization::Format("cache.take_over.unreadable",
                                                   "Not every unsent change in the older cache file %s could be taken "
                                                   "over. The rest stays in that file.",
                                                   path.c_str()),
                      ToastType::Warning);
    }
    for (const std::string& path : result.NotTold) {
        ToastTakeOver(
            SmatchetLocalization::Format(
                "prefs.local_db.older_not_told",
                "The older cache file %s could not be changed. Do not go back to an older version of Smatchet "
                "for now: it would send changes again that this version has taken over.",
                path.c_str()),
            ToastType::Warning);
    }
    if (!result.Failed.empty()) {
        ToastTakeOver(SmatchetLocalization::Format("cache.take_over.failed",
                                                   "The unsent changes could not be taken over: %s",
                                                   result.Failed.c_str()),
                      ToastType::Warning);
    }
    if (result.Rows == 0 && result.Parked == 0 && result.Failed.empty() && result.InUse.empty() &&
        result.Unreadable.empty() && result.NotTold.empty()) {
        ToastTakeOver(SmatchetLocalization::T("cache.take_over.none", "There are no changes to take over."),
                      ToastType::Info);
    }
}

} // namespace

void AppController::FinishTakeOverOlderQueues_(const OlderQueueTakeOver& outcome) {
    // UI thread, no SQLite.
    takingOverOlderQueues_ = false;
    if (offlineQueue_) {
        offlineQueue_->RequestSnapshotRefresh();
    }
    if (pendingActions_) {
        pendingActions_->RequestSnapshotRefresh();
    }
    if (!outcome.Error.empty()) {
        ToastTakeOver(SmatchetLocalization::Format("cache.take_over.failed",
                                                   "The unsent changes could not be taken over: %s",
                                                   outcome.Error.c_str()),
                      ToastType::Warning);
        if (outcome.Result.Rows + outcome.Result.Parked > 0) {
            ToastTakeOverResult(outcome.Result); // only a later step failed; the next start repeats that one
        }
        return;
    }
    smatchet::persistence::LocalCacheStatus status = GetLocalCacheStatus();
    std::vector<smatchet::persistence::OlderQueue> left = outcome.Left;
    for (const smatchet::persistence::OlderQueue& queue : status.OlderQueues) {
        // A file somebody is using counts as empty while they do: it stays on the list.
        const bool inUse = std::find(outcome.Result.InUse.begin(), outcome.Result.InUse.end(), queue.Path) !=
                           outcome.Result.InUse.end();
        const bool listed =
            std::any_of(left.begin(), left.end(),
                        [&queue](const smatchet::persistence::OlderQueue& other) { return other.Path == queue.Path; });
        if (!listed && (inUse || queue.Rows < 0)) {
            left.push_back(queue);
        }
    }
    status.OlderQueues = left;
    status.OlderCachesNotTold = outcome.Result.NotTold;
    SetLocalCacheStatus_(status, false);
    ToastTakeOverResult(outcome.Result);
}
