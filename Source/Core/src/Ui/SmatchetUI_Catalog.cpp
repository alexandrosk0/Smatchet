// SmatchetUI_Catalog.cpp — the grid's field catalog (its fetch on a worker, the saved copy that can stand in for it,
// applying the result) and the first ticket sync. A SmatchetUI.cpp companion.

#include "SmatchetUI_Internal.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of SmatchetUI.cpp, a companion TU whose catalog fetch and first sync call AppController methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "FieldCatalogCache.h"
#include "Logger.h"
#include "LookupPayloadsPure.h"
#include "NavigationHistory.h"
#include "ProjectResolver.h"
#include "Sync/CatalogRestorePure.h"
#include "Sync/LookupFreshnessPure.h"
#include "TimeNowPure.h"
#include "Tracker/TrackerBackendKind.h"

#include <chrono>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

/// The project the field catalog is scoped to for a view's JQL: the one value both the catalog fetch and the
/// startup-skip decision (a saved snapshot must have been saved for the same project) must agree on.
static std::string ResolveCatalogProjectKey(const std::shared_ptr<ITrackerBackend>& backend,
                                            const TrackerConfig& fetchCfg, const std::string& activeViewJql) {
    // Plane keeps its own resolver (its project is a UUID read from the view or the config query).
    if (smatchet::tracker::IsPlaneBackendType(fetchCfg.TrackerType) && backend != nullptr) {
        return smatchet::ResolvePlaneOperationProject(&backend->Connectivity(), activeViewJql, fetchCfg.JqlQuery);
    }
    return smatchet::ResolveProjectForDraft(backend ? &backend->Connectivity() : nullptr, activeViewJql, std::string(),
                                            std::string());
}

// The grid's catalog fetch, run on a worker: fills `result`, which the UI thread applies.
static void FetchGridFieldCatalogInto(FieldCatalogFetchResult& result, const TrackerConfig& fetchCfg,
                                      const std::string& activeViewJql,
                                      const std::shared_ptr<ITrackerBackend>& latchedBackend,
                                      const std::string& cacheBackendKey) {
    result.BackendKey = ConfigManager::NormalizeViewsBackendKey(fetchCfg.TrackerType);
    result.CacheBackendKey = cacheBackendKey;
    const std::shared_ptr<ITrackerBackend> backend = latchedBackend;
    const std::string projectKey = ResolveCatalogProjectKey(backend, fetchCfg, activeViewJql);
    result.ProjectKey = projectKey;
    std::string error;
    TrackerFieldCatalogResult catalog;
    if (!backend) {
        error = "Tracker backend is not initialized.";
        result.Ok = false;
        result.Error = error;
        return;
    }
    if (!backend->FieldCatalog()) {
        error = "FetchFieldCatalog is not supported by this backend.";
        result.Ok = false;
        result.Error = error;
        return;
    }
    auto catalogResult = backend->FieldCatalog()->FetchFieldCatalog(fetchCfg, projectKey);
    result.Ok = static_cast<bool>(catalogResult);
    if (!result.Ok) {
        result.Error = catalogResult.error().Detail;
        result.ErrorTransient = catalogResult.error().IsRetryable();
        return;
    }
    catalog = std::move(catalogResult.value());
    FieldCatalogCache::FillIncompleteOptionsFromSnapshot(fetchCfg, projectKey, catalog);
    result.Fields = std::move(catalog.Fields);
    result.Components = std::move(catalog.Components);
    result.IssueTypeMeta = std::move(catalog.IssueTypeMeta);
    result.Users = std::move(catalog.Users);
    result.Warning = std::move(catalog.Warning);
    // Serialized here, off the UI thread, for the offline copy of the roster (Pillar 6). The fetch and the
    // stored row have separate caps (jira_users_max_pages, lookup_max_stored_users), and SerializeUsers keeps
    // only a prefix past the stored cap. A partial roster is never saved: the older full row stays instead.
    if (result.Users.size() > smatchet::lookup::MaxStoredUsers()) {
        LOG_WARN("SmatchetUI: user roster (%zu users) is over lookup_max_stored_users (%zu); not saving it for "
                 "offline use",
                 result.Users.size(), smatchet::lookup::MaxStoredUsers());
    } else if (!result.Users.empty()) {
        result.UsersPayloadJson = smatchet::lookup::SerializeUsers(result.Users);
        if (result.UsersPayloadJson.empty()) {
            LOG_WARN("SmatchetUI: user roster too large to save for offline use (%zu users)", result.Users.size());
        }
    }
}

// A fetch that threw still answers for its tracker and project, so the UI's failure path restores that
// project's saved catalog. Nothing else it filled in is kept.
static FieldCatalogFetchResult FailedGridCatalogFetch(const FieldCatalogFetchResult& partial, std::string error) {
    FieldCatalogFetchResult failed;
    failed.BackendKey = partial.BackendKey;
    failed.CacheBackendKey = partial.CacheBackendKey;
    failed.ProjectKey = partial.ProjectKey;
    failed.Ok = false;
    failed.Error = std::move(error);
    return failed;
}

static std::future<FieldCatalogFetchResult>
StartFieldCatalogFetchAsync(AppController& app, const TrackerConfig& fetchCfg, const std::string& activeViewJql) {
    // Latch backend on the UI thread: focusedContext().Backend can become null while the worker
    // runs (multi-grid Slice 3 — focus moves to a freshly spun-up pane before its sync swaps
    // a backend in). FetchFieldCatalog re-reads focusedContext() and would fail spuriously.
    const std::shared_ptr<ITrackerBackend> latchedBackend = app.BackendShared();
    const std::string cacheBackendKey = app.FocusedCacheBackendKey();
    return std::async(std::launch::async, [fetchCfg, activeViewJql, latchedBackend, cacheBackendKey]() {
        FieldCatalogFetchResult result;
        try {
            FetchGridFieldCatalogInto(result, fetchCfg, activeViewJql, latchedBackend, cacheBackendKey);
        } catch (const std::exception& ex) {
            result = FailedGridCatalogFetch(result, std::string("Field catalog load failed: ") + ex.what());
        } catch (...) {
            result = FailedGridCatalogFetch(result, "Field catalog load failed.");
        }
        return result;
    });
}

namespace {
// A saved catalog still inside its lifetime that covers every column of the active view stands in for the
// startup fetch (offline-first: it is what the grid draws, with a "saved" cue); one refresh is scheduled for
// when it expires.
void TrySkipStartupCatalogFetch(AppController& app, UiDrawSession& d, const ViewDefinition* skipView) {
    std::vector<std::string> catalogIds;
    const std::shared_ptr<const std::vector<TrackerField>> catalog = app.GetAvailableFields();
    for (const TrackerField& f : *catalog) {
        catalogIds.push_back(f.Id);
    }
    const std::int64_t nowUnix = TimeNowPure::NowUnixSeconds();
    const std::int64_t savedUnix = app.StartupCatalogSnapshotSavedUnix();
    // The snapshot is only a stand-in for the fetch the view would make: same project scope, or it is
    // missing the project-scoped data (component options) that fetch brings.
    // UI thread: only the pure query parse is allowed here. Plane's resolver may list projects over the
    // network when the query names none, so a Plane startup never skips (the worker fetch resolves it).
    const bool pureResolve = !smatchet::tracker::IsPlaneBackendType(d.cfg.TrackerType);
    const std::string viewProjectKey =
        pureResolve ? ResolveCatalogProjectKey(app.BackendShared(), d.cfg, skipView ? skipView->Jql : d.cfg.JqlQuery)
                    : std::string();
    if (pureResolve &&
        smatchet::sync::CanSkipCatalogFetch(savedUnix, nowUnix, d.cfg.FieldCatalogRefreshTtlSec,
                                            skipView ? skipView->Fields : std::vector<std::string>(), catalogIds,
                                            app.StartupCatalogSnapshotProjectKey(), viewProjectKey)) {
        d.fieldCatalogFetchStarted = true;
        d.catalogServedFromSnapshot = true;
        d.catalogSnapshotRefreshAtUnix =
            nowUnix + smatchet::sync::SecondsUntilLookupStale(savedUnix, nowUnix, d.cfg.FieldCatalogRefreshTtlSec);
        app.SeedAvailableUsersFromStoreAsync(); // the roster the skipped fetch would have brought
        LOG_INFO("SmatchetUI: saved field catalog is fresh; skipping the startup catalog fetch.");
    }
}

// Consumes the finished catalog fetch (if any) into the AppController. Returns false when the result belonged to
// another pane's site and was discarded (the caller ends the frame; a refetch is queued).
bool ApplyReadyFieldCatalogFetch(AppController& app, UiDrawSession& d) {
    if (d.fieldCatalogLoading && d.fieldCatalogFuture.valid() &&
        d.fieldCatalogFuture.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        try {
            FieldCatalogFetchResult result = d.fieldCatalogFuture.get();
            // Same tracker kind is not enough: focus may have moved to a pane on another site of that
            // kind, whose catalog and users these are not.
            if (result.BackendKey != ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType) ||
                result.CacheBackendKey != app.FocusedCacheBackendKey()) {
                d.fieldCatalogLoading = false;
                d.triggerCatalogRefetch = true;
                return false;
            }
            // The result belongs to the pane and configuration latched when the fetch started (#2328): applied there,
            // keyed by them, and dropped if that pane has since switched tracker or site or cleared its catalog. If
            // focus moved to another pane of the same site meanwhile, that pane fetches its own.
            const GridCatalogFetchLatch& latch = d.fieldCatalogFetchLatch;
            if (!app.IsGridCatalogFetchForFocusedPane(latch)) {
                d.triggerCatalogRefetch = true;
            }
            if (result.Ok) {
                // The project the fetch was scoped to keys the snapshot (the project-scoped cache entry carries
                // Phase-3 component options) and is pinned with the catalog.
                const bool applied = app.ApplyGridFieldCatalogResult(
                    latch, d.fieldCatalogFetchConfig, result.ProjectKey, std::move(result.Fields),
                    std::move(result.Components), std::move(result.IssueTypeMeta), std::string(), false);
                // Push the fetched user list into the AppController cache so JQL
                // autocomplete can suggest assignees / reporters by display name. A catalog fetch still
                // succeeds when its user lookup fails (the catalog carries a Warning and no users), so an
                // empty list keeps the roster seeded from the store and never overwrites the saved one. The
                // roster belongs to the site, which the check above matched to the focused pane, so it is kept
                // even when the catalog itself was dropped; the catalog's warning is shown only with its catalog.
                if (!result.Users.empty()) {
                    app.SetAvailableUsers(std::move(result.Users));
                    app.SaveAvailableUsersForOfflineAsync(result.CacheBackendKey, std::move(result.UsersPayloadJson));
                }
                if (applied && app.IsGridCatalogFetchForFocusedPane(latch)) {
                    d.fieldCatalogWarning = result.Warning;
                }
            } else if (result.Error.find("Tracker backend is not initialized") != std::string::npos) {
                d.fieldCatalogLoading = false;
                d.fieldCatalogFetchStarted = false;
                d.triggerCatalogRefetch = true;
            } else {
                // The failure is the fetch's project's too: its offline snapshot is the one to restore.
                app.ApplyGridFieldCatalogResult(latch, d.fieldCatalogFetchConfig, result.ProjectKey, {}, {}, {},
                                                result.Error.empty() ? std::string("Failed to fetch field catalog.")
                                                                     : result.Error,
                                                result.ErrorTransient);
                d.fieldCatalogWarning.clear();
            }
        } catch (const std::exception& ex) {
            // No result, so no resolved project: the failure restores the latched pane's unscoped snapshot.
            app.ApplyGridFieldCatalogResult(d.fieldCatalogFetchLatch, d.fieldCatalogFetchConfig, std::string(), {}, {},
                                            {}, std::string("Field catalog load failed: ") + ex.what(), false);
            d.fieldCatalogWarning.clear();
            LOG_ERROR("SmatchetUI: field catalog future exception: %s", ex.what());
        } catch (...) {
            app.ApplyGridFieldCatalogResult(d.fieldCatalogFetchLatch, d.fieldCatalogFetchConfig, std::string(), {}, {},
                                            {}, "Field catalog load failed.", false);
            d.fieldCatalogWarning.clear();
            LOG_ERROR("SmatchetUI: field catalog future unknown exception");
        }
        d.fieldCatalogLoading = false;
    }
    return true;
}

// First initial-view apply: persist the config, clear the sync warning, and kick the focused pane's live sync
// (unless a same-frame backend switch asked to suppress it).
void StartInitialTicketSync(AppController& app, UiDrawSession& d) {
    // Pillar 2 (#2145 audit): this block re-runs every frame until the grid panes are
    // loaded (neither latch is set on that path), so the save is repeating, not one-shot.
    // `d.cfg` is passed by pointer to the sync kicks below, so deferring only the disk
    // write changes nothing they observe.
    smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    app.ClearLastTrackerTicketSyncWarning();
    // Initial refresh already covers a same-frame connectivity-recovery latch; skip the
    // follow-up resync on the next frame (would duplicate SyncWithBackend / toasts).
    d.connectivityRecoveryTicketResyncPending = false;
    const bool suppressKeyMatches =
        d.suppressNextBackendSwitchInitialSyncKey == ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
    const bool suppressThisKick = d.suppressNextBackendSwitchInitialSync && suppressKeyMatches;
    // Consume-once either way — a stale latch (key mismatch, e.g. a same-frame
    // Preferences backend switch) must not survive to swallow a later sync.
    d.suppressNextBackendSwitchInitialSync = false;
    d.suppressNextBackendSwitchInitialSyncKey.clear();
    if (suppressThisKick) {
        d.initialTicketSyncStarted = true;
        d.appliedInitialView = true;
    } else if (d.gridPanesLoaded && !d.gridPanes.empty()) {
        const GridPane& focused = d.focusedPane();
        if (!app.IsPaneSyncLive(focused.id)) {
            TrackerConfig paneCfg = d.cfg;
            if (!focused.backendKey.empty()) {
                paneCfg.TrackerType = focused.backendKey;
            }
            app.EnsurePaneLiveSyncStarted(focused.id, paneCfg, focused.viewId);
        }
        d.initialTicketSyncStarted = true;
        d.appliedInitialView = true;
    }
    // else: panes not loaded yet — drawGridPaneWindows kicks the focused pane same
    // frame (EnsurePanesLoaded + SetFocusedPane) and marks initialTicketSyncStarted.
}
} // namespace

// Fetch field catalog on first draw and trigger initial backend sync with configuration persistence.
// Handles grid pane initialization and connectivity recovery sync attempts.
void SmatchetUI::drawEnsureCatalogAndInitialSync(AppController& app, UiDrawSession& d) {
    const auto startCatalogFetch = [&](const TrackerConfig& fetchCfg) {
        if (d.fieldCatalogLoading) {
            return;
        }
        if (!app.BackendShared()) {
            return;
        }
        d.fieldCatalogLoading = true;
        d.fieldCatalogFetchStarted = true;
        d.catalogServedFromSnapshot = false;
        d.catalogSnapshotRefreshAtUnix = 0;
        // Pillar 6: a pane with no users yet shows the roster saved by an earlier session until (or
        // unless) this fetch brings a live one.
        app.SeedAvailableUsersFromStoreAsync();
        const ViewDefinition* activeView = ViewState.GetActiveView();
        const std::string jql = activeView ? activeView->Jql : fetchCfg.JqlQuery;
        // Latched with the backend StartFieldCatalogFetchAsync latches: the result is applied to this pane, keyed by
        // this configuration, or dropped (#2328). Focus moving to another pane of the same site does not redirect
        // it; one on another site discards it first (ApplyReadyFieldCatalogFetch).
        d.fieldCatalogFetchLatch = app.LatchGridCatalogFetch();
        d.fieldCatalogFetchConfig = fetchCfg;
        d.fieldCatalogFuture = StartFieldCatalogFetchAsync(app, fetchCfg, jql);
    };

    // A saved catalog still inside its lifetime that covers every column of the active view stands in for the
    // startup fetch (offline-first: it is what the grid draws, with a "saved" cue); one refresh is scheduled for
    // when it expires. Only the first start may skip: later requests are explicit (tracker or preference change).
    // The saved catalog is read on a worker (Pillar 2): the skip decision reads its age, project and columns, so it
    // (and the live fetch it would replace) waits for the read to land, a few frames at most.
    app.PollStartupCatalogRestore();
    const bool catalogRestorePending =
        smatchet::sync::StartupCatalogDecisionMustWait(app.IsStartupCatalogRestorePending());
    if (!catalogRestorePending && !d.fieldCatalogFetchStarted && !d.catalogStartupSkipTried && !d.fieldCatalogLoading) {
        d.catalogStartupSkipTried = true;
        TrySkipStartupCatalogFetch(app, d, ViewState.GetActiveView());
    }
    if (d.catalogSnapshotRefreshAtUnix != 0 && TimeNowPure::NowUnixSeconds() >= d.catalogSnapshotRefreshAtUnix) {
        d.catalogSnapshotRefreshAtUnix = 0;
        d.triggerCatalogRefetch = true; // the snapshot expired: refresh it
    }

    if (!catalogRestorePending && (!d.fieldCatalogFetchStarted || d.triggerCatalogRefetch) && !d.fieldCatalogLoading) {
        d.triggerCatalogRefetch = false;
        startCatalogFetch(d.cfg);
    }

    if (!ApplyReadyFieldCatalogFetch(app, d)) {
        return; // focus moved to another site mid-fetch: the result was discarded and a refetch queued
    }

    if (!d.appliedInitialView) {
        const ViewDefinition* activeView = ViewState.GetActiveView();
        if (activeView) {
            d.cfg.JqlQuery = activeView->Jql;
            d.cfg.SelectedFields = activeView->Fields;
            d.navHistory.Push(NavigationEntry{d.cfg.JqlQuery});
        }
        if (!d.initialTicketSyncStarted) {
            StartInitialTicketSync(app, d);
        }
    }

    else if (d.connectivityRecoveryTicketResyncPending) {
        // In this branch `appliedInitialView` is already true (paired with the `if (!appliedInitialView)` above).
        // Avoid overlapping with an in-flight streaming ticket sync (e.g. initial load): a second
        // SyncWithBackend defers via supersede and replays with a second "Syncing" toast.
        if (app.IsStreamingSyncActive()) {
            return;
        }
        // Pillar 2 (#2145 audit): per-sync path — one write per connectivity recovery, on the
        // frame thread. Same treatment as SyncWithCurrentView; SyncWithBackend reads `d.cfg` by
        // pointer.
        smatchet::config_save::EnqueueTrackerConfig(d.cfg);
        app.ClearLastTrackerTicketSyncWarning();
        d.connectivityRecoveryTicketResyncPending = false;
        app.SyncWithBackend(&d.cfg, &ViewState.GetStore());
    }
}
