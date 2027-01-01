// SmatchetViewsDashboardUi_actions.cpp — what the Views editor does to the saved views: the editor's draft, apply,
// discard, activate, create, delete with Undo, and the window's shortcuts. A SmatchetViewsDashboardUi.cpp
// companion; it draws nothing.

#include "SmatchetUI.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=behavior-preserving TU split of SmatchetViewsDashboardUi.cpp, a companion TU whose view actions call AppController methods needs the full class definition and adds no new coupling; owner=orchestrator; revisit=when AppController.h is narrowed per ADR-0020 / debt.md)
#include "AppController.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "GridPane.h"
#include "Logger.h"
#include "SmatchetAutocompleteUi.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "SmatchetViewsDashboardUi_detail.h"
#include "StringUtil.h"
#include "Tracker/JqlQueryValidatePure.h"
#include "Tracker/NamedIssueView.h"
#include "Tracker/TrackerBackendKind.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "Ui/SmatchetGridPaneWindows.h"
#include "ViewColumnsPure.h"
#include "Views.h"

#include "imgui.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace SmatchetViewsDashboardUiDetail {

// Load the Views editor's draft from a saved view: d.viewDraft (and its rebase ancestor
// d.viewDraftBase) become copies of `view`, and the ImGui text buffers are re-seeded as display
// mirrors of it. Resets autocomplete state too. See UiDrawSession::viewDraft.
void LoadBuffersFromView(UiDrawSession& d, const ViewDefinition& view) {
    std::memset(d.fieldSearchBuf, 0, sizeof(d.fieldSearchBuf));
    TrackerQueryAcp_ResetForNewText(d.viewJqlEditor);

    d.viewDraft = view;
    d.viewDraftBase = view;
    d.viewDraftId = view.Id;
    d.viewNameBuf = view.Name;
    d.viewJqlEditor.buf = view.Jql;
    d.selectedColumnOrderIndex = -1;
    // viewsHasOriginalSnapshot is the grid query strip's pre-edit copy of the view. Reloading the
    // editor from the same view (its Discard) must keep it while the strip is up, or the strip's
    // Discard has nothing to restore and the layout autosave cannot write the view. A snapshot of
    // another view is stale here and goes.
    if (d.viewsHasOriginalSnapshot && d.viewsOriginalSnapshot.Id != view.Id) {
        d.viewsHasOriginalSnapshot = false;
        d.viewsDirty = false;
    }
    d.viewsKeyboardReorderRow = -1;
    d.viewsTitleEditing = false;
    d.viewsTitleWasEditing = false; // a rename asked for right after this is a new one
}

// Bring the editor draft in line with the active view before anything reads it: reload on a
// view switch, otherwise rebase it onto whatever the saved view became since the last sync
// (grid column drag / resize / sort, Sort tab, grid search query, view.* commands). A part the
// user edited in the editor keeps the user's value; everything else follows the saved view.
void SyncViewsEditorDraft(UiDrawSession& d, const ViewDefinition& active) {
    if (d.viewDraftId != active.Id) {
        LoadBuffersFromView(d, active);
        return;
    }
    const ViewDraftRebaseResult rebased = RebaseViewDraft(d.viewDraft, d.viewDraftBase, active);
    // The inline title editor commits to the draft only on Enter/deactivate, so mid-rename the
    // draft still equals its base; leave the buffer the user is typing into alone.
    if (rebased.NameAdopted && !d.viewsTitleEditing) {
        d.viewNameBuf = d.viewDraft.Name;
    }
    if (rebased.JqlAdopted) {
        d.viewJqlEditor.buf = d.viewDraft.Jql;
    }
}

TrackerParseExplain::ParseMessage ViewsEditorQueryProblem(const AppController& app, const UiDrawSession& d) {
    // Only Jira queries are JQL: the other backends take field:value filters, where an apostrophe and a word such as
    // "in" are plain text.
    const bool isJql = smatchet::tracker::BackendIndexFromType(d.cfg.TrackerType) == smatchet::tracker::kBackendJira;
    const std::shared_ptr<const std::vector<TrackerField>> catalog = isJql ? app.GetAvailableFields() : nullptr;
    TrackerParseExplain::ParseMessage problem = JqlQueryValidate::ValidateQuery(
        d.viewJqlEditor.buf, isJql ? JqlQueryValidate::QueryDialect::Jql : JqlQueryValidate::QueryDialect::FieldValue,
        catalog.get());
    if (!problem.IsError() && smatchet::named_view::IsDamagedNamedView(d.cfg.TrackerType, d.viewJqlEditor.buf)) {
        problem = TrackerParseExplain::MakeParseMessage(TrackerParseExplain::ParseMessageId::QueryFixedListDamaged,
                                                        std::string(), 0, 0);
    }
    return problem;
}

void SyncOtherPanesOffQuery(AppController& app, const UiDrawSession& d, const Views& views, const std::string& viewId,
                            const std::string& dropped) {
    const ViewDefinition* const found = views.Find(viewId);
    if (found == nullptr) {
        return;
    }
    const ViewDefinition& view = *found;
    for (const GridPane& pane : d.gridPanes) {
        // A view id names a view of one tracker only.
        const bool showsView = pane.viewId == viewId && (pane.backendKey.empty() || pane.backendKey == views.Backend());
        if (pane.id == d.focusedPaneId || !showsView || app.GetPaneLastSyncedJql(pane.id) != dropped) {
            continue;
        }
        TrackerConfig cfg = d.cfg;
        if (!pane.backendKey.empty()) {
            cfg.TrackerType = pane.backendKey;
        }
        cfg.JqlQuery = view.Jql;
        cfg.SelectedFields = view.Fields;
        ViewsStore store = views.GetStore();
        store.ActiveViewId = view.Id;
        app.RecordPaneSyncKick(pane.id, view.Jql);
        app.SyncPaneWithBackend(pane.id, &cfg, &store);
    }
}

bool RestoreSavedQuery(UiDrawSession& d, Views& views, std::string& dropped) {
    const bool unsaved = d.viewsDirty && d.viewsHasOriginalSnapshot;
    d.viewsDirty = false;
    d.viewsHasOriginalSnapshot = false;
    ViewDefinition* const view = unsaved ? views.FindMutable(d.viewsOriginalSnapshot.Id) : nullptr;
    if (view != nullptr) {
        dropped = std::move(view->Jql);
        // Only the query: layout keeps autosaving into this same view after the snapshot was taken.
        view->Jql = d.viewsOriginalSnapshot.Jql;
        views.BumpRevision();
    }
    return unsaved;
}

bool DropUnsavedQuery(AppController& app, UiDrawSession& d, Views& views) {
    const std::string viewId = d.viewsOriginalSnapshot.Id;
    std::string dropped;
    if (!RestoreSavedQuery(d, views, dropped)) {
        return false;
    }
    SyncOtherPanesOffQuery(app, d, views, viewId, dropped);
    return true;
}

SavedQueryDuringWrite::SavedQueryDuringWrite(const UiDrawSession& d, Views& views) : views_(views) {
    if (!d.viewsDirty || !d.viewsHasOriginalSnapshot) {
        return;
    }
    if (ViewDefinition* const view = views_.FindMutable(d.viewsOriginalSnapshot.Id)) {
        viewId_ = view->Id;
        unsaved_ = view->Jql;
        view->Jql = d.viewsOriginalSnapshot.Jql;
    }
}

SavedQueryDuringWrite::~SavedQueryDuringWrite() {
    if (viewId_.empty()) {
        return;
    }
    if (ViewDefinition* const view = views_.FindMutable(viewId_)) {
        view->Jql = std::move(unsaved_);
    }
}

namespace {

// A query the user changed to one that cannot be sent is not saved (#3282): says why, titled `title`, and returns true.
// A query `saved` already holds never refuses, so it cannot block a save of the name or the columns.
bool RefuseQueryThatCannotBeSent(const AppController& app, const UiDrawSession& d, const ViewDefinition& saved,
                                 const char* title) {
    if (d.viewDraft.Jql == saved.Jql) {
        return false;
    }
    const TrackerParseExplain::ParseMessage problem = ViewsEditorQueryProblem(app, d);
    if (!JqlQueryValidate::IsBlockingQueryError(problem)) {
        return false;
    }
    SmatchetToastManager::Instance().Push(title, TrackerParseExplain::DescribeParseMessage(problem),
                                          ToastType::Warning);
    return true;
}

} // namespace

} // namespace SmatchetViewsDashboardUiDetail

using SmatchetViewsDashboardUiDetail::DropUnsavedQuery;
using SmatchetViewsDashboardUiDetail::LoadBuffersFromView;
using SmatchetViewsDashboardUiDetail::RefuseQueryThatCannotBeSent;
using SmatchetViewsDashboardUiDetail::SavedQueryDuringWrite;
using SmatchetViewsDashboardUiDetail::SyncViewsEditorDraft;

// Commit the editor's edits (name, query, column set/order) onto the active view and sync the
// grid. Layout comes from the live saved view (MergeDraftEditsOntoSaved), so Apply never reverts
// a width/order/sort the grid autosaved while the editor was open. The draft is reloaded from
// what actually landed (ViewState normalizes on write).
bool SmatchetUI::viewsApplyAndSync(AppController& app, UiDrawSession& d, const ViewDefinition* activeView) {
    if (!activeView) {
        return false;
    }
    SyncViewsEditorDraft(d, *activeView);
    // The Apply key runs before the title field draws, so a name still being typed is only in its buffer. Take it the
    // way Enter there would; a blank one keeps the old name.
    if (d.viewsTitleEditing) {
        std::string typedName = TrimCopyAsciiWhitespace(d.viewNameBuf);
        if (!typedName.empty()) {
            d.viewDraft.Name = std::move(typedName);
        }
    }
    if (RefuseQueryThatCannotBeSent(app, d, *activeView,
                                    SmatchetLocalization::T("views.save_refused", "View not saved"))) {
        return false;
    }
    const ViewDefinition merged = MergeDraftEditsOntoSaved(d.viewDraft, *activeView);
    const bool updated = ViewState.UpdateActive(merged);
    if (updated) {
        // UpdateActive persisted the whole view, including a query the grid search box applied
        // (the draft adopted it on sync), so the grid's "not saved" strip no longer applies —
        // and its pre-edit snapshot must go too, or a later strip Discard restores that stale
        // query over the one just saved.
        d.viewsDirty = false;
        d.viewsHasOriginalSnapshot = false;
        const ViewDefinition* saved = ViewState.GetActiveView();
        if (saved) {
            d.cfg.JqlQuery = saved->Jql;
            d.cfg.SelectedFields = saved->Fields;
            SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
            LoadBuffersFromView(d, *saved);
            SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.view_saved", "View saved"),
                                                  saved->Name, ToastType::Success, 1800);
        }
    }
    return updated;
}

// Reload the draft from the store, discarding any in-progress edit. The draft itself never touches the store until
// Apply & Sync, but a query Enter ran is in the live view already: that one is put back first.
void SmatchetUI::viewsDiscardChanges(AppController& app, UiDrawSession& d) {
    const bool queryApplied = d.viewsDirty;
    if (queryApplied) {
        revertUnsavedQuery(app, d); // says "Reverted query"
    }
    const ViewDefinition* a = ViewState.GetActiveView();
    if (a) {
        LoadBuffersFromView(d, *a);
        if (!queryApplied) {
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("toast.discarded_changes", "Discarded changes"), a->Name, ToastType::Info,
                1500);
        }
    }
}

// Activate a view by id + reload buffers/grid. A query applied to the view being left and not saved is dropped.
void SmatchetUI::viewsActivateView(AppController& app, UiDrawSession& d, const std::string& id, bool kickSync) {
    if (ViewState.Find(id) == nullptr) {
        return;
    }
    DropUnsavedQuery(app, d, ViewState);
    if (ViewState.Activate(id)) {
        const ViewDefinition* nowActive = ViewState.GetActiveView();
        if (nowActive) {
            LoadBuffersFromView(d, *nowActive);
            d.cfg.JqlQuery = nowActive->Jql;
            d.cfg.SelectedFields = nowActive->Fields;
            if (kickSync) {
                SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
            } else {
                // Pane focus switch onto an already-sync-live context (Slice 3): persist the
                // adopted identity + keep nav history, but skip the SyncWithBackend network
                // re-fetch — the pane's own GridLiveContext data is already fresh.
                // Pillar 2 (#2026): this is the `WriteConfigJson` half of the violation pair the
                // log shows on every pane show/hide (the `LoadPersistentViewsFromDisk` half is
                // ViewState.Activate's save, now also off-thread). Coalescing worker, not an
                // inline atomic whole-file rewrite on the frame thread.
                smatchet::config_save::EnqueueTrackerConfig(d.cfg);
                d.navHistory.Push(NavigationEntry{d.cfg.JqlQuery});
            }
        }
    }
}

// Request activation, guarded by the unsaved-changes confirm. Only an editor edit the user has
// not applied (name / query / column set or order) prompts — never a layout change, which is
// already saved. A query that was applied and not saved does not prompt either: viewsActivateView drops it.
void SmatchetUI::viewsRequestActivate(AppController& app, UiDrawSession& d, const ViewDefinition* activeView,
                                      const std::string& id) {
    if (id == activeView->Id) {
        return;
    }
    SyncViewsEditorDraft(d, *activeView);
    if (ViewDraftHasUnsavedEdits(d.viewDraft, *activeView)) {
        d.viewsPendingActivateId = id;
        d.viewsShowDiscardConfirm = true;
    } else {
        viewsActivateView(app, d, id);
    }
}

// Create a new view from the current editing buffers. Former createNewView closure body.
// DEFERRED (Pillar 3 crash fix): a mid-frame ViewState.Create reallocates store.Views and
// dangles every ViewDefinition* resolved this frame (this window's ctx.activeView, the
// captured action lambdas, each pane's activeViewForGrid). The payload is copied while
// *activeView is still valid; applyPendingViewCreate consumes the latch next frame.
void SmatchetUI::viewsCreateNewView(AppController& app, UiDrawSession& d, const ViewDefinition* activeView) {
    if (activeView) {
        SyncViewsEditorDraft(d, *activeView);
        if (RefuseQueryThatCannotBeSent(app, d, *activeView,
                                        SmatchetLocalization::T("views.create_refused", "View not created"))) {
            return;
        }
    }
    ViewDefinition created = d.viewDraft;
    created.Name = "New View";
    created.Id.clear();
    d.viewsPendingCreate = true;
    d.viewsPendingCreatePayload = std::move(created);
    d.viewsPendingCreateToastTitle = "View created";
    d.viewsPendingCreateToastMs = 1800;
}

// Consume the one-frame deferred view-create latch (see UiDrawSession::viewsPendingCreate).
// Runs at the top of SmatchetUI::Draw, BEFORE any ViewDefinition* is resolved for the
// frame, so the store mutation can never invalidate a live pointer.
void SmatchetUI::applyPendingViewCreate(AppController& app, UiDrawSession& d) {
    if (!d.viewsPendingCreate) {
        return;
    }
    // Consume-once means ALL latch state — capture + reset the auxiliary fields
    // up front so no early return can leak them into a later latch cycle
    // (review M: the reset was previously split across the success path only).
    const std::string toastTitle = d.viewsPendingCreateToastTitle;
    const int toastMs = d.viewsPendingCreateToastMs;
    d.viewsPendingCreateToastTitle.clear();
    d.viewsPendingCreateToastMs = 1800;
    DropUnsavedQuery(app, d, ViewState); // Create leaves the active view, and saves it
    const ViewDefinition* nowActive = SmatchetViewsDashboardUiDetail::ApplyPendingViewCreateCore(
        ViewState, d.viewsPendingCreate, d.viewsPendingCreatePayload);
    if (!nowActive) {
        return;
    }
    LoadBuffersFromView(d, *nowActive);
    // The grid moves to the new view: it asks for that view's query, unless its rows are that query's already.
    // Changed columns count too: the rows on screen hold only the fields the old ones asked for.
    const bool rowsAreItsOwn = d.cfg.JqlQuery == nowActive->Jql && d.cfg.SelectedFields == nowActive->Fields;
    d.cfg.JqlQuery = nowActive->Jql;
    d.cfg.SelectedFields = nowActive->Fields;
    if (rowsAreItsOwn) {
        smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    } else {
        SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
    }
    SmatchetToastManager::Instance().Push(toastTitle, nowActive->Name, ToastType::Success, toastMs);
}

// Re-home the Views editor, the query config and the grid onto the active view, after a store change made
// another view active (a delete of the active view, or its Undo).
static void RehomeOnActiveView(AppController& app, UiDrawSession& d, Views& views) {
    const ViewDefinition* nowActive = views.GetActiveView();
    if (!nowActive) {
        return;
    }
    LoadBuffersFromView(d, *nowActive);
    d.cfg.JqlQuery = nowActive->Jql;
    d.cfg.SelectedFields = nowActive->Fields;
    SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, views.GetStore(), true);
}

static void PushViewRestoreRefusedToast() {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("toast.view_restore_refused", "View not restored"),
        SmatchetLocalization::T("toast.view_restore_refused_body", "The tracker changed since the view was deleted."),
        ToastType::Warning);
}

// The toast of a deleted view, with Undo (docs/plans/input-ux-w2-view-delete-undo.md; INPUT_UX_AUDIT.md #90).
// Undo only latches what the delete captured (UiDrawSession::viewsPendingRestore): the store is resized at the
// top of the next frame, never from the toast's click handler. `paneIds` are the grid panes that showed the
// view; in the next frame they fall back to `fallbackId`, the view active after the delete (resolvePaneView),
// so the restore binds them to it again. `draft` holds the Views editor's unapplied edits of the view (empty id: none).
static void PushViewDeletedUndoToast(UiDrawSession& d, const std::string& name, const ViewDefinition& removed,
                                     const ViewDefinition& draft, bool wasActive,
                                     const std::vector<std::string>& paneIds, const std::string& fallbackId) {
    if (removed.Id.empty()) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.view_deleted", "View deleted"), name,
                                              ToastType::Info, 1800);
        return;
    }
    UiDrawSession* const dp = &d;
    const std::string backendKey = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
    const std::string focusedPaneId = d.focusedPaneId;
    SmatchetToastManager::Instance().PushUndoable(
        SmatchetLocalization::T("toast.view_deleted", "View deleted"), name, 8000,
        [dp, removed, draft, wasActive, backendKey, paneIds, fallbackId, focusedPaneId]() {
            // Checked again when the latch is consumed; this one answers the click at once.
            if (ConfigManager::NormalizeViewsBackendKey(dp->cfg.TrackerType) != backendKey) {
                LOG_INFO("views: undo of the '%s' delete refused, the tracker changed", removed.Id.c_str());
                PushViewRestoreRefusedToast();
                return;
            }
            dp->viewsPendingRestore = true;
            dp->viewsPendingRestorePayload = removed;
            dp->viewsPendingRestoreDraft = draft;
            dp->viewsPendingRestoreWasActive = wasActive;
            dp->viewsPendingRestoreBackendKey = backendKey;
            dp->viewsPendingRestorePaneIds = paneIds;
            dp->viewsPendingRestoreFallbackId = fallbackId;
            dp->viewsPendingRestoreFocusedPaneId = focusedPaneId;
        },
        nullptr);
}

// Consume the view-delete Undo latch (UiDrawSession::viewsPendingRestore) at the top-of-Draw latch point. The
// restored view keeps its id unless a newer view took it. It becomes the active view again only when the pane
// focused now showed it (RestoredViewTakesFocus) and the Views editor holds no unapplied edits of the view now
// active; otherwise the user stays where they are.
static void ApplyPendingViewRestore(AppController& app, UiDrawSession& d, Views& views) {
    if (!d.viewsPendingRestore) {
        return;
    }
    d.viewsPendingRestore = false;
    const ViewDefinition payload = std::move(d.viewsPendingRestorePayload);
    d.viewsPendingRestorePayload = ViewDefinition();
    const bool wasActive = d.viewsPendingRestoreWasActive;
    d.viewsPendingRestoreWasActive = false;
    const std::string backendKey = std::move(d.viewsPendingRestoreBackendKey);
    d.viewsPendingRestoreBackendKey.clear();
    SmatchetViewsDashboardUiDetail::PaneRestoreTarget target;
    target.PaneIds = std::move(d.viewsPendingRestorePaneIds);
    d.viewsPendingRestorePaneIds.clear();
    target.FallbackId = std::move(d.viewsPendingRestoreFallbackId);
    d.viewsPendingRestoreFallbackId.clear();
    const std::string focusedAtDelete = std::move(d.viewsPendingRestoreFocusedPaneId);
    d.viewsPendingRestoreFocusedPaneId.clear();
    if (ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType) != backendKey) {
        LOG_INFO("views: undo of the '%s' delete refused, the tracker changed", payload.Id.c_str());
        PushViewRestoreRefusedToast();
        return;
    }
    ViewDefinition draft = std::move(d.viewsPendingRestoreDraft);
    d.viewsPendingRestoreDraft = ViewDefinition();
    // Read before Create: it appends to the store, which invalidates every ViewDefinition*.
    std::string keepActiveId;
    if (const ViewDefinition* activeBefore = views.GetActiveView()) {
        bool keep = !SmatchetViewsDashboardUiDetail::RestoredViewTakesFocus(d.gridPanes, d.focusedPaneId,
                                                                            focusedAtDelete, target.PaneIds, wasActive);
        if (!keep) {
            SyncViewsEditorDraft(d, *activeBefore);
            keep = ViewDraftHasUnsavedEdits(d.viewDraft, *activeBefore);
        }
        if (keep) {
            keepActiveId = activeBefore->Id;
        }
    }
    if (keepActiveId.empty()) {
        DropUnsavedQuery(app, d, views);
    }
    const SavedQueryDuringWrite savedQuery(d, views); // the view that stays active keeps its unsaved query
    if (!views.Create(payload)) {
        LOG_WARN("views: undo could not re-create view '%s'", payload.Id.c_str());
        return;
    }
    const ViewDefinition* const restored = views.GetActiveView();
    const std::string restoredId = restored ? restored->Id : payload.Id;
    const std::string restoredName = restored ? restored->Name : payload.Name;
    target.BackendKey = backendKey;
    target.DeletedId = payload.Id;
    target.RestoredId = restoredId;
    if (SmatchetViewsDashboardUiDetail::RebindPanesToRestoredView(d.gridPanes, d.focusedPaneId, target)) {
        SmatchetGridPaneWindows::MarkPanesDirty(d);
    }
    if (!keepActiveId.empty() && views.Find(keepActiveId) != nullptr) {
        // Create made the restored view active; stay on the view the user is on. The editor and the grid
        // already show it.
        views.Activate(keepActiveId);
    } else {
        RehomeOnActiveView(app, d, views);
        if (!draft.Id.empty()) {
            // The editor's edits that were not applied when the view was deleted, over the view just loaded.
            draft.Id = restoredId;
            d.viewNameBuf = draft.Name;
            d.viewJqlEditor.buf = draft.Jql;
            d.viewDraft = std::move(draft);
        }
    }
    LOG_INFO("views: undo restored view '%s' (active: '%s')", restoredId.c_str(),
             keepActiveId.empty() ? restoredId.c_str() : keepActiveId.c_str());
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.view_restored", "View restored"), restoredName,
                                          ToastType::Success, 1800);
}

// Consume the one-frame deferred view-DELETE latch (see
// UiDrawSession::viewsPendingDeleteActive). Runs immediately after the create
// latch at the top of SmatchetUI::Draw — same rationale: Views::DeleteActive
// erases from store.Views, so it must never run while frame-resolved
// ViewDefinition* are live. The view-delete Undo latch is consumed here first.
void SmatchetUI::applyPendingViewDelete(AppController& app, UiDrawSession& d) {
    ApplyPendingViewRestore(app, d, ViewState);
    if (!d.viewsPendingDeleteActive) {
        return;
    }
    d.viewsPendingDeleteActive = false;
    const std::string deletedName = d.viewsPendingDeleteToastName;
    d.viewsPendingDeleteToastName.clear();
    const std::string targetId = d.viewsPendingDeleteId;
    d.viewsPendingDeleteId.clear();

    // DR13b: delete the explicitly-targeted view. An empty target (or a target that IS the active
    // view) uses the DeleteActive path so the editor + grid re-home onto the new active view.
    // Deleting a NON-active view leaves the current editing context and grid untouched.
    const ViewDefinition* activeBefore = ViewState.GetActiveView();
    const std::string activeIdBefore = activeBefore ? activeBefore->Id : std::string();
    const bool deletingActive = targetId.empty() || targetId == activeIdBefore;
    // Taken before the erase: Undo puts this definition back, the panes that showed it, and the editor's edits. A
    // query applied and not saved goes back as such an edit, never as the view's saved query.
    ViewDefinition draft;
    if (deletingActive && activeBefore != nullptr) {
        SyncViewsEditorDraft(d, *activeBefore);
        draft = d.viewDraft;
        DropUnsavedQuery(app, d, ViewState);
    }
    const ViewDefinition* const doomed = ViewState.Find(deletingActive ? activeIdBefore : targetId);
    const ViewDefinition removedView = doomed ? *doomed : ViewDefinition();
    if (!ViewDraftHasUnsavedEdits(draft, removedView)) {
        draft = ViewDefinition();
    }
    const std::vector<std::string> paneIds =
        SmatchetViewsDashboardUiDetail::PaneIdsShowingView(d.gridPanes, removedView.Id);
    {
        const SavedQueryDuringWrite savedQuery(d, ViewState); // deleting another view must not save this one's query
        if (!(deletingActive ? ViewState.DeleteActive() : ViewState.Delete(targetId))) {
            return;
        }
    }
    if (deletingActive) {
        RehomeOnActiveView(app, d, ViewState);
    }
    const ViewDefinition* const fallback = ViewState.GetActiveView();
    PushViewDeletedUndoToast(d, deletedName, removedView, draft, deletingActive, paneIds,
                             fallback ? fallback->Id : std::string());
}

// Window-level keyboard shortcuts. Ctrl+Enter (Apply & Sync) and Alt+N (new view) are the rebindable
// view.dashboard.apply / view.dashboard.new_view commands, which dispatchKeybindings runs only while this window
// had the keyboard on the last frame (Ui/ActionKeysPure.h); they leave a request here, consumed the frame this
// window draws. The window's part of the key rule is the stamp: it used to read the keys itself, with a loose
// modifier test that also fired on Ctrl+Shift+N and Ctrl+Alt+Enter, and inside text fields.
void SmatchetUI::handleViewsDashboardShortcuts(AppController& app, UiDrawSession& d, const ViewDefinition* activeView) {
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_RootWindow)) {
        d.viewsDashboardKeyboard.Note(ImGui::GetFrameCount());
    }
    if (d.viewsDashboardApplyRequestFrames > 0) {
        d.viewsDashboardApplyRequestFrames = 0;
        viewsApplyAndSync(app, d, activeView);
    } else if (d.viewsDashboardNewRequestFrames > 0) {
        d.viewsDashboardNewRequestFrames = 0;
        viewsCreateNewView(app, d, activeView);
    }
}
