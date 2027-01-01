// AppController_PaneContexts.cpp — multi-grid / pane-context cluster extracted from
// AppController.cpp (behavior-preserving TU split, plan
// docs/plans/appcontroller-service-extraction.md, Slice 2). Holds the per-pane
// GridLiveContext lifecycle + live-sync coordination (the pane's own field catalog lives in
// AppController_PaneCatalog.cpp): focused-context tracking,
// EnsurePaneLiveSyncStarted / SyncPaneWithBackend, TickAllContexts, TickChangeMonitors +
// the membership/ticket-change diff glue, and the hidden-pane eviction / retirement policy.
// Method DECLARATIONS stay in AppController.h; only definitions moved here, so linkage and
// behavior are identical. Includes are curated to the headers the moved bodies reference
// (verified against every free-function call site + type use; GridLiveContext / TrackerConfig /
// CachedTicket / TrackerConnectivityState arrive transitively via AppController.h).
// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of AppController.cpp, a companion TU defining AppController pane-context methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
#include "AppActivity.h"
#include "CacheBackendKeyPure.h"
// clang-format on

#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridContextFieldCatalogOps.h"
#include "GridPaneEvictionPolicy.h"
#include "ITrackerBackend.h" // change probe: backend->Reader()
#include "LocalCacheManager.h"
#include "PaneSyncKickPolicy.h"
#include "Sync/PaneQueryPure.h"
#include "Sync/PaneRowRule.h"
#include "SalientRosterResolve.h"
#include "TicketSyncService.h"
#include "TimeNowPure.h"
#include "Views.h"

#include "Sync/LazyEnrichmentCarryForwardPure.h"
#include "Sync/ChangeMonitorPaneState.h"
#include "Sync/ChangeMonitorRosterProbe.h"
#include "Sync/MonitorProbeConfigPure.h"
#include "Sync/WalkOwnedKeysPure.h"
#include "Tracker/ParentHierarchyPure.h" // ParentKeyOf: the parent-field contract the walk-owned check applies
#include "Sync/DeltaSyncPure.h"
#include "Sync/MembershipDiffPure.h"
#include "Sync/RemoteChangeInvalidationPure.h"
#include "Sync/RemoteVersionPure.h"
#include "Sync/TicketChangeDiffPure.h"
#include "SmatchetTicketChangeNotifications.h"

#include "Logger.h"
#include "SystemOpener.h"
#include "UiPerfMonitor.h" // SMATCHET_UI_PERF_SCOPE in TickAllContexts (multi-grid concurrent-sync perf scope)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
/// Hidden-pane grace window before a non-default context is retired (multi-grid Slice 3,
/// plan item 17). Long enough that tab-flipping never churns contexts; short enough that a
/// pane parked behind another all session frees its sync worker + ticket memory.
const std::chrono::milliseconds kHiddenContextGrace(30000);

/// The window in force: kHiddenContextGrace outside tests (SetHiddenPaneGraceForTest). UI thread only.
std::chrono::milliseconds g_hiddenContextGrace = kHiddenContextGrace;

// Salient field ids of the pane's catalog (UI thread, catalog mutex); empty while the catalog is not loaded.
std::vector<std::string> ResolveSalientFieldIds(GridLiveContext& ctx) {
    std::lock_guard<std::mutex> lock(ctx.fieldCatalog.availableFieldsMutex_);
    const std::vector<smatchet::SalientFieldRole> roster =
        smatchet::ResolveSalientRoster(*ctx.fieldCatalog.AvailableFields);
    std::vector<std::string> ids;
    ids.reserve(roster.size());
    for (std::size_t i = 0; i < roster.size(); ++i) {
        ids.push_back(roster[i].fieldId);
    }
    return ids;
}

// UI-thread snapshot of the pane's resident rows for a change probe: their ids (the membership reconcile's
// baseline) and, on the roster path, id -> held "updated" stamp. `useRoster` is cleared when the pane is still
// empty before its first sync (an empty baseline would read the whole view as "new" and download every body).
// Rows the hierarchy walk owns (the parents and children of the view's rows) are left out of the membership
// baseline - the view's key list never names them - and returned in `walkOwned` for the roster path.
void SnapshotResidentForProbe(GridLiveContext& ctx, bool& useRoster, std::vector<std::string>& cachedKeys,
                              std::unordered_map<std::string, std::string>& residentUpdated,
                              std::unordered_set<std::string>& walkOwned, std::uint64_t& editMark) {
    std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
    // An edit made from here on is newer than what the probe brings back. Edits older than the previous probe's mark
    // are of no interest to a probe that may still be on its way.
    editMark = ctx.localRefreshGate_.Begin();
    ctx.localRefreshGate_.ForgetEditsBefore(ctx.monitorState.LastProbeEditMark);
    ctx.monitorState.LastProbeEditMark = editMark;
    walkOwned = smatchet::sync::WalkOwnedKeys(ctx.ActiveTickets,
                                              ctx.monitorState.ViewListedKnown ? &ctx.monitorState.ViewListed : nullptr,
                                              &ParentHierarchyPure::ParentKeyOf);
    cachedKeys.reserve(ctx.ActiveTickets.size());
    if (useRoster) {
        residentUpdated.reserve(ctx.ActiveTickets.size());
    }
    for (std::size_t i = 0; i < ctx.ActiveTickets.size(); ++i) {
        if (walkOwned.find(ctx.ActiveTickets[i].id) == walkOwned.end()) {
            cachedKeys.push_back(ctx.ActiveTickets[i].id);
        }
        if (useRoster) {
            residentUpdated[ctx.ActiveTickets[i].id] = ctx.ActiveTickets[i].GetFieldValue("updated");
        }
    }
    if (useRoster && ctx.ActiveTickets.empty() && !ctx.initialSyncKicked) {
        useRoster = false;
    }
}

// Window for the backend-native "updated >=" filter: time since the anchor plus a margin to absorb
// minute-granularity timestamps and clock skew.
std::chrono::seconds ProbeWindow(std::chrono::system_clock::time_point polledAt,
                                 std::chrono::system_clock::time_point sinceAnchor) {
    return std::chrono::duration_cast<std::chrono::seconds>(polledAt - sinceAnchor) + std::chrono::seconds(60);
}

// Everything one monitor probe needs, copied off the UI thread: the worker never touches the pane's context.
struct MonitorProbeJob {
    std::string PaneId;
    std::shared_ptr<ITrackerBackend> Backend; // strong handle: a live backend swap must not free it mid-fetch
    TrackerConfig Cfg;                        // the pane's own config (ChooseMonitorProbeConfig)
    std::shared_ptr<const ViewsStore> Views;  // the pane's session views; null: load Cfg's bucket on the worker
    std::vector<std::string> SalientFieldIds;
    std::vector<std::string> CachedKeys;                          // the membership baseline (changed-since path)
    std::unordered_map<std::string, std::string> ResidentUpdated; // id -> held stamp (roster path only)
    std::unordered_set<std::string> WalkOwned;                    // rows the hierarchy walk owns
    std::unordered_set<std::string> RefusedKeys;                  // keys the tracker refused earlier
    bool UseRoster = false;
    std::chrono::seconds Window{0};
};

struct MonitorProbeResult {
    std::vector<CachedTicket> Fetched;
    std::vector<smatchet::MembershipRemovalVerdict> Verdicts;
    smatchet::sync::ChangeProbeCycleNotes Notes;
    bool AddNewRows = false;
    TrackerConfig ProbedCfg; // the config the cycle ran with, its query included
};

// The config and views a pane is probed with (UI thread): those of the pane's latest sync session - its query, its
// repository / project, its fields and its active view - with the monitor's own settings from the global `cfg`.
// The caller has checked that a session started (PaneHasSyncSession).
void ResolveMonitorProbeConfig(const GridLiveContext& ctx, const TrackerConfig& cfg, MonitorProbeJob& job) {
    TrackerConfig sessionCfg;
    (void)ctx.ticketSync_->LastSessionConfig(sessionCfg, job.Views);
    job.Cfg = smatchet::sync::ChooseMonitorProbeConfig(cfg, std::move(sessionCfg));
}

bool PaneHasSyncSession(const GridLiveContext& ctx) { return ctx.ticketSync_ && ctx.ticketSync_->SessionEpoch() != 0; }

// Worker half of one monitor cycle. False = soft failure (logged by the cycle): the caller skips the apply.
bool RunMonitorProbe(MonitorProbeJob& job, MonitorProbeResult& result) {
    // The views the pane's session ran (the bucket's active view can name another pane's view); its config's saved
    // bucket when the session recorded none.
    ViewsStore loadedViews;
    if (!job.Views) {
        loadedViews = ConfigManager::LoadViewsOrBootstrap(job.Cfg);
    }
    const ViewsStore& views = job.Views ? *job.Views : loadedViews;
    result.ProbedCfg = job.Cfg;
    smatchet::sync::RosterProbeContext probeContext;
    probeContext.RefusedKeys = &job.RefusedKeys;
    probeContext.WalkOwned = &job.WalkOwned;
    probeContext.Notes = &result.Notes;
    return smatchet::sync::RunChangeProbeCycle(
        job.Backend->Reader(), job.Cfg, views, job.UseRoster, job.ResidentUpdated, job.CachedKeys, job.Window,
        job.SalientFieldIds, job.PaneId, result.Fetched, result.Verdicts, result.AddNewRows, probeContext);
}

// What merging a change probe's rows into the pane's resident rows changed.
struct ProbeMergeResult {
    bool anyFieldUpdated = false;
    std::vector<CachedTicket> updatedTickets; // rows to persist
    std::vector<std::string> movedKeys;       // resident rows whose tracker version moved
    std::vector<std::string> addedKeys;       // rows the roster path added to the grid
    std::set<std::string> rejectedKeys;       // fetched rows older than what the grid shows: not merged, not announced
    bool skippedLocalEdit = false;            // the tracker's version with an edit made here is still to be read
};

// Merges one fetched row over its resident twin. Never replaces a resident row with one the tracker stamped OLDER
// (a late or reordered probe); an unparsable or missing stamp does not block - the pre-delta behaviour.
void MergeProbeRow(const CachedTicket& t, CachedTicket& resident, ProbeMergeResult& out) {
    if (smatchet::sync::IsIncomingRowStale(t.GetFieldValueRef("updated"), resident.GetFieldValueRef("updated"),
                                           TimeNowPure::NowUnixMs())) {
        out.rejectedKeys.insert(t.id);
        return;
    }
    // A poll row carries no lazily fetched comment thread / tooltip blob; keep the resident
    // ones (as both sync apply paths do) so the merge neither drops them nor counts their
    // absence as a change.
    CachedTicket incoming = t;
    smatchet::sync::LazyCommentFields lazy;
    if (smatchet::sync::SnapshotLazyCommentFields(resident, lazy)) {
        smatchet::sync::CarryForwardLazyCommentFields(lazy, incoming);
    }
    if (!smatchet::sync::HasBoardFields(incoming)) { // the board could not be read
        smatchet::sync::CarryForwardBoardFields(smatchet::sync::SnapshotBoardFields(resident), incoming);
    }
    if (!incoming.GetFieldValueRef("updated").empty() && !resident.GetFieldValueRef("updated").empty() &&
        !smatchet::sync::IsSameRemoteVersion(incoming.GetFieldValueRef("updated"),
                                             resident.GetFieldValueRef("updated"))) {
        out.movedKeys.push_back(t.id); // its tracker version moved: transitions and edit permissions are stale
    }
    if (resident.fieldValues != incoming.fieldValues || resident.fieldRichValues != incoming.fieldRichValues) {
        resident = incoming;                    // Update in place with fully-populated fetched data
        out.updatedTickets.push_back(resident); // Track for cache persistence
        out.anyFieldUpdated = true;
    }
}

// Applies a change probe to ctx.ActiveTickets under its mutex: membership removals first (so removed ids cannot
// be found and re-added by the merge loop - prevents orphan cache entries), then the fetched rows, then ONE
// republish + revision bump when anything changed. Mirrors TicketSyncService::DrainPendingStreamingBatches.
// A row edited here after `editMark` (taken when the probe was issued) keeps the edit: the probe's copy may be the row
// as it was before it, under the same tracker stamp (#3151). One edited shortly before it may be answered from a search
// that lags behind: such a copy in `fetched` gets the edited fields back (#3497).
ProbeMergeResult MergeProbeIntoActiveTickets(GridLiveContext& ctx, std::vector<CachedTicket>& fetched,
                                             const smatchet::MembershipReconcilePlan& plan, bool addNewRows,
                                             std::uint64_t editMark) {
    ProbeMergeResult out;
    std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
    for (std::size_t i = 0; i < plan.residentRemovals.size(); ++i) {
        const std::string& key = plan.residentRemovals[i].issueKey;
        ctx.ActiveTickets.erase(std::remove_if(ctx.ActiveTickets.begin(), ctx.ActiveTickets.end(),
                                               [&key](const CachedTicket& t) { return t.id == key; }),
                                ctx.ActiveTickets.end());
    }
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    for (CachedTicket& t : fetched) {
        if (ctx.localRefreshGate_.EditedSince(t.id, editMark)) {
            out.rejectedKeys.insert(t.id);
            out.skippedLocalEdit = true;
            continue;
        }
        auto it = std::find_if(ctx.ActiveTickets.begin(), ctx.ActiveTickets.end(),
                               [&](const CachedTicket& existing) { return existing.id == t.id; });
        if (it == ctx.ActiveTickets.end()) {
            if (addNewRows && !t.id.empty()) {
                // The roster path found a ticket that entered the view: it joins the grid (and the cache).
                ctx.ActiveTickets.push_back(t);
                out.updatedTickets.push_back(t);
                out.addedKeys.push_back(t.id);
                out.anyFieldUpdated = true;
            }
            continue;
        }
        if (ctx.localRefreshGate_.KeepRecentEdit(*it, t, now)) {
            LOG_DEBUG("Change check: '%s' is the version from before a recent edit; the edit is kept", t.id.c_str());
            out.skippedLocalEdit = true; // the version with the edit is still to be read
        }
        MergeProbeRow(t, *it, out);
    }
    // Readers see atomically consistent state: fire once per invocation when anything changed.
    if (out.anyFieldUpdated || !plan.residentRemovals.empty()) {
        ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx.ActiveTickets);
        ctx.ActiveTicketsRevision.fetch_add(1);
    }
    return out;
}

// Appends the Added (roster path) and LeftView / Deleted (membership reconcile) notifications.
void AppendMembershipChangeSummaries(std::vector<smatchet::TicketChangeSummary>& changes,
                                     const std::vector<std::string>& addedKeys,
                                     const smatchet::MembershipReconcilePlan& plan) {
    for (std::size_t i = 0; i < addedKeys.size(); ++i) {
        smatchet::TicketChangeSummary s;
        s.kind = smatchet::TicketChangeKind::Added;
        s.issueId = addedKeys[i];
        changes.push_back(s);
    }
    for (std::size_t i = 0; i < plan.residentRemovals.size(); ++i) {
        const smatchet::MembershipRemovalVerdict& v = plan.residentRemovals[i];
        smatchet::TicketChangeSummary s;
        s.kind = v.stillExists ? smatchet::TicketChangeKind::LeftView : smatchet::TicketChangeKind::Deleted;
        s.issueId = v.issueKey;
        changes.push_back(s);
    }
}

/// Seeds an empty pane roster with a sync kick's cached rows and publishes them; a roster that already holds rows
/// (a fetch got there first) is never clobbered. True when the rows were published. UI thread.
bool PublishKickSeedIfRosterEmpty(GridLiveContext& ctx, std::vector<CachedTicket> seedTickets) {
    std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
    if (!ctx.ActiveTickets.empty()) {
        return false;
    }
    if (const std::shared_ptr<const smatchet::sync::PaneRowRule> asked = ctx.RowRule()) {
        asked->Filter(seedTickets,
                      ctx.CacheBackendKeyCopy()); // they were read for the view asked for when the read began
    }
    ctx.ActiveTickets = std::move(seedTickets);
    ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx.ActiveTickets);
    ctx.ActiveTicketsRevision.fetch_add(1);
    return true;
}

/// True when a session of the pane finished cleanly after `sessionBefore` (the last finished one at the time): its
/// answer, an empty one included, is newer than rows read from the cache meanwhile. UI thread.
bool SessionAnsweredSince(const GridLiveContext& ctx, std::uint64_t sessionBefore) {
    if (!ctx.ticketSync_) {
        return false;
    }
    const smatchet::sync::SyncSessionStats last = ctx.ticketSync_->LastSessionStats();
    return last.Valid && !last.Cancelled && last.Error.empty() && last.RequestId > sessionBefore;
}

/// Names the pane whose kick is applying, with cached rows of its own, for the length of a scope; "" names none.
struct ScopedPaneKickSeeding {
    std::string& Slot;
    ScopedPaneKickSeeding(std::string& slot, const std::string& paneId) : Slot(slot) { Slot = paneId; }
    ~ScopedPaneKickSeeding() { Slot.clear(); }
    ScopedPaneKickSeeding(const ScopedPaneKickSeeding&) = delete;
    ScopedPaneKickSeeding& operator=(const ScopedPaneKickSeeding&) = delete;
};

/// A sync kick dropped because the pane's backend generation moved while it was prepared: re-arms the one-shot
/// latch, and keeps the kick's cache seed when the move was made by a sync of the SAME site that has not answered.
///
/// A new pane that takes the focus is synced by the focus switch (syncFocusedPaneWithActiveView) in the frame its
/// kick was launched; that sync installs the pane's first backend and clears the roster. Offline its fetch adds
/// nothing and the next kick is 30 s away, so without the seed the pane would stay empty while the rows are in the
/// cache. A backend for another site or tracker stamps another key and still drops the seed, and so does a session
/// that finished cleanly after the kick was launched (`sessionAtKick` is the last finished one then): its answer,
/// an empty one included, is newer than the cache. True when the seed was published. UI thread.
bool RearmDiscardedKick(GridLiveContext& ctx, const TrackerConfig& kickCfg, std::uint64_t sessionAtKick,
                        std::vector<CachedTicket> seedTickets) {
    ctx.initialSyncKicked = false;
    // Cleared WITH the latch (GridLiveContext.h discipline): a stale lastSyncedJql
    // would otherwise suppress the JQL-drift re-kick after the fresh kick lands.
    ctx.lastSyncedJql.clear();
    if (seedTickets.empty()) {
        return false;
    }
    const std::string seedKey = smatchet::cache_keys::TrackerCacheBackendKey(kickCfg);
    if (seedKey.empty() || ctx.CacheBackendKeyCopy() != seedKey) {
        return false;
    }
    if (SessionAnsweredSince(ctx, sessionAtKick)) {
        return false;
    }
    return PublishKickSeedIfRosterEmpty(ctx, std::move(seedTickets));
}
} // namespace

void AppController::refreshFocusedContextPtr_() {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.find(focusedPaneId_);
    if (it == gridContexts_.end()) {
        it = gridContexts_.find(kDefaultPaneId); // permanent — always present
    }
    focusedContextPtr_ = it->second.get();
}

namespace {

bool RosterHasUsers(GridLiveContext& ctx) {
    std::lock_guard<std::mutex> lk(ctx.fieldCatalog.availableFieldsMutex_);
    return !ctx.fieldCatalog.AvailableUsers.empty();
}

} // namespace

bool AppController::CopyUsersFromSiblingPane_(GridLiveContext& ctx) {
    const std::string siteKey = ctx.CacheBackendKeyCopy();
    if (siteKey.empty()) {
        return false;
    }
    std::vector<TrackerUser> users;
    for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
         it != gridContexts_.end() && users.empty(); ++it) {
        GridLiveContext& other = *it->second;
        if (&other != &ctx && other.CacheBackendKeyCopy() == siteKey) {
            std::lock_guard<std::mutex> lk(other.fieldCatalog.availableFieldsMutex_); // one catalog lock at a time
            users = other.fieldCatalog.AvailableUsers;
        }
    }
    if (users.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lk(ctx.fieldCatalog.availableFieldsMutex_);
    ctx.fieldCatalog.AvailableUsers = std::move(users);
    return true;
}

void AppController::SetFocusedPane(const std::string& paneId) {
    if (paneId == focusedPaneId_) {
        return;
    }
    focusedPaneId_ = paneId;
    refreshFocusedContextPtr_();
    NotifyLuaTicketDataChanged(); // a cached Lua window lists the focused pane's tickets (#3144)
    GridLiveContext& ctx = focusedContext();
    if (!RosterHasUsers(ctx) && !CopyUsersFromSiblingPane_(ctx)) {
        SeedUsersFromStore_(ctx); // no pane of this site holds a roster: the saved one (#3148)
    }
}

GridLiveContext* AppController::EnsurePaneContextLive(const std::string& paneId, const std::string& backendKey) {
    // This thread is the map's only writer, so the lookup needs no lock.
    const bool isNew = gridContexts_.find(paneId) == gridContexts_.end();
    return EnsurePaneContextLive(paneId, backendKey, isNew ? ConfigManager::Load() : TrackerConfig());
}

GridLiveContext* AppController::EnsurePaneContextLive(const std::string& paneId, const std::string& backendKey,
                                                      const TrackerConfig& cfg) {
    // Issue #1457: hold the map mutex across the resolve-or-emplace so the User Info worker's
    // snapshot-find cannot observe a half-rebalanced tree. UI thread only, so the body is the
    // sole writer; the lock only excludes the worker's brief snapshot read. O(log n) map ops plus
    // a bounded same-backend catalog seed under the lock (the field list is a shared immutable
    // snapshot; the other catalog vectors are copied) — no I/O, no Pillar-2 block.
    std::lock_guard<std::mutex> mapLk(gridContextsMutex_);
    std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.find(paneId);
    if (it == gridContexts_.end()) {
        std::unique_ptr<GridLiveContext> ctx = std::make_unique<GridLiveContext>();
        ctx->PaneId = paneId; // keys this pane's owned-ticket-id set — set BEFORE the sync service starts
        std::unique_ptr<GridContextDepsAdapter> adapter = std::make_unique<GridContextDepsAdapter>(*this, *ctx);
        ctx->ticketSync_ = std::make_unique<TicketSyncService>(*adapter);
        if (cacheRecreating_.load()) {
            // A pane opened while the cache is being recreated starts blocked, like the others; FinishCacheRecreate_
            // lifts every service. Nothing runs yet, so there is no thread to hand out.
            (void)ctx->ticketSync_->BeginCacheTeardown();
        }
        // Stamp the site key (#2268) before the first sync re-stamps it, so cache writes made in between
        // land in the site's namespace, never in the bare tracker kind's.
        const std::string siteKey = smatchet::cache_keys::ResolvePaneCacheKey(cfg, backendKey);
        if (!siteKey.empty()) {
            ctx->SetCacheBackendKey(siteKey);
        }
        // Same-backend seed: share the default context's field snapshot and copy the rest of its
        // catalog so a duplicated / same-backend pane renders dropdown-eligible cells immediately
        // (one-time, pane-show — off any per cell or steady-state path). Cross-backend panes start
        // empty and fill via the focused backend-switch catalog refetch.
        GridLiveContext& defaultCtx = *gridContexts_.find(kDefaultPaneId)->second;
        if (!siteKey.empty() && siteKey == defaultCtx.CacheBackendKeyCopy()) {
            std::lock_guard<std::mutex> srcLock(defaultCtx.fieldCatalog.availableFieldsMutex_);
            ctx->fieldCatalog.AvailableFields = defaultCtx.fieldCatalog.AvailableFields;
            ctx->fieldCatalog.AvailableComponents = defaultCtx.fieldCatalog.AvailableComponents;
            ctx->fieldCatalog.AvailableIssueTypeMeta = defaultCtx.fieldCatalog.AvailableIssueTypeMeta;
            ctx->fieldCatalog.AvailableUsers = defaultCtx.fieldCatalog.AvailableUsers;
            ctx->fieldCatalog.fieldCatalogEverLoaded_ = defaultCtx.fieldCatalog.fieldCatalogEverLoaded_;
            ctx->fieldCatalog.fieldCatalogRestored_ = defaultCtx.fieldCatalog.fieldCatalogRestored_;
            ctx->fieldCatalog.currentCatalogProjectKey_ = defaultCtx.fieldCatalog.currentCatalogProjectKey_;
            ctx->fieldCatalog.TrackerFieldCatalogRevision.fetch_add(1);
        }
        if (ctx->fieldCatalog.AvailableUsers.empty()) {
            (void)CopyUsersFromSiblingPane_(*ctx); // another pane than the default one may hold the site's roster
        }
        paneAdapters_[paneId] = std::move(adapter);
        it = gridContexts_.emplace(paneId, std::move(ctx)).first;
        LOG_INFO("AppController: spun up GridLiveContext for pane '%s' backendKey='%s' (%zu live)", paneId.c_str(),
                 backendKey.c_str(), gridContexts_.size());
        if (paneId == focusedPaneId_) {
            refreshFocusedContextPtr_();
        }
        if (!RosterHasUsers(*it->second)) {
            SeedUsersFromStore_(*it->second); // the saved roster, read on a worker (#3148)
        }
    }
    it->second->lastVisibleAt = std::chrono::steady_clock::now();
    it->second->everVisible = true;
    // LRU recency stamp (multi-grid Slice 5a): bump every frame the pane is visible so the
    // hidden-pane memory cap evicts in reverse visibility order. UI thread only.
    it->second->lastVisibleOrder = ++paneVisibilityClock_;
    // Frame-recency stamp for the cap's visible/hidden classification — FPS-independent
    // (the wall-clock lastVisibleAt above is kept only for the 30 s retirement grace).
    it->second->lastVisibleFrame = paneFrameClock_;
    return it->second.get();
}

void AppController::EnsurePaneLiveSyncStarted(const std::string& paneId, const TrackerConfig& paneCfg,
                                              const std::string& viewId) {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.find(paneId);
    if (it == gridContexts_.end()) {
        return;
    }
    // Storm damping (issue #1081): a fast-failing backend re-armed initialSyncKicked every
    // failed session, and this per-frame kick site re-launched a full sync at frame rate.
    // The deps session-end hook opens a 30 s retry window (syncRetryAfter) — bail inside it.
    // A refused request waits much longer, but a changed one does not wait at all (#3008).
    if (it->second->lastSyncFailure == smatchet::PaneSyncFailure::Refused &&
        smatchet::RefusedSyncRequestChanged(
            it->second->lastSyncRequest, smatchet::sync::TrackerConnectionFingerprint(paneCfg),
            smatchet::sync::TrackerSignInSet(paneCfg), viewId, paneCfg.JqlQuery, paneId == focusedPaneId_)) {
        it->second->syncRetryAfter = std::chrono::steady_clock::time_point();
    }
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    if (!smatchet::ShouldKickInitialSync(now, it->second->initialSyncKicked, it->second->syncRetryAfter,
                                         smatchet::activity::IsBackgroundIdle(now))) {
        return;
    }
    noteSyncRequest_(*it->second, paneCfg, viewId);
    // The site this kick syncs: a Jira site switch re-arms a pane whose last kick named another site even while its
    // stamp still names the active one (ResyncPanesOffActiveSite).
    noteRequestedSyncSite_(*it->second, &paneCfg);
    // Capture-then-check token (issue #1081): the kick's main-thread post applies against
    // whatever context state exists at COMPLETION time — a backend swap or context
    // retirement while the worker ran makes the queued pre-switch cfgCopy poison: its
    // SyncPaneWithBackend would swap the backend BACK (stale-cfg flip-flop) and the seed
    // would push old-backend rows into the new backend's grid.
    PaneKickCapture captured;
    captured.Generation = it->second->backendGeneration_.load();
    captured.Epoch = it->second->syncKickEpoch;
    if (it->second->ticketSync_) {
        captured.LastSessionRequestId = it->second->ticketSync_->LastSessionStats().RequestId;
    }
    TrackerConfig cfgCopy = paneCfg;
    const bool isFocusedPane = paneId == focusedPaneId_;
    const auto launched = TryLaunchBackgroundTask([this, paneId, cfgCopy, viewId, isFocusedPane, captured]() mutable {
        /* PILLAR2_WORKER_ONLY */ // est-latency: 5ms — smatchet_views.json bucket + cached-ticket seed off the UI
                                  // thread
        ViewsStore views = ConfigManager::LoadViewsOrBootstrap(cfgCopy);
        // Adopt the pane's OWN view query + field set (review HIGH-1): the caller's cfg snapshot carries the FOCUSED
        // view's JqlQuery/SelectedFields, and all three fetchers consume cfg.JqlQuery for the actual query (the
        // viewsOverride re-point only fixes the field list).
        const std::string ownViewId = smatchet::sync::AdoptPaneViewQuery(views, viewId, isFocusedPane, cfgCopy);
        if (!viewId.empty() && !ownViewId.empty() && ownViewId != viewId) {
            LOG_WARN("AppController::EnsurePaneLiveSyncStarted pane='%s': its view '%s' is gone; showing view '%s'",
                     paneId.c_str(), viewId.c_str(), ownViewId.c_str());
        }
        // Durable cross-restart pane snapshot (multi-grid Slice 5a, plan item 21, Deliverable 1):
        // read this pane's LAST-synced rows from tickets_v2 off the UI thread, namespaced by the
        // pane's OWN site key (isolation — a GitHub pane reads only its repo's rows).
        // Seeded into ActiveTickets on the main-thread hop below so the grid renders the cached
        // snapshot instantly, before the live fetch completes (a restored pane is no longer a
        // cold blank grid). GetAllTickets uses non-cached local statements, safe under the LCM's
        // OPEN_FULLMUTEX connection.
        // #2063: GetAllTickets is NAMESPACE-wide, so this seed is every pane's rows for the
        // backend, not this pane's. Filter it to the pane's own recorded set before it reaches
        // the grid, or a revived pane renders its siblings' tickets until its own sync lands —
        // which is the leak #2063 reports. Three cases, and the distinction matters:
        //   * recorded, non-empty  -> seed exactly those ids (the pane's last-synced rows).
        //   * recorded, EMPTY      -> a retired pane: seed what it held then (#2980), else nothing.
        //   * NOT recorded         -> never synced: what the other panes of the site hold, and the whole
        //                             namespace only when none has a recorded set.
        // Fixing only the refresh path (AppController_CatalogAndFieldEdit.cpp) left this one
        // unfiltered, so the pane still showed the union and then collapsed to one row on the
        // first edit, when the refresh finally applied the filter.
        std::vector<CachedTicket> seedTickets;
        const std::shared_ptr<LocalCacheManager> seedCache = std::atomic_load(&Cache); // a recreate may withdraw it
        if (seedCache) {
            // The pane's site key (#2268): the namespace its rows were saved under and its owned ids recorded
            // with (the sync stamps the same key from this config). Never the bare tracker kind.
            const std::string seedKey = smatchet::cache_keys::TrackerCacheBackendKey(cfgCopy);
            if (!seedKey.empty()) {
                try {
                    EnsurePaneOwnedIdsRestored_(); // worker: the saved owned id sets first (RP-4 blocking gate)
                    // The pane's recorded owned ids only (a recorded empty set seeds nothing; no set reads what
                    // the other panes of the site hold).
                    seedTickets = ReadPaneRosterFromCache_(*seedCache, seedKey, paneId, std::string(),
                                                           smatchet::sync::PaneRowRule(cfgCopy))
                                      .Rows;
                    if (paneSeedReadForTest_) {
                        paneSeedReadForTest_(paneId, seedTickets);
                    }
                } catch (const std::exception& ex) {
                    // Non-fatal: an unreadable cache just means no instant snapshot — the live
                    // fetch still populates the grid. Logged, not swallowed (policy).
                    LOG_WARN("AppController::EnsurePaneLiveSyncStarted seed read failed pane='%s' err=%s",
                             paneId.c_str(), ex.what());
                }
            }
        }
        mainThreadDispatcher.PostToMainThread(
            [this, paneId, cfgCopy, views, ownViewId, captured, seedTickets = std::move(seedTickets)]() mutable {
                applyPaneSyncKickOnMainThread_(paneId, std::move(cfgCopy), views, ownViewId, captured,
                                               std::move(seedTickets));
            });
    });
    if (launched == LaunchResult::Started) {
        it->second->initialSyncKicked = true; // the worker reports back on this thread, so never before this line
    } else if (launched == LaunchResult::Failed) {
        // As a session that failed and may pass: tried again later, not on every frame.
        it->second->lastSyncFailure = smatchet::PaneSyncFailure::MayPass;
        it->second->syncRetryAfter = now + std::chrono::seconds(30);
    }
}

void AppController::applyPaneSyncKickOnMainThread_(const std::string& paneId, TrackerConfig cfgCopy,
                                                   const ViewsStore& views, const std::string& viewId,
                                                   const PaneKickCapture& captured,
                                                   std::vector<CachedTicket> seedTickets) {
    if (paneKickApplyForTest_) {
        paneKickApplyForTest_(paneId);
    }
    // UI thread: the context may have been retired while the load ran — find() guards.
    std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator ctxIt = gridContexts_.find(paneId);
    // A Jira site switch re-armed the pane after this kick was prepared: the kick carries the previous site's
    // configuration and a newer kick owns the latch. Dropped without re-arming (the switch already did). Checked before
    // the generation below, whose discard path re-arms the latch and would start a duplicate kick.
    if (ctxIt != gridContexts_.end() &&
        !smatchet::PaneSyncKickEpochCurrent(captured.Epoch, ctxIt->second->syncKickEpoch)) {
        LOG_INFO("AppController::EnsurePaneLiveSyncStarted pane='%s' kick discarded — superseded by a Jira site "
                 "switch while it was prepared.",
                 paneId.c_str());
        return;
    }
    // Capture-then-check (issue #1081): drop BOTH the sync kick and the cache seed
    // when the context is gone or its backend generation moved since kick — applying
    // the stale cfgCopy would swap the backend BACK (flip-flop) and seed the old
    // backend's rows into the new backend's grid. Re-arm the one-shot latch so the
    // pane re-kicks with FRESH state next frame instead of dead-latching unsynced.
    if (!smatchet::PaneSyncKickStillCurrent(ctxIt != gridContexts_.end(), captured.Generation,
                                            ctxIt != gridContexts_.end() ? ctxIt->second->backendGeneration_.load()
                                                                         : 0)) {
        LOG_INFO("AppController::EnsurePaneLiveSyncStarted pane='%s' kick discarded — backend "
                 "generation moved (or context retired) mid-kick (issue #1081); latch re-armed.",
                 paneId.c_str());
        if (ctxIt != gridContexts_.end()) {
            if (RearmDiscardedKick(*ctxIt->second, cfgCopy, captured.LastSessionRequestId, std::move(seedTickets))) {
                NotifyLuaTicketDataChanged();
            }
        }
        return;
    }
    // The view this kick resolved for the pane (null when it resolved none). It scopes the pane's own
    // catalog below; a resolvedOwnView left over from an earlier kick never does.
    std::shared_ptr<const ViewDefinition> kickOwnView;
    if (ctxIt != gridContexts_.end()) {
        // Record the JQL this kick syncs (UI thread only — same discipline as
        // initialSyncKicked). The focus-switch path compares it against the adopted
        // view's saved JQL to detect drift (view edited after the context synced) and
        // re-kick instead of adopting stale rows (review MEDIUM-2). Cleared (with the
        // latch) by the session-end deps hook when the sync fails (review MEDIUM-1).
        ctxIt->second->lastSyncedJql = cfgCopy.JqlQuery;
        // Publish the pane's OWN resolved view (multi-grid Slice 4 cold-start hole):
        // `views` was loaded from the pane's backend bucket, so its matching entry is
        // the pane's real view even when the focused ViewState bucket can't see it. The
        // grid builds this cross-backend pane's columns from it instead of falling back
        // to the focused view's column set on a cold start (no session capture yet).
        if (!viewId.empty()) {
            for (size_t i = 0; i < views.Views.size(); ++i) {
                if (views.Views[i].Id == viewId) {
                    kickOwnView = std::make_shared<const ViewDefinition>(views.Views[i]);
                    ctxIt->second->resolvedOwnView = kickOwnView;
                    break;
                }
            }
        }
    }
    // Kick the live fetch FIRST: for a fresh context SyncPaneWithBackend →
    // SwapBackendIfTrackerChanged creates the backend (backendSwapped) and CLEARS
    // ActiveTickets. Seeding before this would be wiped — so seed AFTER the swap.
    {
        // The swap's own seed would read the same rows. A kick that brings none may have read the cache before it was
        // open (a start): the swap then reads it, as it also voids the read the opening itself asked for.
        const ScopedPaneKickSeeding seeding(paneKickSeeding_, seedTickets.empty() ? std::string() : paneId);
        SyncPaneWithBackend(paneId, &cfgCopy, &views);
    }
    // Seed the just-cleared ActiveTickets with the durable cache rows so the grid shows
    // the last snapshot immediately; the streaming fetch then UPSERTS by id (no double
    // count — DrainPendingStreamingBatches updates-or-pushes per id) and the empty-fetch
    // guard never wipes these rows before a real refresh confirms. Only seed an empty
    // ActiveTickets (a fresh / re-shown husk) so we never clobber rows already applied.
    // The seed is the kick's site's saved rows: publish it only when that site's backend is installed. A sync queued
    // behind the previous site's running session (a Jira site switch) leaves the old backend in place; that sync reads
    // the new site's saved rows itself once it installs the backend (seedRosterAfterBackendSwap_).
    if (!seedTickets.empty()) {
        std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator seedIt = gridContexts_.find(paneId);
        if (seedIt != gridContexts_.end() &&
            smatchet::PaneSeedMatchesInstalledSite(seedIt->second->CacheBackendKeyCopy(),
                                                   smatchet::cache_keys::TrackerCacheBackendKey(cfgCopy))) {
            if (PublishKickSeedIfRosterEmpty(*seedIt->second, std::move(seedTickets))) {
                NotifyLuaTicketDataChanged();
            }
        }
    }
    // Per-pane catalog population (per-pane-catalog-value-read-routing): SyncPaneWithBackend
    // above just created this pane's OWN backend. A cross-backend pane's context catalog is
    // still empty (the same-backend seed in EnsurePaneContextLive didn't apply), so kick an
    // off-thread fetch into ITS context now, scoped by the view this kick resolved. The fetch
    // latches the backend generation itself, after the sync above: when that sync swaps the
    // backend in, as a fresh context's first sync does, SetBackend bumps backendGeneration_ on
    // this thread, so the kick's capturedGeneration is already stale here, and an apply checked
    // against it was dropped every time (the pane then rendered every cell read-only).
    kickPaneCatalogFetch_(paneId, cfgCopy, kickOwnView ? kickOwnView->Jql : std::string());
}

std::shared_ptr<const smatchet::sync::PaneRowRule> AppController::paneRowRule_(const GridLiveContext& ctx) const {
    const std::shared_ptr<const smatchet::sync::PaneRowRule> asked = ctx.RowRule();
    if (asked) {
        return asked;
    }
    if (IsOnUiThread()) {
        return std::make_shared<const smatchet::sync::PaneRowRule>();
    }
    /* PILLAR2_WORKER_ONLY */ // est-latency: 5ms - config, panes and views files, off the UI thread
    TrackerConfig cfg = ConfigManager::Load();
    std::string viewId;
    for (const GridPaneDescriptor& pane : ConfigManager::LoadPanesFromDisk().Panes) {
        if (pane.Id == ctx.PaneId) {
            viewId = pane.ViewId;
            cfg.TrackerType = pane.BackendKey.empty() ? cfg.TrackerType : pane.BackendKey;
            break;
        }
    }
    ViewsStore views = ConfigManager::LoadViewsOrBootstrap(cfg);
    (void)smatchet::sync::AdoptPaneViewQuery(views, viewId, /*cfgIsPanesOwn=*/false, cfg);
    return std::make_shared<const smatchet::sync::PaneRowRule>(cfg);
}

void AppController::applyAskedView_(GridLiveContext& ctx, const TrackerConfig& cfg) {
    const std::shared_ptr<const smatchet::sync::PaneRowRule> rule =
        std::make_shared<const smatchet::sync::PaneRowRule>(cfg);
    const std::shared_ptr<const smatchet::sync::PaneRowRule> before = ctx.RowRule();
    if (before && before->SameView(*rule)) {
        return; // the issues it was told are gone stay gone
    }
    ctx.SetRowRule(rule);
    if (!rule->Restricts() && !(before && before->Restricts())) {
        return;
    }
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        changed = rule->Filter(ctx.ActiveTickets, ctx.CacheBackendKeyCopy());
        if (changed) {
            ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx.ActiveTickets);
            ctx.ActiveTicketsRevision.fetch_add(1); // in the lock: the apply drain's id map trusts the pair
        }
    }
    if (changed) {
        NotifyLuaTicketDataChanged();
    }
    LaunchPaneReread_(ctx);
}

void AppController::seedRosterAfterBackendSwap_(GridLiveContext& ctx) {
    if (!std::atomic_load(&Cache) || ctx.CacheBackendKeyCopy().empty()) {
        return;
    }
    if (!paneKickSeeding_.empty() && paneKickSeeding_ == ctx.PaneId) {
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        if (ctx.ActiveTickets.empty()) {
            return;
        }
    }
    const std::uint64_t generation = ctx.backendGeneration_.load();
    // A context is never freed while the app runs (retired ones become husks), so the pointer stays valid; a husk's
    // generation has moved, which drops the rows.
    GridLiveContext* const pane = &ctx;
    const auto readRows = [this, pane, generation]() {
        /* PILLAR2_WORKER_ONLY */ // est-latency: 5ms - the pane's cached rows, off the UI thread
        try {
            bool landed = false;
            // A sync that ends during a read makes it stale. One end is what to expect; the bound is for safety.
            for (int attempt = 0; attempt < 3 && !landed; ++attempt) {
                std::uint64_t rosters = 0;
                {
                    std::lock_guard<std::mutex> lock(pane->activeTicketsMutex_);
                    rosters = pane->syncRostersRecorded_;
                }
                landed = RefreshLocalDataCheckedImpl_(*pane, &generation, std::string(), &rosters);
            }
        } catch (const std::exception& ex) {
            LOG_WARN("AppController: the saved rows of pane '%s' could not be read after a site switch: %s",
                     pane->PaneId.c_str(), ex.what());
        }
    };
    try {
        LaunchBackgroundTask(readRows);
    } catch (const std::exception& ex) {
        // The seed is optional; the sync this swap belongs to must still start.
        LOG_WARN("AppController: the saved rows of pane '%s' are not shown: %s", ctx.PaneId.c_str(), ex.what());
    }
}

GridLiveContext& AppController::paneContextOrFocused_(const std::string& paneId) {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.find(paneId);
    return (it == gridContexts_.end()) ? focusedContext() : *it->second;
}

const GridLiveContext& AppController::paneContextOrFocused_(const std::string& paneId) const {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    return (it == gridContexts_.end()) ? focusedContext() : *it->second;
}

bool AppController::IsPaneSyncLive(const std::string& paneId) const {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    return it != gridContexts_.end() && it->second->initialSyncKicked;
}

void AppController::noteRequestedSyncSite_(GridLiveContext& ctx, const TrackerConfig* cfg) {
    if (cfg != nullptr) {
        ctx.lastKickSiteKey = smatchet::cache_keys::TrackerCacheBackendKey(*cfg);
    }
}

void AppController::noteSyncRequest_(GridLiveContext& ctx, const TrackerConfig& cfg, const std::string& viewId) {
    ctx.lastSyncFailure = smatchet::PaneSyncFailure::None;
    ctx.lastSyncRequest.Connection = smatchet::sync::TrackerConnectionFingerprint(cfg);
    ctx.lastSyncRequest.ViewId = viewId;
    ctx.lastSyncRequest.Query = cfg.JqlQuery;
}

std::size_t AppController::ResyncPanesOffActiveSite(const TrackerConfig& cfg, bool skipFocused) {
    const GridLiveContext* const focused = &focusedContext();
    std::size_t rearmed = 0;
    for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
         it != gridContexts_.end(); ++it) {
        if (!it->second) {
            continue;
        }
        GridLiveContext& ctx = *it->second;
        const bool isFocused = &ctx == focused;
        if (resyncPaneForActiveSite_(ctx, cfg, isFocused, skipFocused)) {
            ++rearmed;
            LOG_INFO("AppController::ResyncPanesOffActiveSite pane='%s' re-armed; it syncs again on its tracker's "
                     "current site (#2446)",
                     it->first.c_str());
        }
    }
    return rearmed;
}

bool AppController::resyncPaneForActiveSite_(GridLiveContext& ctx, const TrackerConfig& cfg, bool isFocused,
                                             bool skipFocused) {
    using smatchet::cache_keys::IsOffActiveSite;
    // A Linear workspace that became known is the same site under its full key: the pane syncs to take that key, but
    // its catalog and a sync already requested stay valid.
    const auto isAnotherSite = [&cfg](const std::string& key) {
        return IsOffActiveSite(cfg, key) && !smatchet::cache_keys::IsSameLinearSiteIdentified(
                                                cfg, key, smatchet::cache_keys::ResolvePaneCacheKey(cfg, "Linear"));
    };
    const std::string paneKey = ctx.CacheBackendKeyCopy();
    const bool offSite = isAnotherSite(paneKey);
    // The pane's stamp moves only when a sync installs a backend. A sync requested for another site is therefore
    // caught by the site it named, as with a fresh pane that has no stamp yet, or a switch from A to B and back while
    // the pane still runs A with the B sync queued.
    const bool kickOffSite = isAnotherSite(ctx.lastKickSiteKey);
    if (!isFocused) {
        // The focused pane's catalog is the global one, which its own site-switch path resets and re-fetches.
        GridLiveContext::PaneCatalogFetchState& fetch = ctx.paneCatalogFetch;
        const std::string storedRequestKey =
            fetch.Config != nullptr ? smatchet::cache_keys::TrackerCacheBackendKey(*fetch.Config) : std::string();
        const std::string inFlightKey = fetch.InFlight ? fetch.InFlightSiteKey : std::string();
        const bool requestOffSite = isAnotherSite(storedRequestKey) || isAnotherSite(inFlightKey);
        if (offSite) {
            // The other site's catalog must not answer for the active one: an unscoped view would otherwise keep it
            // as "loaded" and skip the active site's fetch. The same reset the focused pane gets on a site switch
            // (ClearFieldCatalogInMemory); the saved snapshot stays and restores the active site's catalog (Pillar 6).
            smatchet::catalogops::ClearCatalogInMemoryInto(ctx.fieldCatalog, /*clearUsers=*/true);
        }
        if (offSite || requestOffSite) {
            // Supersede the other site's catalog request too: a result still in flight is then dropped at the
            // sequence check instead of re-fetching with the stored request (which would repopulate the catalog
            // with that site's fields), and a request parked for that site is never resumed. The slot (InFlight,
            // FetchToken) is left for the in-flight result to release; with no stored request, Retry waits for the
            // active site's kick to store one.
            ctx.fieldCatalog.PaneCatalogFetchSeq.fetch_add(1);
            fetch.Config.reset();
            fetch.ProjectKey.clear();
            fetch.AwaitingBackend = false;
            fetch.AwaitingViewQuery.clear();
            fetch.Failed = false;
            fetch.LastError.clear();
        }
    }
    if ((isFocused && skipFocused) || !(IsOffActiveSite(cfg, paneKey) || kickOffSite)) {
        return false;
    }
    // Re-armed like a dropped kick (UI thread, the latch's only thread): a visible pane runs EnsurePaneLiveSyncStarted
    // each frame and kicks next frame with the configuration that now names the active site. The retry window is
    // cleared too: it was opened for the other site's failures. A kick prepared for the other site is superseded.
    ++ctx.syncKickEpoch;
    ctx.RearmFirstSync();
    return true;
}

std::string AppController::GetPaneLastSyncedJql(const std::string& paneId) const {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    return (it == gridContexts_.end()) ? std::string() : it->second->lastSyncedJql;
}

bool AppController::PaneRanAnotherQuery(const std::string& paneId, const std::string& jql) const {
    const std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    if (it == gridContexts_.end() || !it->second->initialSyncKicked || it->second->lastSyncedJql == jql) {
        return false;
    }
    // A first kick that is still being prepared has recorded no query yet; it reads the view itself.
    TrackerConfig cfg;
    std::shared_ptr<const ViewsStore> views;
    return it->second->ticketSync_ && it->second->ticketSync_->LastSessionConfig(cfg, views);
}

void AppController::RecordPaneSyncKick(const std::string& paneId, const std::string& jql) {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.find(paneId);
    if (it != gridContexts_.end()) {
        it->second->initialSyncKicked = true;
        it->second->lastSyncedJql = jql;
    }
}

std::shared_ptr<const std::vector<CachedTicket>>
AppController::GetPaneTicketsSnapshot(const std::string& paneId) const {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    if (it == gridContexts_.end()) {
        return nullptr;
    }
    if (!ShowsRowsOf_(it->second->CacheBackendKeyCopy())) {
        return std::make_shared<const std::vector<CachedTicket>>();
    }
    std::lock_guard<std::mutex> lock(it->second->activeTicketsMutex_);
    return it->second->activeTicketsPublished_;
}

std::uint64_t AppController::GetPaneTicketsRevision(const std::string& paneId) const {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    return (it == gridContexts_.end()) ? 0 : it->second->ActiveTicketsRevision.load();
}

std::shared_ptr<const ViewDefinition> AppController::GetPaneResolvedView(const std::string& paneId) const {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    return (it == gridContexts_.end()) ? nullptr : it->second->resolvedOwnView;
}

void AppController::SyncPaneWithBackend(const std::string& paneId, const TrackerConfig* configOverride,
                                        const ViewsStore* viewsOverride, smatchet::sync::SyncMode mode) {
    std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.find(paneId);
    if (it != gridContexts_.end() && it->second->ticketSync_) {
        noteRequestedSyncSite_(*it->second, configOverride);
        it->second->ticketSync_->SyncWithBackend(configOverride, viewsOverride, mode);
    }
}

void AppController::TickAllContexts() {
    SMATCHET_UI_PERF_SCOPE("AppController::TickAllContexts");
    smatchet::system_opener::ReapFinished(); // link and attachment openers that have exited
    PollStartupCatalogRestore();             // a no-op once the saved field catalog has been installed
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    // One frame tick — panes drawn this frame stamp lastVisibleFrame with it; the LRU cap
    // classifies visibility by frame recency (see paneFrameClock_).
    ++paneFrameClock_;
    // Shared drain deadline across N panes' streaming applies (plan item 18): each
    // TicketSyncService::TickStreamingApply is row-capped per frame (20 fetched / 500 cache-served
    // rows), so N visible panes applying at once could stack N× on one frame. The deadline bounds the
    // total; the ROTATING start order means a deferred context is first in line next frame —
    // the design-addendum § 3.4 verdict (no dispatcher-level round-robin machinery unless the
    // concurrent-sync scenario shows starvation) holds.
    const std::chrono::steady_clock::time_point deadline = start + std::chrono::milliseconds(4);
    const std::size_t n = gridContexts_.size();
    if (n != 0) {
        std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
        std::advance(it, static_cast<std::ptrdiff_t>(tickRotation_ % n));
        ++tickRotation_;
        for (std::size_t i = 0; i < n; ++i) {
            if (it == gridContexts_.end()) {
                it = gridContexts_.begin();
            }
            if (it->second->ticketSync_) {
                it->second->ticketSync_->TickStreamingApply();
            }
            ++it;
            if (i + 1 < n && std::chrono::steady_clock::now() >= deadline) {
                break; // remaining contexts run next frame, rotated to the front
            }
        }
    }
    retireExpiredHiddenContexts_(start);
    evictHiddenPanesOverCap_();
    TickParkedCacheGate_();
    MaybeStartCacheRetentionSweep_();
}

void AppController::SetWindowFocused(bool focused) {
    // Any-thread (the Standalone host feeds GLFW_FOCUSED from its frame loop). Plain atomic
    // store; TickChangeMonitors reads it once per frame to gate polling on window focus (item 17).
    windowFocused_.store(focused);
}

std::string AppController::PaneCacheBackendKey(const std::string& paneId) const {
    const auto it = gridContexts_.find(paneId);
    return it != gridContexts_.end() && it->second ? it->second->CacheBackendKeyCopy() : FocusedCacheBackendKey();
}

void AppController::TickChangeMonitors(const TrackerConfig& cfg) {
    SMATCHET_UI_PERF_SCOPE("AppController::TickChangeMonitors");
    // Global gate first — the whole feature is off, so do no per-pane work.
    if (!cfg.TicketChangeMonitorEnabled) {
        return;
    }
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    const std::chrono::seconds interval(cfg.TicketChangeMonitorIntervalSec > 0 ? cfg.TicketChangeMonitorIntervalSec
                                                                               : 120);
    const bool backendReachable = GetLastTrackerConnectivityState() == TrackerConnectivityState::AuthenticatedReachable;
    const bool windowFocused = windowFocused_.load();

    for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
         it != gridContexts_.end(); ++it) {
        const std::string& paneId = it->first;
        GridLiveContext& ctx = *it->second;
        // Same recency rule as the LRU cap (default + focused always count; others by frame
        // recency). A hidden/LRU-evicted pane has no reliable in-memory baseline, so it is
        // skipped here — never diffed against an empty set (PaneSyncKickPolicy.h § grill #2).
        const bool paneRecentlyVisible =
            paneId == kDefaultPaneId || paneId == focusedPaneId_ || (paneFrameClock_ - ctx.lastVisibleFrame) <= 1;
        const bool syncActive = ctx.ticketSync_ && ctx.ticketSync_->IsActive();
        if (!smatchet::ShouldPollForChanges(now, /*monitorEnabled=*/true, backendReachable, windowFocused,
                                            paneRecentlyVisible, syncActive, ctx.nextChangePollAt)) {
            continue;
        }
        // No session yet: the pane has no query of its own to probe with (#3023). Polled once its first sync has run.
        if (!PaneHasSyncSession(ctx)) {
            continue;
        }
        // The probe sends the pane's query too: a refused one waits for the pane's own retry (#3008).
        if (ctx.lastSyncFailure == smatchet::PaneSyncFailure::Refused) {
            continue;
        }
        // First poll per context: establish a SILENT baseline (seed the anchor + next-poll time,
        // no fetch, no toast) so enabling the monitor on an already-populated pane does not
        // replay the whole view as "changes".
        if (!ctx.changeBaselineEstablished) {
            ctx.changeBaselineEstablished = true;
            ctx.changeSinceAnchor = std::chrono::system_clock::now();
            ctx.nextChangePollAt = now + interval;
            continue;
        }
        // Resolve the salient roster from THIS pane's field catalog (UI thread, catalog mutex).
        // No salient fields yet (catalog not loaded) → nothing to diff: push the next poll out
        // and skip WITHOUT disturbing the anchor so the window is retried once the catalog lands.
        const std::vector<std::string> salientFieldIds = ResolveSalientFieldIds(ctx);
        if (salientFieldIds.empty()) {
            ctx.nextChangePollAt = now + interval;
            continue;
        }
        // Latch a strong backend handle ON THE UI THREAD (gridContexts_ / ctx.Backend must not be
        // touched off-thread) — keeps the backend alive across a live swap for the fetch (ADR 0012).
        std::shared_ptr<ITrackerBackend> backend = std::atomic_load(&ctx.Backend);
        if (!backend) {
            ctx.nextChangePollAt = now + interval;
            continue;
        }
        const std::uint64_t capturedGeneration = ctx.backendGeneration_.load();
        // Sync epoch at issue time: a streaming sync that starts while the probe is in flight writes
        // rows newer than the probe saw, so the apply drops the probe when this moved.
        const std::uint64_t capturedSyncEpoch = ctx.ticketSync_->SessionEpoch();
        const std::chrono::system_clock::time_point sinceAnchor = ctx.changeSinceAnchor;
        // polledAt = the instant we ISSUE this poll; the next poll's anchor advances to it so a
        // change landing DURING the fetch is caught next round (no gap).
        const std::chrono::system_clock::time_point polledAt = std::chrono::system_clock::now();
        const std::chrono::seconds window = ProbeWindow(polledAt, sinceAnchor);
        // In-flight guard: push nextChangePollAt out NOW so the per-frame tick does not
        // re-dispatch while this probe runs.
        ctx.nextChangePollAt = now + interval;

        MonitorProbeJob job;
        job.PaneId = paneId;
        job.Backend = backend;
        // The pane's own config, not the focused pane's: another repository or query would read its rows as gone.
        ResolveMonitorProbeConfig(ctx, cfg, job);
        job.SalientFieldIds = salientFieldIds;
        job.Window = window;
        // A backend that lists versions needs ONE roster call per cycle instead of the changed-since query plus the
        // keys-only query, and downloads only the bodies that moved. Others keep the old path. A pane whose roster
        // came back incomplete (its view is larger than the reload's caps) goes straight to the changed-since path
        // until its next reload, instead of paying for a capped walk every cycle.
        job.UseRoster =
            ctx.monitorState.ShouldTryRoster(cfg.DeltaSyncEnabled, backend->Reader().SupportsVersionedRoster());
        // Snapshot the pane's CURRENT cached keys ON THE UI THREAD - the membership reconcile's baseline (item 10).
        // ctx must not be touched off-thread, so the worker gets everything by value.
        std::uint64_t editMark = 0;
        SnapshotResidentForProbe(ctx, job.UseRoster, job.CachedKeys, job.ResidentUpdated, job.WalkOwned, editMark);
        job.RefusedKeys = ctx.monitorState.RefusedKeys;
        const auto launched = TryLaunchBackgroundTask(
            [this, job = std::move(job), polledAt, capturedGeneration, capturedSyncEpoch, editMark]() mutable {
                /* PILLAR2_WORKER_ONLY */ // est-latency: one view fetch - off the UI thread
                MonitorProbeResult result;
                if (!RunMonitorProbe(job, result)) {
                    return; // soft failure: logged, the anchor is untouched and the next interval retries
                }
                mainThreadDispatcher.PostToMainThread([this, paneId = job.PaneId, result = std::move(result), polledAt,
                                                       capturedGeneration, capturedSyncEpoch, editMark]() mutable {
                    applyChangeProbeOnMainThread_(paneId, std::move(result.Fetched), std::move(result.Verdicts),
                                                  polledAt, capturedGeneration, capturedSyncEpoch, editMark,
                                                  result.AddNewRows, result.Notes, result.ProbedCfg);
                });
            });
        if (launched == LaunchResult::Failed) {
            LOG_WARN("AppController: the change check of pane '%s' did not run; the next one is due in %lld s",
                     paneId.c_str(), static_cast<long long>(interval.count()));
        }
    }
}

// Drops the shared per-backend cache row of each key the tracker answered 404 for, UNLESS a sibling pane still
// retains that id (the cache spans panes, ADR-0018 decision 4 - an unconditional purge yanked a row out from
// under a pane that is still displaying it, and that pane has no way to notice). The sibling reaches the same
// 404 on its own change poll and purges then, so the row still converges away.
void AppController::dropUnheldCacheRows_(const GridLiveContext& ctx, const std::string& paneId,
                                         const std::string& backendKey, const std::vector<std::string>& goneKeys) {
    if (std::atomic_load(&Cache) && !goneKeys.empty()) {
        const std::vector<std::string> siblingRetained = CollectTicketIdsRetainedByOtherContexts(ctx);
        const std::set<std::string> retained(siblingRetained.begin(), siblingRetained.end());
        std::vector<std::string> keysToDrop;
        for (std::size_t i = 0; i < goneKeys.size(); ++i) {
            const std::string& key = goneKeys[i];
            if (retained.find(key) != retained.end()) {
                LOG_DEBUG("AppController::dropUnheldCacheRows_ kept cache row '%s' — a sibling pane still holds it.",
                          key.c_str());
                continue;
            }
            keysToDrop.push_back(key); // 404, nobody else holds it → drop the shared cache row
        }
        deleteGoneCacheRows_(backendKey, std::move(keysToDrop));
        // This pane's recorded owned-id set must lose the purged ids too, or the next
        // RefreshLocalData would keep whitelisting rows that no longer exist and, worse, keep
        // counting them as in use for the clean-up of old rows.
        DropPaneOwnedTicketIds(backendKey, paneId, goneKeys);
    }
}

void AppController::dropGoneIssueRow_(const std::string& backendKey, const std::string& issueKey) {
    const std::vector<std::string> held = CollectTicketIdsHeld_(backendKey, nullptr);
    if (std::find(held.begin(), held.end(), issueKey) == held.end()) {
        deleteGoneCacheRows_(backendKey, std::vector<std::string>(1, issueKey));
    }
}

void AppController::deleteGoneCacheRows_(const std::string& backendKey, std::vector<std::string> goneKeys) {
    // Latched once: a cache recreate withdraws the cache from the UI thread's view between two loads.
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (!cache || goneKeys.empty()) {
        return;
    }
    // SQLite stays off the UI thread (Pillar 2): the deletes run on a worker with a latched handle.
    const auto launched = TryLaunchBackgroundTask([cache, backendKey, goneKeys = std::move(goneKeys)]() {
        /* PILLAR2_WORKER_ONLY */ // est-latency: one small transaction - off the UI thread
        try {
            const std::size_t kept = cache->DeleteTicketsGoneFromTracker(backendKey, goneKeys);
            if (kept > 0) {
                LOG_INFO("AppController: kept %zu row(s) of deleted issues that still have a queued offline write.",
                         kept);
            }
        } catch (const std::exception& ex) {
            LOG_ERROR("AppController::deleteGoneCacheRows_ delete of %zu row(s) failed: %s", goneKeys.size(),
                      ex.what());
        }
    });
    if (launched == LaunchResult::Failed) {
        LOG_WARN("AppController: the rows of issues deleted from %s stay in the cache", backendKey.c_str());
    }
}

// Persists the rows a change probe updated to the durable cache.
void AppController::persistProbeRows_(const std::string& paneId, const std::string& backendKey,
                                      std::vector<CachedTicket> updatedTickets) {
    // Latched once: a cache recreate withdraws the cache from the UI thread's view between two loads.
    const std::shared_ptr<LocalCacheManager> cacheSnapshot = std::atomic_load(&Cache);
    if (cacheSnapshot && !updatedTickets.empty()) {
        // SQLite never runs on the UI thread (Pillar 2): the write goes to a worker holding a latched
        // strong handle on the cache (a cache recreate may swap it in StartRecreateLocalCacheDatabase). A failed
        // write must not escape the worker (it would end the app): the merge is already published, and
        // the stale cache rows converge on the next sync.
        const std::shared_ptr<const std::vector<CachedTicket>> rows =
            std::make_shared<const std::vector<CachedTicket>>(std::move(updatedTickets));
        const auto launched = TryLaunchBackgroundTask([cacheSnapshot, backendKey, paneId, rows]() {
            /* PILLAR2_WORKER_ONLY */ // est-latency: one batched SQLite transaction - off the UI thread
            try {
                smatchet::sync::SaveFetchedRows(*cacheSnapshot, backendKey, *rows);
            } catch (const std::exception& ex) {
                LOG_ERROR("AppController::persistProbeRows_ cache write failed pane='%s' key='%s' "
                          "rows=%zu: %s",
                          paneId.c_str(), backendKey.c_str(), rows->size(), ex.what());
            }
        });
        if (launched == LaunchResult::Failed) {
            LOG_WARN("AppController: %zu changed row(s) of pane '%s' are not in the cache until its next sync",
                     rows->size(), paneId.c_str());
        }
    }
}

// SMATCHET_DEVIATION(rule=duplication; reason=a declaration and its definition necessarily repeat a long parameter list; owner=orchestrator; revisit=when the probe result becomes one struct parameter)
void AppController::applyChangeProbeOnMainThread_(const std::string& paneId, std::vector<CachedTicket> fetched,
                                                  std::vector<smatchet::MembershipRemovalVerdict> verdicts,
                                                  std::chrono::system_clock::time_point polledAt,
                                                  std::uint64_t capturedGeneration, std::uint64_t capturedSyncEpoch,
                                                  std::uint64_t editMark, bool addNewRows,
                                                  const smatchet::sync::ChangeProbeCycleNotes& notes,
                                                  const TrackerConfig& probedCfg) {
    // UI thread. Re-find the context (retired mid-flight → drop) and re-check the backend
    // generation (swapped mid-flight → drop): a stale apply would diff new-backend rows against
    // the old baseline (capture-then-check, issue #1081). Also drop when a streaming sync started
    // since the probe was issued or is running now: its batches carry newer rows, and merging the
    // probe's older copies over them would roll the grid and the cache back.
    std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator ctxIt = gridContexts_.find(paneId);
    const bool ctxAlive = ctxIt != gridContexts_.end();
    const bool hasSync = ctxAlive && ctxIt->second->ticketSync_;
    if (!smatchet::ChangeProbeStillApplicable(
            ctxAlive, capturedGeneration, ctxAlive ? ctxIt->second->backendGeneration_.load() : 0, capturedSyncEpoch,
            hasSync ? ctxIt->second->ticketSync_->SessionEpoch() : 0,
            hasSync && ctxIt->second->ticketSync_->IsActive())) {
        return;
    }
    GridLiveContext& ctx = *ctxIt->second;
    // Re-resolve the roster on the UI thread (the catalog rarely moves within one fetch RTT) and
    // snapshot the pane's CURRENT in-memory cache as the diff baseline (prev). Both under their
    // own mutex; the diff itself is pure.
    std::vector<smatchet::SalientFieldRole> roster;
    {
        std::lock_guard<std::mutex> lock(ctx.fieldCatalog.availableFieldsMutex_);
        roster = smatchet::ResolveSalientRoster(*ctx.fieldCatalog.AvailableFields);
    }
    std::vector<CachedTicket> prev;
    {
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        prev = ctx.ActiveTickets;
    }
    // Fold in the membership reconcile (item 10). Classify the probe verdicts against the pane's
    // roster at apply time (residentIds = `prev`'s ids; UI thread, no mutation since the snapshot):
    // resident keys are erased + toasted (LeftView/Deleted); a 404 verdict purges the shared
    // per-backend cache row UNLESS a sibling pane still retains that id (the cache spans panes,
    // ADR-0018 decision 4 — an unconditional purge yanked a row out from under a pane that is
    // still displaying it, and that pane has no way to notice). The sibling reaches the same 404
    // on its own change poll and purges then, so the row still converges away. A verdict for a
    // key the pane no longer holds is a silent in-memory no-op. See ClassifyMembershipRemovals.
    std::vector<std::string> residentIds;
    residentIds.reserve(prev.size());
    for (std::size_t i = 0; i < prev.size(); ++i) {
        residentIds.push_back(prev[i].id);
    }
    const smatchet::MembershipReconcilePlan plan = smatchet::ClassifyMembershipRemovals(residentIds, verdicts);
    const std::string backendKey = ctx.CacheBackendKeyCopy();
    dropUnheldCacheRows_(ctx, paneId, backendKey, plan.cacheDeleteKeys);

    // Merge fetched ticket data into ctx.ActiveTickets for tickets that still exist (Modified case) and, on the
    // roster path, add the ones that entered the view.
    ProbeMergeResult merged = MergeProbeIntoActiveTickets(ctx, fetched, plan, addNewRows, editMark);
    // Only what the merge took is announced: a row it turned down did not change on screen.
    if (!merged.rejectedKeys.empty()) {
        const std::set<std::string>& rejected = merged.rejectedKeys;
        fetched.erase(std::remove_if(fetched.begin(), fetched.end(),
                                     [&rejected](const CachedTicket& t) { return rejected.count(t.id) != 0; }),
                      fetched.end());
    }
    std::vector<smatchet::TicketChangeSummary> changes = smatchet::DiffChangedTickets(prev, fetched, roster);
    const bool anyFieldUpdated = merged.anyFieldUpdated;
    const std::vector<std::string>& movedKeys = merged.movedKeys;
    const std::vector<std::string>& addedKeys = merged.addedKeys;
    // Persist updated tickets to durable cache (outside the mutex, mirrors ApplyIssueFetchPack pattern).
    // Without this, later cache reloads (RefreshLocalData, hidden-pane re-seed) would revert the updates
    // since the fresh field values were never written to tickets_v2. persistProbeRows_ hands the whole batch
    // to a worker thread (one transaction), so no SQLite write runs on the UI thread.
    persistProbeRows_(paneId, backendKey, std::move(merged.updatedTickets));

    // The pane's own tracker namespace, not the focused pane's.
    smatchet::sync::InvalidateRemotelyChangedTickets(
        backendKey, movedKeys,
        [this](const std::string& key, const std::string& id) { InvalidateIssueTransitions(key, id); },
        [this](const std::string& key, const std::string& id) { InvalidateIssueEditMeta(key, id); });
    // The added rows now belong to this pane for good; record them, or the next RefreshLocalData (which
    // scopes the namespace read to the pane's recorded ids) would filter them back out.
    for (std::size_t i = 0; i < addedKeys.size(); ++i) {
        AddPaneOwnedTicketId(backendKey, paneId, addedKeys[i]);
    }
    ctx.monitorState.NoteViewRowsAdded(addedKeys); // the roster listed them: they belong to the view itself
    noteMonitorRowsAdded_(ctx, addedKeys, probedCfg);
    AppendMembershipChangeSummaries(changes, addedKeys, plan);
    recordMonitorDepartures_(ctx, paneId, prev, plan, probedCfg);
    // Mark Lua cells for re-record whenever ActiveTickets mutates (field updates OR removals).
    // This matches the convention used in TicketSyncService paths: every mutation of ActiveTickets
    // fires the Lua notify signal. UI thread, cheap.
    if (anyFieldUpdated || !plan.residentRemovals.empty()) {
        NotifyLuaTicketDataChanged();
    }
    if (!changes.empty() && ShowsRowsOf_(backendKey)) { // a probe of the previous Linear user may still answer
        NotifyTicketChanges(changes, paneId);
    }
    ctx.monitorState.Absorb(notes);
    // Advance the anchor to the poll-issue instant (no gap) - unless the cycle left changed rows undownloaded, or a row
    // was skipped for an edit made here (someone else's change to it is then still to be read): a later fall-back to
    // the changed-since window must still reach them. nextChangePollAt was already pushed out at dispatch, so this
    // slice does not re-stamp it here.
    if (!merged.skippedLocalEdit && smatchet::sync::ChangeMonitorPaneState::AnchorMayAdvance(notes)) {
        ctx.changeSinceAnchor = polledAt;
    }
}

void AppController::evictHiddenPanesOverCap_() {
    // Hidden-pane LRU memory cap (multi-grid Slice 5a, plan item 21, Deliverable 2). Builds the
    // pure-decision candidate snapshot, then drops the least-recently-visible idle hidden pane's
    // in-memory ActiveTickets while over cap. Rows survive in tickets_v2, so re-showing the pane
    // re-seeds losslessly (initialSyncKicked is re-armed so EnsurePaneLiveSyncStarted re-runs).
    std::vector<smatchet::HiddenPaneEvictionCandidate> candidates;
    candidates.reserve(gridContexts_.size());
    for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
         it != gridContexts_.end(); ++it) {
        GridLiveContext& ctx = *it->second;
        smatchet::HiddenPaneEvictionCandidate c;
        c.paneId = it->first;
        // The default pane (permanent, holds the focused snapshot + offline-queue chain) and the
        // focused pane are never hidden for cap purposes. A drawn pane stamps lastVisibleFrame
        // with the current paneFrameClock_, so treating it as visible when drawn this frame or
        // the previous one is FPS-independent (the old wall-clock window evicted a
        // genuinely-visible pane at low FPS, flickering it — review finding).
        c.isVisible =
            it->first == kDefaultPaneId || it->first == focusedPaneId_ || (paneFrameClock_ - ctx.lastVisibleFrame) <= 1;
        c.hasActiveSync = ctx.ticketSync_ && ctx.ticketSync_->IsActive();
        {
            std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
            c.hasResidentRows = !ctx.ActiveTickets.empty();
        }
        c.lastVisibleOrder = ctx.lastVisibleOrder;
        candidates.push_back(std::move(c));
    }

    for (;;) {
        const std::string victimId = smatchet::ChooseHiddenPaneToEvict(candidates, hiddenPaneResidentCap_);
        if (victimId.empty()) {
            break;
        }
        std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.find(victimId);
        if (it != gridContexts_.end()) {
            GridLiveContext& ctx = *it->second;
            {
                std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
                std::vector<CachedTicket>().swap(ctx.ActiveTickets);
                ctx.activeTicketsPublished_.reset();
                // Bump the revision inside the lock — matches the seed + stale-drain paths so a
                // reader never sees a null published pointer paired with the pre-bump revision.
                ctx.ActiveTicketsRevision.fetch_add(1);
            }
            // Re-arm the one-shot first-sync latch so the next time this pane is shown,
            // EnsurePaneLiveSyncStarted re-seeds from tickets_v2 + re-syncs (the cap dropped the
            // in-memory snapshot, not the durable rows). Idle-only (busy panes are excluded by
            // the policy), so no worker is racing this flag.
            ctx.RearmFirstSync(); // a refused pane too: its rows must be read again
            LOG_INFO("AppController: LRU-evicted hidden pane '%s' in-memory tickets (cap=%zu)", victimId.c_str(),
                     hiddenPaneResidentCap_);
        }
        // Reflect the eviction in the local snapshot so the next iteration recomputes the count.
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            if (candidates[i].paneId == victimId) {
                candidates[i].hasResidentRows = false;
                break;
            }
        }
    }
}

void smatchet::SetHiddenPaneGraceForTest(std::chrono::milliseconds grace) {
    g_hiddenContextGrace = grace.count() > 0 ? grace : kHiddenContextGrace;
}

void AppController::retireExpiredHiddenContexts_(std::chrono::steady_clock::time_point now) {
    // Issue #1457: hold the map mutex across the whole iterate + erase so the User Info worker's
    // snapshot-find never traverses a tree this loop is restructuring. Lock ordering is map-mutex
    // OUTERMOST then the per-context activeTicketsMutex_ / availableFieldsMutex_ taken below —
    // consistent with the worker (map then, separately, a per-context mutex), so no inversion. The
    // ticketSync_.reset() join here is idle-only (busy syncs postpone via the IsActive() continue),
    // so the joined worker has already exited and cannot re-take this mutex during the join.
    std::lock_guard<std::mutex> mapLk(gridContextsMutex_);
    std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
    while (it != gridContexts_.end()) {
        GridLiveContext& ctx = *it->second;
        const bool retirable = it->first != kDefaultPaneId && it->first != focusedPaneId_ && ctx.everVisible &&
                               (now - ctx.lastVisibleAt) >= g_hiddenContextGrace;
        if (!retirable || (ctx.ticketSync_ && ctx.ticketSync_->HasPendingWork())) {
            // Busy sync: postpone — the join inside ~TicketSyncService must stay instant
            // (Pillar 2: no UI-thread block). Retried next frame.
            ++it;
            continue;
        }
        LOG_INFO("AppController: retiring hidden GridLiveContext for pane '%s'", it->first.c_str());
        ctx.ticketSync_.reset(); // idle — worker join returns immediately
        // Invalidate in-flight work captured against this context (issue #1081): the husk
        // outlives retirement (graveyard below), so a worker holding a latched pointer must
        // see the generation move and drop its apply (capture-then-check).
        ctx.backendGeneration_.fetch_add(1);
        std::shared_ptr<ITrackerBackend> oldBackend =
            std::atomic_exchange(&ctx.Backend, std::shared_ptr<ITrackerBackend>());
        if (oldBackend) {
            RetireBackend(std::move(oldBackend)); // ADR-0012 graveyard (raw subobject ptrs stay valid)
        }
        {
            std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
            std::vector<CachedTicket>().swap(ctx.ActiveTickets);
            ctx.activeTicketsPublished_.reset();
            ctx.localRefreshGate_.ClearSavedRows(); // the retired pane's namespace is gone with its roster
        }
        {
            // Husk hygiene: the retired context stays alive for latched readers (graveyard
            // below), but must not retain a fully-populated field catalog — that would grow
            // unboundedly over show/hide cycles. Clear under the catalog mutex so a worker
            // that latched this context's catalog sees empty (not freed) containers; a reader
            // still holding the old field snapshot keeps it alive until it lets go.
            std::lock_guard<std::mutex> lock(ctx.fieldCatalog.availableFieldsMutex_);
            ctx.fieldCatalog.AvailableFields = std::make_shared<std::vector<TrackerField>>();
            std::vector<TrackerComponent>().swap(ctx.fieldCatalog.AvailableComponents);
            ctx.fieldCatalog.AvailableIssueTypeMeta = std::make_shared<std::vector<TrackerIssueTypeCreateMeta>>();
            std::vector<TrackerUser>().swap(ctx.fieldCatalog.AvailableUsers);
        }
        // Deliberate: retirement (unlike LRU eviction) means this pane is gone for good as far as
        // the retention sweep of THIS session is concerned, so its in-memory owned-id set is emptied.
        // While the tab exists its rows do not age out of the cache: the store remembers what it last
        // showed, and the saved `pane_owned_ids` row keeps its last non-empty set for the next launch.
        // Once the tab is closed they no longer count (ExpireOldCachedRows_), the next launch deletes
        // the saved row, and so does a new pane that gets the same id (Erase).
        // Keyed on the pane id ALONE (issue #2049): a pane whose backend was swapped mid-session
        // filed its set under the key that was live when its sync published, so keying the retire
        // on the key live NOW would leave that orphan pinning rows for the rest of the process.
        // The emptied entry is kept as a tombstone (issue #2063) so a revived pane is still
        // distinguishable from one that has never synced. No lock ordering concern: the store's
        // mutex is innermost and nothing else is taken inside it.
        ForgetPaneOwnedTicketIds(ctx.PaneId);
        // Defer-free husk: a worker may have latched a pointer to this context (it was the
        // focused context once) — keep the now-tiny object alive until ~AppController, the
        // ADR-0012 graveyard pattern applied to contexts.
        retiredContexts_.push_back(std::move(it->second));
        paneAdapters_.erase(it->first);
        it = gridContexts_.erase(it);
    }
}

std::vector<std::string> AppController::LiveCacheBackendKeys() const {
    std::vector<GridLiveContext*> contexts;
    {
        // Issue #1457 lock order: snapshot under the map mutex, release it before any per-context
        // mutex (CacheBackendKeyCopy takes backendKeyMutex_). Retired contexts stay alive in
        // retiredContexts_ until ~AppController, so a snapshotted pointer never dangles.
        std::lock_guard<std::mutex> mapLk(gridContextsMutex_);
        contexts.reserve(gridContexts_.size());
        for (std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.begin();
             it != gridContexts_.end(); ++it) {
            if (it->second) {
                contexts.push_back(it->second.get());
            }
        }
    }
    std::vector<std::string> keys;
    keys.reserve(contexts.size());
    for (std::size_t i = 0; i < contexts.size(); ++i) {
        std::string key = contexts[i]->CacheBackendKeyCopy();
        if (!key.empty() && std::find(keys.begin(), keys.end(), key) == keys.end()) {
            keys.push_back(std::move(key));
        }
    }
    return keys;
}

std::vector<std::string> AppController::CollectTicketIdsRetainedByOtherContexts(const GridLiveContext& self) const {
    return CollectTicketIdsHeld_(self.CacheBackendKeyCopy(), &self);
}

std::vector<std::string> AppController::CollectTicketIdsHeld_(const std::string& backendKey,
                                                              const GridLiveContext* except) const {
    std::vector<std::string> ids = CollectTicketIdsShown_(backendKey, except);

    // A live context's ActiveTickets is not the whole story: the hidden-pane LRU cap
    // (evictHiddenPanesOverCap_) swaps a hidden pane's rows away while its cache rows stay in
    // tickets_v2, and that pane is about to re-seed from them. The recorded owned-id set
    // survives eviction, and is dropped only when the context is genuinely retired.
    const std::vector<std::string> recorded =
        paneOwnedTicketIds_.CollectRetainedByOtherPanes(backendKey, except != nullptr ? except->PaneId : std::string());
    ids.insert(ids.end(), recorded.begin(), recorded.end());
    return ids;
}

std::vector<std::string> AppController::CollectTicketIdsShown_(const std::string& backendKey,
                                                               const GridLiveContext* except,
                                                               const std::set<std::string>& existing) const {
    std::vector<GridLiveContext*> others;
    {
        // Issue #1457 lock order: map mutex OUTERMOST, snapshot the pointers, release it BEFORE
        // taking ANY per-context mutex — including backendKeyMutex_ inside CacheBackendKeyCopy,
        // which is why the key filter happens after this scope. Retired contexts leave the map
        // with their ActiveTickets already cleared (RetireHiddenPaneContexts above), so a pane
        // retired between the snapshot and the read contributes nothing rather than dangling.
        std::lock_guard<std::mutex> mapLk(gridContextsMutex_);
        others.reserve(gridContexts_.size());
        for (std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.begin();
             it != gridContexts_.end(); ++it) {
            GridLiveContext* ctx = it->second.get();
            // The default context is filled at start-up even when no tab shows it, and then nothing refreshes it.
            const bool hasTab = (it->first != kDefaultPaneId || (ctx != nullptr && ctx->everVisible.load())) &&
                                (existing.empty() || existing.count(it->first) != 0u);
            if (ctx != nullptr && ctx != except && hasTab) {
                others.push_back(ctx);
            }
        }
    }

    std::vector<std::string> ids;
    for (std::size_t i = 0; i < others.size(); ++i) {
        GridLiveContext& ctx = *others[i];
        // Only contexts in the same cache namespace can collide: a cached row is scoped by
        // backend key, so a Plane pane's rows are invisible to a Jira pane's sweep either way.
        if (ctx.CacheBackendKeyCopy() != backendKey) {
            continue;
        }
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        ids.reserve(ids.size() + ctx.ActiveTickets.size());
        for (std::size_t t = 0; t < ctx.ActiveTickets.size(); ++t) {
            ids.push_back(ctx.ActiveTickets[t].id);
        }
    }
    return ids;
}

std::vector<std::shared_ptr<const std::vector<CachedTicket>>>
AppController::CollectActiveTicketSnapshotsAcrossContexts() const {
    std::vector<GridLiveContext*> all;
    {
        // Same issue-#1457 order as above: snapshot the pointers under the map mutex, materialise
        // each context's published snapshot (which takes its activeTicketsMutex_) after releasing.
        std::lock_guard<std::mutex> mapLk(gridContextsMutex_);
        all.reserve(gridContexts_.size());
        for (std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.begin();
             it != gridContexts_.end(); ++it) {
            if (it->second) {
                all.push_back(it->second.get());
            }
        }
    }
    std::vector<std::shared_ptr<const std::vector<CachedTicket>>> snaps;
    snaps.reserve(all.size());
    for (std::size_t i = 0; i < all.size(); ++i) {
        snaps.push_back(all[i]->ActiveTicketsSnapshot());
    }
    return snaps;
}

// The owned-id accessors forward onto the header-only store (Sync/PaneOwnedTicketIdStore.h), which owns the innermost
// mutex and carries the absent / recorded / tombstoned state machine + its unit tests. Every change the saved rows must
// follow (RP-4) runs under paneOwnedDirtyMutex_ together with its mark (the store's lock nests inside it, never the
// other way round): a restore or a persist drain sees a change and its mark as one step, so a mark can never land after
// an erase that overtook it. No ids are copied for the mark: only a set the change empties is kept, moved out of the
// store, as the pane's last non-empty set; the drain reads the rest itself, on its worker.
void AppController::SetPaneOwnedTicketIds(const std::string& backendKey, const std::string& paneId,
                                          const std::vector<std::string>& ids) {
    if (paneId.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
        std::vector<std::string> emptied;
        paneOwnedTicketIds_.Set(backendKey, paneId, ids, &emptied);
        NotePaneOwnedLiveKeyLocked_(paneId, backendKey);
        NotePaneOwnedChangedLocked_(paneId, backendKey, std::move(emptied));
    }
    PostPaneOwnedPersistDrain_();
}

void AppController::RecordPaneOwnsNothing_(const std::string& backendKey, const std::string& paneId) {
    if (paneId.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
        paneOwnedTicketIds_.Set(backendKey, paneId, std::vector<std::string>());
        NotePaneOwnedLiveKeyLocked_(paneId, backendKey);
        NotePaneOwnedDroppedLocked_(paneId, backendKey, std::vector<std::string>(), /*emptiedStore=*/true);
    }
    PostPaneOwnedPersistDrain_();
}

bool AppController::TryGetPaneOwnedTicketIds(const std::string& backendKey, const std::string& paneId,
                                             std::vector<std::string>& outIds) const {
    return paneOwnedTicketIds_.TryGet(backendKey, paneId, outIds);
}

bool AppController::AddPaneOwnedTicketId(const std::string& backendKey, const std::string& paneId,
                                         const std::string& id) {
    bool added = false;
    {
        std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
        added = paneOwnedTicketIds_.Add(backendKey, paneId, id);
        if (added) {
            NotePaneOwnedChangedLocked_(paneId, backendKey, std::vector<std::string>());
        }
    }
    if (added) {
        PostPaneOwnedPersistDrain_();
    }
    return added;
}

void AppController::DropPaneOwnedTicketIds(const std::string& backendKey, const std::string& paneId,
                                           const std::vector<std::string>& ids) {
    if (paneId.empty() || ids.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
        const bool emptied = paneOwnedTicketIds_.Drop(backendKey, paneId, ids);
        NotePaneOwnedDroppedLocked_(paneId, backendKey, ids, emptied);
    }
    PostPaneOwnedPersistDrain_();
}

// Retirement keeps the saved rows: they hold the pane's last non-empty set, which a restart restores (RP-4, Q8). The
// sets the retirement empties are kept as that last set, and the pane is marked, so a drain whose copy of the pane
// predates the retirement leaves the pane to a later drain instead of writing that older copy over them. No post here:
// the caller holds gridContextsMutex_; that drain re-posts itself, and the next mark or flush posts one too.
void AppController::ForgetPaneOwnedTicketIds(const std::string& paneId) {
    if (paneId.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
    std::map<std::string, std::vector<std::string>> emptied;
    paneOwnedTicketIds_.Forget(paneId, &emptied);
    MergeNonEmptyPaneOwnedLocked_(paneId, std::move(emptied));
    NotePaneOwnedDirtyLocked_(paneId, PaneOwnedDirtyReason::Changed);
}

void AppController::SeedNewPaneOwnedTicketIds(const std::string& paneId, const TrackerConfig& cfg,
                                              const std::string& paneKey, const std::vector<std::string>& ids) {
    if (paneId.empty() || ids.empty()) {
        return;
    }
    const std::string siteKey = smatchet::cache_keys::ResolvePaneCacheKey(cfg, paneKey);
    if (siteKey.empty()) {
        return;
    }
    SetPaneOwnedTicketIds(siteKey, paneId, ids);
}

// Pane ids are recycled, and a closed pane's context lives on for the hidden-context grace (30 s). A new pane on
// that id would start with the closed pane's rows and its sync latch: until its first answer, and for as long as
// the tracker is offline, it would show another view's issues. The context, its backend and its catalog stay (the
// new pane's first sync swaps what differs); its roster is emptied, the closed pane's session is cancelled (not
// joined), its generation moves so work captured for the closed pane is dropped when it lands, and its sync kick
// is re-armed with a new epoch, so a kick prepared for the closed pane is dropped and the new pane kicks, and
// seeds from the cache, on its first draw. UI thread.
void AppController::resetLeftoverPaneContext_(const std::string& paneId) {
    if (paneId == kDefaultPaneId) {
        return;
    }
    const std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.find(paneId);
    if (it == gridContexts_.end()) {
        return;
    }
    GridLiveContext& ctx = *it->second;
    if (ctx.ticketSync_) {
        ctx.ticketSync_->RequestCancel();
    }
    // Work captured against the closed pane (a queued row save, a catalog or probe result) checks the generation
    // when it lands and is dropped: a row the closed pane edited must not be appended to the new pane's roster or
    // recorded in its owned ids.
    ctx.backendGeneration_.fetch_add(1);
    {
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        ctx.ActiveTickets.clear();
        ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>();
        ctx.ActiveTicketsRevision.fetch_add(1);
        ctx.localRefreshGate_.ClearSavedRows();
    }
    NotifyLuaTicketDataChanged();
    ++ctx.syncKickEpoch;
    ctx.RearmFirstSync();
    ctx.resolvedOwnView.reset();
    LOG_INFO("AppController: pane '%s' reuses a closed pane's context; its rows and sync latch were reset",
             paneId.c_str());
}

// Runs for every new pane, whatever opened it, so this is also where the closed pane's leftover context goes (#2733).
// Reset first: it moves the backend generation, which drops work captured for the closed pane, and a row save past that
// check adds no id once the set is erased (Add needs a recorded set). UI thread.
void AppController::ErasePaneOwnedTicketIds(const std::string& paneId) {
    if (paneId.empty()) {
        return;
    }
    resetLeftoverPaneContext_(paneId);
    {
        // The erase and its mark are one step under the dirty lock: a restore running meanwhile either seeded the
        // recycled id before (and this erases it) or sees the mark and skips it, and a drain whose snapshot this
        // erase overtook sees the mark and leaves the pane to the next drain.
        std::lock_guard<std::mutex> lock(paneOwnedDirtyMutex_);
        paneOwnedTicketIds_.Erase(paneId);
        NotePaneOwnedDirtyLocked_(paneId, PaneOwnedDirtyReason::Erased);
    }
    PostPaneOwnedPersistDrain_();
}
