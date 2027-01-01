#include "TicketSyncService.h"

#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "ITicketSyncDeps.h"
#include "ITrackerBackend.h" // complete type: the factory returns unique_ptr<ITrackerBackend>
#include "ITrackerBackendFactory.h"
#include "ITrackerConnectivity.h" // GetTrackerType (the backend-swap check)
#include "ISyncCache.h"
#include "ITrackerIssueReader.h" // FetchIssuesForKeys + TrackerIssueFetchSummary (parent top-up)
#include "Logger.h"
#include "SmatchetLocalization.h" // the sync-complete toast text
#include "StringUtil.h"
#include "TimeNowPure.h"
#include "TrackerError.h"                        // TrackerError is only forward-declared by TicketSyncService.h
#include "Sync/TrackerAccountService.h"          // whose Linear key it is, asked before its first sync
#include "Sync/RemoteVersionPure.h"              // never persist a row older than the cached version
#include "TicketSyncMeta.h"                      // BuildSyncMeta: the tracker version stored beside each saved row
#include "Sync/RefusalIsolatingFetchPure.h"      // refusal-isolating key-batch download (shared with the monitor)
#include "Sync/DeltaSyncPure.h"                  // strategy, fetch set, full-fetch threshold
#include "Sync/LazyEnrichmentCarryForwardPure.h" // keeps a lazily fetched comment thread across syncs
#include "Sync/TicketRosterFilterPure.h"         // shared keep-set roster filter (also used by the local-data refresh)
#include "Tracker/ParentHierarchyPure.h"         // ParentKeyOf — the one parent-field contract
#include "Tracker/NamedIssueView.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// Quality Pillar 6: a synced row replaces the cached one wholesale, rich values included. Keep the
// comment thread and tooltip blob this session already holds when the row brings none and the
// comment count is unchanged (LazyEnrichmentCarryForwardPure.h), so the comments modal still has
// the thread offline, and keep the project-board values and the parent when they could not be read. Only the
// matching rows' fields are copied, under the lock; the caller's save runs after it is released.
void CarryForwardLazyFields(ITicketSyncDeps& deps, std::vector<CachedTicket>& incoming) {
    std::unordered_set<std::string> ids;
    for (const CachedTicket& t : incoming) {
        if (!t.id.empty() && (t.GetFieldValueRef("comment").empty() ||
                              t.fieldRichValues.find(kCommentThreadRichKey) == t.fieldRichValues.end() ||
                              !smatchet::sync::HasBoardFields(t) || t.ParentNotRead)) {
            ids.insert(t.id);
        }
    }
    if (ids.empty()) {
        return;
    }
    std::unordered_map<std::string, smatchet::sync::LazyCommentFields> previous;
    std::unordered_map<std::string, std::vector<std::pair<std::string, std::string>>> previousBoard;
    std::unordered_map<std::string, std::string> previousParent;
    {
        std::lock_guard<std::mutex> lock(deps.ActiveTicketsMutex());
        for (const CachedTicket& t : deps.ActiveTickets()) {
            if (ids.find(t.id) == ids.end()) {
                continue;
            }
            smatchet::sync::LazyCommentFields fields;
            if (smatchet::sync::SnapshotLazyCommentFields(t, fields)) {
                previous.emplace(t.id, std::move(fields));
            }
            auto board = smatchet::sync::SnapshotBoardFields(t);
            if (!board.empty()) {
                previousBoard.emplace(t.id, std::move(board));
            }
            const std::string& parent = t.GetFieldValueRef("parent");
            if (!parent.empty()) {
                previousParent.emplace(t.id, parent);
            }
        }
    }
    for (CachedTicket& t : incoming) {
        const auto it = previous.find(t.id);
        if (it != previous.end()) {
            smatchet::sync::CarryForwardLazyCommentFields(it->second, t);
        }
        const auto boardIt = previousBoard.find(t.id);
        if (boardIt != previousBoard.end()) {
            smatchet::sync::CarryForwardBoardFields(boardIt->second, t);
        }
        const auto parentIt = previousParent.find(t.id);
        if (parentIt != previousParent.end()) {
            smatchet::sync::CarryForwardParent(parentIt->second, t);
        }
    }
}

constexpr std::size_t kFetchedRowsPerFrame = 20;    // fetched rows merged per frame (the worker persisted them)
constexpr std::size_t kUnchangedRowsPerFrame = 500; // cache-served rows: memory-only, so a bigger slice

// The ids of `rows` edited in this pane after `editMark`: the fetched copy may be the one from before the edit. The
// caller holds ActiveTicketsMutex.
std::unordered_set<std::string> EditedRowIds(const ITicketSyncDeps& deps, std::uint64_t editMark,
                                             const std::vector<CachedTicket>& rows) {
    std::unordered_set<std::string> edited;
    for (const CachedTicket& row : rows) {
        if (deps.LocallyEditedSince(row.id, editMark)) {
            edited.insert(row.id);
        }
    }
    return edited;
}

void DropRows(std::vector<CachedTicket>& rows, const std::unordered_set<std::string>& ids) {
    if (ids.empty()) {
        return;
    }
    rows.erase(
        std::remove_if(rows.begin(), rows.end(), [&ids](const CachedTicket& row) { return ids.count(row.id) != 0; }),
        rows.end());
}

// Drops the rows edited after `editMark` that `active` shows. One it does not show stays: nothing newer is on screen.
void DropShownEditedRows(const ITicketSyncDeps& deps, std::uint64_t editMark, const std::vector<CachedTicket>& active,
                         std::vector<CachedTicket>& rows) {
    const std::unordered_set<std::string> edited = EditedRowIds(deps, editMark, rows);
    if (edited.empty()) {
        return; // the usual frame: no walk over the roster
    }
    std::unordered_set<std::string> shown;
    for (const CachedTicket& row : active) {
        if (edited.count(row.id) != 0) {
            shown.insert(row.id);
        }
    }
    DropRows(rows, shown);
}

// Merges one frame's rows into the in-memory roster (smatchet::sync::MergeRowsIntoActive: fresh rows always replace,
// cache-served rows only when missing or different) and, when anything changed, republishes the snapshot and bumps the
// revision under the same lock. The id -> index map in `index` lives for the whole session; recording the revision
// the bump produced keeps it valid for the next frame. Returns whether anything changed. A shown row edited after
// `editMark` stays as it is.
bool MergeRowsIntoActiveTickets(ITicketSyncDeps& deps, smatchet::sync::ActiveRowIndex& index, std::uint64_t editMark,
                                std::vector<CachedTicket>& fetched, std::vector<CachedTicket>& unchanged,
                                std::vector<std::string>& movedIds) {
    std::lock_guard<std::mutex> lock(deps.ActiveTicketsMutex());
    std::vector<CachedTicket>& active = deps.ActiveTickets();
    DropShownEditedRows(deps, editMark, active, fetched);
    DropShownEditedRows(deps, editMark, active, unchanged);
    const std::uint64_t revisionBefore = deps.ActiveTicketsRevisionNow();
    const bool changed =
        smatchet::sync::MergeRowsIntoActive(active, revisionBefore, index, fetched, unchanged, movedIds);
    if (changed) {
        deps.SetActiveTicketsPublished(std::make_shared<const std::vector<CachedTicket>>(active));
        deps.BumpActiveTicketsRevision();
        // The value our own bump produced. A bump another path made in between leaves the counter ahead of this,
        // so the next merge sees the mismatch and rebuilds instead of trusting a map that path may have outdated.
        index.Revision = revisionBefore + 1;
    }
    return changed;
}

// Drops the rows whose `updated` is provably OLDER than the version already cached for them (a late or
// reordered fetch must not roll a newer cached row back) and returns how many were dropped. A cached stamp more
// than a day in the future is unknown and never blocks. A Full sync is authoritative and does not call this. An
// unknown order (no stamp on either side) keeps the row, exactly as before versions were stored.
std::size_t DropRowsOlderThanCached(std::vector<CachedTicket>& rows,
                                    const std::unordered_map<std::string, TicketSyncMeta>& cachedMeta,
                                    std::vector<std::string>& droppedIds) {
    const std::size_t before = rows.size();
    const std::int64_t nowMs = TimeNowPure::NowUnixMs();
    rows.erase(
        std::remove_if(rows.begin(), rows.end(),
                       [&cachedMeta, &droppedIds, nowMs](const CachedTicket& row) {
                           const auto it = cachedMeta.find(row.id);
                           const bool stale = it != cachedMeta.end() &&
                                              smatchet::sync::IsIncomingRowStale(row.GetFieldValueRef("updated"),
                                                                                 it->second.RemoteUpdated, nowMs);
                           if (stale) {
                               LOG_DEBUG("TicketSyncService: dropped stale fetched row id=%s fetched=%s cached=%s",
                                         row.id.c_str(), row.GetFieldValueRef("updated").c_str(),
                                         it->second.RemoteUpdated.c_str());
                               droppedIds.push_back(row.id); // still part of the view: kept, not queued
                           }
                           return stale;
                       }),
        rows.end());
    return before - rows.size();
}

// The cached copies of rows a fetch lost to a newer cached version (DropRowsOlderThanCached). The fetched copy is
// not persisted, but the pane still has to show the row: a pane that does not hold it yet (a fresh pane, or one that
// evicted it) would otherwise lack it until the next sync. A failed read costs only that: the ids stay kept.
std::vector<CachedTicket> ReadCachedCopies(ISyncCache* cache, const std::string& backendKey,
                                           const std::vector<std::string>& ids) {
    if (cache == nullptr || ids.empty()) {
        return std::vector<CachedTicket>();
    }
    try {
        return cache->GetTicketsByIds(backendKey, ids);
    } catch (const std::exception& ex) {
        LOG_WARN("TicketSyncService: could not read %zu cached row(s) newer than the fetched copy: %s", ids.size(),
                 ex.what());
    } catch (...) {
        LOG_WARN("TicketSyncService: could not read %zu cached row(s) newer than the fetched copy (unknown exception)",
                 ids.size());
    }
    return std::vector<CachedTicket>();
}

// Saves `rows` and, beside each, the tracker version it was fetched at (delta-sync meta), in one
// transaction. A row without an `updated` stamp is saved with no meta (it will always be refetched).
// `overwriteOlder` is a Full sync's authority over the version guard.
void SaveRowsWithMeta(ISyncCache& cache, const std::string& backendKey, const std::vector<CachedTicket>& rows,
                      bool overwriteOlder) {
    smatchet::sync::SaveFetchedRows(cache, backendKey, rows, overwriteOlder);
}

} // namespace

TicketSyncService::TicketSyncService(ITicketSyncDeps& deps) : deps_(deps) {}

TicketSyncService::~TicketSyncService() {
    alive_->store(false);
    CancelAndJoinActiveStreamingSync();
}

bool TicketSyncService::ShouldSkipMassDeletionOnEmptyFullSync(std::size_t keepCount, std::size_t cachedRowCount,
                                                              int consecutiveEmptyFullSyncs, int emptyWipeThreshold,
                                                              std::chrono::milliseconds emptyStreakElapsed,
                                                              std::chrono::milliseconds minEmptyStreakElapsed) {
    if (keepCount > 0) {
        return false;
    }
    if (cachedRowCount == 0) {
        return false;
    }
    if (consecutiveEmptyFullSyncs < emptyWipeThreshold) {
        return true;
    }
    // Count reached, but a count is only evidence if the empty condition actually PERSISTED
    // (#2143). Sync kicks can land back-to-back — pane focus changes, view re-syncs, a
    // connectivity-recovery refresh — so the threshold is reachable in seconds, which is how a
    // query that flapped empty twice deleted 23 offline rows that the next fetch brought back.
    return emptyStreakElapsed < minEmptyStreakElapsed;
}

void TicketSyncService::NoteFullSyncEmptiness(bool fullSyncCompleted, bool keptNothing) {
    // An empty answer is repeated only by the same question: another site, account or query starts its own streak.
    std::string scope = deps_.CacheBackendKey() + '\n' + sessionViewId_ + '\n' + sessionQuery_;
    if (scope != emptyStreakScope_) {
        emptyStreakScope_ = std::move(scope);
        consecutiveEmptyFullSyncs_ = 0;
        firstEmptyFullSyncAt_ = std::chrono::steady_clock::time_point{};
    }
    if (fullSyncCompleted && keptNothing) {
        ++consecutiveEmptyFullSyncs_;
        if (consecutiveEmptyFullSyncs_ == 1) {
            // Opening stamp of this streak. Only the FIRST empty is stamped: the floor measures how
            // long the empty condition has held, not the gap between the last two samples.
            firstEmptyFullSyncAt_ = std::chrono::steady_clock::now();
        }
        return;
    }
    if (!keptNothing) {
        // Any non-empty result contradicts the streak outright — drop both the count and the stamp
        // so the next empty starts a fresh window rather than inheriting an old one.
        consecutiveEmptyFullSyncs_ = 0;
        firstEmptyFullSyncAt_ = std::chrono::steady_clock::time_point{};
    }
}

std::chrono::milliseconds TicketSyncService::EmptyStreakElapsed() const {
    if (consecutiveEmptyFullSyncs_ <= 0 || firstEmptyFullSyncAt_ == std::chrono::steady_clock::time_point{}) {
        return std::chrono::milliseconds::zero();
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 firstEmptyFullSyncAt_);
}

bool TicketSyncService::EmptyAnswerTrusted() const {
    // One listed row stands for "there is something to lose": whether there is does not matter to this question.
    return !ShouldSkipMassDeletionOnEmptyFullSync(/*keepCount=*/0, /*cachedRowCount=*/1, consecutiveEmptyFullSyncs_,
                                                  kEmptyFullSyncWipeThreshold, EmptyStreakElapsed(),
                                                  EmptyFullSyncMinStreakElapsed());
}

void TicketSyncService::RequestCancel() {
    activeStreamingSync_.Cancelled = true;
    activeStreamingSync_.Superseded = true;
}

void TicketSyncService::CancelAndJoinAll(const std::vector<TicketSyncService*>& services) {
    std::vector<TicketSyncService*> unique;
    unique.reserve(services.size());
    for (TicketSyncService* svc : services) {
        if (svc && std::find(unique.begin(), unique.end(), svc) == unique.end()) {
            unique.push_back(svc);
        }
    }
    LOG_DEBUG("TicketSyncService::CancelAndJoinAll: cancelling and joining %zu service(s)", unique.size());
    for (TicketSyncService* svc : unique) {
        svc->RequestCancel();
    }
    for (TicketSyncService* svc : unique) {
        svc->CancelAndJoinActiveStreamingSync();
    }
}

void TicketSyncService::CancelAndJoinActiveStreamingSync() {
    RequestCancel();

    if (activeStreamingSync_.WorkerThread.joinable()) {
        activeStreamingSync_.WorkerThread.join();
    }

    activeStreamingSync_.Active = false;
    activeStreamingSync_.ActiveSessionRunning = false;

    {
        std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
        activeStreamingSync_.PendingBatches.clear();
    }
}

std::thread TicketSyncService::BeginCacheTeardown() {
    teardownCutSessionOff_ = teardownCutSessionOff_ || IsSessionRunning(); // called twice: the first call saw it run
    startsBlocked_.store(true);
    hasFoldedMode_ = false; // a fold left by an earlier recreate whose follow-up never ran must not ride on this one
    if (hasPendingSyncRequest_) {
        // A request queued behind the running session before the gate went up: the held slot owns it from here, so
        // the fold or the replay in EndCacheTeardown is the only way it runs (not a superseded start of its own, or a
        // second session after the follow-up). Full stays sticky through the combine.
        RecordBlockedSyncRequest_(&pendingConfig_, &pendingViews_, pendingMode_);
        hasPendingSyncRequest_ = false;
        pendingMode_ = smatchet::sync::SyncMode::Delta;
    }
    RequestCancel();
    return std::move(activeStreamingSync_.WorkerThread);
}

bool TicketSyncService::EndCacheTeardown(bool foldIntoFollowUp) {
    if (!startsBlocked_.load()) {
        return false; // the gate is not up (the same service listed twice): do not cancel a session started since
    }
    CancelAndJoinActiveStreamingSync(); // the worker was handed out and joined: nothing left to wait for
    DropSessionState_();
    startsBlocked_.store(false);
    const bool cutSessionOff = teardownCutSessionOff_;
    teardownCutSessionOff_ = false;
    if (!blockedRequest_.Has) {
        return cutSessionOff;
    }
    // A request arrived while the gate was up (a pane opened mid-recreate, a views load that finished meanwhile):
    // run it now, with the mode it asked for, instead of losing it.
    BlockedSyncRequest request = std::move(blockedRequest_);
    blockedRequest_ = BlockedSyncRequest();
    if (foldIntoFollowUp) {
        // The caller syncs right after this returns: keep only the mode (Full stays sticky), so one session runs.
        foldedMode_ = hasFoldedMode_ ? smatchet::sync::CombineSyncModes(foldedMode_, request.Mode) : request.Mode;
        hasFoldedMode_ = true;
        LOG_INFO("TicketSyncService: the sync requested during the cache recreate rides on the follow-up sync "
                 "(mode=%s).",
                 request.Mode == smatchet::sync::SyncMode::Full ? "full" : "delta");
        return false;
    }
    LOG_INFO("TicketSyncService: replaying the sync requested during the cache recreate (mode=%s).",
             request.Mode == smatchet::sync::SyncMode::Full ? "full" : "delta");
    SyncWithBackend(request.HasConfig ? &request.Config : nullptr, request.HasViews ? &request.Views : nullptr,
                    request.Mode);
    return false;
}

void TicketSyncService::RecordBlockedSyncRequest_(const TrackerConfig* configOverride, const ViewsStore* viewsOverride,
                                                  smatchet::sync::SyncMode mode) {
    blockedRequest_.Mode = blockedRequest_.Has ? smatchet::sync::CombineSyncModes(blockedRequest_.Mode, mode) : mode;
    blockedRequest_.Has = true;
    blockedRequest_.HasConfig = configOverride != nullptr;
    if (configOverride != nullptr) {
        blockedRequest_.Config = *configOverride;
    }
    blockedRequest_.HasViews = viewsOverride != nullptr;
    if (viewsOverride != nullptr) {
        blockedRequest_.Views = *viewsOverride;
    }
}

void TicketSyncService::ApplyIssueFetchPack(TrackerIssueFetchPack pack) {
    if (!deps_.Backend() || !deps_.Cache()) {
        LOG_WARN("TicketSyncService::ApplyIssueFetchPack skipped: backend=%d cache=%d", deps_.Backend() ? 1 : 0,
                 deps_.Cache() ? 1 : 0);
        return;
    }

    deps_.SetLastTrackerTicketSyncWarning(std::string(), /*transient=*/false);

    const std::vector<CachedTicket>& freshTickets = pack.Tickets;
    const std::string& fetchError = pack.FetchError;
    const std::string& fetchWarning = pack.Warning;
    const bool fullSyncCompleted = pack.FullSyncCompleted;

    // The pack carries its transport classification from the composition seam (N12 slice 1) —
    // do not re-classify the text here.
    if (!fetchError.empty() && pack.FetchErrorTransient) {
        deps_.SetLastTrackerTicketSyncWarning("Showing cached issues — live refresh did not complete: " + fetchError,
                                              /*transient=*/true);
        LOG_WARN("TicketSyncService::ApplyIssueFetchPack transport-style fetch issue: %s", fetchError.c_str());
        deps_.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
        const auto nowProbe = std::chrono::steady_clock::now();
        deps_.SetNextTrackerConnectivityProbeAt(nowProbe);
        deps_.PushOfflineReplayTimersDuringTransportOutage(nowProbe);
    } else if (fetchError.empty()) {
        // Soft warnings still count as success — the fetched data is valid, just partial.
        if (!fetchWarning.empty()) {
            deps_.SetLastTrackerTicketSyncWarning("Sync completed with a caveat: " + fetchWarning,
                                                  /*transient=*/false);
            LOG_WARN("TicketSyncService::ApplyIssueFetchPack soft warning: %s", fetchWarning.c_str());
        }
        deps_.RequestDeferredLiveTrackerBackendSuccessNotify();
    }

    // Latch the namespace once per apply — the key only changes on a backend swap, which
    // happens on this (UI) thread between sessions (multi-grid Slice 1b).
    const std::string backendKey = deps_.CacheBackendKey();
    CarryForwardLazyFields(deps_, pack.Tickets);
    // An inline pack is not a Full sync session (activeMode_ belongs to the last streaming session, not this
    // pack): keep the older-version guard.
    SaveRowsWithMeta(*deps_.Cache(), backendKey, freshTickets, /*overwriteOlder=*/false);
    const size_t saved = freshTickets.size();

    // Rows the pack does not name stay cached: they age out 30 days after the tracker last listed them (#3169).
    NoteFullSyncEmptiness(fullSyncCompleted, freshTickets.empty());

    LOG_INFO("TicketSyncService::ApplyIssueFetchPack finished fetched=%zu saved=%zu fullSync=%d", freshTickets.size(),
             saved, fullSyncCompleted ? 1 : 0);

    // Coalesce Lua window dirty-bumps to once-per-session: many ApplyIssueFetchPack calls
    // can run during a single streaming fetch. NotifyLuaTicketDataChanged fires once at
    // session end (TickStreamingApply finalisation). Invariant: every ActiveTickets-
    // mutating path flips this flag in the same scope.
    deps_.SetPendingLuaWindowBump(true);
}

void TicketSyncService::TickStreamingApply() {
    if (startsBlocked_.load()) {
        return; // the cache is being recreated: nothing may start, and nothing may touch it
    }
    // 1. Drain a superseded session, else start a pending request once the previous session
    //    (worker + apply queue) is fully drained.
    const bool isWorkerActive = activeStreamingSync_.Active.load();
    const bool isSessionBusy = isWorkerActive || activeStreamingSync_.ActiveSessionRunning;

    if (activeStreamingSync_.Superseded.load()) {
        if (DiscardSupersededSessionIfNeeded()) {
            return;
        }
    }

    if (!isSessionBusy) {
        if (StartPendingSyncIfIdle(isSessionBusy)) {
            return;
        }
    }

    if (!activeStreamingSync_.ActiveSessionRunning) {
        return;
    }

    // 2. Merge incoming streaming ticket batches in memory, row-capped per frame (the worker persisted them).
    DrainPendingStreamingBatches();

    // 3. When the worker finished and the queue is drained, finalise the session.
    FinalizeStreamingSessionIfDone();
}

bool TicketSyncService::DiscardSupersededSessionIfNeeded() {
    const bool isWorkerActive = activeStreamingSync_.Active.load();
    {
        std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
        activeStreamingSync_.PendingBatches.clear();
    }

    if (isWorkerActive) {
        return true;
    }
    if (activeStreamingSync_.WorkerThread.joinable()) {
        activeStreamingSync_.WorkerThread.join();
    }
    activeStreamingSync_.Active = false;
    activeStreamingSync_.ActiveSessionRunning = false;
    activeStreamingSync_.FullSyncCompleted = false;
    activeStreamingSync_.TotalFetchedCount = 0;
    {
        // FetchError contract: every read/write through QueueMutex (worker joined above).
        std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
        activeStreamingSync_.FetchError.clear();
        activeStreamingSync_.FetchErrorTransient = false;
        activeStreamingSync_.FetchErrorKind = TrackerErrorKind::None;
        activeStreamingSync_.Warning.clear();
    }
    activeStreamingSync_.KeepIds.clear();
    activeStreamingSync_.Cancelled = false;
    activeStreamingSync_.Superseded = false;

    LOG_INFO("TicketSyncService::TickStreamingApply discarded superseded streaming sync session.");

    if (hasPendingSyncRequest_) {
        hasPendingSyncRequest_ = false;
        StartStreamingSync(pendingConfig_, pendingViews_, pendingMode_);
        pendingMode_ = smatchet::sync::SyncMode::Delta;
    }
    return true;
}

bool TicketSyncService::StartPendingSyncIfIdle(bool /*isSessionBusy*/) {
    if (activeStreamingSync_.WorkerThread.joinable()) {
        activeStreamingSync_.WorkerThread.join();
    }
    if (hasPendingSyncRequest_) {
        hasPendingSyncRequest_ = false;
        StartStreamingSync(pendingConfig_, pendingViews_, pendingMode_);
        pendingMode_ = smatchet::sync::SyncMode::Delta;
        return true;
    }
    return false;
}

void TicketSyncService::DrainPendingStreamingBatches() {
    auto start = std::chrono::high_resolution_clock::now();
    std::size_t fetchedInFrame = 0;
    std::size_t unchangedInFrame = 0;
    std::vector<CachedTicket> batchToProcess;
    std::vector<CachedTicket> fetchedThisFrame;
    std::vector<CachedTicket> unchangedThisFrame;
    std::vector<std::string> appliedIds;

    while (true) {
        batchToProcess.clear();
        bool cachedUnchanged = false;
        {
            std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
            if (activeStreamingSync_.PendingBatches.empty()) {
                break;
            }
            SyncBatch& frontBatch = activeStreamingSync_.PendingBatches.front();
            for (const std::string& keepId : frontBatch.KeepOnlyIds) {
                activeStreamingSync_.KeepIds.insert(keepId);
            }
            frontBatch.KeepOnlyIds.clear();
            if (frontBatch.Rows.empty()) {
                activeStreamingSync_.PendingBatches.erase(activeStreamingSync_.PendingBatches.begin());
                continue;
            }
            cachedUnchanged = frontBatch.CachedUnchanged;
            const std::size_t used = cachedUnchanged ? unchangedInFrame : fetchedInFrame;
            const std::size_t limit = cachedUnchanged ? kUnchangedRowsPerFrame : kFetchedRowsPerFrame;
            const std::size_t sliceSize = (std::min)(frontBatch.Rows.size(), limit - used);
            if (sliceSize == 0) {
                break; // Frame limit
            }

            const std::ptrdiff_t sliceOffset = static_cast<std::ptrdiff_t>(sliceSize);
            batchToProcess.insert(batchToProcess.end(), std::make_move_iterator(frontBatch.Rows.begin()),
                                  std::make_move_iterator(frontBatch.Rows.begin() + sliceOffset));
            frontBatch.Rows.erase(frontBatch.Rows.begin(), frontBatch.Rows.begin() + sliceOffset);

            if (frontBatch.Rows.empty()) {
                activeStreamingSync_.PendingBatches.erase(activeStreamingSync_.PendingBatches.begin());
            }
        }

        // The worker already persisted the batch (QueueBatch), so this thread touches memory only. Both kinds
        // keep a lazily fetched comment thread the resident row gained since the worker prepared the batch.
        CarryForwardLazyFields(deps_, batchToProcess);
        for (const auto& t : batchToProcess) {
            if (!t.id.empty()) {
                activeStreamingSync_.KeepIds.insert(t.id);
                appliedIds.push_back(t.id);
            }
        }
        std::size_t& counter = cachedUnchanged ? unchangedInFrame : fetchedInFrame;
        counter += batchToProcess.size();
        std::vector<CachedTicket>& frameRows = cachedUnchanged ? unchangedThisFrame : fetchedThisFrame;
        frameRows.insert(frameRows.end(), std::make_move_iterator(batchToProcess.begin()),
                         std::make_move_iterator(batchToProcess.end()));

        auto elapsed =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now() - start)
                .count();
        const std::size_t limit = cachedUnchanged ? kUnchangedRowsPerFrame : kFetchedRowsPerFrame;
        if (elapsed >= 3 || counter >= limit) {
            break;
        }
    }

    if (fetchedThisFrame.empty() && unchangedThisFrame.empty()) {
        return;
    }
    deps_.NoteSyncAppliedIds(appliedIds); // before the merge: a refresh right after it must already know them
    std::vector<std::string> movedIds;
    const bool changed = MergeRowsIntoActiveTickets(deps_, mergeIndex_, sessionEditMark_, fetchedThisFrame,
                                                    unchangedThisFrame, movedIds);
    if (!movedIds.empty()) {
        deps_.OnTicketsRemotelyChanged(movedIds);
    }
    if (changed || !fetchedThisFrame.empty()) {
        deps_.PruneEditMetaCacheToActiveTickets();
        // Streaming-batch end-of-batch - flip the coalesced bump; session-end emits once.
        deps_.SetPendingLuaWindowBump(true);
    }
}

void TicketSyncService::FinalizeStreamingSessionIfDone() {
    bool isWorkerFinished = !activeStreamingSync_.Active.load();
    bool hasPending = false;
    {
        std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
        hasPending = !activeStreamingSync_.PendingBatches.empty();
    }

    if (!(isWorkerFinished && !hasPending && activeStreamingSync_.ActiveSessionRunning)) {
        return;
    }
    activeStreamingSync_.ActiveSessionRunning = false;

    // FetchError plus Warning are written by the worker thread under QueueMutex; acquire that
    // mutex while reading them. The full-sync-completed flag is atomic and needs no lock.
    std::string fetchError;
    bool fetchErrorTransient = false;
    TrackerErrorKind fetchErrorKind = TrackerErrorKind::None;
    std::string fetchWarning;
    NamedOutcome named;
    {
        std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
        named.Refused = activeStreamingSync_.ViewRefused;
        named.Unanswered = activeStreamingSync_.UnansweredKeys;
        fetchError = activeStreamingSync_.FetchError;
        fetchErrorTransient = activeStreamingSync_.FetchErrorTransient;
        fetchErrorKind = activeStreamingSync_.FetchErrorKind;
        fetchWarning = activeStreamingSync_.Warning;
    }

    named.Failed = !fetchError.empty();
    const bool namesItsIssues = sessionNamedView_.Kind != smatchet::named_view::NamedViewKind::NotNamed;
    // A list of keys is no answer about the rows it does not name, whatever the client says.
    const bool fullSyncCompleted = activeStreamingSync_.FullSyncCompleted && !namesItsIssues;

    // Classification travels with the error from the worker-side seam (N12 slice 1).
    if (!fetchError.empty() && fetchErrorTransient) {
        deps_.SetLastTrackerTicketSyncWarning("Showing cached issues — live refresh did not complete: " + fetchError,
                                              /*transient=*/true);
        LOG_WARN("TicketSyncService::TickStreamingApply transport-style fetch issue: %s", fetchError.c_str());
        deps_.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
        const auto nowProbe = std::chrono::steady_clock::now();
        deps_.SetNextTrackerConnectivityProbeAt(nowProbe);
        deps_.PushOfflineReplayTimersDuringTransportOutage(nowProbe);
        deps_.NotifySyncStatus("Sync Failed", fetchError, ITicketSyncDeps::SyncNotifyLevel::Error, 5000);
    } else if (!fetchError.empty() && named.Refused) {
        // The pane shows no rows of a view that belongs to another place: there are no cached issues to speak of.
        deps_.SetLastTrackerTicketSyncWarning(fetchError, /*transient=*/false);
        deps_.NotifySyncStatus("Sync Warning", fetchError, ITicketSyncDeps::SyncNotifyLevel::Warning, 5000);
    } else if (!fetchError.empty()) {
        // A refused sync is not repeated by itself (#3008), so the banner says that the rows are the saved ones.
        deps_.SetLastTrackerTicketSyncWarning("Showing cached issues — live refresh did not complete: " + fetchError,
                                              /*transient=*/false);
        deps_.NotifySyncStatus("Sync Warning", fetchError, ITicketSyncDeps::SyncNotifyLevel::Warning, 5000);
    } else {
        // Soft warnings: data is good, just partial — still notify success but surface
        // the caveat as a warning banner + toast.
        if (!fetchWarning.empty()) {
            deps_.SetLastTrackerTicketSyncWarning("Sync completed with a caveat: " + fetchWarning,
                                                  /*transient=*/false);
            LOG_WARN("TicketSyncService::TickStreamingApply soft warning: %s", fetchWarning.c_str());
            deps_.NotifySyncStatus("Sync Warning", fetchWarning, ITicketSyncDeps::SyncNotifyLevel::Warning, 5000);
        }
        deps_.RequestDeferredLiveTrackerBackendSuccessNotify();

        const std::string msg = SmatchetLocalization::Format(
            "toast.sync_complete_count", "Synchronized %zu issues successfully.", activeStreamingSync_.KeepIds.size());
        deps_.NotifySyncStatus("Sync Complete", msg, ITicketSyncDeps::SyncNotifyLevel::Success, 4000);
    }

    // Session-end deps hook (review MEDIUM-1): a failed session re-arms the owning pane
    // context's initial-sync latch so the next focus switch retries instead of adopting
    // the failed result forever. UI thread (TickStreamingApply), once per session.
    deps_.OnStreamingSyncSessionFinished(smatchet::sync::KindOfFetchError(fetchError, fetchErrorKind));

    // Track consecutive zero-keep full syncs (UI thread only), mirroring ApplyIssueFetchPack.
    // A full sync that kept at least one ticket resets the streak; a partial fetch leaves it
    // untouched. The streak decides whether an empty answer may empty the pane (EmptyAnswerTrusted).
    const std::size_t keptThisSession = activeStreamingSync_.KeepIds.size();
    NoteFullSyncEmptiness(fullSyncCompleted, keptThisSession == 0);

    mergeIndex_.Release();
    RecordSessionStats(fetchError, fetchErrorTransient, fetchErrorKind,
                       namesItsIssues ? named.Complete(keptThisSession) : fullSyncCompleted);
    std::vector<std::string> listed; // taken before the roster lock
    {
        std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
        listed.swap(activeStreamingSync_.ViewListedIds);
    }
    if (namesItsIssues) {
        ConvergeActiveTicketsToNamedIssues(named);
    } else {
        ConvergeActiveTicketsToSessionKeepSet(fullSyncCompleted && (keptThisSession != 0 || EmptyAnswerTrusted()),
                                              listed);
    }
    PublishViewListing(fullSyncCompleted, std::move(listed));

    LOG_INFO("TicketSyncService::TickStreamingApply finished sync session. saved_or_kept=%zu fullSync=%d err=%s",
             activeStreamingSync_.KeepIds.size(), fullSyncCompleted ? 1 : 0, fetchError.c_str());

    deps_.WarmIssueTypeEditMetaAtStartAsync(ConfigManager::Load());

    // Session-end Lua window bump: emit exactly once if any apply-pack, roster-convergence
    // or streaming-batch scope set the flag during this session. Skipping when no flag
    // was set avoids needless re-records when nothing actually changed.
    if (deps_.GetPendingLuaWindowBump()) {
        deps_.NotifyLuaTicketDataChanged();
        deps_.SetPendingLuaWindowBump(false);
    }
}

bool TicketSyncService::LastSessionConfig(TrackerConfig& outCfg, std::shared_ptr<const ViewsStore>& outViews) const {
    // sessionEpoch_ moves in StartStreamingSync, on the UI thread, right before sessionCfg_ and sessionViews_ are
    // latched there; this reader is on the UI thread too, so a non-zero epoch always comes with the session's state.
    if (sessionEpoch_.load() == 0) {
        return false;
    }
    outCfg = sessionCfg_;
    outViews = sessionViews_;
    return true;
}

smatchet::sync::SyncSessionStats TicketSyncService::LastSessionStats() const {
    std::lock_guard<std::mutex> lock(statsMutex_);
    return lastStats_;
}

void TicketSyncService::RecordSessionStats(const std::string& fetchError, bool fetchErrorTransient,
                                           TrackerErrorKind fetchErrorKind, bool completed) {
    smatchet::sync::SyncSessionStats stats;
    {
        std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
        stats = activeStreamingSync_.WorkerStats;
    }
    const smatchet::sync::TrackerTrafficSample end = deps_.SampleTrackerTraffic();
    const smatchet::sync::TrackerTrafficSample& start = activeStreamingSync_.TrafficAtStart;
    stats.Valid = true;
    if (stats.RequestId == 0) {
        stats.RequestId = activeStreamingSync_.RequestId.load();
    }
    stats.Error = fetchError;
    stats.ErrorTransient = !fetchError.empty() && fetchErrorTransient;
    stats.ErrorKind = smatchet::sync::KindOfFetchError(fetchError, fetchErrorKind);
    if (stats.Mode.empty()) {
        smatchet::sync::NoteSessionEndedWithoutResult(stats); // exception / early return: no result seam reached
    }
    // Session members, not worker fields: WorkerStats is reset at session start and replaced by the worker's result.
    stats.ViewId = sessionViewId_;
    stats.Query = sessionQuery_;
    stats.Requests = end.Requests >= start.Requests ? end.Requests - start.Requests : 0;
    stats.UploadBytes = end.UploadBytes >= start.UploadBytes ? end.UploadBytes - start.UploadBytes : 0;
    stats.DownloadBytes = end.DownloadBytes >= start.DownloadBytes ? end.DownloadBytes - start.DownloadBytes : 0;
    stats.DurationMs =
        static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - activeStreamingSync_.SessionStartedAt)
                                   .count());
    stats.Completed = completed;
    LOG_INFO("TicketSyncService: sync stats req=%llu mode=%s roster=%zu bodies=%zu unchanged=%zu requests=%llu "
             "down=%llu up=%llu durationMs=%lld completed=%d fallback='%s' err='%s'",
             static_cast<unsigned long long>(stats.RequestId), stats.Mode.c_str(), stats.RosterSize,
             stats.BodiesFetched, stats.Unchanged, static_cast<unsigned long long>(stats.Requests),
             static_cast<unsigned long long>(stats.DownloadBytes), static_cast<unsigned long long>(stats.UploadBytes),
             stats.DurationMs, stats.Completed ? 1 : 0, stats.FallbackReason.c_str(), stats.Error.c_str());
    std::lock_guard<std::mutex> lock(statsMutex_);
    lastStats_ = std::move(stats);
}

void TicketSyncService::ConvergeActiveTicketsToSessionKeepSet(bool answerTrusted,
                                                              const std::vector<std::string>& listed) {
    // Only a completed full sync knows the whole answer for this pane's query, and an empty one counts only once it
    // has held (EmptyAnswerTrusted): pruning on the first would empty the grid on a transient glitch. An accepted
    // empty answer must act, or this pane would list its old rows for good (#3006).
    if (!answerTrusted) {
        return;
    }
    // KeepIds is used without QueueMutex on purpose: the streaming worker has already exited by the
    // time TickStreamingApply finalizes a session (same lock-free read as the LOG_INFO above).
    std::unordered_set<std::string>& keep = activeStreamingSync_.KeepIds;

    // The shared backend-keyed cache spans every pane (ADR-0018 decision 4), so a batch apply can
    // have admitted rows belonging to a sibling pane's query. Converge this pane's in-memory roster
    // onto exactly what its OWN query returned, republishing the immutable snapshot and bumping the
    // revision once under one lock so readers never see a half-pruned roster. The rows dropped here stay in the
    // cache until they age out (#3169).
    std::vector<std::string> ownedIds;
    {
        std::lock_guard<std::mutex> lock(deps_.ActiveTicketsMutex());
        std::vector<CachedTicket>& rows = deps_.ActiveTickets();
        for (CachedTicket& row : rows) {
            if (keep.find(row.id) == keep.end()) {
                if (deps_.LocallyAddedDuringSync(row.id)) {
                    keep.insert(row.id); // the listing can be from before the issue existed: the next sync decides
                    continue;
                }
                // Moved, not copied (the lock is held, and a mass drop can be many rows): the last-known values an
                // explanation compares against. The moved-from row has an empty id, which the keep set never names.
                convergedOutRows_.push_back(std::move(row));
            }
        }
        const std::size_t dropped = smatchet::RetainTicketsInKeepSet(rows, keep);
        // The batches only update rows in place or append them, so rows a cache read put in the roster first would
        // keep that read's order for good. The tracker's listing decides it, and the owned set recorded below
        // carries it to the next start.
        const bool reordered = smatchet::OrderTicketsByIds(rows, listed);
        ownedIds.reserve(keep.size());
        for (const CachedTicket& row : rows) {
            ownedIds.push_back(row.id);
        }
        if (dropped != 0 || reordered) {
            deps_.SetActiveTicketsPublished(std::make_shared<const std::vector<CachedTicket>>(rows));
            deps_.BumpActiveTicketsRevision();
            deps_.SetPendingLuaWindowBump(true); // the session-end flush emits it; no batch may have changed a row
            LOG_INFO("TicketSyncService::TickStreamingApply converged pane roster to its own query (dropped %zu, "
                     "%zu remain, reordered=%d).",
                     dropped, rows.size(), reordered ? 1 : 0);
        }
    }
    // Published OUTSIDE the roster lock: the adapter reads the context's backend key under its own
    // mutex, and activeTicketsMutex_ must stay the innermost of that pair.
    // The grid's rows in their order, then the ids the session kept that the grid lacks for any reason: they are
    // still this pane's, and the next refresh from the cache brings them back (#2987).
    if (ownedIds.size() < keep.size()) {
        std::unordered_set<std::string> named(ownedIds.begin(), ownedIds.end());
        for (const std::string& id : listed) {
            if (keep.count(id) != 0 && named.insert(id).second) {
                ownedIds.push_back(id);
            }
        }
        for (const std::string& id : keep) {
            if (named.insert(id).second) {
                ownedIds.push_back(id);
            }
        }
    }
    deps_.PublishOwnedTicketIds(ownedIds);
    appliedIdsRecorded_ = true;
}

void TicketSyncService::ConvergeActiveTicketsToNamedIssues(const NamedOutcome& outcome) {
    // The worker has exited: the same lock-free read as in ConvergeActiveTicketsToSessionKeepSet.
    const std::unordered_set<std::string>& answered = activeStreamingSync_.KeepIds;
    const std::vector<std::string>& keys = sessionNamedView_.Keys; // empty for a damaged query
    const bool answer = !outcome.Failed &&
                        std::any_of(answered.begin(), answered.end(),
                                    [&keys](const std::string& id) { return smatchet::named_view::HasKey(keys, id); });
    // Rows of the view the pane showed before never stay, however the read ended.
    const auto stays = [&](const CachedTicket& row) {
        if (outcome.Refused || !smatchet::named_view::HasKey(keys, row.id)) {
            return false;
        }
        return !answer || answered.count(row.id) != 0 || smatchet::named_view::HasKey(outcome.Unanswered, row.id);
    };
    std::vector<std::string> ownedIds;
    {
        std::lock_guard<std::mutex> lock(deps_.ActiveTicketsMutex());
        std::vector<CachedTicket>& rows = deps_.ActiveTickets();
        const std::size_t before = rows.size();
        rows.erase(std::remove_if(rows.begin(), rows.end(), [&stays](const CachedTicket& row) { return !stays(row); }),
                   rows.end());
        const auto inOrder = [&keys](const CachedTicket& a, const CachedTicket& b) {
            return smatchet::named_view::IndexOfKey(keys, a.id) < smatchet::named_view::IndexOfKey(keys, b.id);
        };
        const bool reordered = !std::is_sorted(rows.begin(), rows.end(), inOrder);
        if (reordered) {
            std::stable_sort(rows.begin(), rows.end(), inOrder);
        }
        for (const CachedTicket& row : rows) {
            ownedIds.push_back(row.id);
        }
        if (reordered || rows.size() != before) {
            deps_.SetActiveTicketsPublished(std::make_shared<const std::vector<CachedTicket>>(rows));
            deps_.BumpActiveTicketsRevision();
            deps_.SetPendingLuaWindowBump(true);
            LOG_INFO("TicketSyncService::TickStreamingApply left the pane %zu named issue(s) of %zu row(s).",
                     rows.size(), before);
        }
    }
    if (!answer) {
        return; // the recorded ids stay: they are what the pane falls back on
    }
    // An answered row the grid lacks for any reason is still this pane's (#2987).
    std::unordered_set<std::string> recorded(ownedIds.begin(), ownedIds.end());
    for (const std::string& id : answered) {
        if (smatchet::named_view::HasKey(keys, id) && recorded.insert(id).second) {
            ownedIds.push_back(id);
        }
    }
    deps_.PublishOwnedTicketIds(ownedIds);
    appliedIdsRecorded_ = true;
    std::vector<std::string> absent;
    const std::vector<std::string> answeredIds(answered.begin(), answered.end());
    std::copy_if(keys.begin(), keys.end(), std::back_inserter(absent), [&](const std::string& key) {
        return !smatchet::named_view::HasKey(answeredIds, key) &&
               !smatchet::named_view::HasKey(outcome.Unanswered, key);
    });
    deps_.OnNamedIssuesAnswered(sessionCfg_, absent);
}

void TicketSyncService::PublishViewListing(bool fullSyncCompleted, std::vector<std::string> listed) {
    if (fullSyncCompleted) {
        deps_.PublishViewListedIds(listed);
    }
    if (fullSyncCompleted && !listed.empty()) {
        ViewListingCompletion completion;
        completion.cfg = &sessionCfg_;
        completion.query = sessionCfg_.JqlQuery;
        completion.viewId = sessionViewId_;
        completion.viewName = sessionViewName_;
        completion.stillHeld = activeStreamingSync_.KeepIds; // the worker has exited: same lock-free read as above
        completion.droppedRows = std::move(convergedOutRows_);
        completion.listed = std::move(listed);
        deps_.OnViewListingCompleted(std::move(completion));
    }
    convergedOutRows_.clear();
}

bool TicketSyncService::IsActive() const { return IsSessionRunning(); }

bool TicketSyncService::IsSessionRunning() const {
    return activeStreamingSync_.Active.load() || activeStreamingSync_.ActiveSessionRunning.load();
}

bool TicketSyncService::HasPendingWork() const { return IsActive() || viewsLoadsInFlight_->load() > 0; }

void TicketSyncService::DropSessionState_() {
    {
        std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
        activeStreamingSync_.PendingBatches.clear();
        activeStreamingSync_.FetchError.clear();
        activeStreamingSync_.FetchErrorTransient = false;
        activeStreamingSync_.FetchErrorKind = TrackerErrorKind::None;
        activeStreamingSync_.Warning.clear();
        activeStreamingSync_.UnansweredKeys.clear();
        activeStreamingSync_.ViewRefused = false;
    }
    activeStreamingSync_.FullSyncCompleted = false;
    activeStreamingSync_.TotalFetchedCount = 0;
    activeStreamingSync_.KeepIds.clear();
    activeStreamingSync_.Cancelled = false;
    activeStreamingSync_.Superseded = false;
}

void TicketSyncService::SyncWithBackend(const TrackerConfig* configOverride, const ViewsStore* viewsOverride,
                                        smatchet::sync::SyncMode mode) {
    ++requestSeq_; // every request counts, so an older one still reading its files knows it was overtaken
    SyncWithBackendNow_(configOverride, viewsOverride, mode);
}

void TicketSyncService::SyncWithBackendNow_(const TrackerConfig* configOverride, const ViewsStore* viewsOverride,
                                            smatchet::sync::SyncMode mode, bool accountAsked) {
    if (startsBlocked_.load()) {
        LOG_INFO("TicketSyncService::SyncWithBackend held back: the local cache is being recreated; it runs when the "
                 "recreate finishes.");
        RecordBlockedSyncRequest_(configOverride, viewsOverride, mode);
        return;
    }
    if (hasFoldedMode_) {
        mode = smatchet::sync::CombineSyncModes(foldedMode_, mode); // the held request rides on this one
        hasFoldedMode_ = false;
    }
    if (mode == smatchet::sync::SyncMode::Full) {
        lastFullAppliedSeq_ = requestSeq_; // requestSeq_ is this request's own place: an overtaken one never gets here
    }
    LOG_INFO("TicketSyncService::SyncWithBackend started (asynchronous streaming refresh).");

    if (configOverride == nullptr || viewsOverride == nullptr ||
        (!accountAsked && smatchet::sync::NeedsAccountIdentification(*configOverride))) {
        // A new Linear key is asked for its account before anything is read with it. The config file and the views file
        // are read on a worker (Pillar 2): a recreate's follow-up, sync.full and the view.* commands pass no config (or
        // no views), and parsing them here would run on the frame.
        SyncWithBackendLoadingViews_(configOverride, viewsOverride, mode);
        return;
    }
    TrackerConfig cfgCopy = *configOverride;
    ViewsStore viewsCopy = *viewsOverride;
    deps_.OnViewAsked(cfgCopy); // every request passes here once its files are read

    const bool isWorkerActive = activeStreamingSync_.Active.load();
    const bool isSessionBusy = isWorkerActive || activeStreamingSync_.ActiveSessionRunning;

    if (isSessionBusy) {
        activeStreamingSync_.Cancelled = true;
        activeStreamingSync_.Superseded = true;
        // Full is sticky: neither a queued Full nor a Full whose fetch is still running is downgraded by a later
        // ordinary refresh (once the fetch is done, the session only drains and a Delta is enough).
        const smatchet::sync::SyncMode held = hasPendingSyncRequest_ ? pendingMode_
                                              : isWorkerActive       ? requestedMode_
                                                                     : smatchet::sync::SyncMode::Delta;
        pendingMode_ = smatchet::sync::CombineSyncModes(held, mode);
        hasPendingSyncRequest_ = true;
        pendingConfig_ = cfgCopy;
        pendingViews_ = viewsCopy;
        LOG_INFO("TicketSyncService: Active sync/apply/cleanup session busy. New sync request "
                 "deferred to avoid UI thread block.");
        return;
    }

    StartStreamingSync(cfgCopy, viewsCopy, mode);
}

namespace {
/// The settings file can still hold the query of the view shown before, since the two files are written one after the
/// other. For a view that names its issues that query would list something else, so the view's own one counts.
void UseQueryOfNamedActiveView(const ViewsStore& views, TrackerConfig& cfg) {
    for (const ViewDefinition& view : views.Views) {
        if (view.Id == views.ActiveViewId) {
            const smatchet::named_view::NamedView named =
                smatchet::named_view::ReadNamedView(cfg.TrackerType, view.Jql);
            if (named.Kind != smatchet::named_view::NamedViewKind::NotNamed) {
                cfg.JqlQuery = view.Jql;
            }
            return;
        }
    }
}

/// Lowers the count of saved-views reads in flight when the last copy goes (see SyncWithBackendLoadingViews_).
struct ViewsLoadCount {
    explicit ViewsLoadCount(std::shared_ptr<std::atomic<int>> count) : count_(std::move(count)) {}
    ~ViewsLoadCount() { count_->fetch_sub(1); }
    ViewsLoadCount(const ViewsLoadCount&) = delete;
    ViewsLoadCount& operator=(const ViewsLoadCount&) = delete;

  private:
    std::shared_ptr<std::atomic<int>> count_;
};
} // namespace

void TicketSyncService::SyncWithBackendLoadingViews_(const TrackerConfig* configOverride,
                                                     const ViewsStore* viewsOverride, smatchet::sync::SyncMode mode) {
    ITicketSyncDeps* const deps = &deps_;
    const std::shared_ptr<std::atomic<bool>> alive = alive_;
    const std::shared_ptr<std::atomic<int>> inFlight = viewsLoadsInFlight_;
    TicketSyncService* const self = this;
    const std::uint64_t seq = requestSeq_; // this request's place in the order the callers made them
    // Whatever the caller supplied is copied: the worker outlives this call. A part left null is read on the worker.
    const bool haveCfg = configOverride != nullptr;
    const bool haveViews = viewsOverride != nullptr;
    TrackerConfig cfgGiven;
    if (haveCfg) {
        cfgGiven = *configOverride;
    }
    ViewsStore viewsGiven;
    if (haveViews) {
        viewsGiven = *viewsOverride;
    }
    // Counted from the call until the UI-thread post it ends in has run (HasPendingWork): the pane does not retire,
    // so `deps`, which the pane's context owns, outlives the task, and a caller waiting for the sync to settle does
    // not see a gap between the read finishing and the session starting. Raised here, before the launch; the guard
    // carries the count through the task into the post, and whichever copy goes last (the post ran or was dropped,
    // the task was skipped at shutdown, a read threw) lowers it, so no path leaves HasPendingWork stuck.
    inFlight->fetch_add(1);
    const std::shared_ptr<ViewsLoadCount> counted = std::make_shared<ViewsLoadCount>(inFlight);
    deps_.LaunchBackgroundTask([self, deps, alive, haveCfg, haveViews, cfgGiven, viewsGiven, mode, seq, counted]() {
        /* PILLAR2_WORKER_ONLY */ // est-latency: 5ms - config + views file read and parse, off the UI thread
        // A missing config file loads as the defaults, the same as sync.full.
        TrackerConfig cfg = haveCfg ? cfgGiven : ConfigManager::Load();
        ViewsStore views = haveViews ? viewsGiven : ConfigManager::LoadViewsOrBootstrap(cfg);
        if (!haveCfg) {
            UseQueryOfNamedActiveView(views, cfg);
        }
        if (alive->load()) { // a destroyed service has nothing to sync, and its deps may be gone
            try {
                // May wait for the network. Without an answer the sync goes ahead under the API key's own cache key.
                (void)deps->IdentifyTrackerAccount(cfg);
            } catch (const std::exception& ex) {
                LOG_WARN("TicketSyncService: asking for the API key's account failed: %s", ex.what());
            }
        }
        if (alive->load()) {
            deps->PostToMainThread([self, alive, cfg, views, mode, seq, counted]() {
                if (!alive->load()) {
                    return; // the pane's service was destroyed while the files were read
                }
                if (self->requestSeq_ != seq) {
                    // The workers run on separate threads, so the posts can land in any order: a request made
                    // after this one is already applied, or still on its way. Applying this one now would
                    // supersede it and sync the older view.
                    self->FoldDroppedRequest_(mode, seq);
                    return;
                }
                self->SyncWithBackendNow_(&cfg, &views, mode,
                                          /*accountAsked=*/true); // not a new request: it keeps its place
            });
        }
    });
}

void TicketSyncService::FoldDroppedRequest_(smatchet::sync::SyncMode mode, std::uint64_t seq) {
    LOG_INFO("TicketSyncService: a sync request was overtaken by a newer one before its files were read; dropped.");
    if (mode != smatchet::sync::SyncMode::Full) {
        return; // a Delta adds nothing to whatever the newer request runs
    }
    if (lastFullAppliedSeq_ > seq) {
        return; // a newer request already applied a Full (running, done, or queued): a kept Full would run twice
    }
    // Full stays sticky: it rides on the request queued behind a running session, else on the next request.
    if (hasPendingSyncRequest_) {
        pendingMode_ = smatchet::sync::CombineSyncModes(pendingMode_, mode);
    } else {
        foldedMode_ = hasFoldedMode_ ? smatchet::sync::CombineSyncModes(foldedMode_, mode) : mode;
        hasFoldedMode_ = true;
    }
}

std::string TicketSyncService::BackendKindToCreate_(const TrackerConfig& cfg, const std::string& cacheKey,
                                                    bool& siteChange) {
    siteChange = false;
    // JiraClient / PlaneClient report mixed case ("Jira" / "Plane") while GitHubClient reports lowercase ("github").
    // Compare in one case to avoid a silent miss on a GitHub -> Plane switch (etc.).
    const std::string wanted = ToLowerAsciiCopy(cfg.TrackerType.empty() ? std::string("Jira") : cfg.TrackerType);
    const ITrackerConnectivity* const live = deps_.BackendConnectivity();
    const std::string current = live ? ToLowerAsciiCopy(live->GetTrackerType()) : std::string();
    if (wanted != current) {
        for (const char* kind : {"Plane", "Jira", "GitHub", "Linear"}) {
            if (EqualsIgnoreCaseAscii(wanted, kind)) {
                return kind;
            }
        }
    }
    std::string applied = lastAppliedCacheKey_;
    if (applied.empty() && EqualsIgnoreCaseAscii(wanted, "Linear")) {
        applied = deps_.CacheBackendKey(); // the startup client was built before anyone asked whose API key it is
    }
    if (applied.empty() || cacheKey == applied) {
        return std::string();
    }
    // Build the client fresh (it may hold per-site state such as Plane's key-to-id map); the caller treats it as a
    // backend switch.
    siteChange = true;
    return ConfigManager::NormalizeViewsBackendKey(wanted);
}

bool TicketSyncService::SwapBackendIfTrackerChanged(const TrackerConfig& cfgCopy) {
    // Issue #979: pass the live cfgCopy into every Create — the factory must build the
    // new client from the caller's in-memory config, not a disk re-read that races the
    // debounced prefs save.
    const std::string newCacheKey = smatchet::cache_keys::TrackerCacheBackendKey(cfgCopy);
    bool siteChange = false; // same tracker kind, another site or account (#2268)
    const std::string createKind = BackendKindToCreate_(cfgCopy, newCacheKey, siteChange);
    if (createKind.empty()) {
        lastAppliedCacheKey_ = newCacheKey;
        // The backend stays: stamp the namespace of the requested tracker site anyway (multi-grid Slice 1b, #2268).
        // Idempotent; it covers a context whose key was never wired (e.g. a test fixture), so the first sync writes
        // under the right namespace, not under "".
        deps_.SetCacheBackendKey(newCacheKey);
        return true;
    }
    ITrackerBackendFactory* const factory = deps_.BackendFactory();
    if (!factory) {
        // A controller that was never Initialize()d (a headless embedder, a test) has none. Do not run the session
        // against the old tracker (its issues would be cached under the new one's key): say so where the status
        // surface reads it, and leave the applied key alone so a later sync retries.
        LOG_WARN("TicketSyncService: no backend factory; the sync is not started (it cannot switch to %s).",
                 createKind.c_str());
        deps_.SetLastTrackerTicketSyncWarning("Sync not started: no tracker backend can be created for " + createKind +
                                                  " in this session.",
                                              /*transient=*/false);
        return false;
    }
    const std::string previousKey = deps_.CacheBackendKey();
    // A new pane gets its first client here, and may show this site's cached rows by now: keep them.
    const bool firstClientOfSite = deps_.BackendConnectivity() == nullptr && previousKey == newCacheKey;
    // The client and the site's key go in as one value: a write latched on another thread meanwhile gets both
    // from the old site or both from the new one (#2871).
    deps_.SetBackend(factory->Create(createKind, cfgCopy), newCacheKey);
    lastAppliedCacheKey_ = newCacheKey;
    if (siteChange) {
        LOG_INFO("TicketSyncService: Recreated %s client for site '%s'.", createKind.c_str(),
                 smatchet::cache_keys::DescribeCacheBackendKey(newCacheKey).c_str());
    } else {
        LOG_INFO("TicketSyncService: Switched backend to %s.", createKind.c_str());
    }
    refusedKeys_.Clear(); // another tracker or site: what the old one refused says nothing about this one
    if (firstClientOfSite) {
        // The grid reads revision 0 as "the first load still runs": a first sync that brings no rows would leave it so.
        deps_.BumpActiveTicketsRevision();
    } else {
        DropRowsOfPreviousSite_(cfgCopy, previousKey);
    }
    deps_.OnRosterClearedByBackendSwap(); // the new site's or account's saved rows come back in, off this thread
    return true;
}

// Backend switch (another kind, or another site of the same kind): clear in-memory tickets
// so the old backend's items don't linger in the grid while the new backend's first fetch
// is in flight. Without this, switching Jira → GitHub (or site A → site B) leaves stale
// tickets visible and the per-row update path tries to mutate them against the new
// backend, which fails or silently writes to the wrong tracker. SQLite cache rows survive
// under their own key — switching back later re-populates ActiveTickets via the cache
// hydrate path.
void TicketSyncService::DropRowsOfPreviousSite_(const TrackerConfig& cfg, const std::string& previousKey) {
    // Only a Linear pane whose own user became known keeps rows: those whose address names the user's workspace.
    const std::string keptUrlPrefix =
        smatchet::cache_keys::IsSameLinearSiteIdentified(cfg, previousKey, deps_.CacheBackendKey())
            ? smatchet::cache_keys::LinearIssueUrlPrefix(cfg)
            : std::string();
    std::size_t kept = 0;
    {
        // Clear + publish under ONE ActiveTicketsMutex scope (issue #1081). Publishing
        // outside the lock raced worker-thread writers (offline-replay RefreshLocalData,
        // UpdateTicket) and locked readers (GetActiveTicketsSnapshot) on the shared_ptr
        // control block — C++14 UB, the primary std::terminate candidate of the crash.
        // Contract: GridLiveContext.h — activeTicketsPublished_ is guarded by
        // activeTicketsMutex_.
        std::lock_guard<std::mutex> lk(deps_.ActiveTicketsMutex());
        std::vector<CachedTicket>& rows = deps_.ActiveTickets();
        rows.erase(std::remove_if(rows.begin(), rows.end(),
                                  [&keptUrlPrefix](const CachedTicket& row) {
                                      return keptUrlPrefix.empty() || row.GetFieldValue("url").compare(
                                                                          0, keptUrlPrefix.size(), keptUrlPrefix) != 0;
                                  }),
                   rows.end());
        kept = rows.size();
        deps_.SetActiveTicketsPublished(std::make_shared<const std::vector<CachedTicket>>(rows));
    }
    deps_.BumpActiveTicketsRevision();
    // Invariant (see file-level comment ~L108): every ActiveTickets-mutating path
    // flips the Lua-window-bump flag so downstream Lua-side window state stays
    // synchronised with the grid.
    deps_.SetPendingLuaWindowBump(true);
    LOG_INFO("TicketSyncService: Cleared in-memory ActiveTickets on backend change (%zu kept).", kept);
}

void TicketSyncService::StartStreamingSync(const TrackerConfig& cfgCopy, const ViewsStore& viewsCopy,
                                           smatchet::sync::SyncMode mode) {
    if (activeStreamingSync_.WorkerThread.joinable()) {
        activeStreamingSync_.WorkerThread.join();
    }

    if (!SwapBackendIfTrackerChanged(cfgCopy)) {
        return; // no backend to sync against: the warning is set, and no session starts
    }

    deps_.NotifySyncStatus("Syncing", "Refreshing issues from Tracker...", ITicketSyncDeps::SyncNotifyLevel::Info,
                           2500);

    const std::uint64_t reqId = ++currentFetchRequestId_;
    ++sessionEpoch_;
    requestedMode_ = mode;
    sessionNamedView_ = smatchet::named_view::ReadNamedView(cfgCopy.TrackerType, cfgCopy.JqlQuery);
    if (sessionNamedView_.Kind != smatchet::named_view::NamedViewKind::NotNamed) {
        // Every issue is read anyway. In a delta session a cached copy that looks newer would replace the answer.
        mode = smatchet::sync::SyncMode::Full;
    }
    activeMode_ = mode;
    sessionCfg_ = cfgCopy;
    sessionViews_ = std::make_shared<const ViewsStore>(viewsCopy);
    const ViewDefinition* sessionView = ConfigManager::FindActiveViewOrFirst(viewsCopy.Views, viewsCopy.ActiveViewId);
    const std::string viewId = sessionView != nullptr ? sessionView->Id : std::string();
    // A sync of this same view that ended early never recorded its rows: they stay this pane's until a sync does.
    const bool sameView = viewId == sessionViewId_ && cfgCopy.JqlQuery == sessionQuery_;
    if (appliedIdsRecorded_ || !sameView) {
        deps_.ResetSyncAppliedIds();
    }
    appliedIdsRecorded_ = false;
    sessionViewId_ = viewId;
    sessionViewName_ = sessionView != nullptr ? sessionView->Name : std::string();
    sessionQuery_ = cfgCopy.JqlQuery;
    convergedOutRows_.clear();
    mergeIndex_.Release(); // a new session builds its map once, from the roster as it is then
    sessionEditMark_ = deps_.MarkLocalEdits();
    deps_.ResetLocallyAddedIds();
    if (mode == smatchet::sync::SyncMode::Full) {
        refusedKeys_.Clear(); // an explicit full sync asks again about every key (the worker is joined above)
    }
    activeStreamingSync_.SessionStartedAt = std::chrono::steady_clock::now();
    activeStreamingSync_.TrafficAtStart = deps_.SampleTrackerTraffic();
    activeStreamingSync_.RequestId = reqId;
    activeStreamingSync_.Cancelled = false;
    activeStreamingSync_.Superseded = false;
    activeStreamingSync_.Active = true;
    activeStreamingSync_.ActiveSessionRunning = true;
    activeStreamingSync_.TotalFetchedCount = 0;
    activeStreamingSync_.FullSyncCompleted = false;
    activeStreamingSync_.KeepIds.clear();
    {
        // FetchError contract: every read/write through QueueMutex. Worker for the new request
        // has not been spawned yet, so the lock is uncontended.
        std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
        activeStreamingSync_.FetchError.clear();
        activeStreamingSync_.FetchErrorTransient = false;
        activeStreamingSync_.FetchErrorKind = TrackerErrorKind::None;
        activeStreamingSync_.Warning.clear();
        activeStreamingSync_.UnansweredKeys.clear();
        activeStreamingSync_.ViewRefused = false;
        activeStreamingSync_.PendingBatches.clear();
        activeStreamingSync_.ViewListedIds.clear();
        activeStreamingSync_.WorkerStats = smatchet::sync::SyncSessionStats();
    }

    LOG_INFO("TicketSyncService: Spawning background worker for async streaming fetch request ID=%llu",
             static_cast<unsigned long long>(reqId));

    // The worker reads the same immutable store the session latched (sessionViews_), not a second copy.
    activeStreamingSync_.WorkerThread = std::thread([this, reqId, cfgCopy, views = sessionViews_, mode]() {
        RunStreamingWorkerBody(reqId, cfgCopy, *views, mode);
    });
}

std::string TicketSyncService::LoadSessionMeta() {
    sessionMeta_.clear();
    if (!deps_.Cache()) {
        return std::string();
    }
    try {
        sessionMeta_ = deps_.Cache()->GetTicketSyncMeta(deps_.CacheBackendKey());
    } catch (const std::exception& ex) {
        // The snapshot only guards against rolling a row back; a sync must not fail over it.
        LOG_WARN("TicketSyncService: could not read cached ticket versions: %s", ex.what());
        sessionMeta_.clear();
        return ex.what();
    } catch (...) {
        LOG_WARN("TicketSyncService: could not read cached ticket versions (unknown exception)");
        sessionMeta_.clear();
        return "unknown exception";
    }
    return std::string();
}

void TicketSyncService::RunStreamingWorkerBody(std::uint64_t reqId, const TrackerConfig& cfgCopy,
                                               const ViewsStore& viewsCopy, smatchet::sync::SyncMode mode) {
    try {
        deps_.AdoptProvenQueuedWrites(cfgCopy);
        // Versions of the rows already cached, so a fetched row older than its cached copy is never persisted.
        const std::string metaReadError = LoadSessionMeta();
        std::string fallbackReason;
        if (mode == smatchet::sync::SyncMode::Delta) {
            DeltaOutcome outcome;
            if (!metaReadError.empty()) {
                // An unreadable version table is not the expected "no cached ticket versions yet": say so.
                outcome.FallbackReason = "could not read cached ticket versions: " + metaReadError;
            } else {
                try {
                    outcome = RunDeltaFetch(reqId, cfgCopy, viewsCopy);
                } catch (const std::exception& ex) {
                    // Any failure on the delta path falls back to today's full fetch.
                    outcome.Finished = false;
                    outcome.FallbackReason = std::string("delta attempt threw: ") + ex.what();
                }
            }
            if (outcome.Finished) {
                sessionMeta_.clear(); // worker-only; released before the UI thread may start the next session
                activeStreamingSync_.Active = false;
                return;
            }
            fallbackReason = outcome.FallbackReason;
            if (outcome.ExpectedFallback) {
                LOG_DEBUG("TicketSyncService: full fetch instead of delta (%s) for request ID=%llu",
                          fallbackReason.c_str(), static_cast<unsigned long long>(reqId));
            } else {
                LOG_INFO("TicketSyncService: delta reload abandoned (%s); running a full fetch for request ID=%llu",
                         fallbackReason.c_str(), static_cast<unsigned long long>(reqId));
            }
        }
        RunFullFetch(reqId, cfgCopy, viewsCopy, fallbackReason);
        sessionMeta_.clear();
    } catch (const std::exception& ex) {
        sessionMeta_.clear();
        LOG_ERROR("TicketSyncService: Worker thread caught exception: %s", ex.what());
        if (activeStreamingSync_.RequestId == reqId && !activeStreamingSync_.Cancelled) {
            std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
            activeStreamingSync_.FetchError = std::string("Sync failed with exception: ") + ex.what();
            // Deliberately non-transient (13a precedent): transport failures surface as classified
            // statuses from the backends, never as throws - a thrown worker is a bug shape, and
            // the non-transient branch is the safe ask-the-user path.
            activeStreamingSync_.FetchErrorTransient = false;
            activeStreamingSync_.FetchErrorKind = TrackerErrorKind::Unknown;
            activeStreamingSync_.FullSyncCompleted = false;
        }
    } catch (...) {
        sessionMeta_.clear();
        LOG_ERROR("TicketSyncService: Worker thread caught unknown exception.");
        if (activeStreamingSync_.RequestId == reqId && !activeStreamingSync_.Cancelled) {
            std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
            activeStreamingSync_.FetchError = "Sync failed with unknown exception.";
            activeStreamingSync_.FetchErrorTransient = false; // fixed text - never transport-shaped
            activeStreamingSync_.FetchErrorKind = TrackerErrorKind::Unknown;
            activeStreamingSync_.FullSyncCompleted = false;
        }
    }

    activeStreamingSync_.Active = false;
}

void TicketSyncService::RunFullFetch(std::uint64_t reqId, const TrackerConfig& cfgCopy, const ViewsStore& viewsCopy,
                                     const std::string& fallbackReason) {
    std::unordered_set<std::string> workerKeepIds;
    std::vector<std::string> workerParentRefs;  // parent keys referenced by streamed rows (may repeat)
    std::vector<std::string> workerStreamedIds; // ids the view's own JQL/filter actually matched
    auto onBatch = [this, reqId, &workerKeepIds, &workerParentRefs,
                    &workerStreamedIds](std::vector<CachedTicket>&& batch) {
        for (const auto& ticket : batch) {
            if (!ticket.id.empty()) {
                workerKeepIds.insert(ticket.id);
                workerStreamedIds.push_back(ticket.id);
            }
            std::string parentKey = ParentHierarchyPure::ParentKeyOf(ticket);
            if (!parentKey.empty()) {
                workerParentRefs.push_back(std::move(parentKey));
            }
        }
        (void)QueueBatch(reqId, std::move(batch), /*cachedUnchanged=*/false);
    };
    auto shouldCancel = [this, reqId]() -> bool {
        return activeStreamingSync_.Cancelled || activeStreamingSync_.RequestId != reqId;
    };

    TrackerIssueFetchSummary summary;
    if (sessionNamedView_.Kind == smatchet::named_view::NamedViewKind::Malformed) {
        // Refused here for every client: read as an ordinary query it would list a whole repository or project.
        summary.Error = smatchet::named_view::CheckNamedView(sessionNamedView_, std::string());
        summary.FetchError = summary.Error.Detail;
    } else {
        summary = deps_.Backend()->FetchIssuesStreamed(onBatch, shouldCancel, &cfgCopy, &viewsCopy);
    }

    // A view that names its issues shows those alone, without their parents and sub-issues.
    const bool walks = sessionNamedView_.Kind == smatchet::named_view::NamedViewKind::NotNamed;
    if (walks && summary.FetchError.empty() && !shouldCancel()) {
        FetchMissingParentsIntoQueue(reqId, cfgCopy, viewsCopy, workerParentRefs, workerKeepIds, summary);
    }
    if (walks && summary.FetchError.empty() && !shouldCancel()) {
        FetchChildrenIntoQueue(reqId, cfgCopy, viewsCopy, workerStreamedIds, workerKeepIds, summary);
    }

    smatchet::sync::SyncSessionStats partial;
    partial.Mode = "full";
    partial.FallbackReason = fallbackReason;
    PublishWorkerResult(reqId, summary, workerKeepIds, partial, std::move(workerStreamedIds));
}

void TicketSyncService::PublishWorkerResult(std::uint64_t reqId, const TrackerIssueFetchSummary& summary,
                                            const std::unordered_set<std::string>& keepIds,
                                            const smatchet::sync::SyncSessionStats& partialStats,
                                            std::vector<std::string> viewListedIds) {
    if (activeStreamingSync_.RequestId != reqId || activeStreamingSync_.Cancelled) {
        return;
    }
    MarkListedRowsSeen_(keepIds);

    std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
    activeStreamingSync_.FullSyncCompleted = summary.FullSyncCompleted;
    activeStreamingSync_.FetchError = summary.FetchError;
    // Worker-side classification seam (N12): the kind the backend classified at its own error site
    // (summary.Error, item 12). Every backend fills it whenever FetchError is set; an unclassified error is
    // a bug shape and lands on the safe non-transient branch.
    activeStreamingSync_.FetchErrorTransient = !summary.FetchError.empty() && summary.Error.IsRetryable();
    activeStreamingSync_.FetchErrorKind = smatchet::sync::KindOfFetchError(summary.FetchError, summary.Error.Kind);
    activeStreamingSync_.Warning = summary.Warning;
    activeStreamingSync_.UnansweredKeys = summary.UnansweredKeys;
    activeStreamingSync_.ViewRefused = !summary.FetchError.empty() && summary.Error.RequestNotSent &&
                                       summary.Error.Kind == TrackerErrorKind::InvalidRequest;
    activeStreamingSync_.TotalFetchedCount = summary.FetchedCount;
    activeStreamingSync_.WorkerStats = partialStats;
    activeStreamingSync_.WorkerStats.RequestId = reqId;
    activeStreamingSync_.WorkerStats.BodiesFetched = summary.FetchedCount;
    activeStreamingSync_.ViewListedIds = std::move(viewListedIds);
}

void TicketSyncService::MarkListedRowsSeen_(const std::unordered_set<std::string>& ids) {
    // Worker thread, no lock held. Saved rows are stamped by their save; this reaches the ones the tracker listed
    // without a new body. A failure costs nothing but the stamp: the session's result still counts.
    const std::shared_ptr<ISyncCache> cache = deps_.CacheShared();
    if (!cache || ids.empty()) {
        return;
    }
    try {
        // The key cannot change mid-session (swaps happen in StartStreamingSync, which joins the previous worker).
        cache->MarkTicketsSeen(deps_.CacheBackendKey(), std::vector<std::string>(ids.begin(), ids.end()),
                               deps_.NowUnixSeconds());
    } catch (const std::exception& ex) {
        LOG_WARN("TicketSyncService: could not record %zu row(s) as seen: %s", ids.size(), ex.what());
    }
}

void TicketSyncService::ResaveRowsEditedMeanwhile_(const std::vector<CachedTicket>& stored) {
    std::unordered_set<std::string> edited;
    {
        std::lock_guard<std::mutex> lock(deps_.ActiveTicketsMutex());
        edited = EditedRowIds(deps_, sessionEditMark_, stored);
    }
    if (!edited.empty()) {
        LOG_DEBUG("TicketSyncService: %zu row(s) were edited while their fetched copy was stored; storing them again.",
                  edited.size());
        deps_.ResaveShownRows(std::vector<std::string>(edited.begin(), edited.end()));
    }
}

bool TicketSyncService::QueueBatch(std::uint64_t reqId, std::vector<CachedTicket>&& rows, bool cachedUnchanged) {
    if (rows.empty()) {
        return true;
    }
    std::vector<std::string> keepOnlyIds;
    if (!cachedUnchanged) {
        if (activeStreamingSync_.Cancelled || activeStreamingSync_.RequestId != reqId) {
            return false; // superseded: do not spend a transaction on a discarded session
        }
        // Worker thread, no lock held: carry the comment thread forward (takes ActiveTicketsMutex alone),
        // drop rows older than the cached version, then persist rows + versions in one transaction.
        CarryForwardLazyFields(deps_, rows);
        // A fetch (the fallback full fetch included) served these bodies: a key remembered as refused is forgotten
        // when its body arrives at the version it was refused for or a newer one. Worker thread, like refusedKeys_.
        if (!refusedKeys_.Empty()) {
            for (const CachedTicket& row : rows) {
                (void)refusedKeys_.NoteServed(row.id, row.GetFieldValueRef("updated"));
            }
        }
        // A Full sync is authoritative: it neither drops nor refuses a row for being older than the cached copy.
        const bool fullSync = activeMode_ == smatchet::sync::SyncMode::Full;
        // Not even a Full sync knows an edit made after it started. The row keeps its stored version, so the next delta
        // session sees that the tracker's moved and fetches it.
        {
            std::lock_guard<std::mutex> lock(deps_.ActiveTicketsMutex());
            const std::unordered_set<std::string> edited = EditedRowIds(deps_, sessionEditMark_, rows);
            keepOnlyIds.assign(edited.begin(), edited.end());
            DropRows(rows, edited);
            deps_.KeepRecentEdits(rows); // one made shortly before may be missing from the tracker's search (#3497)
        }
        const std::size_t dropped = fullSync ? 0 : DropRowsOlderThanCached(rows, sessionMeta_, keepOnlyIds);
        if (dropped > 0) {
            LOG_INFO("TicketSyncService: kept %zu cached row(s) newer than the fetched copy.", dropped);
        }
        if (deps_.Cache() && !rows.empty()) {
            SaveRowsWithMeta(*deps_.Cache(), deps_.CacheBackendKey(), rows, fullSync);
            ResaveRowsEditedMeanwhile_(rows);
        }
        if (rows.empty() && keepOnlyIds.empty()) {
            return true;
        }
    }
    // Worker thread, no lock held: the newer cached copies of the rows the fetch lost, queued as cache-served rows.
    std::vector<CachedTicket> newerCached = ReadCachedCopies(deps_.Cache(), deps_.CacheBackendKey(), keepOnlyIds);
    std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
    if (activeStreamingSync_.RequestId != reqId || activeStreamingSync_.Cancelled) {
        return false;
    }
    SyncBatch queued;
    queued.Rows = std::move(rows);
    queued.CachedUnchanged = cachedUnchanged;
    queued.KeepOnlyIds = std::move(keepOnlyIds);
    activeStreamingSync_.PendingBatches.push_back(std::move(queued));
    if (!newerCached.empty()) {
        SyncBatch cached;
        cached.Rows = std::move(newerCached);
        cached.CachedUnchanged = true;
        activeStreamingSync_.PendingBatches.push_back(std::move(cached));
    }
    return true;
}

namespace {
/// Ceiling on ancestor hops chased within a single sync. Independent of
/// `ParentHierarchyPure::kMaxHierarchyDepth` (which bounds *display* depth over whatever is
/// already cached): this bounds *network round-trips*, so pathological backend data can't turn
/// one sync into unbounded sequential fetches (a cycle already ends early through the keep-set
/// dedup). Every sync restarts the walk from the streamed rows, so levels past the cap are not
/// loaded by any sync; hitting it is logged and marks the sync partial (see
/// MarkHierarchyWalkIncomplete), so ancestors the pane showed are kept.
constexpr int kMaxParentFetchHops = 16;

/// Ceiling on descendant hops chased within a single sync (the downward mirror of
/// kMaxParentFetchHops). Bounds network round-trips for a pathologically wide/deep tree (a
/// view showing one Epic that fans out into hundreds of stories/tasks/subtasks). As for the
/// parents, descendants past the cap are not loaded by any sync; hitting it is logged and marks
/// the sync partial, so descendants the pane showed are kept.
constexpr int kMaxChildFetchHops = 16;

/// A parent / children walk that stopped before it finished (a failed request or a hop cap) did not
/// see every ticket the view holds through the hierarchy. The sync must then not be authoritative for
/// what the pane shows: rows an earlier, complete walk loaded are not in this sync's keep set, and
/// treating them as gone would empty the pane after a failed fetch (Quality Pillar 6). The rows
/// this sync did fetch still apply.
void MarkHierarchyWalkIncomplete(TrackerIssueFetchSummary& summary, const std::string& warning) {
    summary.FullSyncCompleted = false;
    summary.AppendWarning(warning);
    LOG_WARN("TicketSyncService: %s", warning.c_str());
}

using smatchet::sync::FetchKeysIsolatingRefusals;
using smatchet::sync::RefusalSplitBudget;

/// The tracker refused these keys one by one: a definitive answer that repeats on every sync, so the
/// walk stays authoritative (a refused ticket may leave the pane) and the keys are named.
void NoteRefusedKeys(TrackerIssueFetchSummary& summary, const std::vector<std::string>& refusedKeys, const char* what) {
    if (refusedKeys.empty()) {
        return;
    }
    std::string warning = std::to_string(refusedKeys.size()) + " " + what + " refused by the tracker:";
    for (std::size_t i = 0; i < refusedKeys.size() && i < 5; ++i) {
        warning += " " + refusedKeys[i];
    }
    if (refusedKeys.size() > 5) {
        warning += " ...";
    }
    summary.AppendWarning(warning);
    LOG_WARN("TicketSyncService: %s", warning.c_str());
}

/// The walk cannot follow a parent that was not read, so nothing may leave the pane on its strength. Said once per
/// sync, however many levels have such a row.
void NoteParentsNotRead(TrackerIssueFetchSummary& summary, const std::vector<CachedTicket>& rows) {
    static const char* const kWarning = "the parent of some issue(s) could not be read; cached issues were kept";
    if (!AnyParentNotRead(rows)) {
        return;
    }
    if (summary.Warning.find(kWarning) == std::string::npos) {
        MarkHierarchyWalkIncomplete(summary, kWarning);
    }
    summary.FullSyncCompleted = false;
}

/// True when `keys` names a ticket this sync has not loaded: the hop cap then cut the walk short.
bool AnyKeyNotLoaded(const std::vector<std::string>& keys, const std::unordered_set<std::string>& loaded) {
    for (const std::string& key : keys) {
        if (loaded.count(key) == 0) {
            return true;
        }
    }
    return false;
}
} // namespace

void TicketSyncService::FetchMissingParentsIntoQueue(std::uint64_t reqId, const TrackerConfig& cfgCopy,
                                                     const ViewsStore& viewsCopy,
                                                     const std::vector<std::string>& parentRefs,
                                                     std::unordered_set<std::string>& workerKeepIds,
                                                     TrackerIssueFetchSummary& summary, const HierarchyDelta* delta) {
    if (parentRefs.empty()) {
        return;
    }
    // Global opt-out (Preferences -> Editing -> Grid behaviour -> Load parent issues).
    if (!cfgCopy.LoadParentIssues) {
        return;
    }
    // Per-view opt-out: a view that hides parents never pays for the keyed fetch (FS parity).
    const ViewDefinition* activeView = ConfigManager::FindActiveViewOrFirst(viewsCopy.Views, viewsCopy.ActiveViewId);
    if (activeView != nullptr && activeView->HideParents) {
        return;
    }

    // Chase the ancestor chain hop by hop within this sync: referenced − present at each hop,
    // deduped in first-seen order so every keyed request is deterministic. Each hop's fetch
    // yields the next hop's candidate refs (the parents' OWN `parent` field), so an
    // epic -> story -> task -> subtask chain resolves in one sync instead of one level per sync.
    // Stops when a hop finds nothing new, a fetch fails, or `kMaxParentFetchHops` is hit.
    std::vector<std::string> currentRefs = parentRefs;
    for (int hop = 0; hop < kMaxParentFetchHops; ++hop) {
        std::vector<std::string> missing;
        std::unordered_set<std::string> seen;
        for (const std::string& key : currentRefs) {
            if (workerKeepIds.count(key) == 0 && seen.insert(key).second) {
                missing.push_back(key);
            }
        }
        if (missing.empty()) {
            return;
        }

        LOG_INFO("TicketSyncService: Fetching %zu missing parent issue(s) (hop %d) for request ID=%llu", missing.size(),
                 hop, static_cast<unsigned long long>(reqId));
        // One token for the whole hop: the keyed fetch polls it inside the HTTP retry/backoff window
        // too, so a superseded sync stops mid-request rather than at the request's timeout.
        const std::function<bool()> cancelled = [this, reqId]() {
            return activeStreamingSync_.Cancelled || activeStreamingSync_.RequestId != reqId;
        };
        Result<HopRows, TrackerError> fetched =
            FetchHierarchyHop(cfgCopy, viewsCopy, cancelled, missing, /*childrenOfKeys=*/false, delta);
        if (!fetched.has_value() && (fetched.error().Kind == TrackerErrorKind::Cancelled || cancelled())) {
            return; // the sync's result is discarded; nothing to warn about
        }
        if (!fetched.has_value()) {
            MarkHierarchyWalkIncomplete(summary, std::to_string(missing.size()) +
                                                     " parent issue(s) could not be loaded: " + fetched.error().Detail);
            return;
        }
        HopRows hopRows = std::move(fetched.value());
        NoteRefusedKeys(summary, hopRows.Refused, "parent issue(s)");
        NoteParentsNotRead(summary, hopRows.Changed);
        if (hopRows.Incomplete) {
            MarkHierarchyWalkIncomplete(summary, "some parent issue(s) listed by the tracker were not returned");
        }

        std::vector<std::string> nextRefs;
        for (const std::vector<CachedTicket>* rows : {&hopRows.Unchanged, &hopRows.Changed}) {
            for (const CachedTicket& parent : *rows) {
                if (!parent.id.empty()) {
                    workerKeepIds.insert(parent.id);
                }
                std::string grandparentKey = ParentHierarchyPure::ParentKeyOf(parent);
                if (!grandparentKey.empty()) {
                    nextRefs.push_back(std::move(grandparentKey));
                }
            }
        }
        summary.FetchedCount += hopRows.Changed.size();
        if (!QueueBatch(reqId, std::move(hopRows.Unchanged), /*cachedUnchanged=*/true) ||
            !QueueBatch(reqId, std::move(hopRows.Changed), /*cachedUnchanged=*/false)) {
            return;
        }

        if (nextRefs.empty()) {
            return;
        }
        currentRefs = std::move(nextRefs);
    }
    if (AnyKeyNotLoaded(currentRefs, workerKeepIds)) {
        MarkHierarchyWalkIncomplete(summary, "parent chain deeper than " + std::to_string(kMaxParentFetchHops) +
                                                 " levels; the levels above are not loaded");
    }
}

void TicketSyncService::FetchChildrenIntoQueue(std::uint64_t reqId, const TrackerConfig& cfgCopy,
                                               const ViewsStore& viewsCopy, const std::vector<std::string>& streamedIds,
                                               std::unordered_set<std::string>& workerKeepIds,
                                               TrackerIssueFetchSummary& summary, const HierarchyDelta* delta) {
    if (streamedIds.empty()) {
        return;
    }
    // Global opt-out (Preferences -> Editing -> Grid behaviour -> Load parent issues) — reused
    // here for the downward direction too: one switch controls both extra-fetch shapes.
    if (!cfgCopy.LoadParentIssues) {
        return;
    }
    // Deliberately NOT gated on the active view's HideParents, unlike FetchMissingParentsIntoQueue.
    // That toggle drops rows that are themselves a parent of another visible row — exactly the
    // leaf descendants this fetch supplies are what survive the filter, so skipping the fetch
    // here would defeat the toggle (an epic-only view with hide-parents on would show nothing)
    // rather than save work the toggle made pointless.

    // Chase the descendant tree hop by hop within this sync: every ticket streamed by the
    // view's own JQL/filter is a candidate parent. Each hop's fetched children become the next
    // hop's candidate parents (deduped), so an epic -> story -> task -> subtask tree resolves
    // in one sync from a view that only matched the epic. Stops when a hop finds no children,
    // a fetch fails, or `kMaxChildFetchHops` is hit.
    std::vector<std::string> currentParentKeys = streamedIds;
    // Keys already asked about in this sync, across hops: a child already queried as a parent (every
    // streamed id is one) is not asked about again, so a view that already holds the whole tree stops
    // after one hop instead of re-downloading it level by level.
    std::unordered_set<std::string> queriedParents;
    for (int hop = 0; hop < kMaxChildFetchHops; ++hop) {
        {
            std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
            if (activeStreamingSync_.RequestId != reqId || activeStreamingSync_.Cancelled) {
                return;
            }
        }
        std::vector<std::string> keys;
        for (const std::string& key : currentParentKeys) {
            if (queriedParents.insert(key).second) {
                keys.push_back(key);
            }
        }
        if (keys.empty()) {
            return;
        }

        LOG_INFO("TicketSyncService: Fetching children of %zu ticket(s) (hop %d) for request ID=%llu", keys.size(), hop,
                 static_cast<unsigned long long>(reqId));
        const std::function<bool()> cancelled = [this, reqId]() {
            return activeStreamingSync_.Cancelled || activeStreamingSync_.RequestId != reqId;
        };
        Result<HopRows, TrackerError> fetched =
            FetchHierarchyHop(cfgCopy, viewsCopy, cancelled, keys, /*childrenOfKeys=*/true, delta);
        if (!fetched.has_value() && (fetched.error().Kind == TrackerErrorKind::Cancelled || cancelled())) {
            return; // the sync's result is discarded; nothing to warn about
        }
        if (!fetched.has_value()) {
            MarkHierarchyWalkIncomplete(summary, "children of " + std::to_string(keys.size()) +
                                                     " issue(s) could not be loaded: " + fetched.error().Detail);
            return;
        }
        HopRows hopRows = std::move(fetched.value());
        NoteRefusedKeys(summary, hopRows.Refused, "issue(s) in the children walk");
        if (hopRows.Incomplete) {
            MarkHierarchyWalkIncomplete(summary, "some child issue(s) were not returned (a missing row, or "
                                                 "the tracker's page cap stopped the fetch)");
        }

        std::vector<CachedTicket> newUnchanged;
        std::vector<CachedTicket> newChanged;
        std::vector<std::string> nextParentKeys;
        nextParentKeys.reserve(hopRows.Unchanged.size() + hopRows.Changed.size());
        const auto sift = [&](std::vector<CachedTicket>& rows, std::vector<CachedTicket>& fresh) {
            for (CachedTicket& child : rows) {
                if (child.id.empty()) {
                    continue;
                }
                // Every fetched child is a candidate parent for the NEXT hop regardless of whether
                // it was already cached - a ticket cached by an earlier sync may still have children
                // this sync hasn't chased yet. Only genuinely new tickets get queued as a batch.
                nextParentKeys.push_back(child.id);
                if (workerKeepIds.insert(child.id).second) {
                    fresh.push_back(std::move(child));
                }
            }
        };
        sift(hopRows.Unchanged, newUnchanged);
        sift(hopRows.Changed, newChanged);
        summary.FetchedCount += newChanged.size();
        if (!QueueBatch(reqId, std::move(newUnchanged), /*cachedUnchanged=*/true) ||
            !QueueBatch(reqId, std::move(newChanged), /*cachedUnchanged=*/false)) {
            return;
        }

        if (nextParentKeys.empty()) {
            return;
        }
        currentParentKeys = std::move(nextParentKeys);
    }
    // Keys already asked about cannot hold unseen children; only an unasked one means the cap cut it.
    if (AnyKeyNotLoaded(currentParentKeys, queriedParents)) {
        MarkHierarchyWalkIncomplete(summary, "descendant tree deeper than " + std::to_string(kMaxChildFetchHops) +
                                                 " levels; the levels below are not loaded");
    }
}

// ---- Delta reload (docs/plans/active/delta-sync.md § Phases (phase 3)) ------------------------------

namespace {
/// Ticket downloads of one delta attempt, in refusal-isolating batches (a key the tracker refuses is
/// reported in `refused` instead of failing the rest).
Result<std::vector<CachedTicket>, TrackerError> DownloadChangedRows(ITrackerIssueReader& backend,
                                                                    const TrackerConfig& cfg, const ViewsStore& views,
                                                                    const std::function<bool()>& cancelled,
                                                                    const std::vector<std::string>& keys,
                                                                    std::vector<std::string>& refused) {
    if (keys.empty()) {
        return Result<std::vector<CachedTicket>, TrackerError>::Ok(std::vector<CachedTicket>());
    }
    int budget = RefusalSplitBudget(keys.size());
    return FetchKeysIsolatingRefusals(
        [&](const std::vector<std::string>& batch) {
            return backend.FetchIssuesForKeysCancellable(cfg, batch, views, cancelled);
        },
        cancelled, keys, budget, refused);
}
} // namespace

struct TicketSyncService::DeltaWork {
    TrackerRoster Roster;
    smatchet::sync::DeltaFetchSet Set;
    std::vector<CachedTicket> Unchanged;                  // served from the cache
    std::vector<CachedTicket> Changed;                    // downloaded this session
    std::unordered_map<std::string, TicketSyncMeta> Meta; // cached versions the attempt started from
    std::vector<std::string> RequiredFields;              // fields the active view needs a cached row to carry
    std::int64_t NowSec = 0;
};

namespace {
/// Splits the roster, reads the unchanged rows back from the cache, and moves any row the cache cannot
/// produce into the download list. The rows to use are `unchangedRows`, never set.Unchanged (which still lists
/// the keys the cache could not serve; they are also appended to ToFetch).
void ServeUnchangedRows(ISyncCache& cache, const std::string& backendKey,
                        const std::unordered_map<std::string, TicketSyncMeta>& meta,
                        const std::vector<std::string>& requiredFields, std::int64_t nowSec, std::int64_t maxRowAgeSec,
                        const TrackerRoster& roster, smatchet::sync::DeltaFetchSet& set,
                        std::vector<CachedTicket>& unchangedRows) {
    set = smatchet::sync::ComputeDeltaFetchSet(roster.Entries, meta, requiredFields, nowSec, maxRowAgeSec);
    unchangedRows = cache.GetTicketsByIds(backendKey, set.Unchanged);
    std::unordered_set<std::string> served;
    for (const CachedTicket& row : unchangedRows) {
        served.insert(row.id);
    }
    for (const std::string& key : set.Unchanged) {
        if (served.find(key) == served.end()) {
            set.ToFetch.push_back(key); // the cache lost the row: download it
        }
    }
}

/// ServeUnchangedRows plus the view-level threshold. Returns the reason to abandon the delta attempt, or empty.
std::string PlanDeltaRows(ISyncCache& cache, const std::string& backendKey,
                          const std::unordered_map<std::string, TicketSyncMeta>& meta,
                          const std::vector<std::string>& requiredFields, std::int64_t nowSec,
                          std::int64_t maxRowAgeSec, const TrackerRoster& roster, smatchet::sync::DeltaFetchSet& set,
                          std::vector<CachedTicket>& unchangedRows) {
    ServeUnchangedRows(cache, backendKey, meta, requiredFields, nowSec, maxRowAgeSec, roster, set, unchangedRows);
    if (smatchet::sync::ShouldPreferFullFetch(roster.Entries.size(), set.ToFetch.size())) {
        return "most of the view changed (" + std::to_string(set.ToFetch.size()) + " of " +
               std::to_string(roster.Entries.size()) + " issues)";
    }
    return std::string();
}

/// Keys the tracker refused on an earlier delta attempt leave the download list; their cached rows stand in (the
/// body is unreadable anyway). The key then counts as returned, so the session stays authoritative and raises no
/// caveat on every sync for a ticket that stays refused. A key whose roster version is newer than the one it was
/// refused for is asked for again: the ticket changed since, and may be servable now.
void ServeRememberedRefusals(ISyncCache& cache, const std::string& backendKey,
                             const smatchet::sync::RefusedKeySet& refusedKeys, const TrackerRoster& roster,
                             smatchet::sync::DeltaFetchSet& set, std::vector<CachedTicket>& unchangedRows) {
    if (refusedKeys.Empty()) {
        return;
    }
    std::unordered_map<std::string, const std::string*> listedVersion;
    for (const TrackerRosterEntry& entry : roster.Entries) {
        listedVersion.emplace(entry.Key, &entry.Updated);
    }
    const std::string noVersion;
    std::vector<std::string> kept;
    std::vector<std::string> skipped;
    for (std::string& key : set.ToFetch) {
        const auto listed = listedVersion.find(key);
        const bool skip = refusedKeys.ShouldSkip(key, listed != listedVersion.end() ? *listed->second : noVersion);
        (skip ? skipped : kept).push_back(std::move(key));
    }
    set.ToFetch.swap(kept);
    if (skipped.empty()) {
        return;
    }
    LOG_DEBUG("TicketSyncService: not asking again for %zu key(s) the tracker refused earlier", skipped.size());
    for (CachedTicket& row : ReadCachedCopies(&cache, backendKey, skipped)) {
        unchangedRows.push_back(std::move(row));
    }
}

// Remembers `refused` with the version the roster listed for each key, so a later fetch that serves the body at that
// version (or a newer one) can forget the refusal again.
void RememberRefusals(smatchet::sync::RefusedKeySet& set, const std::vector<std::string>& refused,
                      const TrackerRoster& roster, std::int64_t nowSec) {
    std::unordered_map<std::string, std::string> listedVersion;
    for (const TrackerRosterEntry& entry : roster.Entries) {
        listedVersion.emplace(entry.Key, entry.Updated);
    }
    for (const std::string& key : refused) {
        const auto listed = listedVersion.find(key);
        set.Insert(key, listed != listedVersion.end() ? listed->second : std::string(), nowSec);
    }
}

} // namespace

void TicketSyncService::FailDeltaSession(std::uint64_t reqId, const std::string& message) {
    LOG_ERROR("TicketSyncService: %s", message.c_str());
    std::lock_guard<std::mutex> qLock(activeStreamingSync_.QueueMutex);
    if (activeStreamingSync_.RequestId == reqId && !activeStreamingSync_.Cancelled) {
        activeStreamingSync_.FetchError = message;
        activeStreamingSync_.FetchErrorTransient = false; // a bug shape: the ask-the-user branch is the safe one
        activeStreamingSync_.FetchErrorKind = TrackerErrorKind::Unknown;
        activeStreamingSync_.FullSyncCompleted = false;
    }
}

TicketSyncService::DeltaOutcome TicketSyncService::RunDeltaFetch(std::uint64_t reqId, const TrackerConfig& cfgCopy,
                                                                 const ViewsStore& viewsCopy) {
    DeltaOutcome out;
    const std::function<bool()> cancelled = [this, reqId]() {
        return activeStreamingSync_.Cancelled || activeStreamingSync_.RequestId != reqId;
    };
    ISyncCache* cache = deps_.Cache();
    ITrackerIssueReader* backend = deps_.Backend();
    if (cache == nullptr || backend == nullptr) {
        out.FallbackReason = "no cache or backend";
        return out;
    }
    const std::string backendKey = deps_.CacheBackendKey();
    // The cached versions this session's worker already loaded (RunStreamingWorkerBody, same thread): one read of
    // the table per session. A failed read never reaches here (the worker body reports it as its own fallback).
    const std::unordered_map<std::string, TicketSyncMeta>& meta = sessionMeta_;

    smatchet::sync::SyncStrategyInput input;
    input.Requested = smatchet::sync::SyncMode::Delta;
    input.DeltaEnabled = cfgCopy.DeltaSyncEnabled;
    input.BackendSupportsRoster = backend->SupportsVersionedRoster();
    input.HaveAnyCachedMeta = !meta.empty();
    const smatchet::sync::SyncStrategyChoice choice = smatchet::sync::ChooseSyncStrategy(input);
    if (choice.Mode == smatchet::sync::SyncMode::Full) {
        out.FallbackReason = choice.FallbackReason;
        out.ExpectedFallback = true;
        return out;
    }

    Result<TrackerRoster, TrackerError> roster = backend->FetchViewRoster(cfgCopy, viewsCopy, cancelled);
    if (!roster.has_value()) {
        if (roster.error().Kind == TrackerErrorKind::Cancelled || cancelled()) {
            out.Finished = true; // cancelled: the session's result is discarded, no fallback
        } else {
            out.FallbackReason = "roster request failed: " + roster.error().Detail;
        }
        return out;
    }

    if (!roster.value().Entries.empty() && !smatchet::sync::AnyRosterKeyHasCachedMeta(roster.value().Entries, meta)) {
        // The cache knows versions, but none for this view (another pane's rows): every row would download as new.
        out.FallbackReason = "no cached ticket versions for this view yet";
        out.ExpectedFallback = true;
        return out;
    }

    DeltaWork work;
    work.Roster = std::move(roster.value());
    work.Meta = meta;
    work.NowSec = deps_.NowUnixSeconds();
    const ViewDefinition* activeView = ConfigManager::FindActiveViewOrFirst(viewsCopy.Views, viewsCopy.ActiveViewId);
    work.RequiredFields =
        smatchet::sync::RequiredFieldsOfView(activeView != nullptr ? activeView->Fields : std::vector<std::string>());
    out.FallbackReason = PlanDeltaRows(*cache, backendKey, meta, work.RequiredFields, work.NowSec,
                                       cfgCopy.DeltaSyncMaxRowAgeSec, work.Roster, work.Set, work.Unchanged);
    if (!out.FallbackReason.empty()) {
        return out;
    }
    if (cancelled()) {
        out.Finished = true;
        return out;
    }

    // Keys refused on an earlier attempt are not asked for again until the refusal is old enough to retry.
    refusedKeys_.ExpireOlderThan(work.NowSec, cfgCopy.DeltaSyncMaxRowAgeSec);
    ServeRememberedRefusals(*cache, backendKey, refusedKeys_, work.Roster, work.Set, work.Unchanged);
    std::vector<std::string> refused;
    Result<std::vector<CachedTicket>, TrackerError> downloaded =
        DownloadChangedRows(*backend, cfgCopy, viewsCopy, cancelled, work.Set.ToFetch, refused);
    if (!downloaded.has_value()) {
        if (downloaded.error().Kind == TrackerErrorKind::Cancelled || cancelled()) {
            out.Finished = true;
        } else {
            out.FallbackReason = "ticket download failed: " + downloaded.error().Detail;
        }
        return out;
    }
    if (!refused.empty()) {
        // The roster just listed these keys, so a 400/404/410-style refusal is not proof the ticket is gone (a proxy
        // limit, a permission blip, an oversized request look the same): nothing leaves the pane on its strength, the
        // full fetch decides. The keys are remembered so one that stays refused does not repeat this on every attempt.
        RememberRefusals(refusedKeys_, refused, work.Roster, work.NowSec);
        out.FallbackReason = std::to_string(refused.size()) + " roster-listed issue(s) refused on download (" +
                             refused.front() + (refused.size() > 1 ? ", ..." : "") + ")";
        return out;
    }
    work.Changed = std::move(downloaded.value());
    // From the first queued row on, a second full queue would double the session's rows: whatever goes wrong
    // inside FinishDeltaFetch ends the session instead of falling back.
    try {
        FinishDeltaFetch(reqId, cfgCopy, viewsCopy, work);
    } catch (const std::exception& ex) {
        FailDeltaSession(reqId, std::string("delta reload failed while applying: ") + ex.what());
    } catch (...) {
        FailDeltaSession(reqId, "delta reload failed while applying (unknown exception)");
    }
    out.Finished = true;
    return out;
}

void TicketSyncService::FinishDeltaFetch(std::uint64_t reqId, const TrackerConfig& cfgCopy, const ViewsStore& viewsCopy,
                                         DeltaWork& work) {
    // Keep set: every row actually obtained (served from the cache or downloaded), plus roster keys that came
    // back with neither a row nor a refusal. Those are not proven gone, so they are kept - but the walk is then
    // not authoritative (FullSyncCompleted off), so nothing leaves the pane on the strength of an incomplete answer.
    std::unordered_set<std::string> obtained;
    for (const std::vector<CachedTicket>* rows : {&work.Unchanged, &work.Changed}) {
        for (const CachedTicket& row : *rows) {
            obtained.insert(row.id);
        }
    }
    std::unordered_set<std::string> keepIds;
    std::vector<std::string> streamedIds;
    std::size_t listedButMissing = 0;
    for (const TrackerRosterEntry& entry : work.Roster.Entries) {
        if (entry.Key.empty() || !keepIds.insert(entry.Key).second) {
            continue;
        }
        streamedIds.push_back(entry.Key);
        if (obtained.find(entry.Key) == obtained.end()) {
            ++listedButMissing;
        }
    }
    std::vector<std::string> parentRefs;
    for (const std::vector<CachedTicket>* rows : {&work.Unchanged, &work.Changed}) {
        for (const CachedTicket& row : *rows) {
            std::string parentKey = ParentHierarchyPure::ParentKeyOf(row);
            if (!parentKey.empty()) {
                parentRefs.push_back(std::move(parentKey));
            }
        }
    }

    TrackerIssueFetchSummary summary;
    summary.FetchedCount = work.Changed.size();
    summary.FullSyncCompleted = work.Roster.Complete && listedButMissing == 0;
    summary.AppendWarning(work.Roster.Warning);
    if (listedButMissing > 0) {
        summary.AppendWarning(std::to_string(listedButMissing) + " issue(s) listed by the tracker were not returned");
    }
    if (cfgCopy.LoadParentIssues) {
        NoteParentsNotRead(summary, work.Changed);
    }

    smatchet::sync::SyncSessionStats partial;
    partial.Mode = "delta";
    partial.RosterSize = work.Roster.Entries.size();
    partial.Unchanged = work.Unchanged.size();

    const auto cancelled = [this, reqId]() {
        return activeStreamingSync_.Cancelled || activeStreamingSync_.RequestId != reqId;
    };
    try {
        if (!QueueBatch(reqId, std::move(work.Unchanged), /*cachedUnchanged=*/true) ||
            !QueueBatch(reqId, std::move(work.Changed), /*cachedUnchanged=*/false)) {
            return; // superseded while queueing: the result is discarded
        }
    } catch (const std::exception& ex) {
        // A failed save (SQLite) of the changed rows: some rows may be queued already, so no fallback, and
        // no row leaves the pane. The session publishes what it has and says so.
        summary.FullSyncCompleted = false;
        summary.AppendWarning(std::string("some changed issue(s) could not be saved: ") + ex.what());
        LOG_WARN("TicketSyncService: delta queue threw: %s", ex.what());
        PublishWorkerResult(reqId, summary, keepIds, partial, streamedIds);
        return;
    }
    // Rows are queued: from here a failure must NOT fall back to a second full queue. A throwing top-up just
    // makes the result non-authoritative (no row leaves the pane) and the session still publishes.
    // The parent and child top-ups are delta too: they list versions first and download only changed rows.
    HierarchyDelta hierarchyDelta;
    hierarchyDelta.Meta = &work.Meta;
    hierarchyDelta.RequiredFields = work.RequiredFields;
    hierarchyDelta.NowSec = work.NowSec;
    hierarchyDelta.MaxAgeSec = cfgCopy.DeltaSyncMaxRowAgeSec;
    try {
        if (!cancelled()) {
            FetchMissingParentsIntoQueue(reqId, cfgCopy, viewsCopy, parentRefs, keepIds, summary, &hierarchyDelta);
        }
        if (!cancelled()) {
            FetchChildrenIntoQueue(reqId, cfgCopy, viewsCopy, streamedIds, keepIds, summary, &hierarchyDelta);
        }
    } catch (const std::exception& ex) {
        summary.FullSyncCompleted = false;
        summary.AppendWarning(std::string("hierarchy top-up failed: ") + ex.what());
        LOG_WARN("TicketSyncService: delta top-up threw: %s", ex.what());
    }
    PublishWorkerResult(reqId, summary, keepIds, partial, std::move(streamedIds));
}

Result<TicketSyncService::HopRows, TrackerError>
TicketSyncService::FetchHierarchyHop(const TrackerConfig& cfgCopy, const ViewsStore& viewsCopy,
                                     const std::function<bool()>& cancelled, const std::vector<std::string>& keys,
                                     bool childrenOfKeys, const HierarchyDelta* delta) {
    using HopResult = Result<HopRows, TrackerError>;
    ITrackerIssueReader* backend = deps_.Backend();
    ISyncCache* cache = deps_.Cache();
    HopRows rows;

    if (delta != nullptr && delta->Meta != nullptr && backend != nullptr && cache != nullptr) {
        Result<TrackerRoster, TrackerError> roster = childrenOfKeys
                                                         ? backend->FetchChildRosterOfKeys(cfgCopy, keys, cancelled)
                                                         : backend->FetchRosterForKeys(cfgCopy, keys, cancelled);
        if (!roster.has_value() && (roster.error().Kind == TrackerErrorKind::Cancelled || cancelled())) {
            return HopResult::Err(TrackerErrorCancelled());
        }
        if (roster.has_value() && roster.value().Complete) {
            smatchet::sync::DeltaFetchSet set;
            ServeUnchangedRows(*cache, deps_.CacheBackendKey(), *delta->Meta, delta->RequiredFields, delta->NowSec,
                               delta->MaxAgeSec, roster.value(), set, rows.Unchanged);
            std::vector<std::string> refused;
            Result<std::vector<CachedTicket>, TrackerError> downloaded =
                DownloadChangedRows(*backend, cfgCopy, viewsCopy, cancelled, set.ToFetch, refused);
            if (downloaded.has_value()) {
                rows.Changed = std::move(downloaded.value());
                rows.Refused = std::move(refused);
                // A key the roster listed that came back with no row, or that the tracker refused, is not proven
                // gone (a refusal of a roster-listed key is never authoritative): no row leaves the pane on its
                // strength. The refused keys are still named in the warning.
                rows.Incomplete = !rows.Refused.empty() || set.ToFetch.size() > rows.Changed.size();
                return HopResult::Ok(std::move(rows));
            }
            if (downloaded.error().Kind == TrackerErrorKind::Cancelled || cancelled()) {
                return HopResult::Err(TrackerErrorCancelled());
            }
            rows = HopRows(); // fall through to the full-body hop
        }
        // A roster error or an incomplete roster: today's full-body hop below (it isolates refused keys).
        LOG_INFO("TicketSyncService: %s roster for %zu key(s) unusable (%s); downloading full bodies for this hop.",
                 childrenOfKeys ? "child" : "parent", keys.size(),
                 roster.has_value() ? "incomplete" : roster.error().Detail.c_str());
    }

    std::vector<std::string> refused;
    int budget = RefusalSplitBudget(keys.size());
    bool truncated = false; // a children batch stopped by the backend's page cap
    Result<std::vector<CachedTicket>, TrackerError> fetched = FetchKeysIsolatingRefusals(
        [&](const std::vector<std::string>& batch) {
            if (!childrenOfKeys) {
                return backend->FetchIssuesForKeysCancellable(cfgCopy, batch, viewsCopy, cancelled);
            }
            bool batchTruncated = false;
            Result<std::vector<CachedTicket>, TrackerError> children =
                backend->FetchChildrenOfKeysReportingTruncation(cfgCopy, batch, viewsCopy, cancelled, batchTruncated);
            truncated = truncated || (children.has_value() && batchTruncated);
            return children;
        },
        cancelled, keys, budget, refused);
    if (!fetched.has_value()) {
        return HopResult::Err(fetched.error());
    }
    rows.Changed = std::move(fetched.value());
    rows.Refused = std::move(refused);
    rows.Incomplete = truncated;
    return HopResult::Ok(std::move(rows));
}
