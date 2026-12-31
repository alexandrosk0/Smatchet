// Field-edit write path (SubmitFieldEditOrQueue): rules in Source/Core/src/Sync/AGENTS.md § Invariants.
#include "AppController.h"
#include "AppControllerImpl.h" // unappliedFieldEdits_
#include "LuaAutomationHost.h"
#include "CatalogOfflinePolicyPure.h"
#include "ComponentOptionsPickPure.h" // CatalogIsRowProject: the one scope comparison the catalog and the grid share
#include "GridContextFieldCatalogOps.h"
#include "Config/CacheBackendKeyPure.h" // a guarded catalog apply compares the fetch-time tracker
#include "EditMetaCacheService.h"       // editmeta delegators forward to editMeta_ (god-object decomposition Phase 1).
#include "FieldEditPipelineService.h"   // field-edit delegators forward to fieldEdit_ (decomposition Phase 2).
#include "IssueTransitionsCacheService.h" // transitions delegators forward to transitions_.
#include "ITrackerIssueMutations.h" // fan-in Phase 2: AppController.h fwd-decls it now; this TU calls Mutations() methods.
#include "LocalCacheManager.h" // direct: AppController.h now fwd-decls LocalCacheManager (fan-in Phase 1); this TU calls Cache-> methods.
#include "LookupPayloadsPure.h" // lookup_cache kinds + the user roster codec (Pillar 6).
#include "ScopeExit.h"
#include "Sync/CatalogRestorePure.h"  // which snapshot keys the startup restore tries, and when it may apply
#include "Sync/LookupFreshnessPure.h" // a restored snapshot inside its lifetime is current, not an offline stand-in
#include "Sync/PaneRowRule.h"
#include "Sync/RemoteVersionPure.h" // whether a shown row still is the tracker version a saved one was read at
#include "Sync/TrackerAccountService.h"
#include "TimeNowPure.h"
#include "Ui/AsyncLoadGatePure.h" // LaunchIntoSlot / TakeFromSlot for the single-slot startup restore
#include "LabelListCacheService.h"
#include "ProjectComponentsCacheService.h" // component delegators forward to components_.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "BackendAuditTrail.h"
#include "FieldEditAuditSource.h"
#include "ConfigManager.h"
#include "Tracker/CollaborationPreconditionPure.h" // shared, unit-tested collaboration preflight + error map
#include "Tracker/CommentBlobFormatPure.h"         // shared Comments-cell tooltip blob formatter
#include "FieldCatalogCache.h"
#include "DefaultTrackerBackendFactory.h"
#include "ITrackerActivity.h"
#include "JiraClient.h"
#include "ProjectResolver.h"
#include "Sync/TicketRosterFilterPure.h" // shared keep-set roster filter (also used by TicketSyncService)
#include "TrackerFieldPayload.h"
#include "TrackerHttpUtils.h"

#include "Logger.h"
#include "StringUtil.h"
#include "TrackerFieldSchema.h"
#include "TrackerFieldValueUtils.h"

namespace {

// IsSprintField / IsEditableTimetrackingEstimateFieldId / ErrorTextContainsHttpStatus moved into
// FieldEditPipelineService.cpp (god-object decomposition Phase 2) — their only callers were the
// field-edit pipeline methods now living in the service. IsNonEditableTimetrackingFieldId stays:
// SetFieldCatalog / HandleFieldCatalogError below still mark such fields read-only.
bool IsNonEditableTimetrackingFieldId(const std::string& fieldId) {
    return TrackerFieldValueUtils::IsNonEditableTimetrackingFieldId(fieldId);
}

// --- Field-catalog apply, written into the catalog the caller latched ---------------------------
// SetFieldCatalog applies into the focused pane's catalog; RefreshFieldCatalog applies into the
// catalog of the pane it fetched for, latched before the fetch. One implementation serves both.

// The catalog helpers below work on a catalog that is not published yet (a fetched result or a
// restored snapshot), so they take no lock: the caller publishes the finished vectors in one write
// under availableFieldsMutex_.

// Adds a synthetic read-only column unless the catalog already has one with that id.
void EnsureSyntheticField(std::vector<TrackerField>& fields, const char* id, const char* name, const char* type) {
    const auto it =
        std::find_if(fields.begin(), fields.end(), [id](const TrackerField& field) { return field.Id == id; });
    if (it != fields.end()) {
        return;
    }
    TrackerField field;
    field.Id = id;
    field.Name = name;
    field.Type = type;
    field.ReadOnly = true;
    fields.push_back(std::move(field));
}

// Jira timetracking fields the grid cannot edit are shown read-only.
void MarkNonEditableTimetrackingReadOnly(std::vector<TrackerField>& fields) {
    for (auto& field : fields) {
        if (IsNonEditableTimetrackingFieldId(field.Id)) {
            field.ReadOnly = true;
        }
    }
}

// The Jira-only fixups every applied catalog gets. Jira's legacy system `comment` field (an ADF blob
// labelled "Comment") is dropped because it duplicated the synthetic comments count column in the
// picker (#1291 follow-up). Its text still rides in each ticket's field values and shows as the
// Comments-cell tooltip, so nothing is lost. Then the synthetic read-only history column (#823) and the
// comments count column are added; the latter is typed "number" like the GitHub catalog's comments
// field, so the shared comments cell renders a count.
void EraseLegacyCommentField(std::vector<TrackerField>& fields) {
    fields.erase(
        std::remove_if(fields.begin(), fields.end(), [](const TrackerField& field) { return field.Id == "comment"; }),
        fields.end());
}
void EnsureHistoryField(std::vector<TrackerField>& fields) { EnsureSyntheticField(fields, "history", "History", ""); }
void EnsureCommentsField(std::vector<TrackerField>& fields) {
    EnsureSyntheticField(fields, "comments", "Comments", "number");
}
void AddJiraCatalogFieldFixups(std::vector<TrackerField>& fields) {
    EraseLegacyCommentField(fields);
    EnsureHistoryField(fields);
    EnsureCommentsField(fields);
}

// Every correction a Jira catalog gets before it is published, live or restored from a snapshot (snapshots are
// saved uncorrected). Plane catalogs are published as fetched.
void ApplyJiraCatalogCorrections(std::vector<TrackerField>& fields) {
    MarkNonEditableTimetrackingReadOnly(fields);
    AddJiraCatalogFieldFixups(fields);
}

// Drops a worker's catalog write once the pane it fetched for has moved on: its backend was swapped
// or the pane retired (Generation), its catalog was explicitly cleared, as a tracker switch does
// before the new backend is installed (Epoch), or a newer RefreshFieldCatalog started (RefreshSeq).
// Checked under availableFieldsMutex_ in the same critical section as the write. Each of those moves
// its counter before it writes the catalog, so a guarded write either lands first and is overwritten,
// or sees the move and is dropped. Config is the configuration the fetch ran with: it keys the
// snapshot.
struct CatalogWriteGuard {
    const std::atomic<std::uint64_t>* Generation = nullptr; ///< null: unguarded (UI-thread callers)
    std::uint64_t ExpectedGeneration = 0;
    const std::atomic<std::uint64_t>* Epoch = nullptr; ///< null: unguarded
    std::uint64_t ExpectedEpoch = 0;
    const std::atomic<std::uint64_t>* RefreshSeq = nullptr; ///< null: unguarded
    std::uint64_t ExpectedRefreshSeq = 0;
    /// The pane the catalog belongs to, latched with its backend generation and cache namespace key when the work was
    /// launched (null: not pane-latched). Checked in Holds(), so an async failure restore that lands after the pane
    /// switched tracker or site is dropped instead of writing the old tracker's snapshot into the new one's catalog.
    const GridLiveContext* Pane = nullptr;
    std::uint64_t PaneGeneration = 0;
    std::string PaneCacheKey;
    const TrackerConfig* Config = nullptr; ///< null: key the snapshot by the current configuration
    /// The project the fetch was for: it keys the snapshot and is pinned with the catalog it fetched.
    bool HasProject = false;
    std::string Project;
    bool Holds() const {
        return (Generation == nullptr || Generation->load() == ExpectedGeneration) &&
               (Epoch == nullptr || Epoch->load() == ExpectedEpoch) &&
               (RefreshSeq == nullptr || RefreshSeq->load() == ExpectedRefreshSeq) &&
               (Pane == nullptr || smatchet::sync::PaneLatchHolds(Pane->backendGeneration_.load(), PaneGeneration,
                                                                  Pane->CacheBackendKeyCopy(), PaneCacheKey));
    }
    /// A guard latched to `pane` as it is now (UI thread): the form SetFieldCatalog / HandleFieldCatalogError pass.
    static CatalogWriteGuard LatchedTo(const GridLiveContext& pane) {
        CatalogWriteGuard guard;
        guard.Pane = &pane;
        guard.PaneGeneration = pane.backendGeneration_.load();
        guard.PaneCacheKey = pane.CacheBackendKeyCopy();
        return guard;
    }
    /// Pins the project this guarded write's catalog was fetched for. Caller holds the catalog mutex.
    void PinProjectLocked(GridContextFieldCatalog& cat) const {
        if (HasProject) {
            cat.currentCatalogProjectKey_ = Project;
        }
    }
};

void LogCatalogFailureBanner(smatchet::catalogoffline::CatalogFailureBanner banner, const std::string& error,
                             const std::string& snapErr) {
    using smatchet::catalogoffline::CatalogFailureBanner;
    switch (banner) {
    case CatalogFailureBanner::WarningUsingCached:
        LOG_WARN("AppController::SetFieldCatalog transport failure (catalog preserved): %s", error.c_str());
        break;
    case CatalogFailureBanner::WarningRestoredSnapshot:
        LOG_WARN("AppController::SetFieldCatalog transport failure; loaded snapshot err=%s", snapErr.c_str());
        break;
    case CatalogFailureBanner::WarningSessionHadCatalog:
        LOG_WARN("AppController::SetFieldCatalog transport failure; no snapshot (session had catalog): %s",
                 error.c_str());
        break;
    case CatalogFailureBanner::ErrorKeepCatalog:
        LOG_ERROR("AppController::SetFieldCatalog error (catalog kept): %s", error.c_str());
        break;
    case CatalogFailureBanner::ErrorNoCatalog:
        LOG_ERROR("AppController::SetFieldCatalog error (no cache): %s", error.c_str());
        break;
    }
}

// How a catalog apply reaches the snapshot file (Pillar 2: never on the UI thread). `Queue` is the serial worker
// that writes the snapshot and, for a UI-thread caller, reads it back for a failed refresh. A UI-thread caller
// also sets `PostToUi` (a completion post, never dropped) so the restore hops back to apply itself; a caller
// that is already a worker leaves it empty and reads inline. `RestoresInFlight` is raised while a restore waits.
struct CatalogSnapshotIo {
    smatchet::SerialTaskQueue* Queue = nullptr;
    std::function<void(std::function<void()>)> PostToUi;
    std::atomic<int>* RestoresInFlight = nullptr;
};

// A snapshot read for a failed refresh, with the Jira sweep and fixups already applied.
struct ErrorRestoreSnapshot {
    bool Loaded = false;
    bool Unscoped = false; ///< the unscoped fallback loaded, not the project's own
    std::string Error;
    std::vector<TrackerField> Fields;
    std::vector<TrackerComponent> Components;
    std::vector<TrackerIssueTypeCreateMeta> IssueTypeMeta;
};

// Reads the first snapshot among `candidateKeys` (one parse of the file). File I/O: worker threads only.
ErrorRestoreSnapshot ReadSnapshotForError(const std::vector<std::string>& candidateKeys, bool catalogPlane) {
    ErrorRestoreSnapshot snap;
    std::size_t loadedIndex = 0;
    snap.Loaded = FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot(candidateKeys, snap.Fields, snap.Components,
                                                                      snap.IssueTypeMeta, snap.Error, loadedIndex);
    snap.Unscoped = snap.Loaded && loadedIndex > 0;
    if (snap.Loaded && !catalogPlane) {
        ApplyJiraCatalogCorrections(snap.Fields);
    }
    return snap;
}

// The second half of a failed refresh: the restore and the banner are decided together under the lock, on the
// catalog as it is by then (another apply may have filled it while the file was read). A guarded call that the
// pane has moved past (see CatalogWriteGuard) changes nothing: no restore and no banner.
void FinishCatalogError(GridContextFieldCatalog& cat, ErrorRestoreSnapshot snap, const std::string& error,
                        bool errorTransient, const std::string& backendKey, const CatalogWriteGuard& guard) {
    // The banner names the configured backend (Jira / Plane / GitHub / Linear), never a hard-coded one.
    // It is logged once the mutex is released.
    smatchet::catalogoffline::CatalogFailureBanner banner{};
    bool bumpRevision = true;
    {
        std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_);
        if (!guard.Holds()) {
            return; // the pane moved on; its catalog and banner are no longer this fetch's to set
        }
        const bool restored = snap.Loaded && cat.AvailableFields->empty();
        if (restored) {
            cat.AvailableFields = std::make_shared<std::vector<TrackerField>>(std::move(snap.Fields));
            cat.AvailableComponents = std::move(snap.Components);
            cat.AvailableIssueTypeMeta = std::move(snap.IssueTypeMeta);
            if (snap.Unscoped) {
                cat.currentCatalogProjectKey_.clear(); // the unscoped catalog is no project's
            } else {
                guard.PinProjectLocked(cat);
            }
            cat.fieldCatalogEverLoaded_ = true;
        }
        const bool hasLiveFields = !restored && !cat.AvailableFields->empty();
        banner = smatchet::catalogoffline::DecideCatalogFailureBanner(errorTransient, hasLiveFields, restored,
                                                                      cat.fieldCatalogEverLoaded_);
        bumpRevision =
            smatchet::catalogops::WriteCatalogFailureBannerLocked(cat, banner, backendKey, error, errorTransient);
    }
    LogCatalogFailureBanner(banner, error, snap.Error);
    if (bumpRevision) {
        cat.TrackerFieldCatalogRevision.fetch_add(1);
    }
}

// A UI-thread failure with nothing in memory: the file is read on the snapshot queue's worker (after any save
// still queued, so it sees the newest) and the restore lands on the UI thread. If the worker cannot start, the
// failure is applied with no snapshot at once; whichever of the two runs first wins.
void RestoreSnapshotForErrorAsync(GridContextFieldCatalog& cat, const CatalogSnapshotIo& io,
                                  const std::vector<std::string>& candidateKeys, bool catalogPlane,
                                  const std::string& error, bool errorTransient, const std::string& backendKey,
                                  const CatalogWriteGuard& guard) {
    GridContextFieldCatalog* const catPtr = &cat;
    const auto handled = std::make_shared<std::atomic<bool>>(false);
    // The restore finishes later, on the UI thread: the guard's Config points at the caller's configuration, which
    // is gone by then. The snapshot keys were built from it already; the deferred copy carries no pointer to it.
    CatalogWriteGuard deferredGuard = guard;
    deferredGuard.Config = nullptr;
    const auto finish = [catPtr, io, handled, error, errorTransient, backendKey,
                         deferredGuard](std::shared_ptr<ErrorRestoreSnapshot> snap) {
        if (handled->exchange(true)) {
            return;
        }
        FinishCatalogError(*catPtr, std::move(*snap), error, errorTransient, backendKey, deferredGuard);
        if (io.RestoresInFlight != nullptr) {
            io.RestoresInFlight->fetch_sub(1);
        }
    };
    if (io.RestoresInFlight != nullptr) {
        io.RestoresInFlight->fetch_add(1);
    }
    const std::string launchError = io.Queue->Post([io, candidateKeys, catalogPlane, finish]() {
        auto snap = std::make_shared<ErrorRestoreSnapshot>(ReadSnapshotForError(candidateKeys, catalogPlane));
        io.PostToUi([finish, snap]() { finish(snap); });
    });
    if (!launchError.empty()) {
        LOG_WARN("AppController::SetFieldCatalog: the saved-catalog read did not start: %s", launchError.c_str());
        finish(std::make_shared<ErrorRestoreSnapshot>());
    }
}

// Body of AppController::HandleFieldCatalogError, writing into `cat`. `fallbackCacheKey` (empty: none) is the
// unscoped snapshot to restore when the project's own one is missing, as the startup restore does; a catalog
// restored from it is pinned to no project.
void HandleFieldCatalogErrorInto(GridContextFieldCatalog& cat, const std::string& error, bool errorTransient,
                                 const std::string& catalogCacheKey, const std::string& backendKey,
                                 const CatalogWriteGuard& guard = CatalogWriteGuard(),
                                 const std::string& fallbackCacheKey = std::string(),
                                 const CatalogSnapshotIo& io = CatalogSnapshotIo()) {
    bool hasFieldsNow;
    {
        std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_);
        if (!guard.Holds()) {
            return;
        }
        hasFieldsNow = !cat.AvailableFields->empty();
    }
    // Pillar 6 (offline-first): a failed refresh never clears a catalog the user already has. When memory is
    // empty, restore the local snapshot whatever the error kind; only the banner differs.
    if (hasFieldsNow) {
        FinishCatalogError(cat, ErrorRestoreSnapshot(), error, errorTransient, backendKey, guard);
        return;
    }
    // One parse of the cache file for the project's own snapshot and the unscoped fallback.
    std::vector<std::string> candidateKeys;
    candidateKeys.push_back(catalogCacheKey);
    if (!fallbackCacheKey.empty()) {
        candidateKeys.push_back(fallbackCacheKey);
    }
    const bool catalogPlane = backendKey == "Plane";
    if (io.Queue != nullptr && io.PostToUi) {
        RestoreSnapshotForErrorAsync(cat, io, candidateKeys, catalogPlane, error, errorTransient, backendKey, guard);
        return;
    }
    if (io.Queue != nullptr) {
        io.Queue->Flush(std::chrono::seconds(5)); // a save still queued must reach the file before it is read back
    }
    FinishCatalogError(cat, ReadSnapshotForError(candidateKeys, catalogPlane), error, errorTransient, backendKey,
                       guard);
}

// Saves the raw catalog as the offline snapshot (Pillar 2: the cache file is never written on the calling
// thread). The save works on copies of this call's own vectors (never the shared catalog, which the UI thread
// may be writing) and runs on `snapshotIo`'s serial worker, so two quick applies reach the file in order; the
// sweep and fixups are re-applied on restore. With no queue it writes inline (callers that are workers).
void SaveCatalogSnapshot(smatchet::SerialTaskQueue* snapshotIo, const TrackerConfig& cfgSnap,
                         const std::string& catalogCacheKey, const std::string& projectKey,
                         const std::vector<TrackerField>& fields, const std::vector<TrackerComponent>& components,
                         const std::vector<TrackerIssueTypeCreateMeta>& issueTypeMeta) {
    const FieldCatalogCache::FieldCatalogIndexIdentity index =
        FieldCatalogCache::BuildFieldCatalogIndexIdentity(cfgSnap);
    const int maxProjects = cfgSnap.FieldCatalogCacheMaxProjects;
    const auto save = [catalogCacheKey, index, projectKey, maxProjects, fields, components, issueTypeMeta]() {
        std::string snapErr;
        if (!FieldCatalogCache::SaveFieldCatalogSnapshot(catalogCacheKey, index.backend, index.endpoint, projectKey,
                                                         maxProjects, fields, components, issueTypeMeta, snapErr)) {
            LOG_WARN("AppController::SetFieldCatalog: snapshot save failed: %s", snapErr.c_str());
        }
    };
    if (snapshotIo == nullptr) {
        save();
        return;
    }
    const std::string launchError = snapshotIo->Post(save);
    if (!launchError.empty()) {
        LOG_WARN("AppController::SetFieldCatalog: snapshot save did not start (it stays queued): %s",
                 launchError.c_str());
    }
}

// Body of AppController::SetFieldCatalog, writing into `cat`. True when a catalog was applied (the
// caller then raises the tracker-reachable notice); false when `error` was handled instead.
bool ApplyFieldCatalogInto(GridContextFieldCatalog& cat, std::vector<TrackerField> fields,
                           std::vector<TrackerComponent> components,
                           std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta, const std::string& error,
                           bool errorTransient, const CatalogWriteGuard& guard = CatalogWriteGuard(),
                           const CatalogSnapshotIo& io = CatalogSnapshotIo()) {
    // A guarded apply keys its snapshot by the configuration and project the fetch ran with, never by
    // whatever is configured or pinned when it lands.
    const TrackerConfig cfgSnap = guard.Config != nullptr ? *guard.Config : ConfigManager::Load();
    const std::string backendKey = ConfigManager::NormalizeViewsBackendKey(cfgSnap.TrackerType);
    const bool catalogPlane = backendKey == "Plane";
    // An unguarded apply (SetFieldCatalog) takes the project of the catalog in memory: it keys the snapshot
    // and is pinned with the catalog. Read under the lock: other threads write it.
    CatalogWriteGuard scoped = guard;
    if (!scoped.HasProject) {
        std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_);
        scoped.HasProject = true;
        scoped.Project = cat.currentCatalogProjectKey_;
    }
    const std::string& projectKeyForCache = scoped.Project;
    const std::string catalogCacheKey = FieldCatalogCache::BuildFieldCatalogCacheKey(cfgSnap, projectKeyForCache);
    (void)catalogPlane;

    if (!error.empty()) {
        const std::string fallbackCacheKey = projectKeyForCache.empty()
                                                 ? std::string()
                                                 : FieldCatalogCache::BuildFieldCatalogCacheKey(cfgSnap, std::string());
        HandleFieldCatalogErrorInto(cat, error, errorTransient, catalogCacheKey, backendKey, scoped, fallbackCacheKey,
                                    io);
        return false;
    }

    if (!scoped.Holds()) {
        return false; // already superseded: skip the snapshot write too
    }
    SaveCatalogSnapshot(io.Queue, cfgSnap, catalogCacheKey, projectKeyForCache, fields, components, issueTypeMeta);
    if (!catalogPlane) {
        ApplyJiraCatalogCorrections(fields);
    }
    {
        std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_);
        if (!scoped.Holds()) {
            return false;
        }
        cat.AvailableFields = std::make_shared<std::vector<TrackerField>>(std::move(fields));
        cat.AvailableComponents = std::move(components);
        cat.AvailableIssueTypeMeta = std::move(issueTypeMeta);
        scoped.PinProjectLocked(cat);
        cat.LastTrackerFieldCatalogError.clear();
        cat.LastTrackerFieldCatalogErrorTransient = false;
        cat.LastTrackerFieldCatalogWarning.clear();
        cat.fieldCatalogEverLoaded_ = true;
    }
    cat.TrackerFieldCatalogRevision.fetch_add(1);
    return true;
}

// The configuration a catalog fetch for the pane keyed `paneKey` runs with, in `out`; false when the
// pane cannot take it. A configuration naming another tracker kind than the pane runs comes from a
// backend override (SMATCHET_BACKEND_TYPE, a fixture backend) or a switch whose backend swap is still
// pending (a deferred Save & Sync). An unscoped fetch then runs for the tracker the pane runs. A
// project-scoped one names a project of the configured tracker, which the pane's backend cannot
// answer, so it does not run. A pane keyed by a site (not just a bare kind) only takes a fetch for
// that same site, or one site's catalog would land in another's pane and snapshot.
bool ResolvePaneFetchConfig(const std::string& paneKey, const TrackerConfig& cfg, const std::string& projectKey,
                            TrackerConfig& out) {
    out = cfg;
    if (paneKey.empty()) {
        return true;
    }
    const std::string paneKind = smatchet::cache_keys::CacheBackendKeyKind(paneKey);
    if (paneKind != smatchet::cache_keys::CacheBackendKeyKind(smatchet::cache_keys::TrackerCacheBackendKey(cfg))) {
        if (!projectKey.empty()) {
            return false;
        }
        out.TrackerType = paneKind;
    }
    return paneKey == paneKind || smatchet::cache_keys::TrackerCacheBackendKey(out) == paneKey;
}

} // namespace

namespace {

// The rows the running (or last) sync put in the grid that `latest`, a read of the ids the sync BEFORE it recorded,
// does not hold: moved over, so replacing the grid with `latest` does not drop them (#2987). `afterSwap`: `latest` is
// the first read after a change of site, which took every row of the old one out. What `active` holds then belongs to
// the new site and stays, and the sync's rows also replace the copies `latest` holds. `active` is about to be
// replaced. Call under the roster's lock.
void KeepSyncAppliedRows(std::vector<CachedTicket>& active, const std::unordered_set<std::string>& syncApplied,
                         bool afterSwap, std::vector<CachedTicket>& latest) {
    if (active.empty() || (syncApplied.empty() && !afterSwap)) {
        return;
    }
    std::unordered_map<std::string, std::size_t> held;
    held.reserve(latest.size());
    for (std::size_t i = 0; i < latest.size(); ++i) {
        held.emplace(latest[i].id, i);
    }
    for (CachedTicket& row : active) {
        const auto at = held.find(row.id);
        const bool fromSync = syncApplied.count(row.id) != 0;
        if (at == held.end() ? !(fromSync || afterSwap) : !(fromSync && afterSwap)) {
            continue;
        }
        const std::string id = row.id;
        if (at == held.end()) {
            latest.push_back(std::move(row));
        } else {
            latest[at->second] = std::move(row);
        }
        row.id = id; // the caller still reads the shown order from `active`
    }
}

} // namespace

void AppController::RefreshLocalData() { RefreshLocalDataCheckedImpl_(focusedContext(), nullptr); }

void AppController::RefreshLocalDataAsync() {
    // UI thread: resolve the focused context and latch its generation here; the full-table SQLite
    // read then runs on a worker (Pillar 2). A retired context stays valid as a husk until ~AppController.
    LaunchPaneReread_(focusedContext());
}

bool AppController::RefreshLocalDataCheckedImpl_(GridLiveContext& ctx, const std::uint64_t* capturedBackendGeneration,
                                                 const std::string& savedId, const std::uint64_t* rostersBeforeRead) {
    // Latched once: worker callers (offline replay, UpdateTicket's queued saves) must not race the UI
    // thread's atomic_store in StartRecreateLocalCacheDatabase.
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (cache) {
        // The ticket orders this refresh against the others in flight for the pane (taken before the read starts).
        const std::uint64_t refreshTicket = ctx.localRefreshGate_.Begin();
        if (localDataRefreshCounterForTest_) {
            localDataRefreshCounterForTest_->fetch_add(1, std::memory_order_relaxed);
        }
        // After the ticket: the request for another view, which changes the rule, starts a refresh of its own.
        const std::shared_ptr<const smatchet::sync::PaneRowRule> rule = paneRowRule_(ctx);
        // The cache read stays OUTSIDE activeTicketsMutex_ (SQLite I/O under the tickets mutex would block the
        // UI-thread readers, Pillar 2); the generation re-check below is therefore the authoritative gate, taken
        // immediately before the swap-in.
        const std::string cacheKey = ctx.CacheBackendKeyCopy();
        const std::string admitId = rule->Admits(savedId, cacheKey) ? savedId : std::string();
        if (!IsOnUiThread()) {
            // The blocking gate (RP-4): the owned id sets saved before the restart are in the store before the read
            // below decides between the pane's own ids and the whole namespace. A worker only: it may read SQLite.
            EnsurePaneOwnedIdsRestored_();
        }
        // The namespace is shared by every pane (ADR-0018 decision 4), so a pane reads only the ids its own sync
        // recorded (and `admitId`, the row its caller just saved); a pane WITHOUT a recorded set starts from
        // what the other panes of its site hold, or from the whole namespace when none has a set (a cold start). A
        // recorded but EMPTY set is the retirement tombstone of a pane the user came back to (issue #2063): it shows
        // what it held when it was retired (#2980) until its own sync lands, never another pane's rows. A pane without
        // a set also keeps the rows it shows: a row saved before its first answer is recorded nowhere.
        std::vector<std::string> shownWithoutSet;
        if (!paneOwnedTicketIds_.HasSet(cacheKey, ctx.PaneId)) {
            std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
            shownWithoutSet.reserve(ctx.ActiveTickets.size());
            for (const CachedTicket& row : ctx.ActiveTickets) {
                shownWithoutSet.push_back(row.id);
            }
        }
        PaneRosterReadResult read =
            ReadPaneRosterFromCache_(*cache, cacheKey, ctx.PaneId, admitId, *rule, shownWithoutSet);
        std::vector<CachedTicket> latestTickets = std::move(read.Rows);
        const bool hasOwned = read.HadOwnedSet;
        if (rostersBeforeRead != nullptr && paneRereadForTest_) {
            paneRereadForTest_(ctx.PaneId);
        }
        {
            std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
            // Capture-then-check (issue #1081): the caller latched ctx's backend generation
            // at work-capture time; if the backend was swapped/retired since — including
            // DURING the cache read above — this wholesale replace would push the
            // OLD backend's rows into the NEW backend's just-cleared grid. Re-checked under
            // ctx.activeTicketsMutex_ (the SAME context the caller captured from) so the
            // decision is ordered against the swap path's locked clear+publish.
            if (capturedBackendGeneration != nullptr && ctx.backendGeneration_.load() != *capturedBackendGeneration) {
                LOG_INFO("AppController::RefreshLocalData skipped — backend generation moved since capture "
                         "(issue #1081): key='%s' captured=%llu current=%llu",
                         cacheKey.c_str(), static_cast<unsigned long long>(*capturedBackendGeneration),
                         static_cast<unsigned long long>(ctx.backendGeneration_.load()));
                return true;
            }
            if (rostersBeforeRead != nullptr && ctx.syncRostersRecorded_ != *rostersBeforeRead) {
                return false; // a sync ended meanwhile: this read may hold rows that sync removed
            }
            const std::shared_ptr<const smatchet::sync::PaneRowRule> asked = ctx.RowRule(); // may have changed since
            const smatchet::sync::PaneRowRule& current = asked ? *asked : *rule;
            if (ctx.localRefreshGate_.ClaimWholesale(refreshTicket)) {
                // A row saved after this read started is newer than the copy the read holds: put it back on top.
                const bool overlaid = ctx.localRefreshGate_.OverlayNewerSavedRows(
                    latestTickets, refreshTicket, ctx.backendGeneration_.load(), cacheKey);
                KeepSyncAppliedRows(ctx.ActiveTickets, ctx.syncAppliedIds_, rostersBeforeRead != nullptr,
                                    latestTickets);
                current.Filter(latestTickets, cacheKey); // also what the two lines above put back
                // A sync may have filled the pane while this read ran, in the tracker's order: keep the shown order.
                smatchet::OrderTicketsLikeRoster(latestTickets, ctx.ActiveTickets);
                LOG_TRACE("cache.rows: refresh of pane '%s' applied: ticket=%llu rows=%zu owned_set=%d overlay=%d",
                          ctx.PaneId.c_str(), static_cast<unsigned long long>(refreshTicket), latestTickets.size(),
                          hasOwned ? 1 : 0, overlaid ? 1 : 0);
                ctx.ActiveTickets = std::move(latestTickets);
                ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx.ActiveTickets);
                ctx.ActiveTicketsRevision.fetch_add(1); // in the lock: the apply drain's id map trusts the pair
            } else {
                // A refresh that started after this one has landed already, and its read is the newer: this one
                // only owes the pane the row its caller just saved.
                current.Filter(latestTickets, cacheKey);
                if (smatchet::sync::AdmitRowIfMissing(ctx.ActiveTickets, latestTickets, admitId)) {
                    ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx.ActiveTickets);
                    ctx.ActiveTicketsRevision.fetch_add(1);
                }
                LOG_DEBUG("AppController::RefreshLocalData superseded by a newer refresh on pane '%s'",
                          ctx.PaneId.c_str());
            }
        }
        // The admitted row now belongs to this pane for good — record it, or the NEXT refresh
        // (which re-reads the recorded set) would filter the freshly-saved ticket back out.
        // Appended ATOMICALLY (issue #2050): this method is worker-invoked, so writing back the
        // `owned` copy snapshotted before the cache read above would silently revert a
        // PublishOwnedTicketIds that landed in that window — dropping the freshly-synced rows
        // from the grid AND letting them age out. AddPaneOwnedTicketId
        // re-reads the entry under the store's lock and appends, so both writes survive.
        // A pane whose view names its issues reads those by name, and its recorded set can be an earlier view's.
        if (!admitId.empty() && hasOwned && !rule->Restricts()) {
            AddPaneOwnedTicketId(cacheKey, ctx.PaneId, admitId);
        }
        PruneEditMetaCacheToActiveTickets();
        // Lua window dirty-bump on ticket data change; the other sites are UpdateTicket's in-memory patch
        // (PatchActiveTicketInPlace_) and the saved row's apply (ApplySavedRowToPane_). Stub build turns this into
        // a no-op.
        NotifyLuaTicketDataChanged();
    }
    return true;
}

void AppController::UpdateTicket(const CachedTicket& ticket) {
    GridLiveContext& ctx = focusedContext();
    UpdateTicketInContext_(ctx, ctx.backendGeneration_.load(), ticket);
}

void AppController::UpdateTicketInContext_(GridLiveContext& ctx, std::uint64_t capturedGeneration,
                                           const CachedTicket& ticket, bool userEdit, bool queued) {
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (!cache) {
        return;
    }
    // Latch key + generation TOGETHER (issue #1081): reading the key here and re-reading it inside the
    // refresh raced a backend swap — the save landed under the OLD key while the refresh read the NEW key
    // (proven TOCTOU: a Jira row contaminating the GitHub namespace). A swap after this check is benign:
    // the write still lands under the CAPTURED key, which is where the row belongs, and the checked
    // patch and refresh drop their grid replace.
    const std::string capturedKey = ctx.CacheBackendKeyCopy();
    if (ctx.backendGeneration_.load() != capturedGeneration) {
        // WARN, not INFO: callers reach UpdateTicket after the backend mutation already succeeded
        // upstream — dropping the local save leaves a stale row until the old backend's next sync.
        LOG_WARN("AppController::UpdateTicket skipped — backend swapped during key latch (issue #1081): "
                 "key='%s' ticket='%s' generation=%llu",
                 capturedKey.c_str(), ticket.id.c_str(), static_cast<unsigned long long>(capturedGeneration));
        return;
    }
    // Pillar 2: callers run on the UI thread, so the grid shows the change now and the SQLite write plus
    // the in-memory apply of the saved row run on a worker, in call order (two quick edits of one ticket never
    // land reversed).
    const std::uint64_t edit =
        PatchActiveTicketInPlace_(ctx, capturedGeneration, capturedKey, ticket, userEdit, queued);
    // A context is never freed while the app runs (retired ones become husks), and the queued cache is
    // held weakly so a queued save never keeps a replaced database file open.
    GridLiveContext* const ctxPtr = &ctx;
    const std::weak_ptr<LocalCacheManager> queuedCache = cache;
    const std::string launchError =
        ticketSaves_.Post([this, ctxPtr, capturedGeneration, capturedKey, ticket, queuedCache, edit, userEdit]() {
            SaveTicketThenRefresh_(*ctxPtr, capturedGeneration, capturedKey, ticket, queuedCache, edit, userEdit);
            // Also when the save failed or was dropped: a refresh from here on shows what the cache holds.
            std::lock_guard<std::mutex> lock(ctxPtr->activeTicketsMutex_);
            ctxPtr->localRefreshGate_.SettleEdit(edit);
        });
    if (!launchError.empty()) {
        // The save stays queued and runs with the next one; the grid already shows the change.
        LOG_ERROR("AppController::UpdateTicket could not start the cache write worker ticket='%s' err=%s",
                  ticket.id.c_str(), launchError.c_str());
    }
}

std::uint64_t AppController::PatchActiveTicketInPlace_(GridLiveContext& ctx, std::uint64_t capturedGeneration,
                                                       const std::string& capturedKey, const CachedTicket& ticket,
                                                       bool userEdit, bool queued) {
    std::uint64_t edit = 0;
    {
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        if (ctx.backendGeneration_.load() != capturedGeneration) {
            return edit;
        }
        edit = ctx.localRefreshGate_.RecordEditedRow(capturedGeneration, capturedKey, ticket, userEdit);
        const auto it = std::find_if(ctx.ActiveTickets.begin(), ctx.ActiveTickets.end(),
                                     [&ticket](const CachedTicket& row) { return row.id == ticket.id; });
        if (it == ctx.ActiveTickets.end()) {
            return edit; // not shown in this pane (any more): the queued refresh admits it if it belongs here
        }
        if (queued) {
            ctx.localRefreshGate_.NoteQueuedEdit(*it, ticket);
        } else if (userEdit) {
            ctx.localRefreshGate_.NoteSavedEdit(*it, ticket, std::chrono::steady_clock::now());
        }
        *it = ticket;
        ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx.ActiveTickets);
    }
    ctx.ActiveTicketsRevision.fetch_add(1);
    NotifyLuaTicketDataChanged();
    return edit;
}

void AppController::SaveTicketThenRefresh_(GridLiveContext& ctx, std::uint64_t capturedGeneration,
                                           const std::string& capturedKey, const CachedTicket& ticket,
                                           const std::weak_ptr<LocalCacheManager>& queuedCache, std::uint64_t edit,
                                           bool userEdit) {
    const std::shared_ptr<LocalCacheManager> cache = queuedCache.lock();
    if (!cache || cache != std::atomic_load(&Cache)) {
        // The database was recreated since: it resyncs from the tracker, and this row with it.
        LOG_INFO("AppController::UpdateTicket dropped a queued cache write — the local cache was replaced "
                 "ticket='%s'",
                 ticket.id.c_str());
        return;
    }
    // A SQLite write can throw — most plausibly BUSY once RunWriteTxnWithBusyRetry's deadline is spent.
    // Report it and keep the row as the grid shows it; the offline queue and the next sync already
    // expect a stale cache row. (Log-only: this domain TU cannot reach the grid's error state, which
    // lives in Ui/.)
    try {
        // The edit does not change which tracker version the row stands for: keep its sync meta, or the next
        // delta sync would refetch a ticket it already holds.
        cache->SaveTicketKeepingSyncMeta(capturedKey, ticket, /*keepOtherVersion=*/!userEdit);
    } catch (const std::exception& ex) {
        LOG_ERROR("AppController::UpdateTicket local cache write failed key='%s' ticket='%s' err=%s",
                  capturedKey.c_str(), ticket.id.c_str(), ex.what());
        return;
    }
    if (shuttingDown_.load()) {
        // The tail flush at quit runs a stranded save here: the row is stored; nothing is left to show it.
        return;
    }
    // Apply the saved row to the pane in memory: no namespace re-read, and a read already in flight cannot put the
    // older row back (the refresh gate's overlay).
    try {
        ApplySavedRowToPane_(ctx, capturedGeneration, capturedKey, ticket, edit, /*onlyIfShown=*/false, userEdit);
    } catch (const std::exception& ex) {
        // The grid keeps its patched row; the next refresh re-reads the cache.
        LOG_ERROR("AppController::UpdateTicket could not apply the saved row key='%s' ticket='%s' err=%s",
                  capturedKey.c_str(), ticket.id.c_str(), ex.what());
    }
}

void AppController::ApplySavedRowToPane_(GridLiveContext& ctx, std::uint64_t capturedGeneration,
                                         const std::string& capturedKey, const CachedTicket& ticket, std::uint64_t edit,
                                         bool onlyIfShown, bool userEdit) {
    if (localDataRefreshCounterForTest_) {
        localDataRefreshCounterForTest_->fetch_add(1, std::memory_order_relaxed);
    }
    std::shared_ptr<const smatchet::sync::PaneRowRule> rule = paneRowRule_(ctx);
    bool appended = false;
    {
        std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
        if (const std::shared_ptr<const smatchet::sync::PaneRowRule> asked = ctx.RowRule()) {
            rule = asked; // it may have changed since
        }
        if (ctx.backendGeneration_.load() != capturedGeneration) {
            LOG_TRACE("cache.rows: saved row '%s' not applied to pane '%s': generation %llu moved to %llu",
                      ticket.id.c_str(), ctx.PaneId.c_str(), static_cast<unsigned long long>(capturedGeneration),
                      static_cast<unsigned long long>(ctx.backendGeneration_.load()));
            return; // the pane switched tracker or was retired since the save was queued
        }
        // A tracker swap bumps the generation first and sets the new cache key a moment later, so a save latched in
        // between holds the new generation with the old site's key: its row must not enter the new roster. (The key
        // mutex is a leaf lock.)
        if (ctx.CacheBackendKeyCopy() != capturedKey) {
            LOG_TRACE("cache.rows: saved row '%s' not applied to pane '%s': the cache key changed from '%s'",
                      ticket.id.c_str(), ctx.PaneId.c_str(), capturedKey.c_str());
            return;
        }
        const auto it = std::find_if(ctx.ActiveTickets.begin(), ctx.ActiveTickets.end(),
                                     [&ticket](const CachedTicket& row) { return row.id == ticket.id; });
        if (it == ctx.ActiveTickets.end() && (onlyIfShown || !rule->Admits(ticket.id, capturedKey))) {
            return;
        }
        if (!userEdit && (it == ctx.ActiveTickets.end() ||
                          !smatchet::sync::IsSameRemoteVersion(it->GetFieldValueRef("updated"),
                                                               ticket.GetFieldValueRef("updated")))) {
            LOG_DEBUG(
                "cache.rows: row '%s' with its comments not shown in pane '%s': a sync removed the row or brought "
                "another version while its save waited",
                ticket.id.c_str(), ctx.PaneId.c_str());
            return;
        }
        if (ctx.localRefreshGate_.IsNewestEdit(edit, ticket.id)) {
            // Taken inside the roster lock, after the save committed: a wholesale read that started earlier holds an
            // older copy of this row and is overlaid with it when it lands.
            const std::uint64_t ticketNo = ctx.localRefreshGate_.Begin();
            if (it != ctx.ActiveTickets.end()) {
                *it = ticket;
            } else {
                ctx.ActiveTickets.push_back(ticket);
                appended = true;
            }
            ctx.activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(ctx.ActiveTickets);
            ctx.ActiveTicketsRevision.fetch_add(1); // in the lock: the apply drain's id map trusts the pair
            ctx.localRefreshGate_.RecordSavedRow(ticketNo, capturedGeneration, capturedKey, ticket);
            LOG_TRACE("cache.rows: saved row '%s' applied to pane '%s' (%s, ticket=%llu)", ticket.id.c_str(),
                      ctx.PaneId.c_str(), appended ? "appended" : "replaced",
                      static_cast<unsigned long long>(ticketNo));
        } else {
            // The grid already shows a later edit of this ticket, whose own save follows: this older row must not
            // take its place, not even for the moment until then (#3294).
            LOG_TRACE("cache.rows: saved row '%s' not shown in pane '%s': a later edit is on screen", ticket.id.c_str(),
                      ctx.PaneId.c_str());
        }
    }
    if (onlyIfShown) {
        NotifyLuaTicketDataChanged(); // which ids the pane owns is the sync's to say
        return;
    }
    // The row belongs to this pane for good: record it, or the next refresh (which reads the recorded ids) would
    // leave it out. A no-op on a pane with no recorded set yet, whose refresh keeps the rows it shows. Appended
    // atomically (issue #2050) so a PublishOwnedTicketIds that lands meanwhile is extended, never clobbered.
    if (!rule->Restricts()) {
        AddPaneOwnedTicketId(capturedKey, ctx.PaneId, ticket.id);
    }
    if (appended) {
        // A replaced row was announced by PatchActiveTicketInPlace_; a newly shown one was not.
        PruneEditMetaCacheToActiveTickets();
        NotifyLuaTicketDataChanged();
    }
}

std::uint64_t AppController::MarkUserEditsForTest() { return focusedContext().localRefreshGate_.Begin(); }

bool AppController::UserEditedSinceForTest(const std::string& id, std::uint64_t mark) {
    GridLiveContext& ctx = focusedContext();
    std::lock_guard<std::mutex> lock(ctx.activeTicketsMutex_);
    return ctx.localRefreshGate_.EditedSince(id, mark);
}

void AppController::ResaveShownRows_(GridLiveContext& ctx, const std::vector<std::string>& ids) {
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (!cache || ids.empty()) {
        return;
    }
    const std::uint64_t generation = ctx.backendGeneration_.load();
    const std::string key = ctx.CacheBackendKeyCopy();
    GridLiveContext* const ctxPtr = &ctx; // never freed while the app runs (retired contexts become husks)
    const std::weak_ptr<LocalCacheManager> queuedCache = cache;
    const std::string launchError = ticketSaves_.Post([this, ctxPtr, generation, key, ids, queuedCache]() {
        const std::shared_ptr<LocalCacheManager> target = queuedCache.lock();
        if (!target || target != std::atomic_load(&Cache)) {
            return; // the database was recreated since: it resyncs from the tracker
        }
        std::vector<CachedTicket> rows;
        {
            std::lock_guard<std::mutex> lock(ctxPtr->activeTicketsMutex_);
            if (ctxPtr->backendGeneration_.load() != generation || ctxPtr->CacheBackendKeyCopy() != key) {
                return; // the pane switched tracker: its rows are another site's now
            }
            const std::unordered_set<std::string> wanted(ids.begin(), ids.end());
            std::copy_if(ctxPtr->ActiveTickets.begin(), ctxPtr->ActiveTickets.end(), std::back_inserter(rows),
                         [&wanted](const CachedTicket& row) { return wanted.count(row.id) != 0; });
        }
        try {
            target->SaveTickets(key, rows); // without a version: the next delta sync fetches them again
        } catch (const std::exception& ex) {
            LOG_ERROR("AppController::ResaveShownRows_ cache write failed key='%s' rows=%zu err=%s", key.c_str(),
                      rows.size(), ex.what());
        }
    });
    if (!launchError.empty()) {
        // It stays queued and runs with the next save.
        LOG_ERROR("AppController::ResaveShownRows_ could not start the cache write worker: %s", launchError.c_str());
    }
}

AppController::PaneRosterReadResult AppController::ReadPaneRosterFromCache_(
    LocalCacheManager& cache, const std::string& cacheKey, const std::string& paneId, const std::string& admitId,
    const smatchet::sync::PaneRowRule& rule, const std::vector<std::string>& shownWithoutSet) const {
    PaneRosterReadResult result;
    std::vector<std::string> owned;
    result.HadOwnedSet = paneOwnedTicketIds_.TryGetForDisplay(cacheKey, paneId, owned);
    if (rule.Restricts()) {
        std::vector<std::string> ids = rule.IdsToRead(cacheKey);
        // The recorded ids have the tracker's own spelling, which can differ from the query's in case.
        std::copy_if(owned.begin(), owned.end(), std::back_inserter(ids),
                     [&rule, &cacheKey](const std::string& id) { return rule.Admits(id, cacheKey); });
        if (!ids.empty()) {
            result.Rows = cache.GetTicketsByIds(cacheKey, ids);
        }
        LOG_TRACE("cache.rows: roster read of pane '%s' key '%s': mode=named rows=%zu", paneId.c_str(),
                  cacheKey.c_str(), result.Rows.size());
        return result;
    }
    // A pane that never synced starts from what the panes of its site hold, not from every cached row: the cache keeps
    // rows no view returns any more for 30 days (#3169), and those are nobody's results.
    const bool hasSeed = result.HadOwnedSet || paneOwnedTicketIds_.CollectHeldByAnyPane(cacheKey, owned);
    if (!result.HadOwnedSet && hasSeed) {
        owned.insert(owned.end(), shownWithoutSet.begin(), shownWithoutSet.end());
    }
    const smatchet::PaneRosterRead mode = smatchet::DecidePaneRosterRead(hasSeed, owned.empty(), !admitId.empty());
    LOG_TRACE("cache.rows: roster read of pane '%s' key '%s': mode=%s owned=%zu admit=%d", paneId.c_str(),
              cacheKey.c_str(),
              mode == smatchet::PaneRosterRead::WholeNamespace
                  ? "whole-namespace"
                  : (mode == smatchet::PaneRosterRead::OwnedIds ? "owned-ids" : "nothing"),
              owned.size(), admitId.empty() ? 0 : 1);
    switch (mode) {
    case smatchet::PaneRosterRead::WholeNamespace:
        result.Rows = cache.GetAllTickets(cacheKey);
        // Until the first sync after a Linear workspace became known, its rows are saved under the older key only.
        smatchet::sync::AddProvenLinearRows(cache, ConfigManager::Load(), cacheKey, result.Rows);
        break;
    case smatchet::PaneRosterRead::OwnedIds:
        if (!admitId.empty()) {
            owned.push_back(admitId); // GetTicketsByIds reads a repeated id once
        }
        result.Rows = cache.GetTicketsByIds(cacheKey, owned); // in the order of `owned`: the tracker's listing
        break;
    case smatchet::PaneRosterRead::Nothing:
        break;
    }
    return result;
}

GridLiveContext* AppController::liveContextForTarget_(const PendingActionTarget& target) const {
    if (target.PaneId.empty()) {
        return nullptr;
    }
    GridLiveContext* const ctx = FindPaneContext_(target.PaneId);
    if (ctx == nullptr || ctx->backendGeneration_.load() != target.BackendGeneration) {
        return nullptr;
    }
    return ctx;
}

std::shared_ptr<const std::vector<CachedTicket>>
AppController::TicketsSnapshotForTarget_(const PendingActionTarget& target) const {
    const GridLiveContext* ctx = liveContextForTarget_(target);
    return ctx != nullptr ? ctx->ActiveTicketsSnapshot() : nullptr;
}

void AppController::UpdateTicketForTarget_(const PendingActionTarget& target, const CachedTicket& ticket, bool queued) {
    GridLiveContext* ctx = liveContextForTarget_(target);
    if (ctx == nullptr) {
        LOG_INFO("AppController::UpdateTicketForTarget_ pane '%s' was closed or switched tracker; ticket='%s' not "
                 "saved locally",
                 target.PaneId.c_str(), ticket.id.c_str());
        return;
    }
    UpdateTicketInContext_(*ctx, target.BackendGeneration, ticket, /*userEdit=*/true, queued);
}

void AppController::ShowSavedTicketsInPane_(const PendingActionTarget& target, const std::vector<std::string>& ids) {
    GridLiveContext* const ctx = liveContextForTarget_(target);
    if (ctx == nullptr || ctx->CacheBackendKeyCopy() != target.BackendKey) {
        LOG_INFO("AppController::ShowSavedTicketsInPane_ pane '%s' was closed or switched tracker; %zu saved row(s) "
                 "stay in the cache",
                 target.PaneId.c_str(), ids.size());
        return;
    }
    if (!IsOnUiThread()) {
        // Before the ids join it: a set restored afterwards would replace them (RP-4).
        EnsurePaneOwnedIdsRestored_();
    }
    const bool namesItsIssues = paneRowRule_(*ctx)->Restricts(); // it shows none but its own, and records none here
    if (!namesItsIssues) {
        // Before they are recorded below: a sync that ends in between replaces the recorded ids, and names these again.
        std::lock_guard<std::mutex> lock(ctx->activeTicketsMutex_);
        if (ctx->backendGeneration_.load() == target.BackendGeneration) {
            ctx->addedDuringSync_.insert(ids.begin(), ids.end());
        }
    }
    for (const std::string& id : ids) {
        if (!id.empty() && !namesItsIssues) {
            AddPaneOwnedTicketId(target.BackendKey, ctx->PaneId, id);
        }
    }
    const std::shared_ptr<LocalCacheManager> cache = std::atomic_load(&Cache);
    if (cache && !ids.empty() && !paneOwnedTicketIds_.HasSet(target.BackendKey, ctx->PaneId)) {
        // Nothing was recorded above. The refresh below shows such a pane what its siblings hold and the rows it shows
        // already, so these rows are put there first.
        for (const CachedTicket& row : cache->GetTicketsByIds(target.BackendKey, ids)) {
            ApplySavedRowToPane_(*ctx, target.BackendGeneration, target.BackendKey, row, /*edit=*/0);
        }
    }
    RefreshLocalDataCheckedImpl_(*ctx, &target.BackendGeneration);
}

RequiredFieldSet AppController::GetCreateMetaFieldSet(const std::string& projectKey, const std::string& issueTypeId,
                                                      const std::string& issueTypeName) const {
    RequiredFieldSet result;
    const GridContextFieldCatalog& cat = fieldCatalog();
    std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_); // SetFieldCatalog replaces the list on a worker
    const auto it =
        std::find_if(cat.AvailableIssueTypeMeta.begin(), cat.AvailableIssueTypeMeta.end(),
                     [&](const TrackerIssueTypeCreateMeta& meta) {
                         if (!meta.ProjectKey.empty() && !projectKey.empty() && meta.ProjectKey != projectKey) {
                             return false;
                         }
                         return (!issueTypeId.empty() && meta.IssueTypeId == issueTypeId) ||
                                (!issueTypeName.empty() && meta.IssueTypeName == issueTypeName);
                     });
    if (it != cat.AvailableIssueTypeMeta.end()) {
        result.FieldIds = it->RequiredFieldIds;
        result.IsSubtask = it->IsSubtask;
    }
    return result; // empty -> hard minimum only
}

std::vector<TrackerIssueTypeCreateMeta> AppController::CopyIssueTypeCreateMeta() const {
    const GridContextFieldCatalog& cat = fieldCatalog();
    std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_); // SetFieldCatalog replaces the list on a worker
    return cat.AvailableIssueTypeMeta;
}

namespace {

std::string CatalogProjectKeyOf(const GridContextFieldCatalog& cat) {
    std::lock_guard<std::mutex> lock(cat.availableFieldsMutex_);
    return cat.currentCatalogProjectKey_;
}

} // namespace

bool AppController::RefreshFieldCatalog(const TrackerConfig& cfg) {
    // The pane and the project its catalog is scoped to are latched together: an unscoped refetch would drop the
    // project's versions, sprints, custom-field options and issue types (#3145).
    const GridCatalogFetchLatch latch = LatchGridCatalogFetch();
    return latch.Pane != nullptr && RefreshFieldCatalog(latch, cfg, CatalogProjectKeyOf(latch.Pane->fieldCatalog));
}

bool AppController::RefreshFieldCatalog(const TrackerConfig& cfg, const std::string& projectKey) {
    return RefreshFieldCatalog(LatchGridCatalogFetch(), cfg, projectKey);
}

void AppController::StartFieldCatalogRefresh(IAppThreading& threading, const TrackerConfig& cfg,
                                             const std::string& projectKey) {
    // Latched here, on the UI thread: on the worker, focus may already be on another pane.
    const GridCatalogFetchLatch latch = LatchGridCatalogFetch();
    // The background-task pool is joined at shutdown, before the panes go, so `this` outlives the task.
    threading.LaunchBackgroundTask([this, latch, cfg, projectKey]() {
        try {
            RefreshFieldCatalog(latch, cfg, projectKey);
        } catch (const std::exception& e) {
            LOG_WARN("AppController: the background catalog refresh failed: %s", e.what());
        } catch (...) {
            LOG_WARN("AppController: the background catalog refresh failed");
        }
    });
}

bool AppController::RefreshFieldCatalog(const GridCatalogFetchLatch& latch, const TrackerConfig& cfg,
                                        const std::string& projectKey) {
    if (latch.Pane == nullptr) {
        return false;
    }
    // Runs on a background worker (the new-issue draft / picker catalog refresh). Both read the pane's
    // backend and write its catalog through the latch the caller took: resolving focus
    // again (a second focusedContext(), or SetFieldCatalog's fieldCatalog() at completion) would pair
    // one pane's backend with another pane's catalog, or land the result in whichever pane is focused
    // when the fetch finishes. The retired-context husk graveyard keeps the latched context valid for
    // the life of this call. The write guard (checked under the catalog mutex at each write) drops a
    // result whose pane switched tracker, was retired, had its catalog cleared, or started a newer
    // refresh during the fetch. The project is pinned with the catalog it was fetched for, so the
    // catalog never claims a project whose answer has not landed.
    GridLiveContext& ctx = *latch.Pane;
    GridContextFieldCatalog& cat = ctx.fieldCatalog;
    CatalogWriteGuard guard;
    guard.Generation = &ctx.backendGeneration_;
    guard.ExpectedGeneration = latch.PaneGeneration;
    guard.Epoch = &cat.CatalogEpoch;
    guard.ExpectedEpoch = latch.CatalogEpoch;
    if (!guard.Holds()) {
        LOG_INFO("AppController::RefreshFieldCatalog: pane '%s' moved on before the fetch started; skipped",
                 ctx.PaneId.c_str());
        return false;
    }
    TrackerConfig fetchCfg;
    const std::string paneKey = ctx.CacheBackendKeyCopy();
    if (!ResolvePaneFetchConfig(paneKey, cfg, projectKey, fetchCfg)) {
        LOG_INFO(
            "AppController::RefreshFieldCatalog: pane '%s' runs '%s' while the configuration names '%s'; "
            "skipped",
            ctx.PaneId.c_str(), smatchet::cache_keys::DescribeCacheBackendKey(paneKey).c_str(),
            smatchet::cache_keys::DescribeCacheBackendKey(smatchet::cache_keys::TrackerCacheBackendKey(cfg)).c_str());
        return false;
    }
    guard.Config = &fetchCfg;
    guard.HasProject = true;
    guard.Project = projectKey;
    // From here this is the pane's newest refresh: one still in flight drops its result.
    guard.RefreshSeq = &cat.RefreshSeq;
    guard.ExpectedRefreshSeq = cat.RefreshSeq.fetch_add(1) + 1;
    // Strong handle: a live tracker switch (SetBackend on the UI thread) must not free the backend
    // mid-FetchFieldCatalog — the FieldCatalog object dereferenced below lives inside it (ADR 0012).
    std::shared_ptr<ITrackerBackend> backend = std::atomic_load(&ctx.Backend);
    // This runs on a worker: the snapshot is queued for writing and a failed refresh reads it back inline.
    CatalogSnapshotIo workerIo;
    workerIo.Queue = &catalogSnapshotIo_;
    if (!backend) {
        // config-class: non-transient default
        ApplyFieldCatalogInto(cat, {}, {}, {}, "Tracker backend is not initialized.", false, guard, workerIo);
        return false;
    }

    TrackerFieldCatalogResult catalog;
    std::string error;
    bool errorTransient = false;
    bool ok = false;
    if (!backend->FieldCatalog()) {
        error = "This tracker backend has no field catalog.";
    } else {
        auto catalogResult = backend->FieldCatalog()->FetchFieldCatalog(fetchCfg, projectKey);
        ok = static_cast<bool>(catalogResult);
        if (ok) {
            catalog = std::move(catalogResult.value());
            FieldCatalogCache::FillIncompleteOptionsFromSnapshot(fetchCfg, projectKey, catalog);
        } else {
            error = catalogResult.error().Detail;
            // N12 item 13b: classify at the flatten seam from the structured kind.
            errorTransient = catalogResult.error().IsRetryable();
            if (error.empty()) {
                error = "The field catalog fetch failed.";
            }
        }
    }
    if (!ok) {
        if (!guard.Holds()) {
            // A stale failure must not set the error banner of a pane that has moved on.
            LOG_INFO("AppController::RefreshFieldCatalog: pane '%s' moved on during the fetch; its error was dropped",
                     ctx.PaneId.c_str());
            return false;
        }
        ApplyFieldCatalogInto(cat, {}, {}, {}, error, errorTransient, guard, workerIo);
        LOG_ERROR("AppController::RefreshFieldCatalog failed: %s", error.c_str());
        return false;
    }

    if (!ApplyFieldCatalogInto(cat, std::move(catalog.Fields), std::move(catalog.Components),
                               std::move(catalog.IssueTypeMeta), std::string(), false, guard, workerIo)) {
        // With no error passed in, false means the guard dropped the write.
        LOG_INFO("AppController::RefreshFieldCatalog: pane '%s' switched tracker, was retired, had its catalog "
                 "cleared or started a newer refresh during the fetch; its result was dropped",
                 ctx.PaneId.c_str());
        return false;
    }
    requestDeferredLiveTrackerBackendSuccessNotify_();
    return true;
}

bool AppController::FetchFieldCatalog(const TrackerConfig& cfg, TrackerFieldCatalogResult& outCatalog,
                                      std::string& outError) const {
    std::shared_ptr<ITrackerBackend> backend = std::atomic_load(
        &focusedContext()
             .Backend); // latch: live tracker swap (SetBackend) must not free the backend mid-call (ADR 0012)
    outCatalog = TrackerFieldCatalogResult{};
    outError.clear();
    if (!backend) {
        outError = "Tracker backend is not initialized.";
        return false;
    }
    // Project is per-operation (there is no global project key). This convenience overload is
    // called by config-time probes that don't pin a project; backend returns the unscoped catalog.
    if (!backend->FieldCatalog()) {
        outError = "FetchFieldCatalog is not supported by this backend.";
        return false;
    }
    auto result = backend->FieldCatalog()->FetchFieldCatalog(cfg, std::string());
    if (!result) {
        outError = result.error().Detail;
        return false;
    }
    outCatalog = std::move(result.value());
    return true;
}

bool AppController::FetchFieldCatalog(const TrackerConfig& cfg, const std::string& projectKey,
                                      TrackerFieldCatalogResult& outCatalog, std::string& outError) const {
    std::shared_ptr<ITrackerBackend> backend = std::atomic_load(
        &focusedContext()
             .Backend); // latch: live tracker swap (SetBackend) must not free the backend mid-call (ADR 0012)
    outCatalog = TrackerFieldCatalogResult{};
    outError.clear();
    if (!backend) {
        outError = "Tracker backend is not initialized.";
        return false;
    }
    if (!backend->FieldCatalog()) {
        outError = "FetchFieldCatalog is not supported by this backend.";
        return false;
    }
    auto result = backend->FieldCatalog()->FetchFieldCatalog(cfg, projectKey);
    if (!result) {
        outError = result.error().Detail;
        return false;
    }
    outCatalog = std::move(result.value());
    return true;
}

std::string AppController::BuildIssueBrowseUrl(const TrackerConfig& cfg, const std::string& issueKey) const {
    std::shared_ptr<ITrackerBackend> backend = std::atomic_load(
        &focusedContext()
             .Backend); // latch: live tracker swap (SetBackend) must not free the backend mid-call (ADR 0012)
    return backend ? backend->Reader().BuildBrowseUrl(cfg, issueKey) : std::string();
}

std::string AppController::BuildPaneIssueBrowseUrl(const std::string& paneId, const TrackerConfig& cfg,
                                                   const std::string& issueKey) const {
    const LatchedBackend latched = paneContextOrFocused_(paneId).LatchBackend(); // client and site as one value
    TrackerConfig paneCfg;
    if (!latched.Backend || !ResolvePaneFetchConfig(latched.CacheKey, cfg, std::string(), paneCfg)) {
        return std::string(); // no link is better than one to another site
    }
    return latched.Backend->Reader().BuildBrowseUrl(paneCfg, issueKey);
}

std::string AppController::BuildQueryBrowseUrl(const TrackerConfig& cfg, const std::string& query) const {
    const std::shared_ptr<ITrackerBackend> backend = std::atomic_load(
        &focusedContext()
             .Backend); // latch: live tracker swap (SetBackend) must not free the backend mid-call (ADR 0012)
    return backend ? backend->Reader().BuildQueryBrowseUrl(cfg, query) : std::string();
}

std::string AppController::BuildIssueKeyQuery(const std::string& backendKey, const std::string& issueKey) {
    // The query needs the tracker's syntax only, so the client is built without any site or credentials. Never through
    // an injected factory: a fixture one reads its file, and this runs on the UI thread.
    const std::unique_ptr<ITrackerBackend> backend = DefaultTrackerBackendFactory().Create(backendKey, TrackerConfig());
    return backend ? backend->Reader().BuildIssueKeyQuery(issueKey) : std::string();
}

void AppController::SetFieldCatalog(std::vector<TrackerField> fields, std::vector<TrackerComponent> components,
                                    const std::string& error, bool errorTransient) {
    SetFieldCatalog(std::move(fields), std::move(components), {}, error, errorTransient);
}

void AppController::SetAvailableUsers(std::vector<TrackerUser> users) {
    // UI thread, like every write of AvailableUsers. The roster belongs to the site, so every pane on it gets one: a
    // pane restored at launch exists before the roster arrives and would have none (#3148).
    GridLiveContext& focused = focusedContext();
    const std::string siteKey = focused.CacheBackendKeyCopy();
    if (!users.empty() && !siteKey.empty()) {
        for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
             it != gridContexts_.end(); ++it) {
            GridLiveContext& ctx = *it->second;
            if (&ctx != &focused && ctx.CacheBackendKeyCopy() == siteKey) {
                std::lock_guard<std::mutex> lk(ctx.fieldCatalog.availableFieldsMutex_);
                ctx.fieldCatalog.AvailableUsers = users;
            }
        }
    }
    std::lock_guard<std::mutex> lk(focused.fieldCatalog.availableFieldsMutex_);
    focused.fieldCatalog.AvailableUsers = std::move(users);
}

std::shared_ptr<ILookupCache> AppController::LookupCacheShared() const { return std::atomic_load(&Cache); }

std::shared_ptr<ISyncCache> AppController::SyncCacheShared() const { return std::atomic_load(&Cache); }

void AppController::SaveAvailableUsersForOfflineAsync(const std::string& cacheBackendKey,
                                                      std::string usersPayloadJson) {
    const std::shared_ptr<LocalCacheManager> store = std::atomic_load(&Cache);
    if (!store || cacheBackendKey.empty() || usersPayloadJson.empty()) {
        return;
    }
    {
        // Latest wins: a roster still waiting for its turn is replaced, never written after the newer one.
        std::lock_guard<std::mutex> lock(pendingRosterMutex_);
        PendingRoster& slot = pendingRosterByBackend_[cacheBackendKey];
        slot.Store = store;
        slot.Payload = std::move(usersPayloadJson);
    }
    const std::string launchError =
        usersRosterIo_.Post([this, cacheBackendKey]() { WritePendingRoster_(cacheBackendKey); });
    if (!launchError.empty()) {
        // The roster stays queued and is written by the next post (or the shutdown flush).
        LOG_WARN("AppController: saving the user roster did not start: %s", launchError.c_str());
    }
}

void AppController::WritePendingRoster_(const std::string& cacheBackendKey) {
    PendingRoster pending;
    {
        std::lock_guard<std::mutex> lock(pendingRosterMutex_);
        const auto it = pendingRosterByBackend_.find(cacheBackendKey);
        if (it == pendingRosterByBackend_.end()) {
            return; // an earlier task of this queue already wrote the newest roster
        }
        pending = std::move(it->second);
        pendingRosterByBackend_.erase(it);
    }
    const std::shared_ptr<LocalCacheManager> store = pending.Store.lock();
    if (!store) {
        return; // the cache was replaced meanwhile: the new one resyncs and refetches the roster
    }
    try {
        store->UpsertLookup(cacheBackendKey, smatchet::lookup::kUsersKind, smatchet::lookup::kUsersKey,
                            pending.Payload);
    } catch (const std::exception& ex) {
        LOG_WARN("AppController: saving the user roster for '%s' failed: %s", cacheBackendKey.c_str(), ex.what());
    }
}

bool AppController::FlushUsersRosterSaves(std::chrono::milliseconds timeout) { return usersRosterIo_.Flush(timeout); }

void AppController::SeedAvailableUsersFromStoreAsync() { SeedUsersFromStore_(focusedContext()); }

void AppController::SeedUsersFromStore_(GridLiveContext& ctx) {
    {
        std::lock_guard<std::mutex> lk(ctx.fieldCatalog.availableFieldsMutex_);
        if (!ctx.fieldCatalog.AvailableUsers.empty()) {
            return;
        }
    }
    const std::shared_ptr<LocalCacheManager> store = std::atomic_load(&Cache);
    const std::string backendKey = ctx.CacheBackendKeyCopy();
    if (!store || backendKey.empty()) {
        return;
    }
    // Dangle-safety: a retired context stays alive as a husk in retiredContexts_ until ~AppController,
    // and the backend generation + namespace re-check below drops an apply after a tracker swap.
    GridLiveContext* ctxPtr = &ctx;
    const std::uint64_t generation = ctx.backendGeneration_.load();
    try {
        LaunchBackgroundTask([this, store, backendKey, ctxPtr, generation]() {
            LookupCacheRow row;
            auto users = std::make_shared<std::vector<TrackerUser>>();
            if (!store->TryGetLookup(backendKey, smatchet::lookup::kUsersKind, smatchet::lookup::kUsersKey, row) ||
                !smatchet::lookup::ParseUsers(row.PayloadJson, *users) || users->empty()) {
                return;
            }
            // AvailableUsers is read by reference on the UI thread, so it is only written there.
            PostToMainThread([this, ctxPtr, generation, backendKey, users]() {
                if (ctxPtr->backendGeneration_.load() != generation || ctxPtr->CacheBackendKeyCopy() != backendKey) {
                    return; // the pane switched tracker meanwhile
                }
                // Every pane on the site that still has none; a live roster is never overridden.
                for (std::map<std::string, std::unique_ptr<GridLiveContext>>::iterator it = gridContexts_.begin();
                     it != gridContexts_.end(); ++it) {
                    GridLiveContext& pane = *it->second;
                    if (pane.CacheBackendKeyCopy() != backendKey) {
                        continue;
                    }
                    std::lock_guard<std::mutex> lk(pane.fieldCatalog.availableFieldsMutex_);
                    if (pane.fieldCatalog.AvailableUsers.empty()) {
                        pane.fieldCatalog.AvailableUsers = *users;
                    }
                }
            });
        });
    } catch (const std::exception& ex) {
        LOG_WARN("AppController: loading the saved user roster did not start: %s", ex.what());
    }
}

void AppController::SetFieldCatalog(std::vector<TrackerField> fields, std::vector<TrackerComponent> components,
                                    std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta, const std::string& error,
                                    bool errorTransient) {
    // Latch the catalog once: fieldCatalog() re-resolves focusedContextPtr_ per call; a focus
    // switch between two calls would lock context A's mutex while mutating context B (Pillar 3).
    GridLiveContext& pane = focusedContext();
    GridContextFieldCatalog& cat = pane.fieldCatalog;
    if (fields.empty() && components.empty() && issueTypeMeta.empty() && error.empty()) {
        smatchet::catalogops::ClearCatalogInMemoryInto(cat, /*clearUsers=*/false);
        return;
    }
    // UI thread: the snapshot is queued for writing, and a failure with nothing in memory reads it back on the
    // queue's worker and applies the restore here when it lands.
    CatalogSnapshotIo io;
    io.Queue = &catalogSnapshotIo_;
    io.PostToUi = [this](std::function<void()> fn) { mainThreadDispatcher.PostCompletionToMainThread(std::move(fn)); };
    io.RestoresInFlight = &pane.fieldCatalog.errorRestoresInFlight;
    // The pane's generation and cache key are latched here: a failed refresh with nothing in memory restores the
    // saved catalog on a worker and applies it later, and by then the pane may run another tracker or site.
    if (ApplyFieldCatalogInto(cat, std::move(fields), std::move(components), std::move(issueTypeMeta), error,
                              errorTransient, CatalogWriteGuard::LatchedTo(pane), io)) {
        requestDeferredLiveTrackerBackendSuccessNotify_();
    }
}

GridCatalogFetchLatch AppController::LatchGridCatalogFetch() {
    GridLiveContext& pane = focusedContext();
    GridCatalogFetchLatch latch;
    latch.Pane = &pane;
    latch.PaneGeneration = pane.backendGeneration_.load();
    latch.CatalogEpoch = pane.fieldCatalog.CatalogEpoch.load();
    latch.RefreshSeq = pane.fieldCatalog.RefreshSeq.load();
    latch.PaneCacheKey = pane.CacheBackendKeyCopy();
    return latch;
}

bool AppController::IsGridCatalogFetchForFocusedPane(const GridCatalogFetchLatch& latch) const {
    return latch.Pane == &focusedContext();
}

bool AppController::IsGridCatalogFetchForPane(const GridCatalogFetchLatch& latch, const std::string& paneId) const {
    if (latch.Pane == nullptr) {
        return false;
    }
    const std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    return it != gridContexts_.end() && it->second.get() == latch.Pane;
}

bool AppController::ApplyGridFieldCatalogResult(const GridCatalogFetchLatch& latch, const TrackerConfig& fetchCfg,
                                                const std::string& projectKey, std::vector<TrackerField> fields,
                                                std::vector<TrackerComponent> components,
                                                std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta,
                                                const std::string& error, bool errorTransient) {
    if (latch.Pane == nullptr) {
        return false;
    }
    GridLiveContext& pane = *latch.Pane;
    GridContextFieldCatalog& cat = pane.fieldCatalog;
    // The grid fetches with the session configuration, which can name another tracker or site than the pane runs:
    // a Preferences switch whose backend swap waits for a running sync. Such a fetch asked the pane's backend with
    // the other tracker's settings, so its result is no catalog of either: drop it. The swap's own catalog refetch
    // (after the live sync) fetches again with the matching configuration.
    TrackerConfig paneCfg;
    if (!ResolvePaneFetchConfig(latch.PaneCacheKey, fetchCfg, projectKey, paneCfg) ||
        paneCfg.TrackerType != fetchCfg.TrackerType) {
        LOG_INFO("AppController: grid field catalog fetched for '%s' while its pane runs '%s'; dropped",
                 smatchet::cache_keys::DescribeCacheBackendKey(smatchet::cache_keys::TrackerCacheBackendKey(fetchCfg))
                     .c_str(),
                 smatchet::cache_keys::DescribeCacheBackendKey(latch.PaneCacheKey).c_str());
        return false;
    }
    // The same guard RefreshFieldCatalog builds, from what the grid latched at launch: a pane that switched
    // tracker or site, was retired, or had its catalog cleared since then drops the result, and so does one
    // whose RefreshFieldCatalog (a draft's project catalog) started after the grid fetch: the newer one wins.
    CatalogWriteGuard guard;
    guard.Generation = &pane.backendGeneration_;
    guard.ExpectedGeneration = latch.PaneGeneration;
    guard.Epoch = &cat.CatalogEpoch;
    guard.ExpectedEpoch = latch.CatalogEpoch;
    guard.Pane = &pane;
    guard.PaneGeneration = latch.PaneGeneration;
    guard.PaneCacheKey = latch.PaneCacheKey;
    guard.Config = &fetchCfg;
    guard.HasProject = true;
    guard.Project = projectKey;
    guard.RefreshSeq = &cat.RefreshSeq;
    guard.ExpectedRefreshSeq = latch.RefreshSeq;
    // UI thread: the snapshot is queued for writing, and a failure with nothing in memory reads it back on the
    // queue's worker and applies the restore here when it lands (as SetFieldCatalog does).
    CatalogSnapshotIo io;
    io.Queue = &catalogSnapshotIo_;
    io.PostToUi = [this](std::function<void()> fn) { mainThreadDispatcher.PostCompletionToMainThread(std::move(fn)); };
    io.RestoresInFlight = &cat.errorRestoresInFlight;
    if (!ApplyFieldCatalogInto(cat, std::move(fields), std::move(components), std::move(issueTypeMeta), error,
                               errorTransient, guard, io)) {
        return false;
    }
    requestDeferredLiveTrackerBackendSuccessNotify_();
    return true;
}

void AppController::ClearFieldCatalogInMemory() {
    smatchet::catalogops::ClearCatalogInMemoryInto(fieldCatalog(),
                                                   /*clearUsers=*/true); // latch once (see SetFieldCatalog)
}

namespace {

// The project the active view's JQL names, so the startup restore looks under the project-scoped snapshot (which
// carries the component options). Empty when no project resolves (filter-id / cross-project / no `project =`).
// Reads the saved views file: worker threads only. Mirrors the grid's StartFieldCatalogFetchAsync scoping so the
// two key spaces agree.
std::string ResolveViewProjectKeyForCatalog(ITrackerBackend* backend, const std::string& activeTrackerType) {
    if (backend == nullptr) {
        return std::string();
    }
    try {
        const PersistentViewsFile disk = ConfigManager::LoadPersistentViewsFromDisk();
        const std::string backendKey = ConfigManager::NormalizeViewsBackendKey(activeTrackerType);
        const auto bucketIt = disk.Backends.find(backendKey);
        if (bucketIt == disk.Backends.end()) {
            return std::string();
        }
        const ViewWorkspaceState& bucket = bucketIt->second;
        const ViewDefinition* activeView = ConfigManager::FindActiveViewOrFirst(bucket.Views, bucket.ActiveViewId);
        return activeView != nullptr ? backend->Connectivity().ExtractProjectFromQuery(activeView->Jql) : std::string();
    } catch (const std::exception& ex) {
        LOG_WARN("AppController::Initialize: active-view project resolve for catalog snapshot failed: %s", ex.what());
        return std::string();
    }
}

} // namespace

AppController::StartupCatalogRestore
AppController::ReadStartupCatalogRestore_(const std::shared_ptr<ITrackerBackend>& backend, const TrackerConfig& cfg,
                                          const std::string& activeTrackerType) {
    StartupCatalogRestore restore;
    const std::string projectKey = ResolveViewProjectKeyForCatalog(backend.get(), activeTrackerType);
    // One parse of the file for both candidates: the project-scoped key and then, when that has no snapshot yet
    // (first run with this project, or it was evicted), the unscoped one so some catalog is still restored
    // offline; the grid's scoped fetch repopulates the project entry later. The load also reports the save time.
    const std::vector<std::string> candidateKeys = smatchet::sync::CatalogSnapshotCandidates(
        projectKey, FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, projectKey),
        FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, std::string()));
    std::size_t loadedIndex = 0;
    restore.Loaded = FieldCatalogCache::TryLoadFirstFieldCatalogSnapshot(
        candidateKeys, restore.Fields, restore.Components, restore.IssueTypeMeta, restore.Error, loadedIndex,
        &restore.SavedUnix);
    restore.ProjectKey = smatchet::sync::RestoredSnapshotScope(projectKey, loadedIndex, candidateKeys.size());
    return restore;
}

void AppController::LaunchStartupCatalogRestore_(const TrackerConfig& cfg, const std::string& activeTrackerType) {
    if (startupCatalogRestoreInFlight_ && startupCatalogRestoreSlot_.valid()) {
        // A second Initialize (an embedded host re-initialising, a test) while the first read is still running. The
        // slot is single, and a future from std::async blocks in its destructor, so overwriting it would wait for the
        // first read just the same: waiting here only makes that explicit. It is one small snapshot-file read, at most
        // once per re-Initialize, never in the frame loop.
        startupCatalogRestoreSlot_.wait();
    }
    GridLiveContext& ctx = focusedContext();
    startupCatalogRestoreLatch_.Ctx = &ctx;
    startupCatalogRestoreLatch_.Generation = ctx.backendGeneration_.load();
    startupCatalogRestoreLatch_.CacheKey = ctx.CacheBackendKeyCopy();
    startupCatalogRestoreLatch_.TrackerType = activeTrackerType;
    startupCatalogRestoreLatch_.RefreshTtlSec = cfg.FieldCatalogRefreshTtlSec;
    const std::shared_ptr<ITrackerBackend> backend = BackendShared();
    std::string launchError;
    const bool launched = smatchet::async_load::LaunchIntoSlot(
        startupCatalogRestoreSlot_, startupCatalogRestoreInFlight_,
        [backend, cfg, activeTrackerType]() {
            return std::async(std::launch::async, [backend, cfg, activeTrackerType]() {
                return AppController::ReadStartupCatalogRestore_(backend, cfg, activeTrackerType);
            });
        },
        launchError);
    if (!launched) {
        LOG_WARN("AppController::Initialize: the saved field catalog could not be read in the background: %s",
                 launchError.c_str());
    }
}

bool AppController::IsFieldCatalogRestoring(const std::string& paneId) const {
    const std::map<std::string, std::unique_ptr<GridLiveContext>>::const_iterator it = gridContexts_.find(paneId);
    const GridLiveContext& ctx = it != gridContexts_.end() && it->second ? *it->second : focusedContext();
    return ctx.fieldCatalog.errorRestoresInFlight.load() > 0 ||
           (startupCatalogRestoreInFlight_ && startupCatalogRestoreLatch_.Ctx == &ctx);
}

bool AppController::IsFieldCatalogRestoring() const { return IsFieldCatalogRestoring(focusedPaneId_); }

void AppController::PollStartupCatalogRestore() {
    if (!startupCatalogRestoreInFlight_ || !startupCatalogRestoreSlot_.valid() ||
        startupCatalogRestoreSlot_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        return;
    }
    StartupCatalogRestore restore;
    std::string error;
    // The latch clears before get(): a worker exception is rethrown by it (see AsyncLoadGatePure.h).
    if (!smatchet::async_load::TakeFromSlot(startupCatalogRestoreSlot_, startupCatalogRestoreInFlight_, restore,
                                            error)) {
        LOG_WARN("AppController: reading the saved field catalog failed: %s", error.c_str());
        return;
    }
    ApplyStartupCatalogRestore_(std::move(restore));
}

void AppController::ApplyStartupCatalogRestore_(StartupCatalogRestore restore) {
    const StartupCatalogRestoreLatch latch = startupCatalogRestoreLatch_;
    const bool paneLatched = latch.Ctx != nullptr;
    bool catalogEmpty = false;
    if (restore.Loaded && paneLatched) {
        const GridContextFieldCatalog& live = latch.Ctx->fieldCatalog;
        std::lock_guard<std::mutex> lk(live.availableFieldsMutex_);
        catalogEmpty = live.AvailableFields->empty();
    }
    // Generation AND cache key: a same-kind site switch during the read keeps the generation but moves the key, and
    // ResetOnCacheSiteChange has emptied the catalog by then, so the generation alone would install the previous
    // site's snapshot into the new site's pane.
    const bool latchHolds =
        paneLatched && smatchet::sync::PaneLatchHolds(latch.Ctx->backendGeneration_.load(), latch.Generation,
                                                      latch.Ctx->CacheBackendKeyCopy(), latch.CacheKey);
    const smatchet::sync::StartupRestoreAction action =
        smatchet::sync::DecideStartupRestore(restore.Loaded, paneLatched, catalogEmpty, latchHolds);
    if (action == smatchet::sync::StartupRestoreAction::NothingToApply) {
        return; // no saved catalog: the grid's own fetch brings the first one
    }
    if (action == smatchet::sync::StartupRestoreAction::Superseded) {
        LOG_INFO("AppController: the saved field catalog was not restored: a newer catalog, another tracker or another "
                 "site is in place.");
        return;
    }
    GridContextFieldCatalog& cat = latch.Ctx->fieldCatalog;
    // A snapshot inside its lifetime is current, not an offline stand-in: the grid may skip the live fetch, so no
    // "working offline" notice either.
    const bool snapshotFresh =
        smatchet::sync::IsLookupRowFresh(restore.SavedUnix, TimeNowPure::NowUnixSeconds(), latch.RefreshTtlSec);
    if (!ApplyStartupFieldCatalogSnapshot(cat, std::move(restore.Fields), std::move(restore.Components),
                                          std::move(restore.IssueTypeMeta), latch.TrackerType, restore.ProjectKey,
                                          snapshotFresh)) {
        LOG_INFO("AppController: the saved field catalog was not restored: a live catalog landed first.");
        return;
    }
    startupCatalogSavedUnix_.store(restore.SavedUnix);
    // The scope the snapshot was restored under: a fresh UNSCOPED snapshot must not stand in for the
    // project-scoped fetch of a view that resolves a project (see CanSkipCatalogFetch).
    startupCatalogProjectKey_ = restore.ProjectKey;
}

bool AppController::ApplyStartupFieldCatalogSnapshot(GridContextFieldCatalog& cat, std::vector<TrackerField> snapFields,
                                                     std::vector<TrackerComponent> snapComponents,
                                                     std::vector<TrackerIssueTypeCreateMeta> snapIssueTypeMeta,
                                                     const std::string& activeTrackerType,
                                                     const std::string& projectKey, bool snapshotFresh) {
    // The same corrections every other catalog path applies (the snapshot was saved before them): every tracker
    // but Plane, not only Jira, as the live fetch of a GitHub or Linear catalog already gets them.
    ApplyCatalogCorrections(snapFields, activeTrackerType);
    const std::size_t fieldCount = snapFields.size();
    std::shared_ptr<const std::vector<TrackerField>> published =
        std::make_shared<std::vector<TrackerField>>(std::move(snapFields));
    const char* const kind = activeTrackerType == "Plane" ? "Plane field catalog" : "tracker field catalog";
    const std::string warning =
        std::string("Working offline: ") + kind + " loaded from local snapshot until a live refresh succeeds.";
    {
        std::lock_guard<std::mutex> lk(cat.availableFieldsMutex_);
        // Checked again under the install lock: a worker's live fetch (ApplyFieldCatalogInto) can land between the
        // caller's empty check and here, and a live catalog always wins over the older saved copy.
        if (!cat.AvailableFields->empty()) {
            return false;
        }
        // Record the scope the snapshot was saved under, so FieldCatalogLacksProjectScope (#2146) describes the
        // catalog actually in memory until the grid's live fetch replaces it.
        cat.currentCatalogProjectKey_ = projectKey;
        cat.AvailableFields = std::move(published);
        cat.AvailableComponents = std::move(snapComponents);
        cat.AvailableIssueTypeMeta = std::move(snapIssueTypeMeta);
        cat.fieldCatalogEverLoaded_ = true;
        cat.LastTrackerFieldCatalogError.clear();
        cat.LastTrackerFieldCatalogErrorTransient = false;
        cat.LastTrackerFieldCatalogWarning = snapshotFresh ? std::string() : warning;
    }
    cat.TrackerFieldCatalogRevision.fetch_add(1);
    LOG_INFO("AppController::Initialize: restored field catalog from snapshot (%zu fields)", fieldCount);
    return true;
}

bool AppController::FlushFieldCatalogSnapshotIo(std::chrono::milliseconds timeout) {
    return catalogSnapshotIo_.Flush(timeout);
}

void AppController::HandleFieldCatalogError(const std::string& error, bool errorTransient,
                                            const std::string& catalogCacheKey, const std::string& backendKey) {
    // Latch the catalog once (Pillar 3), as SetFieldCatalog does.
    CatalogSnapshotIo io;
    io.Queue = &catalogSnapshotIo_;
    io.PostToUi = [this](std::function<void()> fn) { mainThreadDispatcher.PostCompletionToMainThread(std::move(fn)); };
    GridLiveContext& pane = focusedContext();
    io.RestoresInFlight = &pane.fieldCatalog.errorRestoresInFlight;
    HandleFieldCatalogErrorInto(pane.fieldCatalog, error, errorTransient, catalogCacheKey, backendKey,
                                CatalogWriteGuard::LatchedTo(pane), std::string(), io);
}

std::shared_ptr<const TrackerField> AppController::FindFieldSnapshotById(const std::string& fieldId) const {
    const GridContextFieldCatalog& cat =
        fieldCatalog(); // latch once — lock/object must resolve to the same context (Pillar 3)
    return cat.FindFieldSnapshot(fieldId);
}

void AppController::ApplyCatalogCorrections(std::vector<TrackerField>& fields, const std::string& trackerType) {
    // Normalized like the focused apply's backend key: clients report their kind in their own case ("github").
    if (ConfigManager::NormalizeViewsBackendKey(trackerType) != "Plane") {
        ApplyJiraCatalogCorrections(fields);
    }
}

// FieldEditSupportsOfflineQueue + the field-edit pipeline (CommitOrQueue and its network / offline-
// prepare helpers, ApplyFieldEditResult) live in FieldEditPipelineService (god-object decomposition
// Phase 2). Only thin public delegators remain here; see the delegator block below. The editmeta cache
// methods moved earlier (Phase 1, EditMetaCacheService).

ProjectComponentsLookup AppController::GetComponentOptionsForProject(const std::string& projectKey) const {
    return components_ ? components_->GetComponentOptions(projectKey) : ProjectComponentsLookup();
}

bool AppController::EnsureProjectComponentsLoaded(const std::string& projectKey) {
    return components_ && components_->EnsureComponentsLoaded(projectKey);
}

bool AppController::RefreshProjectComponents(const std::string& projectKey) {
    return components_ && components_->RefreshComponents(projectKey);
}

LabelListLookup AppController::TrackerLabelsForProject(const std::string& projectKey) const {
    return labelLists_ ? labelLists_->LabelsFor(projectKey) : LabelListLookup();
}

bool AppController::IsFieldCatalogScopedToProject(const std::string& projectKey) const {
    return smatchet::components::CatalogIsRowProject(GetFieldCatalogProjectKey(), projectKey);
}

std::string AppController::GetFieldCatalogProjectKey() const {
    return CatalogProjectKeyOf(fieldCatalog()); // latch once — lock/object resolve to the same context (Pillar 3)
}

std::string AppController::GetPaneFieldCatalogProjectKey(const std::string& paneId) const {
    return CatalogProjectKeyOf(paneContextOrFocused_(paneId).fieldCatalog);
}

bool AppController::FieldCatalogLacksProjectScope() const {
    // Jira only: Plane resolves its project per operation and GitHub / Linear have no
    // createmeta-shaped scoping, so an empty key means nothing for them.
    const std::shared_ptr<ITrackerBackend> backend = BackendShared();
    if (!backend || backend->Connectivity().GetTrackerType() != "Jira") {
        return false;
    }
    const GridContextFieldCatalog& cat =
        fieldCatalog(); // latch once — lock/object must resolve to the same context (Pillar 3)
    std::lock_guard<std::mutex> lock(cat.availableFieldsMutex_);
    return cat.fieldCatalogEverLoaded_ && cat.currentCatalogProjectKey_.empty();
}

// Editmeta-cache delegators — forward to `editMeta_` (EditMetaCacheService, god-object
// decomposition Phase 1). The service owns `editMetaMutex_` + its three containers + the
// service-private ResolveIssueTypeKeyForIssue + WarmIssueTypeEditMetaWorker. `editMeta_` is
// constructed eagerly in Initialize, so it is non-null for every call after startup.

bool AppController::CanEditFieldForIssue(const std::string& issueId, const std::string& fieldId,
                                         const TrackerField* fieldMeta, const std::string* issueTypeKeyOverride) const {
    return editMeta_->CanEditFieldForIssue(issueId, fieldId, fieldMeta, issueTypeKeyOverride);
}

bool AppController::CanEditFieldForIssueWithType(const std::string& backendKey, const std::string& issueId,
                                                 const std::string& fieldId, const TrackerField* fieldMeta,
                                                 const std::string& issueTypeKey) const {
    return editMeta_->CanEditFieldForIssueWithType(backendKey, issueId, fieldId, fieldMeta, issueTypeKey);
}

VoidResult AppController::EnsureIssueEditMetaLoaded(const std::string& issueId, const std::string* issueTypeKeyOverride,
                                                    const TrackerConfig* configSnapshot) {
    return editMeta_->EnsureIssueEditMetaLoaded(issueId, issueTypeKeyOverride, configSnapshot);
}

VoidResult AppController::RefreshIssueEditMeta(const std::string& issueId, const std::string* issueTypeKeyOverride) {
    return editMeta_->RefreshIssueEditMeta(issueId, issueTypeKeyOverride);
}

void AppController::InvalidateIssueEditMeta(const std::string& issueId) { editMeta_->InvalidateIssueEditMeta(issueId); }

void AppController::InvalidateIssueEditMeta(const std::string& backendKey, const std::string& issueId) {
    editMeta_->InvalidateIssueEditMeta(backendKey, issueId);
}

void AppController::PruneEditMetaCacheToActiveTickets() {
    editMeta_->PruneEditMetaCacheToActiveTickets();
    // The live transitions map is bounded by the same roster; a no-op under its cap.
    if (transitions_) {
        transitions_->PruneLiveToActiveTickets();
    }
}

void AppController::WarmIssueTypeEditMetaAtStartAsync(TrackerConfig trackerCfgForWorker) {
    // The same warm fills the per-project component options, so each row's components editor has them.
    if (components_) {
        components_->WarmForActiveTicketsAsync(trackerCfgForWorker);
    }
    if (editMeta_) { // absent in a controller that was never Initialize()d (a headless embedder, a test)
        editMeta_->WarmIssueTypeEditMetaAtStartAsync(std::move(trackerCfgForWorker));
    }
}

void AppController::WarmIssueEditMetaAsync(const std::string& issueId) { editMeta_->WarmIssueEditMetaAsync(issueId); }

// Issue-transitions delegators — forward to `transitions_` (IssueTransitionsCacheService).
// The service owns the per-issue transitions cache and load/invalidate methods.
// `transitions_` is constructed eagerly in Initialize, so it is non-null for every call after startup.

struct TransitionsLookup AppController::GetAvailableTransitionsForIssue(const TransitionsQuery& query,
                                                                        const PendingActionTarget& source) const {
    return transitions_->GetAvailableTransitions(query, source);
}

void AppController::EnsureIssueTransitionsLoaded(const TransitionsQuery& query,
                                                 const PendingActionTarget& source) const {
    transitions_->EnsureIssueTransitionsLoaded(query, source);
}

void AppController::InvalidateIssueTransitions(const std::string& issueId) {
    transitions_->InvalidateIssueTransitions(issueId);
}

void AppController::InvalidateIssueTransitions(const std::string& backendKey, const std::string& issueId) {
    transitions_->InvalidateIssueTransitions(backendKey, issueId);
}

// Field-edit pipeline delegators — forward to `fieldEdit_` (FieldEditPipelineService, god-object
// decomposition Phase 2). The service owns the network / offline-prepare helpers (all service-private).
// `fieldEdit_` is constructed eagerly in Initialize, so it is non-null for every call after startup.

PendingActionSubmitResult AppController::SubmitFieldEditOrQueue(const PendingActionTarget& target,
                                                                const std::string& issueId, const TrackerField& field,
                                                                const std::vector<std::string>& values) {
    return SubmitFieldEdit_(target, issueId, field, values, false);
}

PendingActionSubmitResult AppController::QueueFieldEditWithoutSending(const PendingActionTarget& target,
                                                                      const std::string& issueId,
                                                                      const TrackerField& field,
                                                                      const std::vector<std::string>& values) {
    return SubmitFieldEdit_(target, issueId, field, values, true);
}

PendingActionSubmitResult AppController::SubmitFieldEditWithBase(const PendingActionTarget& target,
                                                                 const std::string& issueId, const TrackerField& field,
                                                                 const std::vector<std::string>& values,
                                                                 const std::string& base, bool queueOnly) {
    return SubmitFieldEdit_(target, issueId, field, values, queueOnly, &base);
}

FieldEditCommitRequest AppController::BuildFieldEditRequest_(const PendingActionTarget& target,
                                                             const std::string& issueId, const TrackerField& field,
                                                             const std::vector<std::string>& values) const {
    FieldEditCommitRequest req;
    req.IssueId = issueId;
    req.Field = field;
    req.Values = values;
    req.Target = target.PaneId.empty() ? LatchPendingActionTarget() : target;
    // Conflict base + estimate / issue-type snapshots from the ticket as the edited pane shows it.
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = TicketsSnapshotForTarget_(req.Target);
    if (tickets) {
        const auto ticketIt = std::find_if(tickets->begin(), tickets->end(),
                                           [&issueId](const CachedTicket& ticket) { return ticket.id == issueId; });
        if (ticketIt != tickets->end()) {
            CachedTicket ticket = *ticketIt;
            impl_->unappliedFieldEdits_.ApplyTo(req.Target.BackendKey, ticket);
            FieldEditPipelineService::CaptureTicketSnapshots(ticket, true, req);
        }
    }
    return req;
}

PendingActionSubmitResult AppController::SubmitFieldEdit_(const PendingActionTarget& target, const std::string& issueId,
                                                          const TrackerField& field,
                                                          const std::vector<std::string>& values, bool queueOnly,
                                                          const std::string* base) {
    FieldEditCommitRequest req = BuildFieldEditRequest_(target, issueId, field, values);
    if (base != nullptr) {
        UseWriteAsConflictBase(req, *base);
    }
    return CommitAndApplyFieldEdit_(req, queueOnly);
}

PendingActionSubmitResult AppController::AssignPersonOrQueue(const PendingActionTarget& target,
                                                             const std::string& issueId,
                                                             const TrackerField& assigneeField,
                                                             const std::string& accountId) {
    FieldEditCommitRequest req = BuildFieldEditRequest_(target, issueId, assigneeField, {accountId});
    req.AddsAssignee = true;
    return CommitAndApplyFieldEdit_(req, false);
}

PendingActionSubmitResult AppController::CommitAndApplyFieldEdit_(const FieldEditCommitRequest& req, bool queueOnly) {
    // queueOnly sends nothing: the quit path, where no frame runs any more and the row replays on the next start.
    return FinishFieldEditSubmit_(req.Target, req.IssueId, req.Field.Id,
                                  queueOnly ? fieldEdit_->QueueWithoutSending(req) : fieldEdit_->CommitOrQueue(req));
}

void AppController::SubmitFieldEditBatch(const PendingActionTarget& target, const TrackerField& field,
                                         const std::vector<std::string>& values,
                                         const std::vector<std::string>& issueIds,
                                         const std::function<void(std::size_t, PendingActionSubmitResult&&)>& onRow) {
    FieldEditBatchRequest batch;
    batch.Field = field;
    batch.Values = values;
    batch.Target = target.PaneId.empty() ? LatchPendingActionTarget() : target;
    std::unordered_map<std::string, const CachedTicket*> byId;
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = TicketsSnapshotForTarget_(batch.Target);
    if (tickets) {
        byId.reserve(tickets->size());
        for (const CachedTicket& ticket : *tickets) {
            byId.emplace(ticket.id, &ticket);
        }
    }
    FieldEditCommitRequest row;
    row.Field.Id = field.Id;   // the conflict base needs the field and
    row.Target = batch.Target; // the tracker: a blank means something else on Jira
    for (const std::string& issueId : issueIds) {
        static_cast<FieldEditRowRequest&>(row) = FieldEditRowRequest();
        row.IssueId = issueId;
        const std::unordered_map<std::string, const CachedTicket*>::const_iterator it = byId.find(issueId);
        if (it != byId.end()) {
            CachedTicket ticket = *it->second;
            impl_->unappliedFieldEdits_.ApplyTo(batch.Target.BackendKey, ticket); // as BuildFieldEditRequest_ does
            FieldEditPipelineService::CaptureTicketSnapshots(ticket, true, row);
        }
        batch.Rows.push_back(static_cast<const FieldEditRowRequest&>(row));
    }
    batch.Refresh = [this, &batch](FieldEditRowRequest& stale) {
        const std::shared_ptr<const std::vector<CachedTicket>> shown = TicketsSnapshotForTarget_(batch.Target);
        if (!shown) {
            return;
        }
        for (const CachedTicket& candidate : *shown) {
            if (candidate.id == stale.IssueId) {
                CachedTicket ticket = candidate;
                impl_->unappliedFieldEdits_.ApplyTo(batch.Target.BackendKey, ticket);
                FieldEditPipelineService::RefreshSnapshots(ticket, batch.Field.Id, stale);
                return;
            }
        }
    };
    CommitFieldEditBatchOrQueue(batch, [&](std::size_t i, FieldEditCommitOutcome&& outcome) {
        onRow(i, FinishFieldEditSubmit_(batch.Target, issueIds[i], field.Id, std::move(outcome)));
    });
}

PendingActionSubmitResult AppController::FinishFieldEditSubmit_(const PendingActionTarget& target,
                                                                const std::string& issueId, const std::string& fieldId,
                                                                FieldEditCommitOutcome&& outcome) {
    PendingActionSubmitResult result;
    result.QueueId = outcome.QueueId;
    result.QueuedAfterNetworkFailure = outcome.QueuedAfterTransportFailure;
    result.Error = outcome.Error;
    result.Unconfirmed = outcome.Unconfirmed;
    result.HeldForAccount = outcome.HeldForAccount;
    result.HeldForSite = outcome.HeldForSite;
    if (outcome.Kind == FieldEditCommitKind::Failed) {
        return result;
    }
    result.K = outcome.Kind == FieldEditCommitKind::QueuedOffline ? PendingActionSubmitResult::Kind::Queued
                                                                  : PendingActionSubmitResult::Kind::Sent;
    const auto shownIt = outcome.Apply.UpdatedDisplayValues.find(fieldId);
    if (shownIt != outcome.Apply.UpdatedDisplayValues.end()) {
        result.AppliedDisplay = shownIt->second;
        result.HasAppliedDisplay = true;
    }
    // The local update and the probe request touch UI-thread state: run them there.
    const PendingActionTarget applyTarget = target;
    const bool probeNow = outcome.QueuedAfterTransportFailure;
    const bool applyHere = IsOnUiThread();
    const std::uint64_t unapplied =
        applyHere ? 0U
                  : impl_->unappliedFieldEdits_.Add(applyTarget.BackendKey, issueId, outcome.Apply.UpdatedDisplayValues,
                                                    outcome.Apply.UpdatedRichValues);
    // Ends the entry when an overflow of the dispatcher drops the task unrun: it would go into every later edit of the
    // ticket. The grid then shows the old value until the next sync, and an edit made before it builds on that value.
    // A quit drops the task too, but the edits it left unsent are queued afterwards and build on the entry.
    const std::shared_ptr<void> endIfDropped(nullptr, [this, unapplied](void*) {
        if (unapplied != 0U && !mainThreadDispatcher.HasBegunShutdown()) {
            impl_->unappliedFieldEdits_.Remove(unapplied);
        }
    });
    std::function<void()> applyOnUi = [this, applyTarget, issueId, apply = std::move(outcome.Apply), probeNow,
                                       unapplied, endIfDropped]() {
        bool afterSave = false;
        const smatchet::ScopeExit forget([this, unapplied, &afterSave]() {
            if (!afterSave) {
                impl_->unappliedFieldEdits_.Remove(unapplied);
            }
        });
        const VoidResult applied = fieldEdit_->ApplyFieldEditResult(applyTarget, issueId, apply);
        if (!applied.has_value()) {
            LOG_WARN("AppController::SubmitFieldEditOrQueue local update failed issue=%s: %s", issueId.c_str(),
                     applied.error().c_str());
        } else if (unapplied != 0U) {
            // The saves of edits applied just before put their whole row into the grid again, without this edit's
            // value, until its own save lands. So the entry ends behind that save, in the same queue.
            afterSave =
                ticketSaves_.Post([this, unapplied, endIfDropped]() { impl_->unappliedFieldEdits_.Remove(unapplied); })
                    .empty();
        }
        if (probeNow) {
            RequestTrackerProbeNow();
        }
    };
    if (applyHere) {
        applyOnUi();
    } else {
        PostCompletionToMainThread(std::move(applyOnUi)); // it also ends the edit's `unapplied` entry
    }
    return result;
}

void AppController::AddUnappliedFieldEdits(const PendingActionTarget& target, CachedTicket& ticket) const {
    impl_->unappliedFieldEdits_.ApplyTo(target.BackendKey, ticket);
}

FieldEditCommitOutcome AppController::CommitOrQueueFieldEdit(const FieldEditCommitRequest& req) {
    return fieldEdit_->CommitOrQueue(req);
}

FieldEditCommitOutcome AppController::QueueFieldEditRequestWithoutSending(const FieldEditCommitRequest& req) {
    return fieldEdit_->QueueWithoutSending(req);
}

std::size_t AppController::FieldEditBulkChunkSize(const PendingActionTarget& target, const TrackerField& field,
                                                  const std::vector<std::string>& values) const {
    return fieldEdit_->BulkChunkSize(target, field, values);
}

void AppController::CommitFieldEditBatchOrQueue(
    const FieldEditBatchRequest& batch, const std::function<void(std::size_t, FieldEditCommitOutcome&&)>& onRow) {
    fieldEdit_->CommitBatchOrQueue(batch, [this]() { return IsShuttingDown(); }, onRow);
}

VoidResult AppController::ApplyFieldEditResult(const PendingActionTarget& target, const std::string& issueId,
                                               const FieldEditResult& result) {
    return fieldEdit_->ApplyFieldEditResult(target, issueId, result);
}
template <typename T>
Result<T, TrackerError> AppController::callFocusedCollaboration_(
    const char* what, const std::string& subject,
    const std::function<Result<T, TrackerError>(ITrackerCollaboration&)>& call) const {
    return callCollaborationOn_<T>(focusedContext(), what, subject, call);
}

template <typename T>
Result<T, TrackerError>
AppController::callCollaborationOn_(const GridLiveContext& ctx, const char* what, const std::string& subject,
                                    const std::function<Result<T, TrackerError>(ITrackerCollaboration&)>& call) const {
    // Latch: a live tracker swap (SetBackend) must not free the backend mid-call (ADR 0012).
    return callCollaborationOnBackend_<T>(std::atomic_load(&ctx.Backend), what, subject, call);
}

template <typename T>
Result<T, TrackerError> AppController::callCollaborationOnBackend_(
    const std::shared_ptr<ITrackerBackend>& backend, const char* what, const std::string& subject,
    const std::function<Result<T, TrackerError>(ITrackerCollaboration&)>& call) const {
    using CallResult = Result<T, TrackerError>;
    if (!backend) {
        // Backend-agnostic wording (issue #2065): these calls are reached on Linear / GitHub / Plane too.
        return CallResult::Err(TrackerErrorInvalidRequest("Tracker backend is not initialized."));
    }
    ITrackerCollaboration* collaboration = backend->Collaboration();
    if (!collaboration) {
        return CallResult::Err(TrackerErrorInvalidRequest("Tracker backend does not support collaboration features."));
    }
    CallResult outcome = call(*collaboration);
    if (!outcome.has_value()) {
        LOG_ERROR("AppController::%s failed for %s kind=%s err=%s", what, subject.c_str(),
                  ToString(outcome.error().Kind), outcome.error().Detail.c_str());
        return outcome;
    }
    requestDeferredLiveTrackerBackendSuccessNotify_();
    return outcome;
}

Result<std::vector<TrackerUser>> AppController::FetchIssueWatchers(const std::string& issueKey) const {
    return smatchet::collab::CollaborationResultToResult<std::vector<TrackerUser>>(FetchIssueWatchersTyped(issueKey));
}

Result<std::vector<TrackerUser>, TrackerError>
AppController::FetchIssueWatchersTyped(const std::string& issueKey) const {
    return callFocusedCollaboration_<std::vector<TrackerUser>>(
        "FetchIssueWatchers", issueKey, [&issueKey](ITrackerCollaboration& collab) {
            return collab.FetchIssueWatchers(ConfigManager::Load(), issueKey);
        });
}

Result<TrackerIssueVotes> AppController::FetchIssueVotes(const std::string& issueKey) const {
    return smatchet::collab::CollaborationResultToResult<TrackerIssueVotes>(FetchIssueVotesTyped(issueKey));
}

Result<TrackerIssueVotes, TrackerError> AppController::FetchIssueVotesTyped(const std::string& issueKey) const {
    return callFocusedCollaboration_<TrackerIssueVotes>(
        "FetchIssueVotes", issueKey,
        [&issueKey](ITrackerCollaboration& collab) { return collab.FetchIssueVotes(ConfigManager::Load(), issueKey); });
}

Result<std::vector<TrackerUser>> AppController::SearchUsersByQuery(const std::string& query) const {
    return smatchet::collab::CollaborationResultToResult<std::vector<TrackerUser>>(SearchUsersByQueryTyped(query));
}

Result<std::vector<TrackerUser>, TrackerError> AppController::SearchUsersByQueryTyped(const std::string& query) const {
    return callFocusedCollaboration_<std::vector<TrackerUser>>(
        "SearchUsersByQuery", TruncateForLog(query, 120),
        [&query](ITrackerCollaboration& collab) { return collab.SearchUsersByQuery(ConfigManager::Load(), query); });
}

Result<std::vector<TrackerUser>, TrackerError>
AppController::SearchUsersForBackendTyped(const std::string& expectedCacheBackendKey, const std::string& query) const {
    return callPaneBoundPeople_("SearchUsersForBackendTyped", TruncateForLog(query, 120), expectedCacheBackendKey,
                                [&query](ITrackerCollaboration& collab, const TrackerConfig& cfg) {
                                    return collab.SearchUsersByQuery(cfg, query);
                                });
}

Result<std::vector<TrackerUser>, TrackerError>
AppController::FetchUsersByAccountIdsForBackendTyped(const std::string& expectedCacheBackendKey,
                                                     const std::vector<std::string>& accountIds) const {
    return callPaneBoundPeople_("FetchUsersByAccountIdsForBackendTyped", std::to_string(accountIds.size()) + " id(s)",
                                expectedCacheBackendKey,
                                [&accountIds](ITrackerCollaboration& collab, const TrackerConfig& cfg) {
                                    return collab.FetchUsersByAccountIds(cfg, accountIds);
                                });
}

Result<std::vector<TrackerUser>, TrackerError> AppController::callPaneBoundPeople_(
    const char* what, const std::string& subject, const std::string& expectedCacheBackendKey,
    const std::function<Result<std::vector<TrackerUser>, TrackerError>(ITrackerCollaboration&, const TrackerConfig&)>&
        call) const {
    using CallResult = Result<std::vector<TrackerUser>, TrackerError>;
    // The config is loaded once: the Jira client takes its site and token from it, so the config that is checked
    // has to be the one that is sent.
    const TrackerConfig cfg = ConfigManager::Load();
    const std::string requestJiraSiteKey = smatchet::cache_keys::ActiveJiraSiteCacheKey(cfg);
    // The key checked here and the backend called below are read from this one latched context.
    const GridLiveContext& ctx = focusedContext();
    const std::string paneKey = ctx.CacheBackendKeyCopy();
    TrackerError refused =
        smatchet::collab::PaneBoundSearchPrecondition(expectedCacheBackendKey, paneKey, requestJiraSiteKey);
    if (!refused.IsOk()) {
        LOG_WARN("AppController::%s refused: latched=%s pane=%s config=%s", what,
                 smatchet::cache_keys::DescribeCacheBackendKey(expectedCacheBackendKey).c_str(),
                 smatchet::cache_keys::DescribeCacheBackendKey(paneKey).c_str(),
                 smatchet::cache_keys::DescribeCacheBackendKey(requestJiraSiteKey).c_str());
        return CallResult::Err(std::move(refused));
    }
    CallResult outcome = callCollaborationOn_<std::vector<TrackerUser>>(
        ctx, what, subject, [&cfg, &call](ITrackerCollaboration& collab) { return call(collab, cfg); });
    // The key above and the backend the call latches are two reads, so a tracker change between them could pair the
    // latched key with another tracker's backend. Re-check the focused pane after the call and drop the ids rather
    // than credit them to the latched site.
    if (outcome.has_value()) {
        TrackerError raced = smatchet::collab::PaneBoundSearchPrecondition(
            expectedCacheBackendKey, focusedContext().CacheBackendKeyCopy(), requestJiraSiteKey);
        if (!raced.IsOk()) {
            LOG_WARN("AppController::%s dropped: focused pane changed during the call", what);
            return CallResult::Err(std::move(raced));
        }
    }
    return outcome;
}

bool AppController::FocusedBackendSupportsMentions() const {
    const std::shared_ptr<ITrackerBackend> backend = std::atomic_load(&focusedContext().Backend);
    if (!backend) {
        return false;
    }
    const ITrackerCollaboration* collaboration = backend->Collaboration();
    return collaboration != nullptr && collaboration->SupportsMentions();
}

Result<std::vector<TrackerIssueComment>> AppController::FetchIssueComments(const std::string& issueKey) {
    return smatchet::collab::CollaborationResultToResult<std::vector<TrackerIssueComment>>(
        FetchIssueCommentsTyped(issueKey));
}

Result<std::vector<TrackerIssueComment>, TrackerError>
AppController::FetchIssueCommentsTyped(const std::string& issueKey) {
    return callFocusedCollaboration_<std::vector<TrackerIssueComment>>(
        "FetchIssueComments", issueKey,
        [&issueKey](ITrackerCollaboration& collab) { return collab.FetchIssueComments(issueKey); });
}

Result<std::vector<TrackerIssueComment>, TrackerError>
AppController::FetchIssueCommentsTyped(const PendingActionTarget& target, const std::string& issueKey) {
    return callCollaborationOnBackend_<std::vector<TrackerIssueComment>>(
        target.Backend, "FetchIssueComments", issueKey,
        [&issueKey](ITrackerCollaboration& collab) { return collab.FetchIssueComments(issueKey); });
}

void AppController::UpdateCachedCommentsFromThread(const std::string& paneKey, const std::string& issueId,
                                                   const std::vector<TrackerIssueComment>& comments,
                                                   bool afterOwnPost) {
    const PendingActionTarget shown = LatchPendingActionTarget(); // a later swap is refused by its generation
    if (shown.BackendKey != paneKey && // the same user may have become known since the thread was asked for
        !smatchet::cache_keys::IsSameLinearSiteIdentified(ConfigManager::Load(), paneKey, shown.BackendKey)) {
        LOG_INFO("Comments of '%s' arrived after the pane switched tracker, site or account; not stored",
                 issueId.c_str());
        return;
    }
    UpdateCachedCommentsFromThread(shown, issueId, comments, afterOwnPost);
}

void AppController::UpdateCachedCommentsFromThread(const PendingActionTarget& target, const std::string& issueId,
                                                   const std::vector<TrackerIssueComment>& comments,
                                                   bool afterOwnPost) {
    // issue-comments fix (#1291, extended) — after a comment-thread fetch (comments modal open,
    // post-success re-fetch, or the grid tooltip's first-hover lazy fetch), push the observed
    // thread into the cached ticket so the grid reflects it without a full re-sync: the numeric
    // `comments` count AND the flattened `comment` blob the Comments-cell tooltip renders. The
    // blob is formatted once here (FormatCommentBlob — the same pipeline the Jira search mapper
    // uses), never per frame. Called on the UI thread from a main-thread post-back (mirrors the
    // optimistic-update pattern: mutate a ticket copy → UpdateTicket → SaveTicket + grid refresh).
    // Skips when both values are unchanged, so a routine modal-open fetch causes no grid churn.
    if (!ShowsRowsOf_(target.BackendKey)) {
        LOG_INFO("Comments of '%s' are not stored: the settings name another Linear user by now", issueId.c_str());
        return;
    }
    const std::shared_ptr<const std::vector<CachedTicket>> snapshot = TicketsSnapshotForTarget_(target);
    if (!snapshot) {
        return;
    }
    const std::string newCount = std::to_string(comments.size());
    const std::string newBlob = smatchet::tracker::FormatCommentBlob(comments);
    // The structured thread is what the comments modal shows offline (Pillar 6); the blob alone
    // is capped display text.
    const std::string newThread = smatchet::tracker::SerializeCommentThread(comments);
    for (const CachedTicket& ticket : *snapshot) {
        if (ticket.id != issueId) {
            continue;
        }
        const auto threadIt = ticket.fieldRichValues.find(kCommentThreadRichKey);
        const bool threadSame =
            threadIt == ticket.fieldRichValues.end() ? newThread.empty() : threadIt->second == newThread;
        if (ticket.GetFieldValueRef("comments") == newCount && ticket.GetFieldValueRef("comment") == newBlob &&
            threadSame && !afterOwnPost) {
            // No change (avoid a needless grid refresh). After the user's own post the row is recorded all the same: an
            // earlier read may have brought the comment without protecting it.
            return;
        }
        CachedTicket updated = ticket;
        updated.fieldValues["comments"] = newCount;
        updated.fieldValues["comment"] = newBlob;
        if (newThread.empty()) {
            updated.fieldRichValues.erase(kCommentThreadRichKey);
        } else {
            updated.fieldRichValues[kCommentThreadRichKey] = newThread;
        }
        if (GridLiveContext* const ctx = liveContextForTarget_(target)) {
            UpdateTicketInContext_(*ctx, target.BackendGeneration, updated, /*userEdit=*/afterOwnPost);
        }
        return;
    }
}

Result<std::vector<std::string>> AppController::FetchUserGroupNames(const std::string& accountId) const {
    return FetchPaneUserGroupNames(std::string(), accountId); // no pane has an empty id: the focused one answers
}

LatchedBackend AppController::latchPaneBackendOffUi_(const std::string& paneId) const {
    const GridLiveContext* const own = FindPaneContext_(paneId);
    return (own != nullptr ? own : focusedContextPtr_.load())->LatchBackend();
}

namespace {

constexpr const char* kPaneShowsOtherSite = "This grid now shows another tracker site than the one this user is from.";

// Readies an activity lookup (groups, members, activity) of the client `latched`: the configuration it runs with in
// `cfg`, or the reason it must not run. The configuration must name the site the client is of. In a site change
// either one can be ahead of the other, and the answer would then be another site's (#2990).
std::string PrepareActivityLookup(const LatchedBackend& latched, const std::string& siteKey, TrackerConfig& cfg) {
    if (!latched.Backend) {
        return "Tracker backend is not initialized.";
    }
    if (!latched.Backend->Activity()) {
        return "Tracker backend does not support activity features.";
    }
    if (!siteKey.empty() && siteKey != latched.CacheKey) {
        LOG_INFO("User lookup refused: the pane shows %s, the user is from %s",
                 smatchet::cache_keys::DescribeCacheBackendKey(latched.CacheKey).c_str(),
                 smatchet::cache_keys::DescribeCacheBackendKey(siteKey).c_str());
        return kPaneShowsOtherSite;
    }
    if (!ResolvePaneFetchConfig(latched.CacheKey, ConfigManager::Load(), std::string(), cfg)) {
        LOG_INFO("User lookup refused: the settings name another site than the pane's %s",
                 smatchet::cache_keys::DescribeCacheBackendKey(latched.CacheKey).c_str());
        return "The settings name another tracker site than this grid. Try again in a moment, or sync the grid.";
    }
    return std::string();
}

} // namespace

Result<std::vector<std::string>> AppController::FetchPaneUserGroupNames(const std::string& paneId,
                                                                        const std::string& accountId,
                                                                        const std::string& siteKey,
                                                                        const std::function<bool()>& cancelled) const {
    using GroupNamesResult = Result<std::vector<std::string>>;
    const LatchedBackend latched = latchPaneBackendOffUi_(paneId);
    TrackerConfig cfg;
    const std::string refusal = PrepareActivityLookup(latched, siteKey, cfg);
    if (!refusal.empty()) {
        return GroupNamesResult::Err(refusal);
    }
    ITrackerActivity* const activity = latched.Backend->Activity();
    Result<std::vector<std::string>, TrackerError> fetched = activity->FetchUserGroupNames(cfg, accountId, cancelled);
    if (!fetched && fetched.error().Kind == TrackerErrorKind::Cancelled) {
        return GroupNamesResult::Err(fetched.error().Detail); // no failure, and no sign of a tracker
    }
    GroupNamesResult outcome =
        smatchet::collab::CollaborationResultToResult<std::vector<std::string>>(std::move(fetched));
    if (!outcome.has_value()) {
        LOG_ERROR("AppController::FetchPaneUserGroupNames failed pane=%s account=%s err=%s", paneId.c_str(),
                  TruncateForLog(accountId, 40).c_str(), outcome.error().c_str());
        return outcome;
    }
    requestDeferredLiveTrackerBackendSuccessNotify_();
    return outcome;
}

bool AppController::PaneSupportsActivity(const std::string& paneId) const {
    std::shared_ptr<ITrackerBackend> backend = std::atomic_load(
        &paneContextOrFocused_(paneId)
             .Backend); // latch: live tracker swap (SetBackend) must not free the backend mid-call (ADR 0012)
    return backend && backend->Activity() != nullptr;
}

Result<std::vector<TrackerActivityEntry>>
AppController::FetchPaneUserActivity(const std::string& paneId, const std::string& accountId,
                                     const std::string& dayFrom, const std::string& dayTo,
                                     const std::string& projectScope, TrackerActivityProgress& progress,
                                     const std::string& siteKey, const std::function<bool()>& cancelled) const {
    using ActivityResult = Result<std::vector<TrackerActivityEntry>>;
    const LatchedBackend latched = latchPaneBackendOffUi_(paneId);
    TrackerConfig cfg;
    const std::string refusal = PrepareActivityLookup(latched, siteKey, cfg);
    if (!refusal.empty()) {
        return ActivityResult::Err(refusal);
    }
    ITrackerActivity* const activity = latched.Backend->Activity();
    // The cancel must reach this client even after the pane switched tracker or the focus moved (#3146).
    {
        std::lock_guard<std::mutex> lk(activityScansMutex_);
        activityScans_[paneId] = latched.Backend;
    }
    // progress stays a reference param — the worker streams live progress into it during the
    // multi-second fetch; only the entries payload + error fold into the Result.
    Result<std::vector<TrackerActivityEntry>, TrackerError> fetched =
        activity->FetchUserActivity(cfg, accountId, dayFrom, dayTo, projectScope, progress, cancelled);
    if (!fetched && fetched.error().Kind == TrackerErrorKind::Cancelled) {
        return ActivityResult::Err(fetched.error().Detail); // the window closed: no failure, and no sign of a tracker
    }
    ActivityResult outcome =
        smatchet::collab::CollaborationResultToResult<std::vector<TrackerActivityEntry>>(std::move(fetched));
    if (!outcome.has_value()) {
        LOG_ERROR("AppController::FetchPaneUserActivity failed pane=%s account=%s err=%s", paneId.c_str(),
                  TruncateForLog(accountId, 40).c_str(), outcome.error().c_str());
        return outcome;
    }
    requestDeferredLiveTrackerBackendSuccessNotify_();
    return outcome;
}

void AppController::ClearPaneUserActivity(const std::string& paneId) const {
    std::shared_ptr<ITrackerBackend> scanned;
    {
        std::lock_guard<std::mutex> lk(activityScansMutex_);
        const std::map<std::string, std::weak_ptr<ITrackerBackend>>::iterator it = activityScans_.find(paneId);
        if (it != activityScans_.end()) {
            scanned = it->second.lock();
            activityScans_.erase(it);
        }
    }
    if (!scanned) {
        scanned = std::atomic_load(&paneContextOrFocused_(paneId).Backend); // latch (ADR 0012)
    }
    if (scanned && scanned->Activity()) {
        scanned->Activity()->ClearUserActivity();
    }
}

Result<std::vector<TrackerUser>> AppController::FetchPaneGroupMembers(const std::string& paneId,
                                                                      const std::string& groupName, bool forceReload,
                                                                      const std::string& siteKey,
                                                                      const std::function<bool()>& cancelled) {
    using MembersResult = Result<std::vector<TrackerUser>>;
    // Runs on a User Info worker (Issue #1457). A pane without a context falls back to the focused one, as
    // paneContextOrFocused_ does.
    GridLiveContext* const own = FindPaneContext_(paneId);
    GridLiveContext* const ctx = own != nullptr ? own : focusedContextPtr_.load();
    const LatchedBackend latched = ctx->LatchBackend(); // client and site as one value (ADR 0012, #2990)
    if (!siteKey.empty() && siteKey != latched.CacheKey) {
        return MembersResult::Err(kPaneShowsOtherSite); // its held members are another site's too
    }
    if (!forceReload) {
        std::vector<TrackerUser> held;
        if (ctx->groupRoster.TryGet(latched.CacheKey, groupName, held)) {
            return MembersResult::Ok(std::move(held)); // no HTTP, no success-notify
        }
    }
    TrackerConfig cfg;
    const std::string refusal = PrepareActivityLookup(latched, siteKey, cfg);
    if (!refusal.empty()) {
        return MembersResult::Err(refusal);
    }
    Result<std::vector<TrackerUser>, TrackerError> fetched =
        latched.Backend->Activity()->FetchGroupMembers(cfg, groupName, cancelled);
    if (!fetched && fetched.error().Kind == TrackerErrorKind::Cancelled) {
        return MembersResult::Err(fetched.error().Detail); // no failure, and no sign of a tracker
    }
    MembersResult outcome = smatchet::collab::CollaborationResultToResult<std::vector<TrackerUser>>(std::move(fetched));
    if (outcome.has_value()) {
        requestDeferredLiveTrackerBackendSuccessNotify_();
    } else {
        LOG_ERROR("AppController::FetchPaneGroupMembers failed pane=%s group=%s err=%s", paneId.c_str(),
                  TruncateForLog(groupName, 40).c_str(), outcome.error().c_str());
    }
    // Only the pane that asked keeps the answer (a fallback pane's roster in the focused context would mix trackers),
    // and only while it shows the site that answered. Writing into a retired husk is a harmless no-op.
    if (own != nullptr && outcome.has_value() && ctx->LatchBackend().Generation == latched.Generation) {
        ctx->groupRoster.Store(latched.CacheKey, groupName, outcome.value());
    }
    return outcome;
}
