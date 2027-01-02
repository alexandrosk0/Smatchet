#pragma once

// GridLiveContext is the per-pane live engine bundle of the multi-grid foundation
// (ADR-0018, plan multi-grid-tabs Slice 1a): one grid pane's tracker backend, streaming-sync
// service, and in-memory active-ticket cache plus published snapshot, moved verbatim from
// AppController, which now owns a map from pane id to heap-owned context (one entry in
// Slice 1, so behaviour is unchanged). The struct holds atomics and a mutex, so it is
// non-movable; heap ownership keeps the Backend slot address-stable for the atomic
// load/store discipline below. The ADR-0012 retired-backend graveyard stays on AppController.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "CachedTicketTypes.h"
#include "PaneSyncKickPolicy.h" // PaneSyncFailure, PaneSyncRequestMark
#include "Sync/ChangeMonitorPaneState.h"
#include "Sync/LocalRefreshGatePure.h"
#include "TrackerFieldSchema.h"

class ITrackerBackend;
class TicketSyncService;
struct TrackerConfig;
struct ViewDefinition;
namespace smatchet {
namespace sync {
class PaneRowRule;
}
} // namespace smatchet

/// A pane's tracker client with the cache key of the site it was built for, read as one value
/// (GridLiveContext::LatchBackend). A write that is sent through `Backend` and queued under `CacheKey` can then never
/// be filed under another site.
struct LatchedBackend {
    std::shared_ptr<ITrackerBackend> Backend; ///< strong handle, alive while the caller holds it; may be null
    std::string CacheKey;
    std::uint64_t Generation = 0; ///< backendGeneration_ when latched
};

/// Per-context in-memory field-catalog block (multi-grid Slice 3, plan item 17 +
/// slice1-design § 3.1). Moved verbatim out of AppController: the block is mutex-guarded but
/// SEMANTICALLY single-backend — two live different-backend panes sharing one copy would
/// overwrite each other's catalog. Each GridLiveContext now owns its own. Member names are
/// unchanged so the AppController call sites stay greppable against their history.
struct GridContextFieldCatalog {
    /// Bumped when the field catalog changes (fetch, error clear, etc.); UI sort caches key on it.
    std::atomic<std::uint64_t> TrackerFieldCatalogRevision{0};
    /// Bumped by an explicit catalog clear (AppController::SetFieldCatalog with nothing in it), the reset
    /// a tracker switch starts with. A worker fetch latched before the clear drops its result.
    std::atomic<std::uint64_t> CatalogEpoch{0};
    /// Bumped as each AppController::RefreshFieldCatalog starts: an older refresh still in flight then
    /// drops its result, so the newest refresh decides the catalog. A catalog applied by another path
    /// (the grid's own fetch) does not supersede a refresh.
    std::atomic<std::uint64_t> RefreshSeq{0};
    /// Bumped as each pane-own catalog fetch starts (AppController::populatePaneCatalogAfterSync_, UI thread);
    /// its apply lands only while it is still the latest, so a fetch for the pane's previous view that
    /// finishes last never replaces the current view's catalog.
    std::atomic<std::uint64_t> PaneCatalogFetchSeq{0};
    /// Failed-refresh snapshot restores (SetFieldCatalog / HandleFieldCatalogError) waiting on the file read for THIS
    /// pane: drives the pane's "loading saved fields" cue (AppController::IsFieldCatalogRestoring).
    std::atomic<int> errorRestoresInFlight{0};
    /// Guards every member below (same contract as the former AppController::availableFieldsMutex_).
    mutable std::mutex availableFieldsMutex_;
    /// Copy-on-write and never null: a published catalog generation is immutable. Writers build a new
    /// vector off-lock and swap this pointer under the mutex; readers copy the pointer under it
    /// (AppController::GetAvailableFields) and iterate with no lock held, so a concurrent swap can neither
    /// free nor reallocate the vector a reader still holds.
    std::shared_ptr<const std::vector<TrackerField>> AvailableFields = std::make_shared<std::vector<TrackerField>>();
    std::vector<TrackerComponent> AvailableComponents;
    /// The issue types with their required fields. Copy-on-write and never null, like AvailableFields.
    std::shared_ptr<const std::vector<TrackerIssueTypeCreateMeta>> AvailableIssueTypeMeta =
        std::make_shared<std::vector<TrackerIssueTypeCreateMeta>>();
    /// Publishes one fetched catalog's lists. Call under availableFieldsMutex_.
    void ReplaceListsLocked(std::vector<TrackerField> fields, std::vector<TrackerComponent> components,
                            std::vector<TrackerIssueTypeCreateMeta> issueTypes) {
        AvailableFields = std::make_shared<std::vector<TrackerField>>(std::move(fields));
        AvailableComponents = std::move(components);
        AvailableIssueTypeMeta = std::make_shared<std::vector<TrackerIssueTypeCreateMeta>>(std::move(issueTypes));
    }
    /// Last-fetched user catalog (see AppController::GetAvailableUsers for semantics).
    std::vector<TrackerUser> AvailableUsers;
    std::string LastTrackerFieldCatalogError;
    /// Transport-shaped LastTrackerFieldCatalogError (N12 item 13b) — classified where the
    /// catalog fetch's TrackerError is flattened; set/cleared with the string.
    bool LastTrackerFieldCatalogErrorTransient = false;
    std::string LastTrackerFieldCatalogWarning;
    bool fieldCatalogEverLoaded_ = false;
    /// The catalog holds a saved snapshot restored after a failed fetch (Pillar 6). It serves reads like
    /// a loaded catalog, but fieldCatalogEverLoaded_ stays false so the next sync retries the live fetch.
    bool fieldCatalogRestored_ = false;
    /// Project the in-memory catalog was fetched for: set with the catalog it describes.
    std::string currentCatalogProjectKey_;
    // Per-project component options are not per-pane: ProjectComponentsCacheService keys them by
    // tracker and project, so panes on one tracker share them.

    /// Copies of the error and warning texts, taken under the mutex: a catalog worker replaces both. Any thread.
    std::string ErrorCopy() const {
        std::lock_guard<std::mutex> lock(availableFieldsMutex_);
        return LastTrackerFieldCatalogError;
    }
    std::string WarningCopy() const {
        std::lock_guard<std::mutex> lock(availableFieldsMutex_);
        return LastTrackerFieldCatalogWarning;
    }

    /// The catalog field with this id, or null when the catalog has none. The handle shares the lifetime of
    /// the generation it was found in, so the field stays readable after a writer swaps the catalog. Costs one
    /// lock and one refcount bump, never a field copy. Safe on any thread.
    std::shared_ptr<const TrackerField> FindFieldSnapshot(const std::string& fieldId) const {
        std::shared_ptr<const std::vector<TrackerField>> generation;
        {
            std::lock_guard<std::mutex> lock(availableFieldsMutex_);
            generation = AvailableFields;
        }
        if (!generation) {
            return nullptr;
        }
        for (const TrackerField& field : *generation) {
            if (field.Id == fieldId) {
                return std::shared_ptr<const TrackerField>(generation, &field);
            }
        }
        return nullptr;
    }
};

/// Per-context lazy in-memory group roster (user-info-window Slice 3, plan item 15;
/// "group roster" per Tracker CONTEXT.md — NOT "group catalog", which collides with the
/// field catalog). Mutex-guarded like GridContextFieldCatalog and per-context for the same
/// reason: rosters are backend-scoped, so two live different-backend panes must not share
/// one copy. Filled lazily by the AppController group delegators; never persisted.
class GridContextGroupRoster {
  public:
    /// The members held for `groupName` of the site `siteKey` names; false when none are. Any thread.
    bool TryGet(const std::string& siteKey, const std::string& groupName, std::vector<TrackerUser>& out) const {
        std::lock_guard<std::mutex> lock(rosterMutex_);
        if (siteKey != siteKey_) {
            return false;
        }
        const std::unordered_map<std::string, std::vector<TrackerUser>>::const_iterator hit =
            membersByGroup_.find(groupName);
        if (hit == membersByGroup_.end()) {
            return false;
        }
        out = hit->second;
        return true;
    }

    /// Keeps `members` for `groupName`. The groups of another site than `siteKey` are dropped first: a group with the
    /// same name there has other people in it (#2990). Any thread.
    void Store(const std::string& siteKey, const std::string& groupName, const std::vector<TrackerUser>& members) {
        std::lock_guard<std::mutex> lock(rosterMutex_);
        if (siteKey != siteKey_) {
            membersByGroup_.clear();
            siteKey_ = siteKey;
        }
        membersByGroup_[groupName] = members;
    }

  private:
    /// Guards the members below.
    mutable std::mutex rosterMutex_;
    std::string siteKey_; ///< the cache key of the site the members came from
    /// FetchGroupMembers results keyed by group name (active users, deduped by AccountId).
    std::unordered_map<std::string, std::vector<TrackerUser>> membersByGroup_;
};

/// Next backend-generation seed — one disjoint 2^32-wide band per context, so no two live contexts
/// can ever hold the same generation value (see GridLiveContext::backendGeneration_). Defined in
/// GridLiveContext.cpp over a function-local atomic counter (thread-safe init, C++11 onwards).
std::uint64_t NextBackendGenerationSeed();

struct GridLiveContext {
    // Ctor/dtor are out-of-line (GridLiveContext.cpp) so the sync-service member only needs
    // a forward declaration here; pulling the full TicketSyncService header into
    // AppController.h would regress the compile cost of its roughly 105 includers.
    GridLiveContext();
    ~GridLiveContext();
    GridLiveContext(const GridLiveContext&) = delete;
    GridLiveContext& operator=(const GridLiveContext&) = delete;

    /// Shared (not unique) so off-thread workers can capture a strong handle that survives
    /// a live tracker swap freeing this slot. All reads latch via atomic load, all writes go
    /// through atomic store/exchange — shared_ptr is not concurrently copy-safe. See ADR 0012.
    /// A caller that also needs the cache key takes both from LatchBackend(), and a live swap goes through
    /// InstallBackend(): two separate accesses can pair one site's client with the other site's key.
    std::shared_ptr<ITrackerBackend> Backend;

    /// Backend-generation token (issue #1081): bumped by InstallBackend (after the slot
    /// swap) and by AppController::retireExpiredHiddenContexts_. In-flight
    /// workers capture the value at work-capture time and re-check it immediately before
    /// applying results into this context — a mismatch means the backend was swapped/retired
    /// mid-flight and the stale apply is dropped (capture-then-check; cancel/await was rejected:
    /// it would block the UI thread up to an HTTP timeout, Pillar 2).
    /// SEEDED PER CONTEXT, not from 0: a focus-following GridContextDepsAdapter can capture the
    /// generation from one pane and re-resolve a different pane at apply time (focus moved
    /// mid-flight), and two zero-initialised counters would compare EQUAL and wave the stale apply
    /// through onto the wrong pane. NextBackendGenerationSeed() hands every context a disjoint
    /// 2^32-wide band, so a cross-context comparison always mismatches.
    std::atomic<std::uint64_t> backendGeneration_{NextBackendGenerationSeed()};

    /// The pane this context belongs to (`AppController::kDefaultPaneId` for the default context).
    /// Set at construction time by EnsurePaneContextLive; empty only for a context that is not in
    /// `gridContexts_` yet. Used to key the per-pane owned-ticket-id map.
    std::string PaneId;

    std::vector<CachedTicket> ActiveTickets;
    mutable std::shared_ptr<const std::vector<CachedTicket>> activeTicketsPublished_;
    std::atomic<std::uint64_t> ActiveTicketsRevision{0};
    /// Orders this pane's reads of the local cache: a refresh that started earlier never replaces the rows of one
    /// that started later and landed first. The ticket is taken before the read; the claim is made under
    /// activeTicketsMutex_ (AppController::RefreshLocalDataCheckedImpl_).
    smatchet::sync::LocalRefreshGate localRefreshGate_;
    /// Guards ActiveTickets + activeTicketsPublished_ (same contract as the old
    /// AppController::activeTicketsMutex_).
    mutable std::mutex activeTicketsMutex_;
    /// The ids the running (or last) sync session put in ActiveTickets. A refresh from the cache keeps those rows even
    /// when the recorded owned set, which only changes when a session ends, does not name them (#2987).
    /// Guarded by activeTicketsMutex_.
    std::unordered_set<std::string> syncAppliedIds_;
    /// The issues the app added to this pane since its last sync session started (a create, a queued create that was
    /// sent, an import). That session may have listed the view before they existed, so its end keeps them.
    /// Guarded by activeTicketsMutex_.
    std::unordered_set<std::string> addedDuringSync_;
    /// How many syncs have ended and recorded their issues: a read of the cache that spans one is stale.
    /// Guarded by activeTicketsMutex_.
    std::uint64_t syncRostersRecorded_ = 0;

    /// THIS context's published active-tickets snapshot, materialised on first read. Mirrors
    /// AppController::GetActiveTicketsSnapshot() but without the focused-context re-resolve, so a
    /// pane-frozen adapter answers with its OWN pane's rows. Takes activeTicketsMutex_ — never call
    /// it while already holding that mutex.
    std::shared_ptr<const std::vector<CachedTicket>> ActiveTicketsSnapshot() const {
        std::lock_guard<std::mutex> lock(activeTicketsMutex_);
        if (!activeTicketsPublished_) {
            activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ActiveTickets);
        }
        return activeTicketsPublished_;
    }

    /// Which cached rows the view the pane was last asked for may show; null until the first sync request. Written on
    /// the UI thread, read on any. Its mutex is a leaf, taken inside activeTicketsMutex_ where a roster is written.
    std::shared_ptr<const smatchet::sync::PaneRowRule> RowRule() const {
        std::lock_guard<std::mutex> lock(rowRuleMutex_);
        return rowRule_;
    }
    void SetRowRule(std::shared_ptr<const smatchet::sync::PaneRowRule> rule) {
        std::lock_guard<std::mutex> lock(rowRuleMutex_);
        rowRule_ = std::move(rule);
    }

    /// Cache/queue namespacing key (NormalizeViewsBackendKey output). Wired in Slice 1b:
    /// set from the resolved tracker type at backend init and on every backend-kind swap;
    /// every LocalCacheManager ticket call scopes its rows with it. Reads cross threads
    /// (Lua automation worker, streaming-sync worker) while the UI thread may rewrite it on
    /// a tracker swap — access ONLY via the mutex-guarded accessors below.
    std::string CacheBackendKeyCopy() const {
        std::lock_guard<std::mutex> lk(backendKeyMutex_);
        return backendKey;
    }
    void SetCacheBackendKey(const std::string& key) {
        std::lock_guard<std::mutex> lk(backendKeyMutex_);
        backendKey = key;
    }
    /// The live client and its cache key as one value: a swap on the UI thread is seen whole or not at all. Any thread.
    LatchedBackend LatchBackend() const;
    /// Publishes `backend` and the key of the site it was built for as one step, and bumps the generation. Returns the
    /// client it replaced, for the caller to retire (ADR 0012). UI thread.
    std::shared_ptr<ITrackerBackend> InstallBackend(std::shared_ptr<ITrackerBackend> backend, const std::string& key);
    /// Resolved field-catalog cache key for this context (backend, endpoint, project).
    /// Declared in Slice 1a; consumed when the catalog moves per-context in Slice 3.
    std::string catalogKey;

    /// Per-context in-memory field catalog (multi-grid Slice 3 — see struct doc above).
    GridContextFieldCatalog fieldCatalog;

    /// Per-context lazy group roster (user-info-window Slice 3 — see struct doc above).
    GridContextGroupRoster groupRoster;

    // --- Visibility lifecycle (multi-grid Slice 3, plan item 17) -----------------------
    // UI-thread-only bookkeeping driven by AppController::NotifyPaneVisible /
    // TickAllContexts: a pane that stops being drawn keeps its snapshot but no new syncs
    // are kicked for it; after the hidden-grace window its context is retired (backend to
    // the ADR-0012 graveyard) — EXCEPT the default pane's context, which is permanent
    // (offlineQueue_ holds a reference chain through its deps adapter).
    std::chrono::steady_clock::time_point lastVisibleAt{};
    /// Written on the UI thread; a worker reads it to tell a default context no tab shows (CollectTicketIdsShown_).
    std::atomic<bool> everVisible{false};
    /// Monotonic LRU recency stamp (multi-grid Slice 5a, plan item 21): assigned from
    /// AppController::paneVisibilityClock_ each frame the pane is visible (UI thread only, in
    /// EnsurePaneContextLive). Smaller == less recently visible == evicted first by the
    /// hidden-pane memory cap. A deterministic counter rather than a wall-clock so the
    /// eviction order is reproducible in tests (mirrors the ActiveTicketsRevision pattern).
    std::uint64_t lastVisibleOrder = 0;
    /// Frame index (AppController::paneFrameClock_, bumped once per TickAllContexts frame) of
    /// the last frame this pane was drawn. The hidden-pane cap classifies "visible" by frame
    /// recency (drawn this/last frame) rather than wall-clock elapsed, so a genuinely-visible
    /// non-focused pane is never misclassified as hidden under a low frame rate (vsync/power
    /// throttle) — which would evict its snapshot and flicker/re-sync a pane the user is viewing.
    std::uint64_t lastVisibleFrame = 0;
    /// One-shot latch for AppController::EnsurePaneLiveSyncStarted (UI thread only):
    /// a non-focused visible pane's first sync is kicked exactly once per context
    /// generation (a retired-then-reshown pane gets a fresh context → fresh kick).
    /// Re-armed (set back to false) by GridContextDepsAdapter::OnStreamingSyncSessionFinished
    /// when the session ends with a fetch error, so the next focus switch / visibility kick
    /// retries instead of suppressing the re-sync forever (review MEDIUM-1).
    bool initialSyncKicked = false;
    /// Failure backoff for the initial-sync kick (issue #1081 sync-storm fix). Set to
    /// now + 30 s by GridContextDepsAdapter::OnStreamingSyncSessionFinished for a failure that may pass
    /// (kRefusedSyncRetry for a refusal)
    /// alongside the latch re-arm above; AppController::EnsurePaneLiveSyncStarted bails while
    /// now < syncRetryAfter (see PaneSyncKickPolicy.h). Without it a fast-failing backend
    /// re-kicked a full sync EVERY FRAME (re-arm each failed session + per-frame kick site).
    /// UI thread only — same single-thread discipline as initialSyncKicked. Same 30 s as the
    /// lookup backoff (smatchet::offline::kLookupRetryAfterSeconds).
    std::chrono::steady_clock::time_point syncRetryAfter{};
    /// How the last finished session failed, and what the last request asked (UI thread only, same discipline). A
    /// refused pane waits kRefusedSyncRetry unless its request changes (RefusedSyncRequestChanged, #3008).
    smatchet::PaneSyncFailure lastSyncFailure = smatchet::PaneSyncFailure::None;
    smatchet::PaneSyncRequestMark lastSyncRequest;
    /// Makes the next visible frame kick the pane's sync, whatever the last one ended with (UI thread). lastSyncedJql
    /// is cleared with the latch: a stale one would suppress the re-kick for a changed query.
    void RearmFirstSync() {
        initialSyncKicked = false;
        lastSyncedJql.clear();
        syncRetryAfter = std::chrono::steady_clock::time_point();
        lastSyncFailure = smatchet::PaneSyncFailure::None;
    }
    /// Sync-kick epoch (UI thread only, same discipline as initialSyncKicked). Advanced by
    /// AppController::ResyncPanesOffActiveSite; EnsurePaneLiveSyncStarted captures it and the kick's
    /// main-thread apply drops a kick whose epoch was superseded (PaneSyncKickEpochCurrent), so a kick prepared for
    /// an earlier Jira site never lands after the newer one.
    std::uint64_t syncKickEpoch = 0;
    /// TrackerCacheBackendKey of the configuration the last sync request for this context named (UI thread only;
    /// written by AppController::noteRequestedSyncSite_ from EnsurePaneLiveSyncStarted, SyncPaneWithBackend and the
    /// focused SyncWithBackend / SyncWithBackendMode when they are given a configuration). The site-switch re-sync
    /// reads it to catch a kick, or a sync queued behind a running one, for another site before the pane's stamped key
    /// moves. Overwritten by the next request, never cleared.
    std::string lastKickSiteKey;
    /// JQL the most-recent kicked sync for this context used (UI thread only — written by
    /// the EnsurePaneLiveSyncStarted main-thread post and AppController::RecordPaneSyncKick (a focus switch, and every
    /// SyncWithCurrentView of the focused pane, a query run without saving it included),
    /// cleared by the session-end deps hook on fetch error; same single-thread discipline
    /// as initialSyncKicked). Compared against the adopted view's saved JQL on a pane focus
    /// switch: a drift (view edited after the context synced) re-kicks the sync instead of
    /// rendering stale rows (review MEDIUM-2). It names the query asked for, not the one a session
    /// ran: the change monitor polls with TicketSyncService::LastSessionConfig and falls back to this only before the
    /// first session.
    std::string lastSyncedJql;

    /// The pane's OWN ViewDefinition, resolved from ITS backend's views bucket by the
    /// first-sync worker (multi-grid Slice 4, cold-start frozen-capture hole). Published on
    /// the UI thread via the EnsurePaneLiveSyncStarted main-thread hop; read on the UI
    /// thread (same single-thread discipline as initialSyncKicked). A cross-backend pane
    /// whose view the focused ViewState bucket can't see builds its OWN columns from this
    /// instead of leaking the focused view's column set on cold start. Null until the
    /// pane's first sync resolves it. shared_ptr<const> so the type stays forward-declared
    /// here (full ViewDefinition is heavy — see ConfigManager.h).
    std::shared_ptr<const ViewDefinition> resolvedOwnView;

    /// The pane's own field-catalog fetch (AppController::populatePaneCatalogAfterSync_), for the grid's cue and its
    /// Retry. UI thread only: written by the launch and by the main-thread apply, read by the grid draw.
    struct PaneCatalogFetchState {
        /// The pane's latest catalog-fetch configuration: stored by every populate call (each sync kick, re-fetch
        /// and Retry), even when the pane's live catalog already answers it, while a fetch runs or when none could
        /// start, so it can differ from the one the running fetch uses; the apply judges a result by the
        /// configuration captured with that fetch, never by this. Retry and the apply's re-fetch run this one. Null
        /// until populate first runs for the pane. shared_ptr<const> so TrackerConfig stays forward-declared here.
        std::shared_ptr<const TrackerConfig> Config;
        /// The project that latest request is scoped to ("" = unscoped), stored with Config.
        std::string ProjectKey;
        /// Names the fetch in flight (AppController::paneCatalogFetchSeq_, unique for the process). A result whose
        /// token differs is from a superseded fetch, or from a context this pane id had before it was retired, and
        /// touches nothing here.
        std::uint64_t FetchToken = 0;
        bool InFlight = false;
        /// The scope (project, "" = unscoped), tracker site (cache key) and PaneCatalogFetchSeq of the fetch in
        /// flight. A request for the same scope and site while that fetch is still the pane's latest is a duplicate
        /// and waits for it; any other request supersedes it. Once a skip (the loaded catalog answers the view) or a
        /// newer fetch has moved the sequence, the fetch in flight will be dropped, so it is no request's answer.
        std::string InFlightProjectKey;
        std::string InFlightSiteKey;
        std::uint64_t InFlightSeq = 0;
        /// The last fetch failed with no saved copy to fall back to, or its result was owed after a backend change.
        /// Also set when the fetch failed and its saved copy did not replace the catalog the pane shows. Cleared when
        /// a fetch starts, a catalog lands, or the loaded catalog turns out to answer the pane's latest request.
        bool Failed = false;
        std::string LastError;
        /// The pane's catalog step ran before its backend existed (its first sync was held back, as during a cache
        /// recreate), so no fetch could start and the view's project could not be read with the backend's parser.
        /// The request is parked, not failed: installing the backend (GridContextDepsAdapter::SetBackend) resumes it
        /// (AppController::resumePaneCatalogFetch_), scoping it from AwaitingViewQuery, the query of the view the
        /// parked kick resolved. Cleared by any kick that finds a backend.
        bool AwaitingBackend = false;
        std::string AwaitingViewQuery;
    };
    PaneCatalogFetchState paneCatalogFetch;

    // --- Ticket-change monitor anchors (ticket-change-monitor plan, S1c-2, item 8) --------
    // UI-thread-only bookkeeping for the per-pane change probe, same single-thread discipline
    // as syncRetryAfter / lastSyncedJql above (written/read only on the UI thread by
    // AppController::TickChangeMonitors and its main-thread apply hop).
    /// Earliest steady-clock instant the next change probe may be dispatched for this pane.
    /// Stamped to now + interval at dispatch (the in-flight guard — a probe in flight keeps
    /// this in the future so the per-frame tick does not re-dispatch) and re-advanced on apply.
    /// Consulted by smatchet::ShouldPollForChanges (PaneSyncKickPolicy.h).
    std::chrono::steady_clock::time_point nextChangePollAt{};
    /// Wall-clock "changed since" anchor for the backend query. Advanced to now after each
    /// successful poll; the probe asks for issues whose salient fields changed since roughly
    /// one interval before it (window margin absorbs minute-granularity / clock skew).
    std::chrono::system_clock::time_point changeSinceAnchor{};
    /// False until the first poll establishes the silent baseline (seeds changeSinceAnchor
    /// without fetching or toasting), so enabling the monitor on an already-populated pane
    /// does not replay the whole view as "changes".
    bool changeBaselineEstablished = false;
    /// What the monitor learned about this pane between cycles (roster found incomplete, keys the tracker refuses).
    /// Cleared when the pane's next reload finishes (GridContextDepsAdapter::OnStreamingSyncSessionFinished).
    smatchet::sync::ChangeMonitorPaneState monitorState;

  private:
    /// Guarded by backendKeyMutex_ — see CacheBackendKeyCopy/SetCacheBackendKey above. InstallBackend holds the same
    /// mutex across the Backend slot swap, which is what lets LatchBackend read both as one value.
    std::string backendKey;
    mutable std::mutex backendKeyMutex_;
    std::shared_ptr<const smatchet::sync::PaneRowRule> rowRule_; ///< guarded by rowRuleMutex_
    mutable std::mutex rowRuleMutex_;

  public:
    /// Owns the streaming-sync FSM (worker thread, batch queue, supersede/cancel) and applies
    /// fetched batches to the cache. Declared LAST so it is destroyed FIRST: teardown joins
    /// the sync worker while Backend and the active-ticket state above are still alive.
    std::unique_ptr<TicketSyncService> ticketSync_;
};
