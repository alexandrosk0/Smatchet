// AppController_LocalCacheDb.cpp — local-cache database block extracted from
// AppController.cpp (behavior-preserving TU split, plan
// docs/plans/appcontroller-clusters-followup.md). The method DECLARATIONS stay in
// AppController.h; only the definitions moved, so linkage and behavior are identical.
// This TU holds the cache status, the startup open and reopen, the shutdown flush, the
// test seams and the retention sweep. The recreate / repair cluster (and the file-local
// RemoveLocalCacheDbFiles helper only it uses) lives in AppController_LocalCacheRebuild.cpp.
// It reaches the pImpl only for the attachment staging store.
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of AppController.cpp, a companion TU defining the AppController local-cache database methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
#include "AppControllerImpl.h"
// The pImpl's inline constructor needs the Lua automation host complete in every TU that includes it.
#include "LuaAutomationHost.h"
#include "LeftViewHistoryService.h"
// clang-format on

#include "Config/CacheBackendKeyPure.h" // LegacyCacheKeyRekeys
#include "ConfigManager.h"
#include "EditMetaCacheService.h"
#include "LocalCacheManager.h"
#include "Persistence/LocalCacheLocationMigration.h"
#include "Logger.h"
#include "Persistence/CacheRetentionPolicyPure.h"
#include "Persistence/LocalCacheDbPathPure.h"
#include "Persistence/LocalCacheQueueCopy.h"
#include "SmatchetLocalization.h"
#include "StartupTimeline.h"
// GridLiveContext::ticketSync_ and offlineQueue_ are member unique_ptrs that AppController.h only
// forward-declares, so the pointees must be complete here for the method calls.
#include "OfflineQueueService.h"
#include "Sync/PendingActionQueueService.h"
#include "Sync/CacheRecreateReportPure.h"
#include "TicketSyncService.h"
#include "TimeNowPure.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

// ~AppController flush budgets (SQLite writes must not be lost at quit). The pre-flag budget is shared by every queue
// flushed before the pool's shutdown flag is set; the tail budget by every queue flushed after the pool is joined.
constexpr std::chrono::seconds kShutdownPreFlagBudget{5};
constexpr std::chrono::seconds kShutdownTailBudget{3};

long long MsSince(std::chrono::steady_clock::time_point start) {
    return static_cast<long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
}

/// A session-only start, a rebuild of this launch and what an older version left behind are told to the user once; a
/// recovery from an earlier launch is only shown in Preferences.
bool NeedsStartupNotice(const smatchet::persistence::LocalCacheStatus& status) {
    return status.State == smatchet::persistence::LocalCacheState::SessionOnly ||
           smatchet::persistence::HasOlderChanges(status) || !status.OlderCachesNotTold.empty() ||
           (status.LastRecovery.Rebuilt && status.LastRecovery.FromThisLaunch);
}

/// The import decision's name for a `cache.open:` line, in `LegacyCacheImportKind` declaration order.
const char* ImportKindName(smatchet::persistence::LegacyCacheImportKind kind) {
    static const char* const kNames[] = {"NotNeeded",        "Imported", "CreatedEmpty", "UseLegacyThisSession",
                                         "LegacyUnreadable", "Deferred"};
    const std::size_t index = static_cast<std::size_t>(kind);
    return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

/// The open worker's result, one line (a template so the private outcome type is never named here).
template <typename Outcome>
void TraceStartupCacheOpenOutcome(const Outcome& outcome, bool isReopen, std::chrono::steady_clock::time_point start) {
    if (!Logger::Instance().ShouldLog(LogLevel::Trace)) {
        return;
    }
    const char* result = outcome.Aborted ? "aborted" : (outcome.SessionOnly ? "session-only" : "opened");
    LOG_TRACE("cache.open: %s open %s in %lld ms: path='%s' legacy=%d imported_from='%s' rebuilt=%d salvaged=%lld "
              "incomplete_tables=%zu legacy_dropped=%zu error='%s'",
              isReopen ? "reopen" : "startup", result, MsSince(start), outcome.OpenedPath.c_str(),
              outcome.UsingLegacyPath ? 1 : 0, outcome.ImportedFrom.c_str(),
              outcome.Recovery.Rebuilt && outcome.Recovery.FromThisLaunch ? 1 : 0,
              static_cast<long long>(outcome.Recovery.SalvagedRows), outcome.Recovery.IncompleteTables.size(),
              outcome.LegacyDropped, outcome.Error.c_str());
}

/// The UI thread's publish of an open, one line (a template for the same reason as the worker's outcome line).
template <typename Outcome>
void TraceStartupCachePublished(const Outcome& outcome, bool isReopen, unsigned openGeneration) {
    if (!Logger::Instance().ShouldLog(LogLevel::Trace)) {
        return;
    }
    LOG_TRACE("cache.open: published (state=%s, cache=%s, reopen=%d, generation=%u, legacy=%d, imported=%d, "
              "rebuilt=%d)",
              outcome.SessionOnly ? "SessionOnly" : "Ready", outcome.OpenedCache ? "yes" : "none", isReopen ? 1 : 0,
              openGeneration, outcome.UsingLegacyPath ? 1 : 0, outcome.ImportedFrom.empty() ? 0 : 1,
              outcome.Recovery.Rebuilt ? 1 : 0);
}

/// The retention sweep's plan for each namespace it scanned: kept (in use), stamped (clock starts or restarts) or due
/// for a purge. Keys only; a key names a tracker site and account, never a secret.
void TraceRetentionPlan(const std::vector<smatchet::persistence::CacheNamespaceStat>& stats,
                        const std::vector<std::string>& keep, const std::vector<std::string>& toStamp,
                        const std::vector<std::string>& toPurge, std::int64_t nowSec) {
    if (!Logger::Instance().ShouldLog(LogLevel::Trace)) {
        return;
    }
    LOG_TRACE("cache.retention: plan: %zu namespace(s), %zu key(s) in use, stamp=%zu purge=%zu", stats.size(),
              keep.size(), toStamp.size(), toPurge.size());
    for (std::size_t i = 0; i < stats.size(); ++i) {
        const smatchet::persistence::CacheNamespaceStat& st = stats[i];
        const bool kept = std::find(keep.begin(), keep.end(), st.BackendKey) != keep.end();
        const bool purge = std::find(toPurge.begin(), toPurge.end(), st.BackendKey) != toPurge.end();
        const bool stamp = std::find(toStamp.begin(), toStamp.end(), st.BackendKey) != toStamp.end();
        LOG_TRACE("cache.retention: namespace '%s': %s (seen=%d last_seen_age_s=%lld queued=%d)", st.BackendKey.c_str(),
                  purge ? "purge" : (kept ? "kept" : (stamp ? "stamped" : "aging")), st.Seen ? 1 : 0,
                  st.Seen ? static_cast<long long>(nowSec - st.LastSeenAtSec) : -1LL, st.HasQueuedRows ? 1 : 0);
    }
}

} // namespace

std::string AppController::GetResolvedLocalCacheDbPath() const {
    if (localCacheDbPath_.empty()) {
        return {};
    }
    namespace fs = ghc::filesystem;
    std::error_code ec;
    fs::path p(localCacheDbPath_);
    if (!p.is_absolute()) {
        p = fs::absolute(p, ec);
        if (ec) {
            return localCacheDbPath_;
        }
    }
    return p.string();
}

void AppController::SetLocalCacheStatus_(const smatchet::persistence::LocalCacheStatus& status, bool notify) {
    {
        std::lock_guard<std::mutex> lock(localCacheStatusMutex_);
        localCacheStatus_ = status;
        localCacheNoticePending_ = notify;
    }
    localCacheState_.store(static_cast<std::uint8_t>(status.State), std::memory_order_release);
}

smatchet::persistence::LocalCacheStatus AppController::GetLocalCacheStatus() const {
    smatchet::persistence::LocalCacheStatus status;
    {
        std::lock_guard<std::mutex> lock(localCacheStatusMutex_);
        status = localCacheStatus_;
    }
    // The latch lives on the open cache object (an atomic read, no SQLite); a repair or a reopen replaces the object,
    // so the suggestion goes away with the damaged connection.
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    status.RepairSuggested = cache != nullptr && cache->CorruptionSuspected();
    return status;
}

smatchet::persistence::CacheEnqueueBlock AppController::LocalCacheEnqueueBlock() const {
    using smatchet::persistence::CacheEnqueueBlock;
    using smatchet::persistence::LocalCacheState;
    const LocalCacheState state = static_cast<LocalCacheState>(localCacheState_.load(std::memory_order_acquire));
    if (state == LocalCacheState::Opening) {
        return CacheEnqueueBlock::Opening;
    }
    if (cacheRecreating_.load()) {
        return CacheEnqueueBlock::Recreating;
    }
    return state == LocalCacheState::SessionOnly ? CacheEnqueueBlock::SessionOnly : CacheEnqueueBlock::None;
}

std::string AppController::TakeLocalCacheStartupNotice() {
    smatchet::persistence::LocalCacheStatus status;
    {
        std::lock_guard<std::mutex> lock(localCacheStatusMutex_);
        if (!localCacheNoticePending_) {
            return std::string();
        }
        localCacheNoticePending_ = false;
        status = localCacheStatus_;
    }
    smatchet::persistence::LocalCacheNoticeStrings strings;
    strings.SessionOnly = SmatchetLocalization::T(
        "cache.notice.session_only",
        "The local database at {path} could not be opened ({error}). Smatchet is using a temporary cache for this "
        "session: edits cannot be saved offline until it opens.");
    strings.Rebuilt = SmatchetLocalization::T(
        "cache.notice.rebuilt",
        "The local database was damaged and has been rebuilt. The damaged copy is kept at {quarantined}.");
    strings.RebuiltSalvaged = SmatchetLocalization::T(
        "cache.notice.rebuilt_salvaged",
        "The local database was damaged and has been rebuilt. {rows} queued item(s) were recovered. The damaged copy "
        "is kept at {quarantined}.");
    strings.RebuiltSalvageIncomplete = SmatchetLocalization::T(
        "cache.notice.rebuilt_salvage_incomplete",
        "The local database was damaged and has been rebuilt. {rows} queued item(s) were recovered, but some queued "
        "changes could not be. The damaged copy is kept at {quarantined}.");
    strings.OlderQueue = SmatchetLocalization::T(
        "cache.notice.older_queue",
        "An older version of Smatchet left {rows} unsent change(s) in {path}. Open Preferences > General and choose "
        "\"Take over unsent changes\" to send them from this version.");
    strings.OlderCacheNotTold = SmatchetLocalization::T(
        "cache.notice.older_not_told",
        "The older cache file {path} could not be changed. Do not go back to an older version of Smatchet for now: it "
        "would send changes again that this version has taken over.");
    return smatchet::persistence::DescribeLocalCacheStartupNotice(status, strings);
}

std::string AppController::TakeLocalCacheRepairNotice() {
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (cache == nullptr || !cache->CorruptionSuspected()) {
        return std::string();
    }
    // Compared by ownership, not by address: a repaired cache can be allocated where the old one was, and an expired
    // weak_ptr keeps its control block, so that address cannot be handed to a different cache while it is remembered.
    const bool alreadyAnnounced = !repairNoticedFor_.owner_before(cache) &&
                                  !std::weak_ptr<LocalCacheManager>(cache).owner_before(repairNoticedFor_);
    if (alreadyAnnounced) {
        return std::string();
    }
    repairNoticedFor_ = cache; // settled for this cache either way, so a borrowed file is not re-checked every frame
    if (GetLocalCacheStatus().UsingLegacyPath) {
        return std::string(); // a borrowed older file cannot be repaired: do not point at a button that is off
    }
    return SmatchetLocalization::T("cache.notice.repair_suggested",
                                   "The local database reported damage. Open Preferences > General and choose "
                                   "\"Repair local database\" to keep your queued changes.");
}

bool AppController::IsLocalCacheOpening() const {
    return localCacheState_.load(std::memory_order_acquire) ==
           static_cast<std::uint8_t>(smatchet::persistence::LocalCacheState::Opening);
}

bool AppController::WaitForLocalCacheOpen(std::chrono::milliseconds timeout) {
    // The completion is a main-thread task, so a caller with no frame loop (the one-shot CLI, a test) pumps it here.
    // Call it outside a main-thread drain: a completion already swapped into the running drain's batch is invisible to
    // the nested pump, so the wait would run to its timeout.
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + timeout;
    while (IsLocalCacheOpening()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        DrainMainThreadOnce();
        if (IsLocalCacheOpening()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    return true;
}

void AppController::RunOneTimeCacheMigrations_(LocalCacheManager& cache, const std::string& resolvedCacheKey,
                                               const std::vector<std::pair<std::string, std::string>>& rekeys) {
    try {
        // Legacy rows were necessarily cached against the then-only configured backend.
        (void)cache.RunOneTimeTicketsV2CopyMigration(resolvedCacheKey);
    } catch (const std::exception& ex) {
        // Pillar 3 graceful degradation: a failed copy leaves the flag unset (transactional), so the next launch
        // retries; the session continues with whatever v2 already holds.
        LOG_ERROR("AppController: tickets_v2 copy migration failed: %s", ex.what());
    }
    // Multi-grid Slice 1c: backfill the pending-queue backend_key columns once. Legacy queue rows were necessarily
    // queued against the then-only configured backend.
    try {
        (void)cache.RunOneTimePendingQueueBackendKeyStamp(resolvedCacheKey);
    } catch (const std::exception& ex) {
        LOG_ERROR("AppController: pending-queue backend_key stamp failed: %s", ex.what());
    }
    // #2268: move rows keyed by tracker kind ("Jira", "Plane", ...) to the site-and-account keys the cache now uses,
    // once, after the stamps above and before the first ticket read or replay tick.
    try {
        (void)cache.RunOneTimeCacheIdentityRekey(rekeys);
    } catch (const std::exception& ex) {
        // The transaction leaves the flag unset on failure. Until the next start the legacy rows sit under keys no
        // context uses: hidden and held, never replayed.
        LOG_ERROR("AppController: cache site-key re-key failed: %s", ex.what());
    }
}

// Worker: copies the best older cache file to `target` when `target` does not exist yet (never touching the older
// file) and records the result on `outcome`. Returns the path to open: `target`, or the older file itself when it
// could not be copied just now (this session then borrows it).
std::string AppController::ImportLegacyCacheForOpen_(const std::string& target,
                                                     const std::vector<std::string>& candidates,
                                                     const std::atomic<bool>& abort, StartupCacheOpenOutcome& outcome) {
    if (candidates.empty()) {
        LOG_TRACE("cache.open: no legacy candidates; opening the planned target '%s'", target.c_str());
        return target;
    }
    smatchet::persistence::LegacyCacheImportOptions importOptions;
    importOptions.Abort = &abort;
    const smatchet::persistence::LegacyCacheImportResult imported =
        smatchet::persistence::ImportLegacyLocalCacheIfNeeded(target, candidates, importOptions);
    for (std::size_t i = 0; i < imported.OtherCandidates.size(); ++i) {
        const std::string& other = imported.OtherCandidates[i];
        // An owed one is reported by the open below, and only when its queue could not be taken over there.
        if (std::find(imported.OwedCandidates.begin(), imported.OwedCandidates.end(), other) ==
            imported.OwedCandidates.end()) {
            outcome.OtherLegacyCaches.push_back(other);
        }
    }
    LOG_TRACE("cache.open: legacy import decision=%s legacy='%s' open='%s' other_candidates=%zu (of %zu)",
              ImportKindName(imported.Kind), imported.LegacyPath.c_str(), imported.OpenPath.c_str(),
              imported.OtherCandidates.size(), candidates.size());
    if (!imported.Detail.empty()) {
        LOG_INFO("AppController: local cache location: %s", imported.Detail.c_str());
    }
    switch (imported.Kind) {
    case smatchet::persistence::LegacyCacheImportKind::Imported:
        outcome.ImportedFrom = imported.LegacyPath;
        break;
    case smatchet::persistence::LegacyCacheImportKind::UseLegacyThisSession:
        outcome.UsingLegacyPath = true;
        outcome.BorrowLease = imported.BorrowLease;
        outcome.LegacyPath = imported.LegacyPath;
        outcome.OpenedPath = imported.OpenPath;
        return imported.OpenPath;
    case smatchet::persistence::LegacyCacheImportKind::Deferred:
        // Nothing could be copied and the target must not be created outside the import lock: this session runs on a
        // memory-only cache (the next start tries again), with the reason shown.
        throw std::runtime_error("the cache could not be moved from its older location yet: " + imported.Detail);
    case smatchet::persistence::LegacyCacheImportKind::NotNeeded:
    case smatchet::persistence::LegacyCacheImportKind::CreatedEmpty:
    case smatchet::persistence::LegacyCacheImportKind::LegacyUnreadable:
        break;
    }
    return target;
}

AppController::StartupCacheOpenOutcome
AppController::OpenStartupCacheOnWorker_(StartupCacheOpenRequest request) noexcept {
    /* PILLAR2_WORKER_ONLY */ // est-latency: 50-25000 ms (open, busy wait, migrations, legacy sweeps)
    StartupCacheOpenOutcome outcome;
    outcome.OpenedPath = request.TargetPath;
    try {
        if (request.ReadConfigOnWorker) {
            const TrackerConfig cfg = ConfigManager::Load();
            request.FocusedCacheKey = smatchet::cache_keys::CacheKeyForUnstampedRows(cfg, request.FocusedCacheKey);
            request.Rekeys = smatchet::cache_keys::LegacyCacheKeyRekeys(cfg);
            if (request.ActiveTrackerType.empty()) {
                request.ActiveTrackerType = cfg.TrackerType;
            }
        }
        const std::string openPath =
            ImportLegacyCacheForOpen_(request.TargetPath, request.LegacyCandidates, cacheRecreateAbort_, outcome);
        if (cacheRecreateAbort_.load()) {
            outcome.Aborted = true;
            return outcome;
        }
        LocalCacheManager::OpenOptions options;
        options.Abort = &cacheRecreateAbort_;
        // An older location's file borrowed for this session is not ours to repair: a corrupt one is never moved aside.
        options.RebuildCorruptFile = !outcome.UsingLegacyPath;
        options.KeepAlive = std::move(outcome.BorrowLease);
        options.HandedOverNote = request.HandedOverNote;
        options.OlderCaches = request.LegacyCandidates;
        std::shared_ptr<LocalCacheManager> cache = std::make_shared<LocalCacheManager>(openPath, options);
        const std::vector<std::string>& owed = cache->OwedLegacyCaches();
        outcome.OtherLegacyCaches.insert(outcome.OtherLegacyCaches.end(), owed.begin(), owed.end());
        outcome.OlderCachesNotTold = cache->OlderCachesNotTold();
        if (!outcome.UsingLegacyPath) {
            outcome.OlderQueues = cache->FindOlderQueues(request.LegacyCandidates, &cacheRecreateAbort_);
        }
        if (cacheRecreateAbort_.load()) {
            outcome.Aborted = true;
            return outcome;
        }
        try {
            outcome.LegacyDropped = cache->RunOneTimeLegacyDropPendingAtMaxAttempts();
        } catch (const std::exception& ex) {
            LOG_ERROR("AppController: legacy pending cleanup failed: %s", ex.what());
        }
        RunOneTimeCacheMigrations_(*cache, request.FocusedCacheKey, request.Rekeys);
        if (offlineQueue_ && !cacheRecreateAbort_.load()) {
            outcome.QueueChangedBySweep = offlineQueue_->RunLegacyProjectSweepOn(*cache, request.ActiveTrackerType);
        }
        if (request.ActiveTrackerType == "Plane" && !cacheRecreateAbort_.load()) {
            try {
                // One-shot: the saved Plane views are checked once for a project scope (logged on the UI thread, where
                // the backend is reachable), then the flag stops it from ever looking again.
                static const std::string kPlaneSweepFlag = "legacy_plane_view_swept_v1";
                if (!cache->HasCacheMetaFlag(kPlaneSweepFlag)) {
                    const PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
                    const auto bucket = disk.Backends.find(ConfigManager::NormalizeViewsBackendKey("Plane"));
                    if (bucket != disk.Backends.end()) {
                        for (const ViewDefinition& view : bucket->second.Views) {
                            outcome.PlaneViewsToCheck.push_back(std::make_pair(view.Name, view.Jql));
                        }
                    }
                    if (!disk.FromUnreadableFile) { // nothing was checked: look again at the next start (#2898)
                        cache->SetCacheMetaFlag(kPlaneSweepFlag);
                    }
                }
            } catch (const std::exception& ex) {
                LOG_ERROR("AppController: legacy Plane-view sweep failed: %s", ex.what());
            }
        }
        if (cacheRecreateAbort_.load()) {
            outcome.Aborted = true;
            return outcome;
        }
        outcome.Recovery = cache->RecoveryReport();
        if (!outcome.Recovery.Rebuilt) {
            try {
                (void)cache->ReadLastRecoveryReport(outcome.Recovery); // an earlier launch's rebuild, for Preferences
            } catch (const std::exception& ex) {
                LOG_WARN("AppController: the last recovery record could not be read: %s", ex.what());
            }
        }
        outcome.OpenedCache = std::move(cache);
        outcome.Opened = true;
        return outcome;
    } catch (const std::exception& ex) {
        outcome.Error = ex.what();
    } catch (...) { // catch-all-ok: recorded as the failure reason and degraded to a session-only cache below
        outcome.Error = "unknown exception";
    }
    if (cacheRecreateAbort_.load()) {
        outcome.Aborted = true;
        return outcome;
    }
    LOG_ERROR("AppController: the local cache '%s' could not be opened (%s); continuing with a session-only cache",
              request.TargetPath.c_str(), outcome.Error.c_str());
    // A corrupt file is rebuilt inside the constructor, so a throw here is an environment fault: an unwritable or
    // missing directory, a locked file, or too old an SQLite. Reads and sync still work against a memory-only cache.
    // Durable enqueues are refused with the reason (CacheEnqueueBlock::SessionOnly) instead of being lost at exit.
    outcome.SessionOnly = true;
    outcome.ImportedFrom.clear();
    outcome.UsingLegacyPath = false;
    outcome.OlderQueues.clear();
    outcome.LegacyPath.clear();
    outcome.OpenedPath = request.TargetPath;
    try {
        outcome.OpenedCache = std::make_shared<LocalCacheManager>(":memory:");
    } catch (const std::exception& ex) {
        LOG_ERROR("AppController: the session-only cache could not be opened either: %s", ex.what());
        outcome.OpenedCache.reset();
    } catch (...) { // catch-all-ok: no cache at all; every reader null-guards
        LOG_ERROR("AppController: the session-only cache could not be opened either: unknown exception");
        outcome.OpenedCache.reset();
    }
    return outcome;
}

std::shared_ptr<std::vector<std::thread>>
AppController::QuiescePaneSyncsForCacheGate_(std::vector<TicketSyncService*>& outServices) {
    // DR6: quiesce EVERY live pane's streaming-sync worker, not just the focused one. Each non-focused
    // GridLiveContext runs its own TicketSyncService std::thread that dereferences Cache via the sync-worker path.
    // The services are flagged cancelled, blocked from starting anything new, and hand their worker threads over:
    // the UI thread never joins them (a request on the wire runs to its own timeout), a worker does.
    outServices = CollectPaneSyncServices_();
    std::shared_ptr<std::vector<std::thread>> syncThreads = std::make_shared<std::vector<std::thread>>();
    for (TicketSyncService* svc : outServices) {
        std::thread handedOut = svc->BeginCacheTeardown();
        if (handedOut.joinable()) {
            syncThreads->push_back(std::move(handedOut));
        }
    }
    return syncThreads;
}

void AppController::LaunchStartupCacheOpen_(StartupCacheOpenRequest request) {
    // UI thread. The gate stays up from here until FinishStartupCacheOpen_: no sync starts (requests are held), and an
    // enqueue is refused with "still opening".
    if (backgroundTasks_.HasBegunShutdown()) {
        LOG_TRACE("cache.open: launch skipped: shutting down");
        return;
    }
    if (!request.IsReopen) {
        smatchet::StartupTimeline::Mark(
            smatchet::StartupMark::CacheOpenBegin); // the launch open only: no I/O, set once
    }
    request.HandedOverNote = SmatchetLocalization::T("cache.handed_over_note", smatchet::persistence::kHandedOverNote);
    LOG_TRACE("cache.open: launching the %s open on a worker: target='%s' candidates=%zu",
              request.IsReopen ? "reopen" : "startup", request.TargetPath.c_str(), request.LegacyCandidates.size());
    cacheRecreating_.store(true);
    {
        smatchet::persistence::LocalCacheStatus status = GetLocalCacheStatus();
        status.State = smatchet::persistence::LocalCacheState::Opening;
        status.Path = request.TargetPath;
        status.LastError.clear();
        SetLocalCacheStatus_(status, false);
    }
    if (cacheRecreateWorker_.joinable()) {
        cacheRecreateWorker_.join(); // the previous run posted its completion as its last step: an instant join
    }
    cacheRecreateAbort_.store(false);
    std::vector<TicketSyncService*> services;
    const std::shared_ptr<std::vector<std::thread>> syncThreads = QuiescePaneSyncsForCacheGate_(services);
    const bool isReopen = request.IsReopen;
    try {
        cacheRecreateWorker_ = StartCacheGateThread_([this, syncThreads, isReopen, request]() {
            for (std::thread& t : *syncThreads) {
                if (t.joinable()) {
                    t.join();
                }
            }
            syncThreads->clear();
            const std::chrono::steady_clock::time_point openStart = std::chrono::steady_clock::now();
            StartupCacheOpenOutcome outcome = OpenStartupCacheOnWorker_(request);
            TraceStartupCacheOpenOutcome(outcome, isReopen, openStart);
            if (outcome.Aborted) {
                return; // shutting down: nothing is published, and the controller's teardown joins this thread
            }
            mainThreadDispatcher.PostCompletionToMainThread(
                [this, outcome, isReopen]() { FinishStartupCacheOpen_(outcome, isReopen); });
        });
    } catch (const std::exception& ex) {
        LOG_ERROR("AppController: the cache open worker could not start (%s); using a session-only cache", ex.what());
        LOG_TRACE("cache.open: session-only reason=worker-start-failed");
        StartupCacheOpenOutcome outcome;
        outcome.OpenedPath = request.TargetPath;
        outcome.Error = ex.what();
        outcome.SessionOnly = true;
        try {
            outcome.OpenedCache = std::make_shared<LocalCacheManager>(":memory:"); // no file I/O: fine on this thread
        } catch (const std::exception& memEx) {
            LOG_ERROR("AppController: the session-only cache could not be opened either: %s", memEx.what());
        }
        // Published once the sync threads handed out above are joined off the UI thread: FinishStartupCacheOpen_
        // ends each service's teardown, which needs its old worker gone.
        const std::shared_ptr<StartupCacheOpenOutcome> parked =
            std::make_shared<StartupCacheOpenOutcome>(std::move(outcome));
        ParkCacheGateSyncThreads_(
            syncThreads, [this, parked, isReopen]() { FinishStartupCacheOpen_(std::move(*parked), isReopen); });
    }
}

namespace {

void WarnUnscopedPlaneViews(ITrackerBackend* backend,
                            const std::vector<std::pair<std::string, std::string>>& viewQueries) {
    if (backend == nullptr) {
        return;
    }
    for (std::size_t i = 0; i < viewQueries.size(); ++i) {
        if (backend->Connectivity().ExtractProjectFromQuery(viewQueries[i].second).empty()) {
            LOG_WARN("Plane view '%s' has no project scope; pick a project in the view editor",
                     viewQueries[i].first.c_str());
        }
    }
}

} // namespace

void AppController::FinishStartupCacheOpen_(StartupCacheOpenOutcome outcome, bool isReopen) {
    // UI thread, and no SQLite or file I/O: the worker did all of it.
    if (outcome.Aborted || backgroundTasks_.HasBegunShutdown()) {
        LOG_TRACE("cache.open: publish skipped (%s)", outcome.Aborted ? "aborted" : "shutting down");
        return;
    }
    // A retry that failed again brings an empty memory-only cache. The session already runs on one, which holds the
    // rows on screen, so that one stays and nothing is read again (#3147).
    const bool keepSessionCache = isReopen && !outcome.Opened && std::atomic_load(&Cache) != nullptr;
    if (!keepSessionCache) {
        std::atomic_store(&Cache, outcome.OpenedCache);
    }
    smatchet::persistence::LocalCacheStatus status = GetLocalCacheStatus();
    status.Path = outcome.OpenedPath;
    status.State = outcome.SessionOnly ? smatchet::persistence::LocalCacheState::SessionOnly
                                       : smatchet::persistence::LocalCacheState::Ready;
    status.LastError = outcome.SessionOnly ? outcome.Error : std::string();
    status.UsingLegacyPath = outcome.UsingLegacyPath;
    status.LegacyPath = outcome.LegacyPath;
    status.ImportedFrom = outcome.ImportedFrom;
    status.OtherLegacyCaches = outcome.OtherLegacyCaches;
    status.OlderQueues = outcome.OlderQueues;
    status.OlderCachesNotTold = outcome.OlderCachesNotTold;
    status.LastRecovery = outcome.Recovery;
    SetLocalCacheStatus_(status, NeedsStartupNotice(status));
    const unsigned openGeneration =
        localCacheOpenGeneration_.fetch_add(1, std::memory_order_acq_rel) + 1; // after the status, for its readers
    TraceStartupCachePublished(outcome, isReopen, openGeneration);

    if (outcome.LegacyDropped > 0 && offlineQueue_) {
        char buf[384];
        std::snprintf(buf, sizeof(buf),
                      "Startup: dropped %zu legacy offline pending row(s) already at max retries "
                      "(not archived). They were removed from the active queue only.",
                      outcome.LegacyDropped);
        offlineQueue_->legacyPendingStartupBanner_ = buf;
    }
    WarnUnscopedPlaneViews(focusedContext().Backend.get(), outcome.PlaneViewsToCheck);

    // The queue views and every pane's rows come from the cache that is now there.
    if (offlineQueue_) {
        offlineQueue_->RequestSnapshotRefresh();
    }
    if (pendingActions_) {
        pendingActions_->RequestSnapshotRefresh();
    }
    if (leftViewHistory_ && !keepSessionCache) {
        if (isReopen) {
            leftViewHistory_->ResetForCacheRecreate(); // the rows on screen came from the memory-only cache
        } else {
            leftViewHistory_->Load(); // the load at init found no cache yet: read the history now that it is there
        }
    }
    if (isReopen && outcome.Opened) {
        MarkAllPaneOwnedDirty_(); // the reopened file gets the owned id sets the panes hold now (RP-4, X6)
    }
    // The owned id sets saved before the restart (RP-4, X3): one restore on a worker; the refresh workers below wait
    // for it before they read a pane's rows, and the clean-up of old rows waits for it too (ExpireOldCachedRows_). Once
    // it has settled this posts the persist drain instead, for the marks that waited for a cache.
    LaunchPaneOwnedRestore_();
    if (isReopen && outcome.Opened) {
        // The file holds older copies of the rows on screen, or none of them: they stay until each pane's sync lands.
        KeepPaneRowsAndResyncAfterReopen_();
    } else if (!keepSessionCache) {
        RefreshLocalDataAsync();
        RereadOtherPanesFromCache_();
    }
    // The saved user roster is read once per launch by the UI, on its first draw, which is before this open published
    // the cache: an offline start would show no roster for the whole session. Seed it now (a live roster is never
    // overridden).
    SeedAvailableUsersFromStoreAsync();

    // After a successful retry the focused pane's held request rides on the full sync started below; a retry that
    // failed again starts no sync, so nothing is folded.
    LiftPaneSyncGates_(isReopen && outcome.Opened, keepSessionCache);
    cacheRecreating_.store(false); // down before the follow-up sync starts
    SeedCacheRetentionSchedule_();
    impl_->StartStagedAttachmentSweep(); // after the gate above is down: the sweep does nothing while it is up
    if (isReopen && outcome.Opened) {
        LOG_INFO("AppController: the local cache is open on its file again.");
        SyncWithBackendMode(nullptr, nullptr, smatchet::sync::SyncMode::Full);
    }
    if (!isReopen && !outcome.SessionOnly) {
        // The cold-start scenario reads it. A session-only fallback is not a cache open: it leaves the mark unset, so
        // no cache_open_ms row reads a fast ':memory:' degrade as an improvement.
        smatchet::StartupTimeline::Mark(smatchet::StartupMark::CacheOpenPublished);
    }
}

void AppController::LiftPaneSyncGates_(bool foldFocused, bool restartCutOff) {
    const TicketSyncService* const focusedSync = focusedContext().ticketSync_.get();
    std::set<const TicketSyncService*> cutOff;
    for (TicketSyncService* svc : CollectPaneSyncServices_()) {
        if (svc->EndCacheTeardown(foldFocused && svc == focusedSync)) {
            cutOff.insert(svc);
        }
    }
    if (!restartCutOff || cutOff.empty()) {
        return;
    }
    for (const auto& entry : gridContexts_) {
        if (entry.second && cutOff.count(entry.second->ticketSync_.get()) != 0) {
            entry.second->RearmFirstSync();
        }
    }
}

VoidResult AppController::StartReopenLocalCache() {
    // UI thread.
    if (backgroundTasks_.HasBegunShutdown()) {
        LOG_TRACE("cache.open: Retry refused: shutting down");
        return VoidResult::Err("Application is shutting down.");
    }
    if (localCacheState_.load(std::memory_order_acquire) !=
        static_cast<std::uint8_t>(smatchet::persistence::LocalCacheState::SessionOnly)) {
        LOG_TRACE("cache.open: Retry refused: the cache is not session-only");
        return VoidResult::Err("The local cache is already open.");
    }
    bool expected = false;
    if (!cacheRecreating_.compare_exchange_strong(expected, true)) {
        LOG_TRACE("cache.open: Retry refused: the recreate gate is up");
        return VoidResult::Err("The local cache is busy; try again in a moment.");
    }
    LOG_TRACE("cache.open: Retry: reopening the file '%s'", localCacheDbPath_.c_str());
    StartupCacheOpenRequest request;
    request.IsReopen = true;
    request.TargetPath = localCacheDbPath_;
    request.LegacyCandidates = legacyCacheCandidates_;
    request.FocusedCacheKey = focusedContext().CacheBackendKeyCopy();
    ITrackerBackend* const backend = focusedContext().Backend.get();
    if (backend != nullptr) {
        request.ActiveTrackerType = backend->Connectivity().GetTrackerType();
    }
    request.ReadConfigOnWorker = true; // a button handler: a config read can wait on a save (#2986)
    LaunchStartupCacheOpen_(std::move(request));
    return VoidOk();
}

void AppController::StartStartupCacheOpenForTest(const std::string& dbPath, const std::string& cacheKey,
                                                 const std::vector<std::string>& legacyCandidates) {
    localCacheDbPath_ = dbPath;
    legacyCacheCandidates_ = legacyCandidates;
    WireCoreServices();
    initLeftViewHistory_(); // as InitConfig does: its first load runs while the cache is still opening
    focusedContext().SetCacheBackendKey(cacheKey);
    StartupCacheOpenRequest request;
    request.TargetPath = dbPath;
    request.LegacyCandidates = legacyCandidates;
    request.FocusedCacheKey = cacheKey;
    request.ActiveTrackerType = cacheKey.substr(0, cacheKey.find('@'));
    LaunchStartupCacheOpen_(std::move(request));
}

void AppController::FlushQueuesBeforeShutdownFlag_() {
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const auto deadline = start + kShutdownPreFlagBudget;
    LOG_TRACE("cache.shutdown: pre-flag flush: pending ticket=%zu pane-owned=%zu roster=%zu catalog=%zu",
              ticketSaves_.PendingCount(), paneOwnedPersist_.PendingCount(), usersRosterIo_.PendingCount(),
              catalogSnapshotIo_.PendingCount());
    DrainCatalogWorkBeforeShutdown_(deadline);
    FlushTicketSavesBeforeShutdown_(deadline);
    LOG_TRACE("cache.shutdown: pre-flag flush done in %lld ms (budget %lld s)", MsSince(start),
              static_cast<long long>(kShutdownPreFlagBudget.count()));
}

void AppController::DrainCatalogWorkBeforeShutdown_(std::chrono::steady_clock::time_point deadline) {
    if (!catalogSnapshotIo_.Flush(smatchet::RemainingUntil(deadline))) {
        LOG_WARN("AppController shutdown: the field-catalog snapshot save did not finish within the %lld s budget.",
                 static_cast<long long>(kShutdownPreFlagBudget.count()));
    }
    if (!usersRosterIo_.Flush(smatchet::RemainingUntil(deadline))) {
        LOG_WARN("AppController shutdown: a queued user-roster save did not finish within the %lld s budget.",
                 static_cast<long long>(kShutdownPreFlagBudget.count()));
    }
    if (editMeta_ && !editMeta_->FlushScopeSaves(smatchet::RemainingUntil(deadline))) {
        LOG_WARN("AppController shutdown: a queued edit-permissions save did not finish within the %lld s budget.",
                 static_cast<long long>(kShutdownPreFlagBudget.count()));
    }
    if (startupCatalogRestoreSlot_.valid()) {
        startupCatalogRestoreSlot_.wait();
    }
}

void AppController::FlushTicketSavesBeforeShutdown_(std::chrono::steady_clock::time_point deadline) {
    // Once the pool's shutdown flag is set, LaunchBackgroundTask drops the queue's drain task, so a save posted just
    // before quit would never reach SQLite. Bounded by the budget shared with the catalog flush above.
    if (!ticketSaves_.Flush(smatchet::RemainingUntil(deadline))) {
        LOG_WARN("AppController shutdown: a queued ticket cache save did not finish within the %lld s budget.",
                 static_cast<long long>(kShutdownPreFlagBudget.count()));
    }
    // The undo windows closed just before this: their discards become final here.
    if (impl_->queuedDiscards_ && !impl_->queuedDiscards_->Flush(smatchet::RemainingUntil(deadline))) {
        LOG_WARN("AppController shutdown: a queued-row discard did not finish within the %lld s budget.",
                 static_cast<long long>(kShutdownPreFlagBudget.count()));
    }
    // After the ticket saves: a save can admit an id into a pane's owned set, which queues a write here. The post
    // first: a mark a failed or withdrawn write kept has no queued drain of its own.
    PostPaneOwnedPersistDrain_();
    if (!paneOwnedPersist_.Flush(smatchet::RemainingUntil(deadline))) {
        LOG_WARN("AppController shutdown: a queued pane-owned id save did not finish within the %lld s budget.",
                 static_cast<long long>(kShutdownPreFlagBudget.count()));
    }
    FlushLeftViewHistoryBeforeShutdown_(deadline); // the same risk: its queue's drain is a background task too
}

void AppController::FlushSerialQueuesOnShutdownThread_() {
    // Pool joined: no drain runs, so Flush runs every stranded task on this thread. A task found here ran after
    // the pool's shutdown flag was set (SaveTicketThenRefresh_ then skips its grid re-read).
    const auto deadline = std::chrono::steady_clock::now() + kShutdownTailBudget;
    const long long budgetSec = static_cast<long long>(kShutdownTailBudget.count());
    struct NamedQueue {
        const char* Name;
        smatchet::SerialTaskQueue* Queue;
    };
    const NamedQueue queues[] = {{"ticket cache saves", &ticketSaves_},
                                 {"pane-owned id saves", &paneOwnedPersist_},
                                 {"user-roster saves", &usersRosterIo_},
                                 {"field-catalog snapshot saves", &catalogSnapshotIo_}};
    for (const NamedQueue& entry : queues) {
        const std::size_t pending = entry.Queue->PendingCount();
        LOG_TRACE("cache.shutdown: tail flush of %s: %zu task(s), %lld ms left", entry.Name, pending,
                  static_cast<long long>(smatchet::RemainingUntil(deadline).count()));
        if (!entry.Queue->Flush(smatchet::RemainingUntil(deadline))) {
            LOG_ERROR("AppController shutdown: %s still pending after the %lld s tail flush (%zu task(s)).", entry.Name,
                      budgetSec, entry.Queue->PendingCount());
        } else if (pending > 0) {
            LOG_INFO("AppController shutdown: tail flush ran %zu stranded %s task(s).", pending, entry.Name);
        }
    }
    if (impl_->queuedDiscards_ && !impl_->queuedDiscards_->Flush(smatchet::RemainingUntil(deadline))) {
        LOG_ERROR("AppController shutdown: queued-row discards still pending after the %lld s tail flush.", budgetSec);
    }
    if (leftViewHistory_ && !leftViewHistory_->Flush(smatchet::RemainingUntil(deadline))) {
        LOG_ERROR("AppController shutdown: left-view history writes still pending after the %lld s tail flush.",
                  budgetSec);
    }
    if (editMeta_ && !editMeta_->FlushScopeSaves(smatchet::RemainingUntil(deadline))) {
        LOG_ERROR("AppController shutdown: edit-permissions saves still pending after the %lld s tail flush.",
                  budgetSec);
    }
}

bool AppController::FlushPendingCacheWrites(std::chrono::milliseconds budget) {
    // catalogSnapshotIo_ writes a JSON file, not the cache, so it stays out.
    const auto deadline = std::chrono::steady_clock::now() + budget;
    bool drained = ticketSaves_.Flush(smatchet::RemainingUntil(deadline));
    if (impl_->queuedDiscards_) {
        drained = impl_->queuedDiscards_->Flush(smatchet::RemainingUntil(deadline)) && drained;
    }
    if (leftViewHistory_) {
        drained = leftViewHistory_->Flush(smatchet::RemainingUntil(deadline)) && drained;
    }
    drained = usersRosterIo_.Flush(smatchet::RemainingUntil(deadline)) && drained;
    PostPaneOwnedPersistDrain_(); // a mark a failed or withdrawn write kept has no queued drain of its own
    drained = paneOwnedPersist_.Flush(smatchet::RemainingUntil(deadline)) && drained;
    if (editMeta_) {
        drained = editMeta_->FlushScopeSaves(smatchet::RemainingUntil(deadline)) && drained;
    }
    if (!drained) {
        LOG_WARN("AppController: queued cache writes did not finish within %lld ms.",
                 static_cast<long long>(budget.count()));
    }
    LOG_TRACE("cache.shutdown: FlushPendingCacheWrites drained=%d budget=%lld ms", drained ? 1 : 0,
              static_cast<long long>(budget.count()));
    return drained;
}

void AppController::SetLocalDataRefreshCounterForTest(std::shared_ptr<std::atomic<std::uint32_t>> counter) {
    localDataRefreshCounterForTest_ = std::move(counter);
}

bool AppController::OpenLocalCacheFileForTest(const std::string& dbPath) {
    try {
        std::atomic_store(&Cache, std::make_shared<LocalCacheManager>(dbPath));
    } catch (const std::exception& ex) {
        LOG_ERROR("OpenLocalCacheFileForTest: failed to open '%s': %s", dbPath.c_str(), ex.what());
        return false;
    }
    localCacheDbPath_ = dbPath;
    // The services that read the cache (edit-meta, offline queues) exist only once wired; the recreate's refresh uses
    // them.
    WireCoreServices();
    return true;
}

bool AppController::MarkFieldEditConflictForTest(std::int64_t id, const std::string& contextJson) {
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (!cache || !offlineQueue_) {
        return false;
    }
    try {
        cache->MarkFieldEditConflict(id, contextJson);
    } catch (const std::exception& ex) {
        LOG_ERROR("MarkFieldEditConflictForTest: id=%lld err=%s", static_cast<long long>(id), ex.what());
        return false;
    }
    offlineQueue_->RequestSnapshotRefresh();
    return true;
}

bool AppController::EnsureLocalCacheForUiTest() {
    // Bucket-E opt-in (SMATCHET_UITEST_WITH_LOCAL_CACHE=1). The startup open runs on a worker: wait for it first, or
    // its cache would replace the throwaway one below. A normal boot already
    // opened a file-backed cache in InitBackends; only stand one up when it is unset
    // so this is a true no-op in the common case. The in-memory db lives for the
    // AppController's lifetime (torn down with `Cache`), so the scenario's offline
    // writes never touch the developer profile or any file.
    if (IsLocalCacheOpening() && !WaitForLocalCacheOpen(std::chrono::seconds(30))) {
        LOG_WARN("EnsureLocalCacheForUiTest: the local cache did not finish opening in 30 s");
    }
    if (!Cache) {
        try {
            // DR6: publish via atomic_store to stay consistent with the off-thread snapshot
            // readers (mirrors the ADR-0012 Backend atomic-swap pattern).
            std::atomic_store(&Cache, std::make_shared<LocalCacheManager>(":memory:"));
            LOG_INFO("EnsureLocalCacheForUiTest: opened throwaway in-memory LocalCacheManager");
            // The throwaway cache holds no saved owned-id sets. Once the state has left Opening the restore settles
            // on it and old rows can age out. If the 30 s open-wait above timed out the state still reads Opening:
            // the restore does not settle on this cache, old rows stay, and FinishStartupCacheOpen_
            // launches the restore again once the open lands.
            const bool stillOpening = IsLocalCacheOpening();
            LOG_TRACE("EnsureLocalCacheForUiTest: launching the pane-owned restore on the throwaway cache "
                      "(startup open still pending=%d)",
                      stillOpening ? 1 : 0);
            LaunchPaneOwnedRestore_();
        } catch (const std::exception& ex) {
            LOG_ERROR("EnsureLocalCacheForUiTest: failed to open in-memory cache: %s", ex.what());
            return false;
        }
    }
    // Idempotent (`if (!x)` guards inside) — guarantees offlineQueue_ exists so
    // QueueCreateOffline routes to a live cache instead of returning 0.
    WireCoreServices();
    // A fresh bucket-E spawn child has no setup config file, so ConfigManager::Load()
    // applies the first-run safety default ReadOnlyMode=true (ConfigManager.cpp). That
    // default trips the very first guard in OfflineQueueService::QueueCreateOffline
    // (return 0 under read-only), which would keep the case-8 offline-create populated
    // path SKIPping even with a live cache. This opt-in seam already means "this UI test
    // wants to exercise offline writes", so clear read-only + persist + invalidate so the
    // next ConfigManager::Load() inside the guard observes it. Throwaway profile only
    // (SMATCHET_USER_DATA tmpdir under the harness) — never the developer's real config.
    {
        if (ConfigManager::Load().ReadOnlyMode) {
            // Update re-reads under the write lock (#2191), so this cannot revert a concurrent edit.
            ConfigManager::Update([](TrackerConfig& cfg) { cfg.ReadOnlyMode = false; });
            ConfigManager::InvalidateCache();
            LOG_INFO("EnsureLocalCacheForUiTest: cleared first-run ReadOnlyMode default so "
                     "offline-create populated path can activate");
        }
    }
    return Cache != nullptr;
}

// ---- Retention of unused cache namespaces (cache-hardening RP-5) -------------------------------------------------

void AppController::SeedCacheRetentionSchedule_() {
    // UI thread, from FinishStartupCacheOpen_: the first check waits so the sweep never competes with startup work.
    nextRetentionCheckAt_ =
        std::chrono::steady_clock::now() + std::chrono::seconds(smatchet::persistence::kRetentionStartupDelaySec);
}

void AppController::MaybeStartCacheRetentionSweep_() {
    // UI thread, once per frame: one clock compare until the next check is due.
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    if (now < nextRetentionCheckAt_) {
        return;
    }
    nextRetentionCheckAt_ = now + std::chrono::minutes(10); // the worker decides from the stored last-run time
    if (backgroundTasks_.HasBegunShutdown() || cacheRecreating_.load() || retentionSweepRunning_.load()) {
        LOG_TRACE("cache.retention: check skipped (shutting_down=%d recreating=%d running=%d)",
                  backgroundTasks_.HasBegunShutdown() ? 1 : 0, cacheRecreating_.load() ? 1 : 0,
                  retentionSweepRunning_.load() ? 1 : 0);
        return;
    }
    // Only a file this process owns: never a memory-only session cache, and never a file borrowed from an older
    // location another Smatchet may use. A file that has reported damage is left alone too: a purge or a vacuum
    // moves pages, and the pages at risk can be the queues a repair would carry over.
    const smatchet::persistence::LocalCacheStatus status = GetLocalCacheStatus();
    if (status.State != smatchet::persistence::LocalCacheState::Ready || status.UsingLegacyPath ||
        status.RepairSuggested) {
        LOG_TRACE("cache.retention: check skipped (ready=%d legacy=%d repair_suggested=%d)",
                  status.State == smatchet::persistence::LocalCacheState::Ready ? 1 : 0, status.UsingLegacyPath ? 1 : 0,
                  status.RepairSuggested ? 1 : 0);
        return;
    }
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (!cache) {
        LOG_TRACE("cache.retention: check skipped (no cache)");
        return;
    }
    LOG_TRACE("cache.retention: check due: starting the sweep worker");
    retentionSweepRunning_.store(true);
    const std::weak_ptr<LocalCacheManager> weakCache = cache;
    // The configuration is read by the worker, and only once the sweep is due: its cache is cold after any save, so a
    // read here could go to disk and the secret store on the UI thread.
    try {
        LaunchBackgroundTask([this, weakCache]() { RunCacheRetentionSweepOnWorker_(weakCache); });
    } catch (const std::exception& ex) {
        retentionSweepRunning_.store(false);
        LOG_WARN("AppController: the cache retention sweep did not start: %s", ex.what());
    }
}

bool AppController::Impl::CollectStagedReferences(std::set<std::string>& out) {
    const smatchet::persistence::LocalCacheStatus status = app_.GetLocalCacheStatus();
    // The store sweeps only the copies this run's own database staged (AttachmentStagingStore::SetOwner). A memory-only
    // cache counts as the default one there, and cannot tell which copies the default database still needs.
    if (status.Path.empty() || status.Path == ":memory:") {
        return false;
    }
    // A cache rebuilt in this launch may have lost queue rows that a repair can still bring back, and an older cache
    // file left beside this one may hold queue rows of its own.
    if (status.State != smatchet::persistence::LocalCacheState::Ready || status.UsingLegacyPath ||
        !status.OtherLegacyCaches.empty() || status.RepairSuggested ||
        (status.LastRecovery.Rebuilt && status.LastRecovery.FromThisLaunch) || app_.cacheRecreating_.load()) {
        return false;
    }
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&app_.Cache);
    return cache && !cache->CorruptionSuspected() && smatchet::sync::CollectStagedReferences(*cache, out);
}

bool AppController::Impl::CollectStagedReferencesForCleanup(std::set<std::string>& out) {
    // Drafts first: a posted comment is queued before its draft is erased, so its files are seen on one side.
    return smatchet::sync::CollectStagedReferencesInDrafts(out) && CollectStagedReferences(out);
}

void AppController::Impl::StartStagedAttachmentSweep() {
    if (!attachmentStaging_) {
        return;
    }
    try {
        app_.LaunchBackgroundTask([this]() {
            /* PILLAR2_WORKER_ONLY */ // est-latency: ~20 ms of small reads, after up to 10 s of waiting for the drafts
            const smatchet::persistence::LocalCacheStatus status = app_.GetLocalCacheStatus();
            std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&app_.Cache);
            if (cache && status.State == smatchet::persistence::LocalCacheState::Ready && !status.UsingLegacyPath) {
                std::set<std::string> named;
                (void)smatchet::sync::CollectStagedReferences(*cache, named); // each one it could read counts
                attachmentStaging_->AdoptReferenced(named);
            }
            cache.reset(); // a recreate waits for every holder: do not keep it over the wait below
            // The cache can be open before the first frame has started the draft store, or before its file was read.
            const std::chrono::steady_clock::time_point giveUp =
                std::chrono::steady_clock::now() + std::chrono::seconds(10);
            std::set<std::string> inDrafts;
            while (!smatchet::sync::CollectStagedReferencesInDrafts(inDrafts) && !app_.IsShuttingDown() &&
                   std::chrono::steady_clock::now() < giveUp) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            std::size_t removed = 0;
            if (!attachmentStaging_->SweepUnused(TimeNowPure::NowUnixSeconds(), removed)) {
                LOG_TRACE("staged attachments: sweep skipped (the queues or the drafts cannot be read in full)");
                return;
            }
            LOG_TRACE("staged attachments: sweep removed %zu", removed);
        });
    } catch (const std::exception& ex) {
        LOG_WARN("AppController: the staged attachment sweep did not start: %s", ex.what());
    }
}

bool AppController::ExpireOldCachedRows_(LocalCacheManager& cache, const std::string& backendKey, std::int64_t nowSec,
                                         const std::set<std::string>& existingPanes, bool siteHasPane,
                                         std::size_t& rowBudget, const std::function<bool()>& shouldStop) {
    // Worker. The sets saved before the restart come first: without them a row a pane still holds looks unused.
    EnsurePaneOwnedIdsRestored_();
    std::vector<std::string> held;
    const bool recorded =
        PaneOwnedIdsKnown_() && paneOwnedTicketIds_.CollectHeldByAnyPane(backendKey, held, existingPanes);
    const bool nobodyHolds = PaneOwnedIdsKnown_() && !existingPanes.empty() && !siteHasPane;
    if (!recorded && !nobodyHolds) {
        // Not read yet, or no pane of the site has recorded a set: one may be showing any of these rows.
        LOG_TRACE("cache.retention: rows of '%s' not aged: what the panes hold is unknown", backendKey.c_str());
        return true;
    }
    // What a pane shows is in use, however long the tracker has been out of reach (Pillar 6).
    // The rows on screen count too: a pane whose answers are always partial records no set.
    const std::vector<std::string> shown = CollectTicketIdsShown_(backendKey, nullptr, existingPanes);
    held.insert(held.end(), shown.begin(), shown.end());
    cache.MarkTicketsSeen(backendKey, held, nowSec);
    const LocalCacheManager::RowExpiryResult r = cache.ExpireUnseenTickets(backendKey, nowSec, rowBudget, shouldStop);
    rowBudget -= (std::min)(rowBudget, r.TicketsDeleted);
    LOG_TRACE("cache.retention: rows of '%s': held=%zu clocks_started=%zu removed=%zu", backendKey.c_str(), held.size(),
              r.ClocksStarted, r.TicketsDeleted);
    if (r.TicketsDeleted > 0) {
        LOG_INFO("AppController: cache retention removed %zu issue(s) of '%s' that no view returned for 30 days",
                 r.TicketsDeleted, backendKey.c_str());
    }
    return !r.Interrupted;
}

bool AppController::ExpireOldCachedRowsOfSites_(LocalCacheManager& cache, const std::vector<std::string>& backendKeys,
                                                const TrackerConfig& cfg, const PersistentPanesFile& panes,
                                                std::int64_t nowSec, const std::function<bool()>& shouldStop) {
    const std::set<std::string> existingPanes = existingPaneIds_(panes);
    std::set<std::string> paneSites;
    for (const GridPaneDescriptor& pane : panes.Panes) {
        paneSites.insert(smatchet::cache_keys::ResolvePaneCacheKey(cfg, pane.BackendKey));
    }
    const bool someSiteUnknown = paneSites.count(std::string()) != 0u; // a saved tab that names no tracker
    std::size_t rowBudget = smatchet::persistence::kExpiredRowsPerSweep;
    for (const std::string& key : backendKeys) {
        const bool siteHasPane = someSiteUnknown || paneSites.count(key) != 0u;
        if (!ExpireOldCachedRows_(cache, key, nowSec, existingPanes, siteHasPane, rowBudget, shouldStop)) {
            return false;
        }
    }
    return true;
}

void AppController::RunCacheRetentionSweepOnWorker_(const std::weak_ptr<LocalCacheManager>& weakCache) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: ~50 ms scan, then ~5 ms per 500-ticket purge chunk
    struct ClearOnExit {
        std::atomic<bool>& Flag;
        ~ClearOnExit() { Flag.store(false); }
    } clearOnExit{retentionSweepRunning_};
    namespace persistence = smatchet::persistence;
    constexpr const char* kLastSweepKey = "retention_sweep_last_at";
    try {
        const std::shared_ptr<LocalCacheManager> cache = weakCache.lock();
        if (!cache) {
            return; // the cache was replaced meanwhile
        }
        const std::int64_t nowSec = TimeNowPure::NowUnixSeconds();
        std::string lastText;
        std::int64_t lastSweepSec = 0;
        if (cache->TryGetCacheMetaValue(kLastSweepKey, lastText)) {
            lastSweepSec = std::strtoll(lastText.c_str(), nullptr, 10);
        }
        const bool due = persistence::RetentionSweepDue(nowSec, lastSweepSec);
        LOG_TRACE("cache.retention: sweep due=%d (last run %lld s ago)", due ? 1 : 0,
                  lastSweepSec > 0 ? static_cast<long long>(nowSec - lastSweepSec) : -1LL);
        if (!due) {
            return;
        }

        // The keys still in use: what the configuration reaches (every tracker, the saved panes' trackers) and
        // what a live pane context holds.
        const TrackerConfig cfg = ConfigManager::Load(); // may read the disk and the secret store: a worker only
        std::vector<std::string> paneKeys;
        const PersistentPanesFile panes = ConfigManager::LoadPanesFromDisk();
        if (cfg.FromUnreadableFile || panes.FromUnreadableFile) {
            LOG_WARN(
                "cache.retention: sweep skipped, the settings or panes file could not be read, so the caches still "
                "in use are unknown");
            return;
        }
        for (std::size_t i = 0; i < panes.Panes.size(); ++i) {
            paneKeys.push_back(panes.Panes[i].BackendKey);
        }
        std::vector<std::string> keep = smatchet::cache_keys::ConfiguredCacheBackendKeys(cfg, paneKeys);
        const std::vector<std::string> live = LiveCacheBackendKeys();
        keep.insert(keep.end(), live.begin(), live.end());
        const auto isKept = [&keep](const std::string& key) {
            return std::find(keep.begin(), keep.end(), key) != keep.end();
        };

        std::vector<std::string> toStamp;
        std::vector<std::string> toPurge;
        const std::vector<persistence::CacheNamespaceStat> stats = cache->LoadCacheNamespaceStats();
        for (std::size_t i = 0; i < stats.size(); ++i) {
            const persistence::CacheRetentionDecision d =
                persistence::DecideCacheRetention(stats[i], isKept(stats[i].BackendKey), nowSec);
            if (d.StampNow) {
                toStamp.push_back(stats[i].BackendKey);
            } else if (d.Purge) {
                toPurge.push_back(stats[i].BackendKey);
            }
        }
        TraceRetentionPlan(stats, keep, toStamp, toPurge, nowSec);
        cache->StampCacheNamespacesSeen(toStamp, nowSec);

        // Every chunk asks again, outside the connection guard: stop for shutdown or a cache that is being replaced,
        // and spare a key a pane has taken up since the scan.
        const std::function<bool()> shouldStop = [this, &cache]() {
            return backgroundTasks_.HasBegunShutdown() || cacheRecreating_.load() || cacheRecreateAbort_.load() ||
                   std::atomic_load(&Cache) != cache || cache->CorruptionSuspected();
        };
        const std::function<bool(const std::string&)> isKeyLive = [this](const std::string& key) {
            const std::vector<std::string> liveNow = LiveCacheBackendKeys();
            return std::find(liveNow.begin(), liveNow.end(), key) != liveNow.end();
        };
        bool interrupted = false;
        std::size_t purgedNamespaces = 0;
        std::size_t purgedTickets = 0;
        for (std::size_t i = 0; i < toPurge.size() && !interrupted; ++i) {
            const LocalCacheManager::CachePurgeResult r =
                cache->PurgeCacheNamespace(toPurge[i], persistence::kRetentionPurgeChunkRows, shouldStop, isKeyLive);
            purgedTickets += r.TicketsDeleted;
            if (r.Stopped == LocalCacheManager::CachePurgeStop::None) {
                ++purgedNamespaces;
                LOG_INFO("AppController: cache retention removed the unused namespace '%s' (%zu tickets)",
                         toPurge[i].c_str(), r.TicketsDeleted);
            } else if (r.Stopped == LocalCacheManager::CachePurgeStop::Requested) {
                interrupted = true; // resumes at the next sweep: the stamp is still there
            }
        }
        std::vector<std::string> staying;
        for (const persistence::CacheNamespaceStat& stat : stats) {
            if (std::find(toPurge.begin(), toPurge.end(), stat.BackendKey) == toPurge.end()) {
                staying.push_back(stat.BackendKey);
            }
        }
        interrupted = interrupted || !ExpireOldCachedRowsOfSites_(*cache, staying, cfg, panes, nowSec, shouldStop);
        if (!interrupted) {
            // Free pages: whatever the purges left now, or an earlier sweep's vacuum that was cut short. Free them a
            // few at a time; two pragmas and nothing more when there are none, and a no-op on a file made before the
            // incremental mode existed.
            const std::size_t pages = cache->IncrementalVacuumStep(shouldStop);
            if (pages > 0) {
                LOG_INFO("AppController: cache retention freed %zu page(s) of the file", pages);
            }
            // A vacuum a stop request cut short has not finished: the sweep is not recorded as done, so the next one
            // runs the step again.
            interrupted = shouldStop();
        }
        if (!interrupted) {
            cache->SetCacheMetaValue(kLastSweepKey, std::to_string(nowSec));
        }
        LOG_INFO("AppController: cache retention sweep %s: %zu namespace(s) seen, %zu removed (%zu tickets)",
                 interrupted ? "interrupted" : "done", stats.size(), purgedNamespaces, purgedTickets);
    } catch (const std::exception& ex) {
        LOG_ERROR("AppController: the cache retention sweep failed: %s", ex.what());
    } catch (...) {
        LOG_ERROR("AppController: the cache retention sweep failed with a non-standard exception.");
    }
}
