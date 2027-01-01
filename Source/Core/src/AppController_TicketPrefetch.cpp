// AppController_TicketPrefetch.cpp — bulk-import ticket-prefetch cluster extracted from
// AppController.cpp (behavior-preserving TU split, plan
// docs/plans/appcontroller-clusters-followup.md). Method DECLARATIONS stay in
// AppController.h; only the definitions moved, so linkage and behavior are identical.
// The cluster dedupes requested keys against the in-flight set, launches a background
// worker, fetches and caches the tickets off the UI thread, then clears the in-flight
// set. Includes are curated from what the moved bodies actually use; this TU never
// touches the pImpl, so it does not need the companion-TU subsystem superset.
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of AppController.cpp, a companion TU defining the AppController ticket-prefetch methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
// clang-format on

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "EditMetaCacheService.h"
#include "LocalCacheManager.h" // direct: AppController.h fwd-decls LocalCacheManager (fan-in Phase 1); this TU calls Cache-> methods.
#include "Logger.h"
#include "IssueTransitionsCacheService.h"
#include "LazyEnrichmentCarryForwardPure.h"
#include "OfflineFirstPure.h" // kLookupRetryAfterSeconds — the failed-prefetch backoff
#include "TicketSyncMeta.h"   // BuildSyncMeta: the version stored beside each prefetched row

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// In-flight prefetches are tracked per (cache backend key, issue key): the same issue key on two
// trackers names two different tickets, and each must be re-read.
std::string PrefetchInFlightKey(const std::string& cacheBackendKey, const std::string& issueKey) {
    return cacheBackendKey + '\x1f' + issueKey;
}

// Erases keys built when they were inserted, so this allocates nothing: it also runs in an exit guard's destructor.
void ErasePrefetchInFlight(std::mutex& mutex, std::unordered_set<std::string>& inFlight,
                           const std::vector<std::string>& inFlightKeys) {
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& k : inFlightKeys) {
        inFlight.erase(k);
    }
}

// Releases the keys whose fetch has ended. One without a row in `answered` (deleted, mistyped, or all of them after a
// failure) also waits before it is asked for again: the import window asks every frame. Both happen under one lock, so
// an ask in between cannot resend at once. A connectivity recovery clears the wait early.
void ReleasePrefetchKeys(std::mutex& mutex, std::unordered_set<std::string>& inFlight,
                         std::unordered_map<std::string, std::chrono::steady_clock::time_point>& retryAfter,
                         const std::vector<std::string>& inFlightKeys, const std::vector<std::string>& issueKeys,
                         const std::vector<CachedTicket>& answered) {
    std::unordered_set<std::string> answeredIds;
    for (const CachedTicket& ticket : answered) {
        answeredIds.insert(ticket.id);
    }
    const std::chrono::steady_clock::time_point retryAt =
        std::chrono::steady_clock::now() + std::chrono::seconds(smatchet::offline::kLookupRetryAfterSeconds);
    std::lock_guard<std::mutex> lock(mutex);
    for (std::size_t i = 0; i < inFlightKeys.size(); ++i) {
        if (answeredIds.count(issueKeys[i]) == 0) {
            retryAfter[inFlightKeys[i]] = retryAt;
        }
        inFlight.erase(inFlightKeys[i]);
    }
}

} // namespace

void AppController::PrefetchIssueTicketsForKeys(const std::vector<std::string>& issueKeys, bool includeAlreadyActive) {
    // Latch the focused pane once, here: the worker fetches from this pane's backend and saves into its
    // cache namespace even if focus moves before it runs, so one tracker's tickets never land under
    // another's key. Nothing is held across the fetch; the old pane may be retired meanwhile (ADR-0012).
    const PendingActionTarget target = LatchPendingActionTarget();
    std::vector<std::string> keys;
    if (includeAlreadyActive) {
        keys = issueKeys;
    } else {
        const auto snap = GetActiveTicketsSnapshot();
        std::unordered_set<std::string> have;
        if (snap) {
            for (const auto& t : *snap) {
                have.insert(t.id);
            }
        }
        for (const auto& k : issueKeys) {
            if (have.count(k) == 0) {
                keys.push_back(k);
            }
        }
    }
    PrefetchIssueTicketsFrom(target, keys,
                             includeAlreadyActive ? PrefetchPurpose::Reread : PrefetchPurpose::FillMissing);
}

void AppController::PrefetchIssueTicketsFrom(const PendingActionTarget& target,
                                             const std::vector<std::string>& issueKeys, PrefetchPurpose purpose,
                                             const std::string& droppedFieldId) {
    if (!std::atomic_load(&Cache) || !target.Backend) {
        return;
    }
    if (IsTrackerOffline()) {
        // Pillar 6: best-effort, so offline it is skipped rather than spending a worker's whole retry
        // window on a request that cannot succeed; the cached tickets stay as they are.
        LOG_DEBUG("AppController::PrefetchIssueTicketsFrom: tracker offline, skipped %zu key(s)", issueKeys.size());
        return;
    }
    std::vector<std::string> toFetch;
    std::vector<std::string> inFlightKeys;
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lock(bulkImportPrefetchKeysMutex_);
        for (const auto& k : issueKeys) {
            if (k.empty()) {
                continue;
            }
            std::string inFlightKey = PrefetchInFlightKey(target.BackendKey, k);
            const auto backoff = bulkImportPrefetchRetryAfter_.find(inFlightKey);
            if (backoff != bulkImportPrefetchRetryAfter_.end()) {
                if (now < backoff->second) {
                    continue; // failed recently: wait out the backoff instead of resending every frame
                }
                bulkImportPrefetchRetryAfter_.erase(backoff);
            }
            if (purpose == PrefetchPurpose::FillMissing) {
                const auto answered = bulkImportPrefetchAnsweredUntil_.find(inFlightKey);
                if (answered != bulkImportPrefetchAnsweredUntil_.end() && now < answered->second) {
                    continue; // the tracker answered for it already: asking again would change nothing
                }
            }
            if (bulkImportPrefetchKeysInFlight_.insert(inFlightKey).second) {
                toFetch.push_back(k);
                inFlightKeys.push_back(std::move(inFlightKey));
            }
        }
    }
    if (toFetch.empty()) {
        return;
    }
    try {
        LaunchBackgroundTask([this, toFetch, inFlightKeys, target, purpose, droppedFieldId]() {
            FetchAndCachePrefetchedTickets(toFetch, inFlightKeys, target, purpose, droppedFieldId);
        });
    } catch (...) {
        // Nothing else would clear these, and a key left in flight blocks every later prefetch of it.
        ErasePrefetchInFlight(bulkImportPrefetchKeysMutex_, bulkImportPrefetchKeysInFlight_, inFlightKeys);
        throw;
    }
}

void AppController::RefetchIssueOfSite(const std::string& cacheBackendKey, const std::string& issueKey,
                                       const std::string& droppedFieldId) {
    if (cacheBackendKey.empty() || issueKey.empty() || droppedFieldId.empty()) {
        return;
    }
    /* PILLAR2_WORKER_ONLY */ // est-latency: 1ms - one row delete, off the UI thread
    try {
        // Before the read, or this would take the version the fetched row is saved with.
        if (const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache)) {
            cache->ForgetTicketVersion(cacheBackendKey, issueKey);
        }
    } catch (const std::exception& ex) {
        LOG_WARN("AppController: could not drop the recorded version of %s: %s", issueKey.c_str(), ex.what());
    }
    mainThreadDispatcher.PostCompletionToMainThread([this, cacheBackendKey, issueKey, droppedFieldId]() {
        LaunchDroppedEditReread_(cacheBackendKey, issueKey, droppedFieldId);
    });
}

void AppController::LaunchDroppedEditReread_(const std::string& cacheBackendKey, const std::string& issueKey,
                                             const std::string& droppedFieldId) {
    PendingActionTarget target;
    target.BackendKey = cacheBackendKey;
    {
        std::lock_guard<std::mutex> mapLk(gridContextsMutex_);
        for (const auto& entry : gridContexts_) {
            LatchedBackend latched = entry.second->LatchBackend(); // the key mutex is a leaf lock
            if (latched.Backend && latched.CacheKey == cacheBackendKey) {
                target.Backend = std::move(latched.Backend);
                target.BackendGeneration = latched.Generation;
                target.PaneId = entry.first;
                break;
            }
        }
    }
    try {
        LaunchBackgroundTask([this, target, issueKey, droppedFieldId]() {
            PrefetchIssueTicketsFrom(target, {issueKey}, PrefetchPurpose::Reread, droppedFieldId); // no backend: no-op
        });
    } catch (const std::exception& ex) {
        LOG_WARN("AppController: could not re-read %s: %s", issueKey.c_str(), ex.what());
    }
}

// The columns to ask for when `keys` are read again after a dropped edit: all that the cached rows hold, which is what
// the panes of the site show between them, and the edited one. The view on screen can belong to another tracker.
static ViewsStore ViewOfCachedColumns(LocalCacheManager& cache, const std::string& cacheBackendKey,
                                      const std::vector<std::string>& keys, const std::string& droppedFieldId) {
    ViewDefinition view;
    view.Id = "refetch";
    for (const CachedTicket& row : cache.GetTicketsByIds(cacheBackendKey, keys)) {
        view.Fields = smatchet::sync::UnionFields(view.Fields, smatchet::sync::FieldsOfRow(row));
    }
    view.Fields = smatchet::sync::UnionFields(view.Fields, {droppedFieldId});
    ViewsStore store;
    store.ActiveViewId = view.Id;
    store.Views.push_back(std::move(view));
    return store;
}

// The read replaces the cached row and can lack what a tracker leaves out of it, a comment thread for one. Fills that
// in from the cached copy: the thread while the comment count is the same, and every column but `droppedFieldId` (which
// may still hold the dropped edit) while the tracker's version is the same.
static void KeepCachedColumns(LocalCacheManager& cache, const std::string& cacheBackendKey,
                              const std::string& droppedFieldId, std::vector<CachedTicket>& fetched) {
    for (CachedTicket& row : fetched) {
        CachedTicket cached;
        if (!cache.TryGetTicket(cacheBackendKey, row.id, cached)) {
            continue;
        }
        smatchet::sync::LazyCommentFields comments;
        if (smatchet::sync::SnapshotLazyCommentFields(cached, comments)) {
            smatchet::sync::CarryForwardLazyCommentFields(comments, row);
        }
        const std::string& version = cached.GetFieldValueRef("updated");
        if (!version.empty() && smatchet::sync::IsSameRemoteVersion(version, row.GetFieldValueRef("updated"))) {
            cached.fieldValues.erase(droppedFieldId);
            cached.fieldRichValues.erase(droppedFieldId);
            row = smatchet::sync::MergeSameVersionRow(cached, row);
        }
    }
}

void AppController::FetchAndCachePrefetchedTickets(const std::vector<std::string>& toFetch,
                                                   const std::vector<std::string>& inFlightKeys,
                                                   const PendingActionTarget& target, PrefetchPurpose purpose,
                                                   const std::string& droppedFieldId) {
    const std::string& cacheBackendKey = target.BackendKey;
    // Safety net for the in-flight keys that PrefetchIssueTicketsFrom inserted: a key left in
    // the set blocks every future prefetch for it until restart, so it must be cleared on every
    // exit. The success path clears the keys inline below and disarms this guard; the guard exists
    // only to cover the exception path that would otherwise leak.
    struct InFlightClearGuard {
        AppController* self;
        const std::vector<std::string>& keys;
        bool armed = true;
        ~InFlightClearGuard() {
            if (armed) {
                ErasePrefetchInFlight(self->bulkImportPrefetchKeysMutex_, self->bulkImportPrefetchKeysInFlight_, keys);
            }
        }
    } inFlightClearGuard{this, inFlightKeys};

    const auto releaseKeys = [&](const std::vector<CachedTicket>& answered) {
        ReleasePrefetchKeys(bulkImportPrefetchKeysMutex_, bulkImportPrefetchKeysInFlight_,
                            bulkImportPrefetchRetryAfter_, inFlightKeys, toFetch, answered);
        inFlightClearGuard.armed = false;
    };

    TrackerConfig cfg = ConfigManager::Load();
    if (!smatchet::cache_keys::ReadAnswersForCacheKey(cfg, cacheBackendKey)) {
        // Another site can answer the same issue key with its own issue, which must not be saved under this one.
        // Best effort: the cached rows stay, and the next sync of the site reads these keys. The backoff keeps a
        // caller that asks every frame from relaunching this worker until the pane has moved too.
        releaseKeys({});
        LOG_INFO("AppController::PrefetchIssueTicketsFrom: the tracker settings moved off %s, skipped %zu key(s)",
                 smatchet::cache_keys::DescribeCacheBackendKey(cacheBackendKey).c_str(), toFetch.size());
        return;
    }

    const auto viewsToAskFor = [&]() {
        // Holds the cache only while it reads: a rebuild waits for every holder, and the request below can take long.
        const std::shared_ptr<LocalCacheManager> cachedRows = std::atomic_load(&Cache);
        return !droppedFieldId.empty() && cachedRows
                   ? ViewOfCachedColumns(*cachedRows, cacheBackendKey, toFetch, droppedFieldId)
                   : ConfigManager::LoadViewsOrBootstrap(cfg);
    };
    const ViewsStore views = viewsToAskFor();

    TrackerError err;

    std::vector<CachedTicket> tickets;

    const std::vector<HeldEditMark> editMarks = HoldEditsOfSite_(cacheBackendKey);
    auto fetchResult = target.Backend->Reader().FetchIssuesForKeys(cfg, toFetch, views);
    const bool ok = static_cast<bool>(fetchResult);
    if (ok) {
        tickets = std::move(fetchResult.value());
    } else {
        err = fetchResult.error();
    }

    if (ok && purpose == PrefetchPurpose::FillMissing) {
        NotePrefetchAnswered_(inFlightKeys);
        inFlightClearGuard.armed = false;
    } else {
        releaseKeys(tickets); // none after a failure. A Reread's rows may stay out of the view: FillMissing still asks
    }

    if (!ok) {

        // N12 item 13: the structured kind from FetchIssuesForKeys is authoritative — no
        // re-classification of the flattened text.
        if (err.IsRetryable()) {

            LOG_INFO("AppController::PrefetchIssueTicketsForKeys skipped (transport): %s", err.Detail.c_str());

        } else {

            LOG_WARN("AppController::PrefetchIssueTicketsForKeys failed: %s", err.Detail.c_str());
        }

        return;
    }

    requestDeferredLiveTrackerBackendSuccessNotify_();

    // Latched once: a cache recreate may withdraw the cache between the check and the write.
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (!cache) {

        return;
    }

    // Among the saves of the edits, in their order: an edit made before this task runs is seen by its check, and the
    // save of a later one follows it.
    const std::weak_ptr<LocalCacheManager> queuedCache = cache;
    const std::string launchError = ticketSaves_.Post([this, queuedCache, target, purpose, droppedFieldId, toFetch,
                                                       editMarks, tickets = std::move(tickets)]() mutable {
        const std::shared_ptr<LocalCacheManager> current = queuedCache.lock();
        if (!current || current != std::atomic_load(&Cache)) {
            LOG_DEBUG("AppController: %zu re-read ticket(s) not stored: the local cache was replaced", tickets.size());
            return; // it resyncs from the tracker
        }
        const std::size_t count = tickets.size();
        try {
            SaveAndShowPrefetchedRows_(*current, target, purpose, droppedFieldId, toFetch, editMarks,
                                       std::move(tickets));
        } catch (const std::exception& ex) {
            LOG_ERROR("AppController: could not store %zu re-read ticket(s) key='%s': %s", count,
                      target.BackendKey.c_str(), ex.what());
        }
    });
    if (!launchError.empty()) {
        // It stays queued and runs with the next save.
        LOG_ERROR("AppController: could not start the cache write of re-read tickets: %s", launchError.c_str());
    }
}

void AppController::SaveAndShowPrefetchedRows_(LocalCacheManager& cache, const PendingActionTarget& target,
                                               PrefetchPurpose purpose, const std::string& droppedFieldId,
                                               const std::vector<std::string>& toFetch,
                                               const std::vector<HeldEditMark>& editMarks,
                                               std::vector<CachedTicket> tickets) {
    const std::string& cacheBackendKey = target.BackendKey;
    // Taken before the drop: a pane that asks for a row edited in another one gets the cached copy.
    std::vector<std::string> ids;
    if (purpose == PrefetchPurpose::FillMissing) { // a re-read after a write must not add an issue to the view
        ids.reserve(tickets.size());
        std::transform(tickets.begin(), tickets.end(), std::back_inserter(ids),
                       [](const CachedTicket& ticket) { return ticket.id; });
    }
    DropRowsEditedSince_(cacheBackendKey, editMarks, tickets);
    for (const std::pair<GridLiveContext*, std::uint64_t>& pane : PanesOfCacheKey_(cacheBackendKey)) {
        std::lock_guard<std::mutex> lock(pane.first->activeTicketsMutex_);
        // A save made shortly before the read may be missing from the tracker's search (#3497).
        (void)pane.first->localRefreshGate_.KeepRecentEdits(pane.first->ActiveTickets, tickets,
                                                            std::chrono::steady_clock::now());
    }
    if (!droppedFieldId.empty()) {
        KeepCachedColumns(cache, cacheBackendKey, droppedFieldId, tickets);
    }
    // Fetched from the tracker just now: store each row with the version it carries (a plain SaveTicket would
    // drop the sync meta and make the next delta sync refetch the ticket).
    smatchet::sync::SaveFetchedRows(cache, cacheBackendKey, tickets);
    if (backgroundTasks_.HasBegunShutdown()) {
        return; // the tail flush at quit: the rows are stored, and nothing is left to show them
    }

    if (!droppedFieldId.empty()) {
        for (const std::string& key : toFetch) { // the version may have moved: what may be edited can differ now
            if (transitions_) {
                transitions_->InvalidateIssueTransitions(cacheBackendKey, key);
            }
            if (editMeta_) {
                editMeta_->InvalidateIssueEditMeta(cacheBackendKey, key);
            }
        }
        // Read back: a sync may have saved a newer copy meanwhile, which the save above keeps.
        ShowRowsInPanesOfCacheKey_(cacheBackendKey, cache.GetTicketsByIds(cacheBackendKey, toFetch));
        return;
    }
    // Reads the whole namespace: on its own worker, so the saves behind this one do not wait for it.
    try {
        LaunchBackgroundTask([this, target, ids]() { ShowSavedTicketsInPane_(target, ids); });
    } catch (const std::exception& ex) {
        // The rows are stored: the next refresh shows those the pane has.
        LOG_ERROR("AppController: could not show re-read tickets (%zu stored): %s", tickets.size(), ex.what());
    }
}

std::vector<std::pair<GridLiveContext*, std::uint64_t>>
AppController::PanesOfCacheKey_(const std::string& cacheBackendKey) {
    std::vector<std::pair<GridLiveContext*, std::uint64_t>> panes;
    std::lock_guard<std::mutex> mapLk(gridContextsMutex_);
    for (const auto& entry : gridContexts_) {
        // The generation is read before the key: a swap after it makes the apply drop its rows.
        const std::uint64_t generation = entry.second->backendGeneration_.load();
        if (entry.second->CacheBackendKeyCopy() == cacheBackendKey) {
            panes.emplace_back(entry.second.get(), generation);
        }
    }
    return panes;
}

std::vector<AppController::HeldEditMark> AppController::HoldEditsOfSite_(const std::string& cacheBackendKey) {
    std::vector<HeldEditMark> marks;
    for (const std::pair<GridLiveContext*, std::uint64_t>& pane : PanesOfCacheKey_(cacheBackendKey)) {
        std::lock_guard<std::mutex> lock(pane.first->activeTicketsMutex_);
        marks.emplace_back(pane.first, pane.first->localRefreshGate_.HoldEdits());
    }
    return marks;
}

void AppController::DropRowsEditedSince_(const std::string& cacheBackendKey, const std::vector<HeldEditMark>& marks,
                                         std::vector<CachedTicket>& rows) {
    const std::size_t fetched = rows.size();
    const auto dropEdited = [&rows](GridLiveContext& pane, std::uint64_t mark) {
        std::lock_guard<std::mutex> lock(pane.activeTicketsMutex_);
        const smatchet::sync::LocalRefreshGate& gate = pane.localRefreshGate_;
        rows.erase(std::remove_if(rows.begin(), rows.end(),
                                  [&](const CachedTicket& row) { return gate.EditedSince(row.id, mark); }),
                   rows.end());
    };
    for (const HeldEditMark& mark : marks) {
        dropEdited(*mark.first, *mark.second);
    }
    for (const std::pair<GridLiveContext*, std::uint64_t>& pane : PanesOfCacheKey_(cacheBackendKey)) {
        const bool marked = std::any_of(marks.begin(), marks.end(),
                                        [&pane](const HeldEditMark& mark) { return mark.first == pane.first; });
        if (!marked) {
            dropEdited(*pane.first, 0); // it came to the site during the read, and so did every edit made in it
        }
    }
    if (rows.size() != fetched) {
        LOG_DEBUG("AppController: %zu of %zu re-read ticket(s) not stored: edited here since the read began",
                  fetched - rows.size(), fetched);
    }
}

void AppController::ShowRowsInPanesOfCacheKey_(const std::string& cacheBackendKey,
                                               const std::vector<CachedTicket>& rows) {
    for (const std::pair<GridLiveContext*, std::uint64_t>& pane : PanesOfCacheKey_(cacheBackendKey)) {
        for (const CachedTicket& row : rows) {
            ApplySavedRowToPane_(*pane.first, pane.second, cacheBackendKey, row, /*edit=*/0, /*onlyIfShown=*/true);
        }
    }
}

void AppController::NotePrefetchAnswered_(const std::vector<std::string>& inFlightKeys) {
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    const std::chrono::steady_clock::time_point until =
        now + std::chrono::seconds(smatchet::offline::kLookupRetryAfterSeconds);
    // One lock for both, so an ask in between cannot resend at once.
    std::lock_guard<std::mutex> lock(bulkImportPrefetchKeysMutex_);
    for (auto it = bulkImportPrefetchAnsweredUntil_.begin(); it != bulkImportPrefetchAnsweredUntil_.end();) {
        it = it->second <= now ? bulkImportPrefetchAnsweredUntil_.erase(it) : std::next(it);
    }
    for (const auto& k : inFlightKeys) {
        bulkImportPrefetchAnsweredUntil_[k] = until;
        bulkImportPrefetchKeysInFlight_.erase(k);
    }
}

bool AppController::IsBulkImportPrefetchInFlight(const std::string& issueKey) const {

    if (issueKey.empty()) {

        return false;
    }

    {
        std::lock_guard<std::mutex> lock(bulkImportPrefetchKeysMutex_);
        if (bulkImportPrefetchKeysInFlight_.empty()) {
            return false; // the common case: no key copy per row per frame
        }
    }
    // The bulk-import rows belong to the focused pane. Its key is read outside the set's lock, so the
    // two mutexes are never held together.
    const std::string key = PrefetchInFlightKey(focusedContext().CacheBackendKeyCopy(), issueKey);
    std::lock_guard<std::mutex> lock(bulkImportPrefetchKeysMutex_);
    return bulkImportPrefetchKeysInFlight_.count(key) > 0;
}
