// SmatchetGridPaneWindows — dockable grid-pane window host (multi-grid-tabs
// Slice 2, plan item 15, ADR-0018). Owns: pane bootstrap from smatchet_panes.json,
// the once-per-pane window loop over the re-entrant drawActiveProjectWindow,
// focus tracking (which pane drives the single Slice-2 live context), the "+"
// duplicate / close-X requests (applied after the loop; min 1 pane survives),
// and the debounced panes-file save. Stacking/splitting is NATIVE ImGui docking
// — no bespoke tab bar or splitter; dock geometry rides ImGui's .ini.

#include "SmatchetUI.h"
#include "SmatchetGridPaneWindows.h"
#include "SmatchetGridUiSupport.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "DictationInsertionRouter.h"
#include "GridListEdit.h"
#include "Config/CacheBackendKeyPure.h"
#include "ITrackerBackend.h"
#include "KnownJiraProjects.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "Ui/LinkGestureSession.h"
#include "Ui/SmatchetLinkGestureTrackers.h"
#include "Ui/SmatchetUnsavedQuery.h"
#include "SmatchetUiSession.h"
#include "UiPerfMonitor.h"
#include "UiThreadAffinity.h"

#include "imgui.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <string>
#include <unordered_set>
#include <vector>

namespace SmatchetGridPaneWindows {

void EnsurePanesLoaded(UiDrawSession& d) {
    if (d.gridPanesLoaded || !d.cfgInitialized) {
        return;
    }
    // PILLAR2_INLINE // est-latency: ~0.5ms (by analogy with the views read in Views::EnsureLoaded, not measured). A
    // one-shot read per process (the gridPanesLoaded latch) of one small JSON file, or two when no pane is saved: the
    // first frame needs the layout. Nothing is written here. The project owner approved this read as an exception to
    // the no-I/O-on-the-UI-thread rule for #2898. The guard tells the runtime gate that it is the reviewed one.
    const UiThreadAffinity::ScopedAllowInlineRead allowInlineRead;
    bool bootstrapped = false;
    const PersistentPanesFile disk = ConfigManager::LoadPanesOrBootstrap(d.cfg, &bootstrapped);
    if (bootstrapped) {
        smatchet::config_save::EnqueuePersistentPanes(disk); // off the frame thread
    }
    d.gridPanesFromUnreadableFile = disk.FromUnreadableFile;
    if (disk.FromUnreadableFile) {
        ConfigManager::NoteUnreadableLayoutFile(ConfigManager::GetPanesPath());
    }
    // Discard any frame-1 self-healed placeholder — nothing meaningful lives in a
    // pane's runtime state before the first pane-window draw.
    d.gridPanes.clear();
    d.gridPanes.reserve(disk.Panes.size());
    for (const auto& desc : disk.Panes) {
        GridPane pane;
        pane.id = desc.Id;
        pane.title = desc.Title;
        pane.backendKey = desc.BackendKey;
        pane.viewId = desc.ViewId;
        d.gridPanes.push_back(pane);
    }
    d.focusedPaneId = disk.FocusedPaneId;
    if (d.gridPanes.empty()) {
        // LoadPanesOrBootstrap never returns an empty list, but stay crash-proof.
        GridPane fallback;
        fallback.id = "main";
        fallback.title = "Grid";
        d.gridPanes.push_back(fallback);
    }
    if (FindGridPaneById(d.gridPanes, d.focusedPaneId) == nullptr) {
        d.focusedPaneId = d.gridPanes.front().id;
    }
    d.gridPanesLoaded = true;
    // Bootstrap restore is a host-side focus assignment: replay it as a real focus
    // switch so the restored focused pane's saved viewId is ACTIVATED on frame 1
    // (review MEDIUM-3 — without this, startup rendered whatever view happened to
    // be active and the steady-state sync rebound the pane to it).
    d.gridPaneFocusReassigned = true;
    LOG_INFO("GridPaneWindows: loaded %zu pane(s), focused='%s'", d.gridPanes.size(), d.focusedPaneId.c_str());
}

void PersistPanes(const UiDrawSession& d, bool viewsFromUnreadableFile) {
    smatchet::config_save::EnqueuePersistentPanes(
        BuildPersistedPanes(d.gridPanes, d.focusedPaneId, d.gridPanesFromUnreadableFile, viewsFromUnreadableFile));
}

void MarkPanesDirty(UiDrawSession& d) {
    if (!d.gridPanesDirty) {
        d.gridPanesDirty = true;
        d.gridPanesSaveDueAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    }
}

void DrainPanesSaveIfDue(UiDrawSession& d, bool viewsFromUnreadableFile) {
    if (d.gridPanesDirty && std::chrono::steady_clock::now() >= d.gridPanesSaveDueAt) {
        d.gridPanesDirty = false;
        PersistPanes(d, viewsFromUnreadableFile);
    }
}

void FlushPanesSave(UiDrawSession& d, bool viewsFromUnreadableFile) {
    if (!d.gridPanesLoaded || !d.gridPanesDirty) {
        return;
    }
    d.gridPanesDirty = false;
    try {
        PersistPanes(d, viewsFromUnreadableFile);
    } catch (const std::exception& ex) {
        LOG_ERROR("GridPaneWindows: panes save at exit failed: %s", ex.what());
    } catch (...) {
        LOG_ERROR("GridPaneWindows: panes save at exit failed (unknown exception)");
    }
}

namespace {

/// A pane the link gesture opened shows, before its first answer and while offline, only the cached rows of the
/// gesture's keys: without a recorded set its seed would be every cached issue of the site.
void SeedLinkGesturePane(AppController& app, const UiDrawSession& d, const std::string& paneId) {
    const smatchet::linkgesture::Session& s = d.linkGesture;
    const GridPane* pane = FindGridPaneById(d.gridPanes, paneId);
    if (s.stage != smatchet::linkgesture::Stage::AwaitPane || pane == nullptr || pane->viewId != s.viewId ||
        pane->backendKey != s.opened.BackendKey) {
        return;
    }
    app.SeedNewPaneOwnedTicketIds(paneId, d.cfg, pane->backendKey, s.opened.Keys);
}

} // namespace

bool ApplyPaneAddAndCloseRequests(AppController& app, UiDrawSession& d,
                                  const std::unordered_map<std::string, ViewWorkspaceState>& viewBuckets) {
    // Pure core (SmatchetGridPaneWindows_detail.cpp — bucket-A covered); the wrapper
    // only forwards the focus-reassignment report into the session latch the host
    // consumes next frame as a real focus switch (review HIGH-2).
    const bool hadAddRequest = !d.paneAddRequest.sourceId.empty();
    const std::string keyboardPaneId = d.lastPaneFocusReport;
    if (hadAddRequest ||
        std::any_of(d.gridPanes.begin(), d.gridPanes.end(), [](const GridPane& pane) { return !pane.open; })) {
        // The panes, and with them the text of their search boxes, move in memory. A box with the caret registers again
        // when it is drawn.
        for (GridPane& pane : d.gridPanes) {
            g_dictationRouter.UnregisterInputText(pane.gridSearchBuf);
        }
    }
    const detail::PaneRequestApplyOutcome outcome =
        detail::ApplyPaneAddAndCloseRequestsCore(d.gridPanes, d.focusedPaneId, d.paneAddRequest, viewBuckets);
    // The link gesture reads which pane its request made (empty: none was made).
    if (hadAddRequest) {
        d.lastPaneAddCreatedId = outcome.CreatedPaneId;
    }
    if (outcome.FocusReassigned) {
        d.gridPaneFocusReassigned = true;
    }
    detail::PushClosedPanes(d.closedPaneStack, outcome.Closed);
    // The pane that had the keyboard is gone: hand it to the pane taking over and show that tab. Left alone, ImGui
    // gives the keyboard to whatever window was used before (the Log, a side panel), where Ctrl+W does nothing.
    if (outcome.CreatedPaneId.empty() && !keyboardPaneId.empty() &&
        FindGridPaneById(d.gridPanes, keyboardPaneId) == nullptr) {
        if (GridPane* successor = FindGridPaneById(d.gridPanes, d.focusedPaneId)) {
            successor->selectTabFrames = 4;
            d.requestActiveProjectFocus = true;
        }
    }
    if (!outcome.CreatedPaneId.empty()) {
        // Pane ids are recycled, so a brand-new pane can land on a closed pane's id. It must inherit
        // neither that pane's leftover context (its rows would show until the new pane's first answer,
        // and for as long as the tracker is offline) nor its retirement tombstone, which would answer
        // "recorded, empty" to the seed lookup and leave the new pane blank offline (only a completed
        // non-empty full sync clears a tombstone). Erase, don't tombstone: a new pane has no history.
        app.ErasePaneOwnedTicketIds(outcome.CreatedPaneId);
        SeedLinkGesturePane(app, d, outcome.CreatedPaneId);
    }
    return outcome.Changed;
}

} // namespace SmatchetGridPaneWindows

// SmatchetUI members below — need ViewState / gridFrameCtx_ / drawActiveProjectWindow.

namespace {

/// RAII: routes shared grid helpers (header toolbar, cell support, new-issue
/// draft) to THIS pane via UiDrawSession::pane() for the duration of one
/// drawActiveProjectWindow call; resets on every exit path.
struct ScopedActivePaneForDraw {
    UiDrawSession& d;
    ScopedActivePaneForDraw(UiDrawSession& session, GridPane& pane) : d(session) { d.activePaneForDraw = &pane; }
    ~ScopedActivePaneForDraw() { d.activePaneForDraw = nullptr; }
};

} // namespace

namespace {

smatchet::sync::SyncMode SyncModeOf(PaneViewRun run) {
    return run == PaneViewRun::Full ? smatchet::sync::SyncMode::Full : smatchet::sync::SyncMode::Delta;
}

/// Runs the views that panes without the focus owe (GridPane::viewRunOwed): a script gave the pane a view on its way to
/// another one, so no focus switch will. The focused pane is skipped while a switch to it is replayed, which runs its
/// view, and while a pane is requested, because it is left at the end of this frame. Call before that switch: it can
/// load another tracker's views.
void RunViewsOwedByPanesLeft(AppController& app, UiDrawSession& d, const Views& views, bool focusSwitched) {
    const bool focusIsMoving = focusSwitched || !d.paneAddRequest.sourceId.empty();
    for (GridPane& pane : d.gridPanes) {
        if (pane.viewRunOwed == PaneViewRun::None || (pane.id == d.focusedPaneId && focusIsMoving) ||
            !SmatchetGridPaneWindows::detail::PaneViewSelfRepairAllowed(pane.backendKey, views.Backend())) {
            continue; // of another tracker: owed until its views are loaded, by the switch to it at the latest
        }
        const smatchet::sync::SyncMode mode = SyncModeOf(pane.viewRunOwed);
        pane.viewRunOwed = PaneViewRun::None;
        const ViewDefinition* const view = views.Find(pane.viewId);
        if (view == nullptr) {
            continue; // deleted since: the pane falls back to another view on its own
        }
        if (!pane.titleOverridden && pane.title != view->Name) {
            pane.title = view->Name; // the focused pane follows the active view's name by itself
            SmatchetGridPaneWindows::MarkPanesDirty(d);
        }
        TrackerConfig cfg = d.cfg;
        cfg.JqlQuery = view->Jql;
        cfg.SelectedFields = view->Fields;
        ViewsStore store = views.GetStore();
        store.ActiveViewId = view->Id;
        app.RecordPaneSyncKick(pane.id, view->Jql);
        app.SyncPaneWithBackend(pane.id, &cfg, &store, mode);
    }
}

} // namespace

void SmatchetUI::drawGridPaneWindows(AppController& app, UiDrawSession& d) {
    SmatchetGridPaneWindows::EnsurePanesLoaded(d);
    // Bootstrap/restored focus must land before the pane draw loop: catalog fetch,
    // ticket snapshots, and EnsurePaneLiveSyncStarted all read focusedContext().
    // Previously SetFocusedPane ran after the loop, so pane-2 could render while the
    // live context was still kDefaultPaneId ("main") until manual refresh.
    app.SetFocusedPane(d.focusedPaneId);

    // Once-per-frame services that lived in the single-grid window before Slice 2
    // (running them per pane would double background work).
    annotateAnalysisUi_.SetAnnotatePanelOpen(d.showAnnotateAnalysis);
    annotateAnalysisUi_.ServiceBackground();

    // Connectivity banner resolved ONCE per frame for every pane + the edit pump
    // below (was per pane — N visible panes paid N probes per frame).
    const TrackerConnectivityBannerForUi trackerBanner = app.GetTrackerConnectivityBannerForUi(nullptr);

    // One dockable window per pane. The vector is stable across the loop — add/close
    // requests are deferred to ApplyPaneAddAndCloseRequests below.
    d.paneWindowFocusedThisFrame.clear();
    for (size_t i = 0; i < d.gridPanes.size(); ++i) {
        SMATCHET_UI_PERF_SCOPE("pane.render");
        GridPane& pane = d.gridPanes[i];
        pane.focused = (pane.id == d.focusedPaneId);
        if (!pane.focused) {
            // Its unsaved query can be dropped, or edited in another pane of the same view, meanwhile: what it shows
            // when the focus is back is taken as it is, so its new-issue row stays open. Here and not in the pane's own
            // draw: one behind another tab is not drawn.
            pane.draftContextKnown = false;
        }
        ScopedActivePaneForDraw activePane(d, pane);
        drawActiveProjectWindow(app, d, pane, trackerBanner);
        // A grid.search.focus request the header did not take this frame counts down and expires.
        if (pane.gridSearchFocusFramesLeft > 0) {
            --pane.gridSearchFocusFramesLeft;
        }
    }

    // Focus switch: the pane whose window holds ImGui focus becomes the focused pane —
    // global actions + the AppController focused-context delegators follow it (every
    // visible pane is live since Slice 3; focus only selects the delegator target).
    // A host-side reassignment from last
    // frame (focused-pane close / "+" duplicate / bootstrap restore) replays as a
    // real switch via d.gridPaneFocusReassigned so the new focused pane's saved
    // view gets activated (review HIGH-2 / MEDIUM-3 — without it, focusSwitched
    // stayed false and the steady-state sync rebound the survivor to the CLOSED
    // pane's still-active view, then persisted the loss).
    // Debounce focus switches across two consecutive frames. With two split panes
    // visible at once on different backends, adopting the focused pane rewrites the
    // session-global cfg.TrackerType (+ Save + ViewState reload + the
    // lastViewsBackendKey session reset); that global churn perturbs which split
    // window holds ImGui nav focus, flipping the report to the sibling next frame and
    // re-triggering adoption — an infinite cross-backend ping-pong. Requiring
    // the same pane to report focus on two frames in a row drops single-frame nav
    // bounces while a genuine click (focus held for many frames) still switches with
    // only one frame of latency.
    const std::string focusReport = d.paneWindowFocusedThisFrame;
    const bool rawFocusMoved = !focusReport.empty() && focusReport != d.focusedPaneId;
    const bool windowFocusMoved = rawFocusMoved && focusReport == d.lastPaneFocusReport;
    // Same two-frame rule for the last-used order a close falls back on.
    if (!focusReport.empty() && focusReport == d.lastPaneFocusReport) {
        SmatchetGridPaneWindows::detail::NotePaneKeyboard(d.gridPanes, focusReport);
    }
    d.lastPaneFocusReport = focusReport;
    const bool focusSwitched = windowFocusMoved || d.gridPaneFocusReassigned;
    d.gridPaneFocusReassigned = false; // consume-once
    if (windowFocusMoved) {
        SMATCHET_UI_PERF_SCOPE("pane.switch");
        d.focusedPaneId = d.paneWindowFocusedThisFrame;
        SmatchetGridPaneWindows::MarkPanesDirty(d);
    }
    for (GridPane& pane : d.gridPanes) {
        pane.focused = pane.id == d.focusedPaneId; // a click can have moved the focus since the draw above
    }
    RunViewsOwedByPanesLeft(app, d, ViewState, focusSwitched);
    // Multi-grid Slice 3: AppController's focused-context delegators follow the UI's
    // focused pane (cheap early-out when unchanged). Must land BEFORE the focus-switch
    // sync below so SyncWithCurrentView targets the newly focused pane's OWN context.
    app.SetFocusedPane(d.focusedPaneId);
    if (GridPane* focused = FindGridPaneById(d.gridPanes, d.focusedPaneId)) {
        syncFocusedPaneWithActiveView(app, d, *focused, focusSwitched);
    }

    // Deferred toolbar actions ({paneId, kind} latch — review MEDIUM-2, extended to
    // "+ New Issue" by plan item 19): a click in a not-yet-focused pane is applied
    // HERE, after the focus/view switch above landed, so the action targets the
    // clicked pane's view/context — not the previously focused pane's.
    drainPaneDeferredActions(app, d);

    pumpGridFieldEditsOncePerFrame(app, d, trackerBanner);

    // A "+" caret Jira site row (#2444): switch the global active site before the new pane is
    // created, so its first sync and cache key resolve to that site. The focused pane follows the
    // switch only when it is itself a Jira pane. An unknown host (site removed since the click)
    // degrades to a plain new pane.
    if (!d.paneAddRequest.sourceId.empty() && !d.paneAddRequest.targetJiraDomain.empty() &&
        !dropUnsafeLinkGestureSwitch(app, d)) {
        const bool focusedIsJira = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType) == "Jira";
        if (!switchActiveJiraSite(app, d, d.paneAddRequest.targetJiraDomain, focusedIsJira)) {
            d.paneAddRequest.targetJiraDomain.clear();
        }
    }
    if (SmatchetGridPaneWindows::ApplyPaneAddAndCloseRequests(app, d, ViewState.GetDiskBackends())) {
        SmatchetGridPaneWindows::MarkPanesDirty(d);
    }
    SmatchetGridPaneWindows::DrainPanesSaveIfDue(d, ViewState.IsFromUnreadableFile());
    serviceLinkGestureWatches(app, d);
}

namespace {

/// An edit queued for a Jira pane, or for no pane (it would go to whichever pane has focus when it is sent).
bool QueuedEditMayReachJira(const UiDrawSession& d, const PendingFieldEdit& edit) {
    if (edit.Target.PaneId.empty()) {
        return true;
    }
    const GridPane* pane = FindGridPaneById(d.gridPanes, edit.Target.PaneId);
    return pane == nullptr || pane->backendKey == "Jira";
}

const char* LinkToastTitle() { return smatchet::linkgesture::GestureToastTitle("Jira"); }

/// How many of the watch's keys are rows of the pane now.
std::size_t CountKeysInPane(const GridPane& pane, const smatchet::linkgesture::FirstFetchWatch& w) {
    if (!pane.ticketsSnapshot) {
        return 0;
    }
    std::unordered_set<std::string> missing(w.Keys.begin(), w.Keys.end());
    std::size_t found = 0;
    for (const CachedTicket& t : *pane.ticketsSnapshot) {
        if (missing.erase(t.id) > 0) {
            ++found;
        }
    }
    return found;
}

/// The answer arrived: says "found N of M" when it is short. A short count is read once more on the next poll,
/// so the rows of the answer have reached the pane. True when the watch is done.
bool ReportAnswer(const GridPane& pane, smatchet::linkgesture::FirstFetchWatch& w) {
    const std::size_t asked = w.Keys.size();
    const std::size_t found = CountKeysInPane(pane, w);
    if (found >= asked) {
        return true;
    }
    if (!w.CountRecheck) {
        w.CountRecheck = true;
        return false;
    }
    const char* text = found == 0
                           ? SmatchetLocalization::Format(
                                 "link_gesture.toast.found_none",
                                 "Jira returned none of the %d issues asked for on %s. Check the site's e-mail and API "
                                 "token in Preferences > Tracker.",
                                 static_cast<int>(asked), w.Authority.c_str())
                           : SmatchetLocalization::Format(
                                 "link_gesture.toast.found", "Jira returned %d of the %d issues asked for on %s.",
                                 static_cast<int>(found), static_cast<int>(asked), w.Authority.c_str());
    SmatchetToastManager::Instance().Push(LinkToastTitle(), text, ToastType::Warning, 8000);
    LOG_INFO("link gesture: first answer held %zu of %zu key(s)", found, asked);
    return true;
}

/// One poll of one watch. True when the watch is done (answered, failed, its pane closed, or out of time).
bool ServiceLinkWatch(AppController& app, UiDrawSession& d, smatchet::linkgesture::FirstFetchWatch& w, double now) {
    using smatchet::linkgesture::FirstFetch;
    if (now < w.NextPollAt) {
        return false;
    }
    w.NextPollAt = now + 0.25;
    const GridPane* pane = FindGridPaneById(d.gridPanes, w.PaneId);
    if (pane == nullptr || now > w.Deadline) {
        return true;
    }
    const smatchet::sync::SyncSessionStats stats = app.GetPaneLastSyncSessionStats(w.PaneId);
    if (!w.BaselineSet) {
        w.BaselineRequestId = stats.RequestId;
        w.BaselineSet = true;
        return false;
    }
    if (w.CountRecheck) {
        return ReportAnswer(*pane, w);
    }
    const FirstFetch answer = smatchet::linkgesture::ResolveFirstFetch(w, stats);
    if (w.BackendKey != "Jira" && answer != FirstFetch::Pending) {
        const std::string text = smatchet::linkgesture::FirstAnswerText(w, answer, stats);
        if (!text.empty()) {
            SmatchetToastManager::Instance().Push(smatchet::linkgesture::GestureToastTitle(w.BackendKey), text,
                                                  ToastType::Warning, 8000);
        }
        return true;
    }
    switch (answer) {
    case FirstFetch::Pending:
        return false;
    case FirstFetch::AuthRejected:
        d.linkGesture.auth.Pending = true;
        d.linkGesture.auth.Authority = w.Authority;
        d.linkGesture.auth.SiteAdded = w.SiteAdded;
        LOG_INFO("link gesture: %s did not accept the account on the first fetch", w.Authority.c_str());
        return true;
    case FirstFetch::QueryRejected:
        SmatchetToastManager::Instance().Push(LinkToastTitle(),
                                              SmatchetLocalization::Format("link_gesture.toast.query_rejected",
                                                                           "%s rejected the query for these links.",
                                                                           w.Authority.c_str()),
                                              ToastType::Warning, 8000);
        return true;
    case FirstFetch::Answered:
        return ReportAnswer(*pane, w);
    case FirstFetch::Transient:
    case FirstFetch::OtherError:
        // The grid's own cue and toast already report these.
        return true;
    }
    return true;
}

} // namespace

bool SmatchetUI::linkGestureSiteSwitchSafe(AppController& app, UiDrawSession& d) {
    (void)app;
    // A write that is still being sent stays on the site its client was built for (#2734), but its result would land
    // on a pane that already shows the new site, so a link does not switch sites under one the session knows of.
    if (d.hasInFlightEdit || d.suspendSave || d.newIssueCreateInFlight || d.quickCreateInFlight ||
        d.pendingBulkConfirm.Active) {
        return false;
    }
    for (const PendingFieldEdit& edit : d.queuedFieldEdits) {
        if (QueuedEditMayReachJira(d, edit)) {
            return false;
        }
    }
    for (const GridPane& pane : d.gridPanes) {
        const std::shared_ptr<PendingFieldEdit>& open = pane.gridState.ListEdit.Edit; // ticks not queued yet
        if (open && QueuedEditMayReachJira(d, *open)) {
            return false;
        }
    }
    return true;
}

/// One SiteRef per configured Jira site, in table order, with the cache key its tickets and saved lists live under.
static std::vector<smatchet::known_projects::SiteRef> LinkGestureSiteRefs(const TrackerConfig& cfg) {
    std::vector<smatchet::known_projects::SiteRef> refs;
    const smatchet::jira_links::SiteTable table = smatchet::linkgesture::BuildSiteTable(cfg);
    for (std::size_t i = 0; i < table.Sites.size(); ++i) {
        smatchet::known_projects::SiteRef ref;
        ref.Authority = table.Sites[i].Authority;
        const std::string& domain = cfg.JiraBackends.empty() ? cfg.Domain : cfg.JiraBackends[i].Domain;
        ref.CacheBackendKey = smatchet::cache_keys::JiraSiteCacheKey(cfg, domain);
        ref.Active = static_cast<int>(i) == table.ActiveIndex;
        refs.push_back(std::move(ref));
    }
    return refs;
}

bool SmatchetUI::startLinkGestureProjectLookup(AppController& app, UiDrawSession& d,
                                               const std::vector<std::string>& projects, bool keysOnly) {
    smatchet::known_projects::Request request;
    request.Sites = LinkGestureSiteRefs(d.cfg);
    request.Projects = projects;
    request.Lookups = app.LookupCacheShared();
    request.Tickets = app.SyncCacheShared();
    request.Offline = app.IsTrackerOffline();
    request.LookupTtlSec = d.cfg.LookupCacheTtlSec;
    // The live project list is asked of the focused Jira backend (the one the project picker uses), for a text of
    // bare keys only; the job keeps the backend alive for as long as the worker runs.
    // It must also be the active row's list: the Jira client sends to the live Domain and the picker files the answer
    // under the focused pane's key, so both have to name the row the answer is credited to.
    static const std::shared_ptr<std::atomic<bool>> liveInFlight = std::make_shared<std::atomic<bool>>(false);
    request.LiveInFlight = liveInFlight;
    std::shared_ptr<ITrackerBackend> backend = app.BackendShared();
    const std::string liveAuthority =
        smatchet::jira_links::ConfiguredSiteAuthority(d.cfg.Domain.empty() ? d.cfg.ActiveJiraDomain : d.cfg.Domain);
    const std::string focusedKey = app.FocusedCacheBackendKey();
    bool liveIsActiveRow = false;
    for (const smatchet::known_projects::SiteRef& site : request.Sites) {
        liveIsActiveRow =
            liveIsActiveRow || (site.Active && site.Authority == liveAuthority && site.CacheBackendKey == focusedKey);
    }
    if (keysOnly && liveIsActiveRow && backend && backend->Connectivity().GetTrackerType() == "Jira") {
        request.AllowLive = true;
        // The site and the account both: the saved list is filed under the row's cache key, which carries the account.
        request.LiveSiteCurrent = [key = focusedKey]() {
            return smatchet::cache_keys::ActiveJiraSiteCacheKey(ConfigManager::Load()) == key;
        };
        request.LiveConnectivity = &backend->Connectivity();
        request.LiveKeepAlive = backend;
    }
    const std::shared_ptr<smatchet::known_projects::Job> job = std::make_shared<smatchet::known_projects::Job>();
    try {
        app.LaunchBackgroundTask([request, job]() { smatchet::known_projects::Read(request, *job); });
    } catch (const std::exception& ex) {
        LOG_WARN("link gesture: the project lookup could not be started: %s", ex.what());
        return false;
    }
    d.linkGesture.projects = job;
    return true;
}

bool SmatchetUI::dropUnsafeLinkGestureSwitch(AppController& app, UiDrawSession& d) {
    smatchet::linkgesture::Session& s = d.linkGesture;
    const bool fromLinkGesture =
        s.stage == smatchet::linkgesture::Stage::AwaitPane && d.paneAddRequest.targetViewId == s.viewId;
    if (!fromLinkGesture || linkGestureSiteSwitchSafe(app, d)) {
        return false;
    }
    d.paneAddRequest = PaneAddRequest();
    s.switchDeferred = true;
    return true;
}

void SmatchetUI::serviceLinkGestureWatches(AppController& app, UiDrawSession& d) {
    std::vector<smatchet::linkgesture::FirstFetchWatch>& watches = d.linkGesture.watches;
    if (watches.empty()) {
        return;
    }
    const double now = ImGui::GetTime();
    for (std::size_t i = 0; i < watches.size();) {
        if (ServiceLinkWatch(app, d, watches[i], now)) {
            watches.erase(watches.begin() + static_cast<std::ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

// Field-edit dispatch pump + chip decay ONCE per frame (review MEDIUM-1): panes
// only ENQUEUE (EnqueueGridFieldEdits). A per-pane pump faded success chips N×
// faster. Each edit carries the pane it was made in, so the pump reads THAT pane's
// live snapshot for estimate bases, whichever pane holds focus now (#2260). Both hosts
// call it every frame: the mobile shell never runs drawGridPaneWindows.
void SmatchetUI::pumpGridFieldEditsOncePerFrame(AppController& app, UiDrawSession& d,
                                                const TrackerConnectivityBannerForUi& banner) {
    const bool readOnlyMode = d.cfg.ReadOnlyMode || (banner.Kind == TrackerConnectivityBannerForUi::Level::Error);
    // A cell's tick-box dropdown sends its ticks once it is gone (GridListEdit.h). Checked here for every pane, not
    // in the pane's draw, so a pane hidden with its dropdown open sends them too. Only the user's own Read-only
    // preference drops them: a tracker error banner holds queued edits.
    std::vector<PendingFieldEdit> closedLists;
    for (GridPane& pane : d.gridPanes) {
        if (pane.open) {
            smatchet::gridlist::FinishClosed(pane.gridState, ImGui::GetFrameCount(), closedLists);
        } else {
            smatchet::gridlist::FinishNow(pane.gridState, closedLists); // removed later this frame
        }
    }
    if (!closedLists.empty()) {
        EnqueueGridFieldEdits(d, closedLists, d.cfg.ReadOnlyMode);
    }
    PumpGridFieldEdits(app, d, readOnlyMode);
}

// Consume-once drain of the {paneId, kind} deferred pane-action latch. Both hosts call this
// after their draw: the desktop pane loop (once the focus/view switch has landed, so the
// action targets the clicked pane's context) and the mobile embedded grid. A request whose
// pane did not gain focus is dropped, never replayed. The latch is cleared at once, or
// after the few frames a query edit waits for its pane's focus switch, so a mobile-latched action
// can never surface stale on a later desktop frame.
void SmatchetUI::drainPaneDeferredActions(AppController& app, UiDrawSession& d) {
    if (!d.paneDeferredActionPaneId.empty()) {
        // The edits of a pane's query (search box, facet chips) also accept THIS frame's focus report, not just the
        // adopted focusedPaneId: focus adoption is debounced across two frames (the cross-backend ping-pong guard),
        // and the user acted in the pane that has the keyboard. They then wait, a few frames at most, for the
        // adoption to land: a sync goes to the focused pane's context, so an earlier apply would run the query in the
        // pane being left, and a pane of another backend would look for its view in the wrong store. The other kinds
        // keep the stricter guard: they act on the active view, whichever pane that is.
        const bool isSearchCommit = d.paneDeferredActionKind == UiDrawSession::PaneDeferredActionKind::GridSearchCommit;
        const bool isFacetApply = d.paneDeferredActionKind == UiDrawSession::PaneDeferredActionKind::GridFacetApply;
        const bool isSearchRevert = d.paneDeferredActionKind == UiDrawSession::PaneDeferredActionKind::GridSearchRevert;
        const bool paneScoped = isSearchCommit || isFacetApply || isSearchRevert;
        const bool adopted = d.paneDeferredActionPaneId == d.focusedPaneId;
        const bool paneHasFocus = adopted || (paneScoped && d.paneDeferredActionPaneId == d.paneWindowFocusedThisFrame);
        constexpr int kFocusWaitFrames = 8;
        if (paneHasFocus && !adopted && d.paneDeferredWaitFrames < kFocusWaitFrames) {
            ++d.paneDeferredWaitFrames;
            return;
        }
        if (paneHasFocus) {
            // The search-box commit runs OUTSIDE the active-view guard below: a ticket-key jump
            // needs no view at all, and a query apply reports its own "no active view" toast.
            if (isSearchCommit) {
                if (GridPane* target = FindGridPaneById(d.gridPanes, d.paneDeferredActionPaneId)) {
                    applyGridSearchEnter(app, d, *target, d.paneDeferredSearchText);
                }
            } else if (isSearchRevert) {
                const GridPane* target = FindGridPaneById(d.gridPanes, d.paneDeferredActionPaneId);
                if (target != nullptr && GridSearchClearRevertsQuery(d, *target)) {
                    revertUnsavedQuery(app, d);
                }
            } else if (isFacetApply) {
                if (GridPane* target = FindGridPaneById(d.gridPanes, d.paneDeferredActionPaneId)) {
                    applyGridFacetEdit(app, d, *target, d.paneDeferredSearchText, d.paneDeferredFacetSource,
                                       d.paneDeferredFacetViewId);
                }
            } else if (const ViewDefinition* active = ViewState.GetActiveView()) {
                if (d.paneDeferredActionKind == UiDrawSession::PaneDeferredActionKind::RefreshView ||
                    d.paneDeferredActionKind == UiDrawSession::PaneDeferredActionKind::RefreshViewFull) {
                    d.cfg.JqlQuery = active->Jql;
                    d.cfg.SelectedFields = active->Fields;
                    SyncWithCurrentView(app, d, ViewState.GetStore(), true,
                                        d.paneDeferredActionKind ==
                                                UiDrawSession::PaneDeferredActionKind::RefreshViewFull
                                            ? smatchet::sync::SyncMode::Full
                                            : smatchet::sync::SyncMode::Delta);
                } else if (d.paneDeferredActionKind == UiDrawSession::PaneDeferredActionKind::NewIssueDraft) {
                    static const std::vector<CachedTicket> kNoTickets;
                    const GridPane& focusedPane = d.focusedPane();
                    StartNewIssueDraft(app, d, ViewState.GetActiveViewMutable(),
                                       focusedPane.ticketsSnapshot ? *focusedPane.ticketsSnapshot : kNoTickets);
                }
            }
        }
        d.paneDeferredActionPaneId.clear();
        d.paneDeferredActionKind = UiDrawSession::PaneDeferredActionKind::None;
        d.paneDeferredSearchText.clear();
        d.paneDeferredFacetSource.clear();
        d.paneDeferredFacetViewId.clear();
        d.paneDeferredWaitFrames = 0;
    }
}

// Another pane of the same view changed the view's query (applied, saved or taken back), or a first sync ran the saved
// query while an unsaved one is up: the pane asks for the query its header shows. Called every frame.
static void SyncPaneBehindItsView(AppController& app, UiDrawSession& d, const ViewsStore& store, GridPane& pane,
                                  const ViewDefinition& view, bool focusSwitched) {
    if (!d.viewsDirty) {
        pane.caughtUpQuery.clear();
    }
    if (!focusSwitched && (!d.viewsDirty || pane.caughtUpQuery == view.Jql)) {
        return;
    }
    const std::string asked = app.GetPaneLastSyncedJql(pane.id);
    // An empty mark on a live pane is a first sync still being prepared: a second one would only restart it. The last
    // test keeps a pane out while its tracker switch is under way.
    if (!app.IsPaneSyncLive(pane.id) || asked.empty() || asked == view.Jql || d.cfg.JqlQuery != view.Jql) {
        return;
    }
    if (d.viewsDirty) {
        pane.caughtUpQuery = view.Jql;
    }
    ::SyncWithCurrentView(app, d, store, /*pushHistory=*/false);
}

// Steady state: keep pane identity in lockstep with the active view + backend.
static void KeepPaneOnActiveView(AppController& app, UiDrawSession& d, const Views& views, GridPane& pane,
                                 bool focusSwitched) {
    const ViewDefinition* nowActive = views.GetActiveView();
    if (nowActive != nullptr && pane.viewId != nowActive->Id &&
        SmatchetGridPaneWindows::detail::ViewIsForRequestedPane(d.paneAddRequest, nowActive->Id)) {
        return; // the pane made at the end of this frame shows that view; this one keeps its own
    }
    if (nowActive != nullptr) {
        if (pane.viewId == nowActive->Id) {
            SyncPaneBehindItsView(app, d, views.GetStore(), pane, *nowActive, focusSwitched);
        }
        bool identityChanged = false;
        if (pane.viewId != nowActive->Id) {
            pane.viewId = nowActive->Id;
            identityChanged = true;
        }
        // A `pane.rename`-pinned custom label stops following the active view name
        // (multi-grid Slice 4). viewId/backendKey below still track the live context.
        if (!pane.titleOverridden && pane.title != nowActive->Name) {
            pane.title = nowActive->Name;
            identityChanged = true;
        }
        const std::string cfgKey = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
        if (pane.backendKey != cfgKey) {
            pane.backendKey = cfgKey;
            identityChanged = true;
        }
        if (identityChanged) {
            SmatchetGridPaneWindows::MarkPanesDirty(d);
        }
    }
}

// Focused-pane <-> active-view reconciliation. Two directions:
//   * focus SWITCH (pane drives): activate the pane's saved view; if the pane points
//     at a different backend, update cfg and let the EXISTING sync chokepoint
//     (SyncWithCurrentView -> TicketSyncService::SwapBackendIfTrackerChanged) perform
//     the per-context backend swap — the grid never talks to Jira/Plane clients
//     directly (plan item 16).
//   * steady state (view drives): the focused pane FOLLOWS the active view, so header
//     combo / Views-dashboard switches update the pane identity + window title.
void SmatchetUI::syncFocusedPaneWithActiveView(AppController& app, UiDrawSession& d, GridPane& pane,
                                               bool focusSwitched) {
    if (focusSwitched) {
        const PaneViewRun owed = pane.viewRunOwed;
        pane.viewRunOwed = PaneViewRun::None;
        // Slice-3 follow-up: every VISIBLE pane already owns a live GridLiveContext whose
        // own sync ran (EnsurePaneContextLive / EnsurePaneLiveSyncStarted). When that holds,
        // a focus switch only ADOPTS the pane's view + backend identity — kicking another
        // SyncWithBackend would re-fetch data the pane's context already published (the
        // user-visible "updating" flash on every cross-pane click). A pane whose context is
        // NOT yet sync-live (cold start / restored-from-disk before its first draw) keeps
        // the full sync path.
        const bool paneSyncLive = app.IsPaneSyncLive(pane.id);
        const std::string cfgKey = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
        const bool crossBackend = !pane.backendKey.empty() && pane.backendKey != cfgKey;
        if (crossBackend) {
            // Re-point the config at the pane's backend; the SESSION-level
            // lastViewsBackendKey delta (consumed in drawViewStateAndConnectivity —
            // review HIGH-4) resets catalog + initial sync next frame, and the sync
            // path performs the actual swap.
            SmatchetViewsDashboardUiDetail::DropUnsavedQuery(app, d, ViewState);
            d.cfg.TrackerType = pane.backendKey;
            // Pillar 2 (#2026): `ConfigManager::Save` funnels into `WriteConfigJson` (io mutex +
            // ScopedFileLock + atomic whole-file replace) — the second half of the violation pair
            // logged on every pane show/hide. Route it through the coalescing config-save worker
            // (started/stopped by AppController, so nothing outlives it) instead of writing on the
            // frame thread. In-memory `d.cfg` is already updated above, so every same-frame reader
            // (EnsureLoaded below included) sees the new tracker type exactly as before.
            smatchet::config_save::EnqueueTrackerConfig(d.cfg);
            ViewState.EnsureLoaded(d.cfg);
            LOG_INFO("GridPaneWindows: focused pane '%s' re-pointed backend to '%s'", pane.id.c_str(),
                     pane.backendKey.c_str());
        }
        // JQL-drift guard (review MEDIUM-2 + the HIGH-1 provenance rule): "the pane's
        // data is already fresh" only holds when its context actually fetched with the
        // view's CURRENT saved JQL. A drift (view edited after the context synced, or a
        // failed first sync whose session-end hook cleared the recorded JQL) re-kicks.
        // Looked up AFTER EnsureLoaded so the store holds the pane's backend bucket.
        std::string adoptedViewJql;
        const ViewsStore& store = ViewState.GetStore();
        for (size_t i = 0; i < store.Views.size(); ++i) {
            if (store.Views[i].Id == pane.viewId) {
                adoptedViewJql = store.Views[i].Jql;
                break;
            }
        }
        const bool provenanceTrusted =
            owed == PaneViewRun::None && paneSyncLive && app.GetPaneLastSyncedJql(pane.id) == adoptedViewJql;
        if (crossBackend && provenanceTrusted) {
            // The session reset must still run (catalog refetch targets this pane's
            // context), but its downstream initial SyncWithBackend kick would
            // double-sync a context that already fetched with this exact JQL —
            // suppress that one kick, bound to this pane's backend key (review LOW).
            d.suppressNextBackendSwitchInitialSync = true;
            d.suppressNextBackendSwitchInitialSyncKey = pane.backendKey;
        }
        const ViewDefinition* active = ViewState.GetActiveView();
        if (!pane.viewId.empty() && (active == nullptr || active->Id != pane.viewId)) {
            // Views::Activate(pane.viewId) + JQL/fields adoption; SyncWithCurrentView
            // (which routes through SwapBackendIfTrackerChanged) only when the pane's
            // context data provenance can't be trusted.
            SmatchetViewsDashboardUiDetail::DropUnsavedQuery(app, d, ViewState);
            viewsActivateView(app, d, pane.viewId, /*kickSync=*/!provenanceTrusted && owed != PaneViewRun::Full);
            if (owed == PaneViewRun::Full) {
                // Another view became active after the full run was asked for (focus, refresh, activate, focus back).
                SyncWithCurrentView(app, d, ViewState.GetStore(), /*pushHistory=*/false,
                                    smatchet::sync::SyncMode::Full);
            }
            if (!provenanceTrusted) {
                // Stamp the kick so the NEXT focus switch onto this pane sees a matching
                // JQL and adopts without another re-fetch (the deps session-end hook
                // clears the stamp again if this kick fails).
                app.RecordPaneSyncKick(pane.id, adoptedViewJql);
            }
        } else if (active != nullptr && active->Id == pane.viewId &&
                   (owed != PaneViewRun::None || app.PaneRanAnotherQuery(pane.id, adoptedViewJql))) {
            // The view needs no activation, but this pane's rows do not answer its query: the query was changed in
            // another pane on the same view (#3149), or a command activated the view for this pane before the pane had
            // the focus (#3525). The editor buffers stay: they belong to the view.
            d.cfg.JqlQuery = active->Jql;
            d.cfg.SelectedFields = active->Fields;
            SyncWithCurrentView(app, d, ViewState.GetStore(), crossBackend || owed != PaneViewRun::None,
                                SyncModeOf(owed));
            if (owed != PaneViewRun::None) {
                app.RecordPaneSyncKick(pane.id, adoptedViewJql); // as above: also for a pane with no finished sync yet
            }
        }
    }

    KeepPaneOnActiveView(app, d, ViewState, pane, focusSwitched);
}
