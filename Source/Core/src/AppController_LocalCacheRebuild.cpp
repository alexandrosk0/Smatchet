// AppController_LocalCacheRebuild.cpp — the local-cache recreate / repair half of the local-cache database block,
// split out of AppController_LocalCacheDb.cpp (behavior-preserving TU split under the 1,200-line TU ceiling). The
// method DECLARATIONS stay in AppController.h. This TU holds the rebuild entry points, the recreate worker (withdraw,
// release, repair or wipe, reopen) and the UI-thread finish that rereads every pane; the startup open, reopen,
// shutdown flush, test seams and retention sweep stay in AppController_LocalCacheDb.cpp. The file-local helpers used
// only by the rebuild (RemoveLocalCacheDbFiles, PurgeDownloadedFileCaches, StampRebuiltCacheMigrations,
// ToastCacheRebuildOutcome) moved with it in anonymous namespaces. This TU never touches the pImpl.
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of AppController_LocalCacheDb.cpp, a companion TU defining the AppController local-cache recreate and repair methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
#include "AttachmentAppUpdateService.h"
#include "LeftViewHistoryService.h"
// clang-format on

#include "Config/CacheBackendKeyPure.h" // LegacyCacheKeyRekeys
#include "ConfigManager.h"
#include "LocalCacheManager.h"
#include "Logger.h"
#include "Persistence/LocalCacheQueueLedger.h"
#include "SmatchetFieldIconRender.h"
#include "SmatchetLocalization.h"
#include "Ui/SmatchetToast.h" // the completion toast (the recreate has no other UI)
// The cache recreate drives per-context streaming-sync teardown through
// GridLiveContext::ticketSync_ and clears OfflineQueueService state via offlineQueue_; both are
// member unique_ptrs that AppController.h only forward-declares, so the pointees must be complete
// here for the destructor and method calls.
#include "OfflineQueueService.h"
#include "Sync/PendingActionQueueService.h"
#include "Sync/CacheRecreateReportPure.h"
#include "Sync/CacheRecreateReportText.h"
#include "TicketSyncService.h"

#include <ghc/filesystem.hpp>

#include <chrono>
#include <cstddef>
#include <ctime>
#include <exception>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

// Deletes the database file and its -wal/-shm sidecars. `anyRemoved` is set once the database file itself is
// gone, so a caller can tell a wipe that removed the rows from one that left them in place.
//
// Every file is first moved aside to a `.wipe` name, and a move that fails puts the moved ones back. A file
// SQLite still holds open cannot be moved on Windows, so the usual failure leaves the database, its WAL and
// its rows exactly as they were. Only then are the staged files deleted, the database first: if that fails
// everything is restored. Once it is gone, a sidecar that will not delete stays under its `.wipe` name, where
// a reopen at the original path cannot pick it up, and the wipe reports an error naming it (with
// `anyRemoved` set), since that file can still hold cached data.
VoidResult RemoveLocalCacheDbFiles(const std::string& dbPathUtf8, bool& anyRemoved) {
    anyRemoved = false;
    namespace fs = ghc::filesystem;
    std::error_code ec;
    fs::path p(dbPathUtf8);
    if (!p.is_absolute()) {
        p = fs::absolute(p, ec);
        if (ec) {
            return VoidResult::Err("Could not resolve database path: " + ec.message());
        }
    }
    const std::string stem = p.string();
    const fs::path paths[3] = {p, fs::path(stem + "-wal"), fs::path(stem + "-shm")};
    std::vector<std::pair<fs::path, fs::path>> staged; // {original, staged}, database first when present
    const auto restore = [&staged]() {
        for (const auto& f : staged) {
            std::error_code rec;
            fs::rename(f.second, f.first, rec);
            if (rec) {
                LOG_WARN("Cache wipe: could not restore %s from %s: %s", f.first.string().c_str(),
                         f.second.string().c_str(), rec.message().c_str());
            }
        }
    };
    for (const auto& f : paths) {
        ec.clear();
        if (!fs::exists(f, ec)) {
            if (ec) {
                // A file that cannot be inspected is not known to be gone. Reopening it as the "fresh"
                // database would mark its one-time migrations done without moving its rows.
                restore();
                return VoidResult::Err("Could not inspect " + f.string() + ": " + ec.message());
            }
            continue;
        }
        const fs::path aside(f.string() + ".wipe");
        fs::rename(f, aside, ec);
        if (ec) {
            restore();
            return VoidResult::Err("Could not remove " + f.string() + ": " + ec.message());
        }
        staged.emplace_back(f, aside);
    }
    std::string leftovers;
    for (std::size_t i = 0; i < staged.size(); ++i) {
        ec.clear();
        fs::remove(staged[i].second, ec);
        if (!ec) {
            if (staged[i].first == p) {
                anyRemoved = true;
            }
            continue;
        }
        if (staged[i].first == p) {
            restore();
            return VoidResult::Err("Could not remove " + p.string() + ": " + ec.message());
        }
        LOG_WARN("Cache wipe: left %s behind (%s); it is no longer at the database's path.",
                 staged[i].second.string().c_str(), ec.message().c_str());
        leftovers += (leftovers.empty() ? "" : ", ") + staged[i].second.string() + " (" + ec.message() + ")";
    }
    if (!leftovers.empty()) {
        return VoidResult::Err("Removed the database but could not remove " + leftovers + ".");
    }
    return VoidOk();
}

} // namespace

VoidResult AppController::StartRecreateLocalCacheDatabase(
    std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone) {
    return StartCacheRebuild_(false, std::move(onDone));
}

VoidResult
AppController::StartRepairLocalCacheDatabase(std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone) {
    return StartCacheRebuild_(true, std::move(onDone));
}

VoidResult AppController::StartCacheRebuild_(bool repair,
                                             std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone) {
    // UI thread. While the startup open runs, the gate is already up for it: say so instead of "already recreating".
    if (IsLocalCacheOpening()) {
        return VoidResult::Err(smatchet::sync::CacheRecreateStartRefusal(false, false, false, true, true));
    }
    if (takingOverOlderQueues_) { // it holds the cache and would only make the rebuild time out
        return VoidResult::Err(
            SmatchetLocalization::T("cache.take_over.busy", "The local cache is busy; try again in a moment."));
    }
    // The gate goes up first, so two callers cannot both start; a refusal lowers it again.
    bool expected = false;
    if (!cacheRecreating_.compare_exchange_strong(expected, true)) {
        return VoidResult::Err(smatchet::sync::CacheRecreateStartRefusal(false, false, true));
    }
    const smatchet::persistence::LocalCacheStatus status = GetLocalCacheStatus();
    const bool notReady = localCacheState_.load(std::memory_order_acquire) !=
                          static_cast<std::uint8_t>(smatchet::persistence::LocalCacheState::Ready);
    const std::string refusal =
        repair
            ? smatchet::sync::CacheRepairStartRefusal(localCacheDbPath_.empty(), backgroundTasks_.HasBegunShutdown(),
                                                      false, notReady, IsLocalCacheOpening(), status.UsingLegacyPath,
                                                      status.RepairSuggested)
            : smatchet::sync::CacheRecreateStartRefusal(localCacheDbPath_.empty(), backgroundTasks_.HasBegunShutdown(),
                                                        false, notReady, IsLocalCacheOpening(), status.UsingLegacyPath);
    if (!refusal.empty()) {
        cacheRecreating_.store(false);
        LOG_TRACE("cache.rebuild: %s refused (not_ready=%d legacy=%d repair_suggested=%d): %s",
                  repair ? "repair" : "recreate", notReady ? 1 : 0, status.UsingLegacyPath ? 1 : 0,
                  status.RepairSuggested ? 1 : 0, refusal.c_str());
        return VoidResult::Err(refusal);
    }
    if (cacheRecreateWorker_.joinable()) {
        cacheRecreateWorker_.join(); // the previous run posted its completion as its last step: an instant join
    }

    // The recreate worker joins the sync threads handed out here (the UI thread never does).
    std::vector<TicketSyncService*> services;
    const std::shared_ptr<std::vector<std::thread>> syncThreads = QuiescePaneSyncsForCacheGate_(services);
    const std::size_t syncThreadCount = syncThreads->size(); // the vector is the worker's once it runs (#3524)
    const std::string focusedCacheKey = focusedContext().CacheBackendKeyCopy();
    try {
        cacheRecreateWorker_ = StartCacheGateThread_([this, syncThreads, focusedCacheKey, repair, onDone]() {
            RunCacheRecreateWorker_(syncThreads, focusedCacheKey, repair, onDone);
        });
    } catch (const std::exception& ex) {
        // No worker could start: undo the gate, but only once the sync threads handed out above are joined off the
        // UI thread (a request on the wire runs to its own timeout). The services are looked up again then: a pane
        // can close while the gate is parked.
        LOG_TRACE("cache.rebuild: %s worker start failed: undoing the gate", repair ? "repair" : "recreate");
        ParkCacheGateSyncThreads_(syncThreads, [this]() {
            LiftPaneSyncGates_(false, true);
            cacheRecreating_.store(false);
        });
        return VoidResult::Err(
            std::string(repair ? "Could not start the cache repair: " : "Could not start the cache recreate: ") +
            ex.what());
    }
    LOG_INFO("AppController: local cache %s started (%zu pane sync worker(s) to stop).", repair ? "repair" : "recreate",
             syncThreadCount);
    return VoidOk();
}

void AppController::JoinCacheRecreateWorker_() {
    cacheRecreateAbort_.store(true);
    if (cacheRecreateWorker_.joinable()) {
        cacheRecreateWorker_.join();
    }
    // Shutdown: the services were cancelled when the gate parked, so these waits are the same in-flight request
    // CancelAndJoinAllPaneStreamingSyncs would wait on next. The parked Finish is dropped (nothing publishes now).
    if (cacheGateJoiner_.joinable()) {
        cacheGateJoiner_.join();
    }
    if (parkedCacheGate_ && parkedCacheGate_->SyncThreads) {
        for (std::thread& t : *parkedCacheGate_->SyncThreads) {
            if (t.joinable()) {
                t.join();
            }
        }
    }
    parkedCacheGate_.reset();
}

std::thread AppController::StartCacheGateThread_(std::function<void()> body) {
    if (failCacheGateThreadStartsForTest_ > 0) {
        --failCacheGateThreadStartsForTest_;
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again),
                                "cache gate thread start failed (test seam)");
    }
    return std::thread(std::move(body));
}

void AppController::ParkCacheGateSyncThreads_(std::shared_ptr<std::vector<std::thread>> syncThreads,
                                              std::function<void()> finish) {
    // UI thread.
    std::size_t pending = 0;
    if (syncThreads) {
        for (const std::thread& t : *syncThreads) {
            pending += t.joinable() ? 1U : 0U;
        }
    }
    if (pending == 0) {
        LOG_TRACE("cache.gate: no pane sync worker to wait for: finishing now");
        finish();
        return;
    }
    // A gate is only ever parked behind a raised cacheRecreating_, and every launch is refused or gated while it is
    // up, so a second park cannot replace a first one.
    parkedCacheGate_ = std::make_unique<ParkedCacheGate>();
    parkedCacheGate_->SyncThreads = std::move(syncThreads);
    parkedCacheGate_->Finish = std::move(finish);
    LOG_TRACE("cache.gate: parked until %zu pane sync worker(s) stop; the gate stays up", pending);
    if (!TryStartCacheGateJoiner_()) {
        LOG_WARN("AppController: the cache gate joiner could not start; retrying every frame until it does");
    }
}

bool AppController::TryStartCacheGateJoiner_() {
    // UI thread, with a parked gate whose joiner has not started.
    parkedCacheGateRetryAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    if (cacheGateJoiner_.joinable()) {
        cacheGateJoiner_.join(); // the previous joiner posted its Finish as its last step: an instant join
    }
    const std::shared_ptr<std::vector<std::thread>> threads = parkedCacheGate_->SyncThreads;
    const std::function<void()> finish = parkedCacheGate_->Finish;
    try {
        cacheGateJoiner_ = StartCacheGateThread_([this, threads, finish]() {
            for (std::thread& t : *threads) {
                if (t.joinable()) {
                    t.join();
                }
            }
            threads->clear();
            LOG_TRACE("cache.gate: the parked pane sync workers stopped: finishing on the UI thread");
            mainThreadDispatcher.PostCompletionToMainThread([finish]() { finish(); });
        });
    } catch (const std::exception& ex) {
        LOG_TRACE("cache.gate: joiner start failed (%s); retrying", ex.what());
        return false;
    }
    parkedCacheGate_.reset(); // the joiner owns the threads now; the park is over
    return true;
}

void AppController::TickParkedCacheGate_() {
    // UI thread, once per frame.
    if (!parkedCacheGate_ || backgroundTasks_.HasBegunShutdown()) {
        return;
    }
    if (std::chrono::steady_clock::now() < parkedCacheGateRetryAt_) {
        return;
    }
    if (TryStartCacheGateJoiner_()) {
        LOG_INFO("AppController: the cache gate joiner started after an earlier thread start failure");
    }
}

std::vector<TicketSyncService*> AppController::CollectPaneSyncServices_() {
    std::vector<TicketSyncService*> services;
    services.reserve(gridContexts_.size() + 1);
    for (auto& entry : gridContexts_) {
        if (entry.second && entry.second->ticketSync_) {
            services.push_back(entry.second->ticketSync_.get());
        }
    }
    // The focused context may be a retired husk (ADR-0012 graveyard) outside the live map. When it is a live
    // entry instead, the duplicate is harmless: BeginCacheTeardown / EndCacheTeardown are idempotent.
    if (focusedContext().ticketSync_) {
        services.push_back(focusedContext().ticketSync_.get());
    }
    return services;
}

void AppController::RunCacheRecreateWorker_(std::shared_ptr<std::vector<std::thread>> syncThreads,
                                            std::string focusedCacheKey, bool repair,
                                            std::function<void(const smatchet::sync::CacheRecreateOutcome&)> onDone) {
    // All flagged before any is joined (Start), so the wait is about one in-flight request, not one per pane.
    for (std::thread& t : *syncThreads) {
        if (t.joinable()) {
            t.join();
        }
    }
    syncThreads->clear();
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    smatchet::sync::CacheRecreateOutcome outcome;
    try {
        outcome = RecreateCacheFilesOnWorker_(focusedCacheKey, repair);
    } catch (const std::exception& ex) {
        outcome = smatchet::sync::CacheRecreateOutcome();
        outcome.Repaired = repair;
        outcome.Error = ex.what();
    } catch (...) {
        outcome = smatchet::sync::CacheRecreateOutcome();
        outcome.Repaired = repair;
        outcome.Error = "unknown error";
    }
    LOG_TRACE(
        "cache.rebuild: %s worker done in %lld ms: ok=%d wiped=%d recovered_rows=%lld incomplete_tables=%zu "
        "error='%s'",
        repair ? "repair" : "recreate",
        static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count()),
        outcome.Ok ? 1 : 0, outcome.Wiped ? 1 : 0, static_cast<long long>(outcome.RecoveredRows),
        outcome.IncompleteTables.size(), outcome.Error.c_str());
    // A completion is never dropped for a full queue; at shutdown the post is a no-op and the process is ending.
    mainThreadDispatcher.PostCompletionToMainThread(
        [this, outcome, onDone]() { FinishCacheRecreate_(outcome, onDone); });
}

bool AppController::WithdrawCacheOnUiThread_(std::shared_ptr<LocalCacheManager>& outOldCache) {
    auto handedBack = std::make_shared<std::promise<std::shared_ptr<LocalCacheManager>>>();
    std::future<std::shared_ptr<LocalCacheManager>> future = handedBack->get_future();
    // atomic_exchange: from this point every reader sees no cache, and the old one is held only by whoever latched it
    // before. Doing it on the UI thread, between frames, means no UI code holds a raw pointer into it (the sync
    // deps hand those out), so it can be closed on this worker without a use-after-free on the UI thread.
    mainThreadDispatcher.PostCompletionToMainThread([this, handedBack]() {
        handedBack->set_value(std::atomic_exchange(&Cache, std::shared_ptr<LocalCacheManager>()));
    });
    handedBack.reset(); // the posted task is now the promise's sole owner: a task the dispatcher drops breaks it
    while (future.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
        if (cacheRecreateAbort_.load() || backgroundTasks_.HasBegunShutdown()) {
            LOG_TRACE("cache.rebuild: withdraw abandoned: shutting down");
            return false;
        }
    }
    try {
        outOldCache = future.get();
    } catch (const std::future_error&) {
        LOG_TRACE("cache.rebuild: withdraw abandoned: the UI-thread post was discarded");
        return false; // the post was discarded (shutdown)
    }
    LOG_TRACE("cache.rebuild: withdrew the cache on the UI thread (%s)", outOldCache ? "a cache was open" : "none");
    return true;
}

bool AppController::ReleaseWithdrawnCache_(std::shared_ptr<LocalCacheManager> oldCache, std::string& outError) {
    if (!oldCache) {
        return true; // there was no cache open: nothing holds the files
    }
    // The files may be deleted only once the old LocalCacheManager is destroyed and SQLite has closed them. A holder
    // still running (a Lua / MCP bind, a chat persist write, a queued save that locked its weak_ptr) keeps the handle
    // open: deleting under it fails on Windows with a sharing violation, and on POSIX unlinks the file under the live
    // handle, so that holder's commits land in a file nothing reads again, and its later close can checkpoint and
    // delete the -wal / -shm files the new database has opened at the same paths.
    const std::chrono::milliseconds budget((std::max)(0LL, cacheRecreateHolderWaitMs_.load()));
    const std::shared_ptr<LocalCacheCloseSignal> closed = oldCache->CloseSignal();
    const bool damaged = oldCache->CorruptionSuspected();
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + budget;
    while (oldCache.use_count() > 1 && !cacheRecreateAbort_.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const long holdersAtDeadline = oldCache.use_count();
    LOG_TRACE("cache.rebuild: release: %ld other holder(s) after the %lld ms wait", holdersAtDeadline - 1,
              static_cast<long long>(budget.count()));
    const std::weak_ptr<LocalCacheManager> oldCacheWeak = oldCache;
    oldCache.reset();
    if (const std::shared_ptr<LocalCacheManager> stillHeld = oldCacheWeak.lock()) {
        // Still in use: keep it, report the recreate as failed with nothing wiped; the user retries once it lets go.
        LOG_WARN("AppController::StartRecreateLocalCacheDatabase: the old cache still had %ld other owner(s) after the "
                 "bounded wait; nothing was deleted and the old cache is back in place.",
                 holdersAtDeadline - 1);
        std::atomic_store(&Cache, stillHeld);
        outError = "The local cache is still in use by a background task. Nothing was deleted; try again in a moment.";
        return false;
    }
    // No owner is left, but if one let go after the wait its thread runs the destructor, not this one: wait for that
    // close to finish (already done when this thread dropped the last reference). Shutdown stops the wait.
    const std::chrono::steady_clock::time_point closeDeadline = std::chrono::steady_clock::now() + budget;
    bool closedInTime = closed->WaitFor(std::chrono::milliseconds(0));
    while (!closedInTime && !cacheRecreateAbort_.load() && std::chrono::steady_clock::now() < closeDeadline) {
        closedInTime = closed->WaitFor(std::chrono::milliseconds(50));
    }
    if (closedInTime) {
        LOG_TRACE("cache.rebuild: release: the old cache is closed");
        return true;
    }
    if (cacheRecreateAbort_.load()) {
        outError = "Application is shutting down."; // nothing deleted, and no reopen while the app tears down
        return false;
    }
    LOG_WARN("AppController::StartRecreateLocalCacheDatabase: the old cache did not finish closing in time; nothing "
             "was deleted and the file is reopened.");
    outError = "The local cache is still closing. Nothing was deleted; try again in a moment.";
    ReopenUnchangedCache_(damaged, outError);
    return false;
}

void AppController::ReopenUnchangedCache_(bool damaged, std::string& outError) {
    LocalCacheManager::OpenOptions options;
    options.Abort = &cacheRecreateAbort_;
    options.CorruptionKnown = damaged; // or the repair would not be offered again (#3011)
    try {
        std::atomic_store(&Cache, std::make_shared<LocalCacheManager>(localCacheDbPath_, options));
    } catch (const std::exception& ex) {
        outError += std::string(" Failed to reopen database: ") + ex.what();
    }
}

namespace {

// Clears the downloaded attachment copies and field-icon files (worker only; best effort, never throws).
void PurgeDownloadedFileCaches(AttachmentAppUpdateService* attachments) {
    try {
        const std::size_t attachmentCopies = attachments != nullptr ? attachments->PurgeLocalAttachmentCache() : 0;
        const std::size_t iconFiles = SmatchetFieldIconRender::PurgeDiskCache();
        LOG_INFO("AppController: recreate cleared %zu attachment copies and %zu icon files", attachmentCopies,
                 iconFiles);
    } catch (const std::exception& ex) {
        LOG_WARN("AppController: clearing the downloaded file caches failed: %s", ex.what());
    }
}

// The one-time stamps a rebuilt file needs before it is published (worker only; never throws): the recreate's file
// is empty and a repaired file carries only the queues, so each stamp either records "nothing to migrate" or finishes
// a migration the salvage did not bring across. Every step is gated on its own `cache_meta` flag, so a flag the
// salvage copied makes the step a no-op.
void StampRebuiltCacheMigrations(LocalCacheManager& fresh, const std::string& focusedCacheKey, bool carriesQueues,
                                 const char* what) {
    try {
        (void)fresh.RunOneTimeLegacyDropPendingAtMaxAttempts();
        std::string unstampedRowsKey = focusedCacheKey;
        std::vector<std::pair<std::string, std::string>> rekeys;
        if (carriesQueues) {
            const TrackerConfig cfg = ConfigManager::Load();
            unstampedRowsKey = smatchet::cache_keys::CacheKeyForUnstampedRows(cfg, focusedCacheKey);
            rekeys = smatchet::cache_keys::LegacyCacheKeyRekeys(cfg);
        }
        // Fresh DB — nothing to copy, but stamp the tickets_v2 migration flag so the one-time
        // sweep never runs against rows written after this point (multi-grid Slice 1b).
        (void)fresh.RunOneTimeTicketsV2CopyMigration(unstampedRowsKey);
        // Same for the pending-queue backend_key stamp (Slice 1c) — fresh DB, nothing to stamp,
        // but consume the one-time flag so it never runs against rows written after this point.
        (void)fresh.RunOneTimePendingQueueBackendKeyStamp(unstampedRowsKey);
        // And the site-key re-key (#2268). Queue rows a repair carried over may still sit under an old site key, where
        // nothing would ever replay them; a fresh file holds no rows, so an empty list only sets the flag.
        (void)fresh.RunOneTimeCacheIdentityRekey(rekeys);
    } catch (const std::exception& ex) {
        LOG_WARN("AppController::%s legacy cleanup: %s", what, ex.what());
    } catch (...) {
        LOG_WARN("AppController::%s legacy cleanup: unknown exception", what);
    }
}

// The user-facing result of a finished recreate or repair (UI thread).
void ToastCacheRebuildOutcome(const smatchet::sync::CacheRecreateOutcome& outcome) {
    const std::string title = std::string(SmatchetLocalization::T("toast.local_db_error_title", "Local database"));
    if (outcome.Ok && outcome.Repaired) {
        const std::string text =
            smatchet::sync::DescribeCacheRepairSuccess(outcome, smatchet::sync::LocalizedCacheRebuildReportStrings());
        LOG_INFO("AppController: local cache repaired (%lld row(s) carried over, damaged file at %s).",
                 static_cast<long long>(outcome.RecoveredRows), outcome.QuarantinedPath.c_str());
        SmatchetToastManager::Instance().Push(
            title, text, outcome.IncompleteTables.empty() ? ToastType::Success : ToastType::Warning, 8000);
    } else if (outcome.Ok && !outcome.Warning.empty()) {
        LOG_WARN("AppController: local cache recreated, with a leftover file: %s", outcome.Warning.c_str());
        SmatchetToastManager::Instance().Push(
            title,
            std::string(SmatchetLocalization::T("toast.local_db_recreated_leftover",
                                                "Local database recreated; refreshing issues. ")) +
                outcome.Warning,
            ToastType::Warning, 6000);
    } else if (outcome.Ok) {
        LOG_INFO("AppController: local cache recreated.");
        SmatchetToastManager::Instance().Push(
            std::string(SmatchetLocalization::T("toast.success", "Success")),
            std::string(
                SmatchetLocalization::T("toast.local_db_recreated", "Local database recreated; refreshing issues.")),
            ToastType::Success, 4000);
    } else {
        LOG_WARN("AppController: local cache %s failed: %s", outcome.Repaired ? "repair" : "recreate",
                 smatchet::sync::DescribeCacheRecreateOutcome(outcome).c_str()); // the log stays in English
        SmatchetToastManager::Instance().Push(title, smatchet::sync::DescribeCacheRecreateOutcomeLocalized(outcome),
                                              ToastType::Error, 6000);
    }
}

} // namespace

void AppController::RepairCacheFileOnWorker_(const std::string& focusedCacheKey,
                                             smatchet::sync::CacheRecreateOutcome& outcome) {
    std::string movedTo; // set by the constructor once the damaged file is out of the way
    LocalCacheManager::OpenOptions options;
    options.Abort = &cacheRecreateAbort_;
    options.QuarantineExistingFile = true;
    options.QuarantinedTo = &movedTo;
    options.FailAfterQuarantineForTest = repairFailAfterQuarantineForTest_;
    std::shared_ptr<LocalCacheManager> fresh;
    LOG_TRACE("cache.rebuild: repair: opening with quarantine of the existing file");
    try {
        fresh = std::make_shared<LocalCacheManager>(localCacheDbPath_, options);
    } catch (const std::exception& ex) {
        outcome.Error = ex.what();
        LOG_TRACE("cache.rebuild: repair: the quarantine open failed (moved=%d): %s", movedTo.empty() ? 0 : 1,
                  ex.what());
        if (movedTo.empty()) {
            // The file never moved: put it back in use the ordinary way (a corrupt one is rebuilt by the constructor
            // itself), so the app is where it was before the repair was tried.
            ReopenUnchangedCache_(true, outcome.Error);
            return;
        }
        // The file moved and the fresh open then failed: the queued rows now live only in the moved copy, which the
        // database still owes. Any open settles that, so try once more; if this one fails too, the next start does it.
        LOG_WARN("AppController: the repair moved the damaged cache to %s but the fresh open failed (%s); opening "
                 "again, which recovers the queue from there.",
                 movedTo.c_str(), ex.what());
        outcome.Wiped = true;
        outcome.QuarantinedPath = movedTo;
        LocalCacheManager::OpenOptions retry;
        retry.Abort = &cacheRecreateAbort_;
        try {
            fresh = std::make_shared<LocalCacheManager>(localCacheDbPath_, retry);
        } catch (const std::exception& again) {
            outcome.Error += std::string("; the retry failed too: ") + again.what() + ". Your queued changes are in " +
                             movedTo + " and are recovered at the next start.";
            return;
        }
        outcome.Error.clear();
    }
    const smatchet::persistence::LocalCacheRecoveryReport& report = fresh->RecoveryReport();
    outcome.Wiped = true; // the damaged file is moved aside from here on
    outcome.RecoveredRows = report.SalvagedRows;
    outcome.IncompleteTables = report.IncompleteTables;
    outcome.QuarantinedPath = report.QuarantinedPath;
    LOG_TRACE("cache.rebuild: repair: quarantined to '%s', salvaged %lld row(s), %zu table(s) incomplete",
              report.QuarantinedPath.c_str(), static_cast<long long>(report.SalvagedRows),
              report.IncompleteTables.size());
    StampRebuiltCacheMigrations(*fresh, focusedCacheKey, true, "RepairLocalCacheDatabase");
    std::atomic_store(&Cache, fresh); // published only once it is fully set up
    outcome.Ok = true;
}

smatchet::sync::CacheRecreateOutcome AppController::RecreateCacheFilesOnWorker_(const std::string& focusedCacheKey,
                                                                                bool repair) {
    smatchet::sync::CacheRecreateOutcome outcome;
    outcome.Repaired = repair;
    std::shared_ptr<LocalCacheManager> oldCache;
    if (!WithdrawCacheOnUiThread_(oldCache)) {
        outcome.Error = "Application is shutting down.";
        return outcome;
    }
    // Background tasks that still use the old cache hold a shared_ptr to it, and ReleaseWithdrawnCache_ waits for those
    // with a limit; a task that does not (a download) is not waited for (#3012). Code that uses the raw pointer of
    // `deps_.Cache()` runs on the UI thread or on a pane sync thread, which was joined before this.
    const bool damaged = oldCache && oldCache->CorruptionSuspected();
    if (!ReleaseWithdrawnCache_(std::move(oldCache), outcome.Error)) {
        return outcome; // nothing deleted; a cache is back in `Cache`
    }
    if (repair) {
        RepairCacheFileOnWorker_(focusedCacheKey, outcome);
        return outcome;
    }

    bool anyRemoved = false;
    const VoidResult removeResult = RemoveLocalCacheDbFiles(localCacheDbPath_, anyRemoved);
    outcome.Wiped = anyRemoved;
    LOG_TRACE("cache.rebuild: recreate: file removal ok=%d any_removed=%d", removeResult.has_value() ? 1 : 0,
              anyRemoved ? 1 : 0);
    if (!removeResult.has_value() && !anyRemoved) {
        outcome.Error = removeResult.error();
        ReopenUnchangedCache_(damaged, outcome.Error);
        return outcome;
    }

    outcome.Wiped = true; // the database is gone from here on, whatever happens to the new one
    // "Recreate" starts empty: what the old database still had to take over or settle goes with it. The files those
    // notes name stay on disk.
    std::string noteError;
    if (!smatchet::persistence::WriteOwedQueues(localCacheDbPath_, {}, noteError) ||
        !smatchet::persistence::WriteQueueCopies(localCacheDbPath_, {}, noteError)) {
        LOG_WARN("AppController: the recreated cache still has notes of the old one: %s", noteError.c_str());
    }
    // Downloaded attachment copies and field icons are cache of the same kind: re-fetched on demand, and keyed to
    // the site and account the database described. "Recreate" clears them too (best effort, per file; a file a
    // viewer holds open is skipped). Runs only after the database files went, so a recreate that is refused or
    // fails earlier deletes nothing.
    PurgeDownloadedFileCaches(attachmentAppUpdate_.get());
    // The database went but a sidecar would not: the new database still gets its one-time stamps below (an
    // unstamped fresh file would run those migrations against rows written later), and the leftover is reported.
    const std::string leftover = removeResult.has_value() ? std::string() : removeResult.error();
    std::shared_ptr<LocalCacheManager> fresh;
    try {
        fresh = std::make_shared<LocalCacheManager>(localCacheDbPath_);
    } catch (const std::exception& ex) {
        outcome.Error = std::string("Failed to open new database: ") + ex.what();
        return outcome;
    }
    StampRebuiltCacheMigrations(*fresh, focusedCacheKey, false, "StartRecreateLocalCacheDatabase");
    std::atomic_store(&Cache, fresh); // published only once it is fully set up
    outcome.Ok = true;
    outcome.Warning = leftover;
    return outcome;
}

void AppController::FinishCacheRecreate_(
    const smatchet::sync::CacheRecreateOutcome& outcome,
    const std::function<void(const smatchet::sync::CacheRecreateOutcome&)>& onDone) {
    // The worker threads are joined and the cache is swapped: drop the cancelled sessions' batches and
    // state, and let syncs start again.
    // On success this function itself starts the full re-fetch of the focused pane (below), so the focused pane's
    // held request rides on that follow-up instead of being replayed first: one session runs, not a replay the
    // follow-up then cancels or duplicates. Every other pane replays its held request as before.
    const bool followUpSync = outcome.Ok;
    LOG_TRACE("cache.rebuild: finish on the UI thread: %s ok=%d wiped=%d (follow-up sync=%d)",
              outcome.Repaired ? "repair" : "recreate", outcome.Ok ? 1 : 0, outcome.Wiped ? 1 : 0,
              followUpSync ? 1 : 0);
    // With nothing deleted there is no follow-up and no other re-arm: the syncs that were cut off start again.
    LiftPaneSyncGates_(followUpSync, !outcome.Ok && !outcome.Wiped);
    if (leftViewHistory_ && (outcome.Ok || outcome.Wiped)) {
        leftViewHistory_->ResetForCacheRecreate(); // the rows on screen came from the file that is gone
    }
    {
        // Preferences and the status line say what a repair did, as for a corrupt-file rebuild at startup; a recreate
        // that deleted the database drops the record of an earlier repair with it (#2592).
        smatchet::persistence::LocalCacheStatus status = GetLocalCacheStatus();
        if (smatchet::sync::ApplyCacheRebuildToStatus(status, outcome, static_cast<std::int64_t>(std::time(nullptr)))) {
            LOG_TRACE("cache.rebuild: recovery record %s",
                      status.LastRecovery.Rebuilt ? "set by the repair" : "cleared");
            SetLocalCacheStatus_(status, false);
        }
    }
    if (outcome.Wiped) {
        ForgetSyncAppliedRows_(); // before the panes are read again, or those rows would come back
    }
    if (outcome.Ok) {
        ClearLastTrackerTicketSyncWarning();
        if (offlineQueue_) {
            offlineQueue_->legacyPendingStartupBanner_.clear();
            offlineQueue_->RequestSnapshotRefresh(); // the queue view must come from the new file
        }
        if (pendingActions_) {
            pendingActions_->RequestSnapshotRefresh(); // the queue view must come from the new file
        }
        MarkAllPaneOwnedDirty_(); // the new file gets the owned id sets the panes still hold (RP-4, X6)
        RefreshLocalDataAsync();
    } else if (outcome.Wiped) {
        MarkAllPaneOwnedDirty_(); // part of the file is gone: write the owned id sets the panes still hold (RP-4)
        RefreshAfterPartialCacheWipe_();
    } else {
        // Nothing was deleted and a cache is back in place, but ticket saves queued before the withdraw were dropped
        // while it was out, so a pane can show rows SQLite never stored: re-read every pane from the file.
        // The owned id set marks a drain kept while the cache was withdrawn are written to it now (RP-4).
        PostPaneOwnedPersistDrain_();
        // A discard whose Undo ended while no cache was open could not put its rows back into the queue views.
        if (offlineQueue_) {
            offlineQueue_->RequestSnapshotRefresh();
        }
        if (pendingActions_) {
            pendingActions_->RequestSnapshotRefresh();
        }
        RefreshLocalDataAsync();
        RereadOtherPanesFromCache_();
    }
    if (outcome.Wiped) {
        RefreshOtherPanesAfterCacheWipe_(); // every pane showed rows from the file that is gone, not only the focused
                                            // one
    }
    cacheRecreating_.store(false); // down before the follow-up sync starts
    ToastCacheRebuildOutcome(outcome);
    if (followUpSync) {
        // The fold above and this sync are one decision: the focused service holds the folded mode until this call
        // consumes it. The configuration and the views come from disk (the recreate is not a settings save).
        SyncWithBackendMode(nullptr, nullptr, smatchet::sync::SyncMode::Full);
    }
    if (onDone) {
        onDone(outcome);
    }
}

void AppController::ForgetSyncAppliedRows_() {
    for (const auto& entry : gridContexts_) { // the map changes on this thread only
        if (entry.second) {
            std::lock_guard<std::mutex> lock(entry.second->activeTicketsMutex_);
            entry.second->syncAppliedIds_.clear();
            entry.second->addedDuringSync_.clear();
        }
    }
}

void AppController::RefreshAfterPartialCacheWipe_() {
    // The cache files are gone but the recreate did not finish: the panes and the queue views must not keep
    // showing rows that no longer exist. A reopened database re-reads empty; with no database at all the focused
    // pane's rows are cleared directly (RefreshLocalDataAsync has nothing to read).
    if (offlineQueue_) {
        offlineQueue_->legacyPendingStartupBanner_.clear();
        offlineQueue_->RequestSnapshotRefresh();
    }
    if (pendingActions_) {
        pendingActions_->RequestSnapshotRefresh();
    }
    if (std::atomic_load(&Cache)) {
        RefreshLocalDataAsync();
        return;
    }
    GridLiveContext& ctx = focusedContext();
    {
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        ctx.ActiveTickets.clear();
        ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>();
    }
    ctx.ActiveTicketsRevision.fetch_add(1);
    NotifyLuaTicketDataChanged();
}

void AppController::LaunchPaneReread_(GridLiveContext& ctx) {
    GridLiveContext* const ctxPtr = &ctx;
    const std::uint64_t generation = ctx.backendGeneration_.load();
    try {
        LaunchBackgroundTask([this, ctxPtr, generation]() { RefreshLocalDataCheckedImpl_(*ctxPtr, &generation); });
    } catch (const std::exception& ex) {
        LOG_WARN("AppController: re-reading pane '%s' from the local cache did not start: %s", ctx.PaneId.c_str(),
                 ex.what());
    }
}

void AppController::RereadOtherPanesFromCache_() {
    GridLiveContext* const focused = &focusedContext();
    for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
         it != gridContexts_.end(); ++it) {
        if (it->second && it->second.get() != focused) {
            LaunchPaneReread_(*it->second);
        }
    }
}

namespace {

// Re-arms the pane's first-sync latch (UI thread, like every write of these fields): a visible pane runs
// EnsurePaneLiveSyncStarted each frame, so it syncs against the new database without being refocused. A pane whose
// service already replayed a request held back by the gate (opened mid-recreate) is syncing: left alone.
void RearmFirstSync(GridLiveContext& ctx) {
    if (!ctx.ticketSync_ || !ctx.ticketSync_->HasPendingWork()) {
        ctx.RearmFirstSync();
    }
}

} // namespace

void AppController::KeepPaneRowsAndResyncAfterReopen_() {
    GridLiveContext* const focused = &focusedContext();
    for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
         it != gridContexts_.end(); ++it) {
        GridLiveContext& ctx = *it->second;
        bool empty = false;
        {
            std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
            empty = ctx.ActiveTickets.empty();
        }
        if (&ctx != focused) {
            RearmFirstSync(ctx); // the caller starts the focused pane's sync itself
        }
        if (empty) {
            LaunchPaneReread_(ctx); // nothing on screen to keep: show what the file has
        }
    }
}

void AppController::RefreshOtherPanesAfterCacheWipe_() {
    const bool haveCache = std::atomic_load(&Cache) != nullptr;
    GridLiveContext* const focused = &focusedContext();
    for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
         it != gridContexts_.end(); ++it) {
        GridLiveContext& ctx = *it->second;
        if (&ctx == focused) {
            continue;
        }
        RearmFirstSync(ctx);
        if (haveCache) {
            LaunchPaneReread_(ctx);
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
            ctx.ActiveTickets.clear();
            ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>();
        }
        ctx.ActiveTicketsRevision.fetch_add(1);
    }
}
