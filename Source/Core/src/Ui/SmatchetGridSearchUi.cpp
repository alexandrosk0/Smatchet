#include "SmatchetUI.h"

// clang-format off
// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=not a new includer — this TU is SmatchetOmnibarUi.cpp renamed, and carried the same include for the same ticket-key jump (OpenUrl / BuildIssueBrowseUrl); total fan-in is unchanged, the ratchet just cannot see a rename; owner=orchestrator; revisit=when the gate detects renames, or when the jump moves behind a narrower navigation interface)
#include "AppController.h" // OpenUrl / BuildIssueBrowseUrl (ticket-key jump)
// clang-format on
#include "GridPane.h"
#include "GridSearchInputClassifier.h"
#include "RecentSelections.h"             // the box records an applied query for its recents list
#include "Tracker/JqlQueryValidatePure.h" // a malformed query is refused with its reason (#63)
#include "Tracker/JqlUserDisplayPure.h"   // RenderQueryWithAccountIds (Jira name→accountId)
#include "Config/CacheBackendKeyPure.h"   // LiveJiraDomain
#include "SmatchetGridUiSupport.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetAutocompleteUi.h" // TrackerQueryAcp_QueryWithAccountIds over the box's suggestion state
#include "SmatchetViewsDashboardUi_detail.h"
#include "SmatchetLocalization.h" // T() for the toast copy (no widget in this TU)
#include "StringUtil.h"           // TrimCopyAsciiWhitespace
#include "Ui/GridSearchBoxPure.h" // GridSearchQueryProblem; QueryRejectWatch, armed on a successful apply

#include <memory>
#include <string>
#include <vector>

// Routing core for the grid header's search box. The box used to be TWO inputs: a global
// omnibox side-bar (key jump / structured query / title search, Enter-committed) plus a
// per-pane "Filter..." box whose only job the omnibox's TitleSearch branch duplicated by
// copying its text into that very buffer. The omnibox is gone; its whole input range now
// lands on the per-pane box (drawn by SmatchetGridHeaderUi.cpp), which classifies what was
// typed and routes Enter here.
//
// This TU owns the routing + the shared view-apply core only — no widget. The commit is
// LATCHED by the header and replayed by drawGridPaneWindows after the pane loop
// (PaneDeferredActionKind::GridSearchCommit), never applied mid-pane-draw: a query apply
// re-runs the view (SyncWithCurrentView) and must not fire while a pane's table is being
// submitted.

namespace gs = smatchet::gridsearch;

namespace {

// Ticket-key Enter (sync v1): jump in-grid when the row is already loaded in the pane's
// snapshot (no network), otherwise open the backend browse URL in the user's browser. Snapshot
// membership only — an async existence-fetch for not-yet-loaded keys is a deferred follow-up.
void GridSearchJumpToTicket(AppController& app, UiDrawSession& d, GridPane& target, const std::string& key) {
    const std::shared_ptr<const std::vector<CachedTicket>>& rows = target.ticketsSnapshot;
    if (rows) {
        // Case-insensitive, like the classifier (a lowercase key is a key) and the row filter that is
        // already showing the row; the row's own id is stored, so the selection stays canonical.
        const std::string wanted = ToLowerAsciiCopy(key);
        for (const CachedTicket& ticket : *rows) {
            if (ToLowerAsciiCopy(ticket.id) == wanted) {
                target.gridState.SetActiveIssue(ticket.id);
                return;
            }
        }
    }
    app.OpenUrl(app.BuildIssueBrowseUrl(d.cfg, key));
}

// After a successful apply, wait for the tracker's answer in this pane's own sync stats: only a session newer than
// the last finished one, for this view and this query, can say it was refused.
void ArmGridSearchRejectWatch(const AppController& app, GridPane& target, const std::string& query) {
    gs::QueryRejectWatch& watch = target.gridSearchRejectWatch;
    watch.Armed = true;
    watch.BaselineRequestId = app.GetPaneLastSyncSessionStats(target.id).RequestId;
    watch.ViewId = target.viewId;
    watch.Query = query;
    watch.NextPollAt = 0;
}

// The empty query boxes list this tracker's recent queries: record what the user typed, not the id-canonical form.
// The config-save worker writes it; the frame never waits.
void RecordRecentQuery(const std::string& backendKey, const std::string& typed) {
    smatchet::recents::RecordAndPersist(
        smatchet::recents::MakeScopeKey(backendKey, smatchet::recents::kQueryScopeFieldId), typed);
}

void PushViewUnavailableToast() {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("toast.search", "Search"),
        SmatchetLocalization::T("gridsearch.no_active_view", "No active view to search — open a grid pane first."),
        ToastType::Warning);
}

} // namespace

static bool IsLinkToAnotherSite(const TrackerConfig& cfg, const std::string& input, gs::GridSearchBackend backend) {
    return gs::IsIssueLinkToAnotherSite(
        input, backend, gs::IssueLinkHost(backend, smatchet::cache_keys::LiveJiraDomain(cfg), cfg.GitHubBaseUrl));
}

bool GridSearchFiltersRows(const GridPane& pane) {
    // Steady state is an empty box: skip the classifier (and its two trims) entirely.
    if (pane.gridSearchBuf[0] == '\0') {
        return false;
    }
    return gs::AppliesAsRowFilter(
        gs::ClassifyGridSearchInput(pane.gridSearchBuf, gs::GridSearchBackendFromKey(pane.backendKey)));
}

std::string GridSearchRowFilterText(const GridPane& pane, const TrackerConfig& cfg) {
    if (!GridSearchFiltersRows(pane)) {
        return std::string();
    }
    // The same trimmed text the classification read: a pasted key with a trailing space must not
    // become a needle its own row fails to contain. A pasted issue link filters by the key inside it,
    // because no row contains the link's text. A link to another site keeps its text, so it matches no row here.
    const gs::GridSearchBackend backend = gs::GridSearchBackendFromKey(pane.backendKey);
    const std::string input = TrimCopyAsciiWhitespace(pane.gridSearchBuf);
    if (IsLinkToAnotherSite(cfg, input, backend)) {
        return input;
    }
    return gs::TicketKeyFromSearchInput(input, backend);
}

TrackerParseExplain::ParseMessage ValidateGridSearchQuery(const AppController& app, const GridPane& pane,
                                                          const std::string& input) {
    const gs::GridSearchBackend backend = gs::GridSearchBackendFromKey(pane.backendKey);
    // Only a Jira pane reads a catalog, through the per-pane accessor (which falls back to the focused catalog
    // until the pane's own has loaded). An unknown field is only a warning, so a borrowed catalog never blocks.
    const std::shared_ptr<const std::vector<TrackerField>> catalog =
        backend == gs::GridSearchBackend::Jira ? app.GetPaneAvailableFields(pane.id) : nullptr;
    return gs::GridSearchQueryProblem(input, backend, catalog.get());
}

// Routes a committed search-box Enter against `target` per GridSearchInputClassifier. Trims
// once, then dispatches on the classified kind: TicketKey jumps the pane, TitleSearch is
// already live (the box IS the filter — the text it holds is being matched against the rows
// every frame), Jql drives applyQueryToPaneView (the shared view-apply core). Empty input is
// a no-op so Enter on a blank box never touches the view.
void SmatchetUI::applyGridSearchEnter(AppController& app, UiDrawSession& d, GridPane& target, const std::string& raw) {
    const std::string input = TrimCopyAsciiWhitespace(raw);
    if (input.empty()) {
        return;
    }
    const gs::GridSearchBackend backend = gs::GridSearchBackendFromKey(target.backendKey);
    switch (gs::ClassifyGridSearchInput(input, backend)) {
    case gs::GridSearchInputKind::TicketKey:
        if (IsLinkToAnotherSite(d.cfg, input, backend)) {
            SmatchetToastManager::Instance().Push(
                SmatchetLocalization::T("toast.search", "Search"),
                SmatchetLocalization::T("gridsearch.other_site",
                                        "This link is to an issue on another site, not in this grid."),
                ToastType::Warning);
            return;
        }
        GridSearchJumpToTicket(app, d, target, gs::TicketKeyFromSearchInput(input, backend));
        return;
    case gs::GridSearchInputKind::TitleSearch:
        // Nothing to apply: GridSearchRowFilterText already feeds this text to the row
        // filter every frame. Enter is just the commit gesture users expect.
        return;
    case gs::GridSearchInputKind::Jql:
    default:
        break;
    }
    // A query that cannot be sent is refused here instead of replacing the view's query and leaving the grid empty
    // (#63). The reason is already on the line under the box, so the refusal adds no toast. Only a structural
    // fault blocks: a field this catalog does not list is the tracker's call, since the catalog may be stale.
    if (JqlQueryValidate::IsBlockingQueryError(ValidateGridSearchQuery(app, target, input))) {
        return;
    }
    // The box holds display names on Jira — apply the id-canonical form so the view of record
    // and the backend both see accountIds. Gate on the PANE's backend (the search box is
    // per-pane; d.cfg.TrackerType may describe a different pane's backend). Linear and GitHub
    // take names and logins as typed, so only a Jira pane is rewritten.
    //
    // Resolve against the PANE's catalog and roster, never the focused-pane accessors: this commit
    // can run while another pane is still the focused one (the drain waits only a few frames for the
    // switch). When this pane's box owns the shared suggestion state, the names its user search resolved
    // count too (a name picked from a search row maps back to its id); that state is cleared whenever
    // another pane takes it, so it never holds names from another tracker. Otherwise the pure mapper
    // reads the catalog and roster alone.
    std::string query = input;
    if (backend == gs::GridSearchBackend::Jira) {
        static const std::vector<TrackerField> kNoFields;
        const std::shared_ptr<const std::vector<TrackerField>> paneFields = app.GetPaneAvailableFields(target.id);
        const std::vector<TrackerField>& fields = paneFields ? *paneFields : kNoFields;
        const std::vector<TrackerUser>& users = app.GetPaneAvailableUsers(target.id);
        query = d.gridSearchAcpPaneId == target.id
                    ? TrackerQueryAcp_QueryWithAccountIds(fields, users, d.gridSearchAcp, input)
                    : jql_user_display::RenderQueryWithAccountIds(input, fields, users, nullptr);
    }
    // A new apply replaces whatever the tracker said about the last one.
    target.gridSearchRejection = TrackerParseExplain::ParseMessage();
    target.gridSearchRejectWatch = gs::QueryRejectWatch();
    switch (applyQueryToPaneView(app, d, target, query)) {
    case ApplyQueryResult::Ok: {
        // The grid re-runs with no toast; the line under the box shows the tracker's answer.
        ArmGridSearchRejectWatch(app, target, query);
        target.gridSearchAppliedQuery = query; // Clear and Esc take it back
        target.gridSearchAppliedViewId = target.viewId;
        RecordRecentQuery(app.PaneCacheBackendKey(target.id), input);
        break;
    }
    case ApplyQueryResult::ViewUnavailable:
        PushViewUnavailableToast();
        break;
    case ApplyQueryResult::UpdateFailed:
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.search", "Search"),
            SmatchetLocalization::T("gridsearch.apply_failed", "Could not apply the query."), ToastType::Warning);
        break;
    case ApplyQueryResult::SourceChanged:
        break; // unreachable: no expected query is passed
    }
}

// A facet chip edit, replayed after the pane loop like the search commit. The edit was computed from one view's query
// at one moment; a Discard, a sync, another apply or a switch to another view (even one holding the same query) may
// have replaced it under the open popup, and such an edit is dropped with one toast instead of being written over
// what the user now sees. The view check is here; the query check is inside applyQueryToPaneView, against the live
// view it is about to write (never the pane's resolved-view snapshot, which keeps the saved query through an unsaved
// apply). A chip change is not recorded as a recent query: the list holds only what was typed.
void SmatchetUI::applyGridFacetEdit(AppController& app, UiDrawSession& d, GridPane& target, const std::string& query,
                                    const std::string& source, const std::string& viewId) {
    ApplyQueryResult result = ApplyQueryResult::SourceChanged;
    if (target.viewId == viewId) {
        result = applyQueryToPaneView(app, d, target, query, &source);
    }
    switch (result) {
    case ApplyQueryResult::Ok:
        // A new apply replaces whatever the tracker said about the last one.
        target.gridSearchRejection = TrackerParseExplain::ParseMessage();
        ArmGridSearchRejectWatch(app, target, query);
        break;
    case ApplyQueryResult::SourceChanged:
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.search", "Search"),
            SmatchetLocalization::T("gridfacet.source_changed", "The view changed. Pick the filter again."),
            ToastType::Warning);
        break;
    case ApplyQueryResult::ViewUnavailable:
        PushViewUnavailableToast();
        break;
    case ApplyQueryResult::UpdateFailed:
        break;
    }
}

// Applies `query` to the view owned by `target` AS AN UNSAVED EDIT and re-runs it. Adopts
// that view's identity first (without a network re-fetch — SyncWithCurrentView below kicks
// the sync) when it isn't already the active view. Mirrors the applied query into
// d.cfg.JqlQuery and the dashboard JQL editor buffer so every surface stays in lock-step.
// Shared core of userInfoAddToQuery (User-Info "add to query"), the search box's Enter and
// the facet chips (applyGridFacetEdit, which passes the query its edit was computed from).
//
// UX critique P2-H1: this used to call ViewState.UpdateActive (which Save()s to disk
// immediately) — a throwaway search durably rewrote the saved view's query of record with
// no dirty flag and no undo. It now routes through the SAME unsaved-edit mechanism as
// column/sort edits: snapshot the pre-edit view, mutate in memory, raise the "Unsaved
// layout changes" strip (Save / Save as new... / Discard decides durability).
SmatchetUI::ApplyQueryResult SmatchetUI::applyQueryToPaneView(AppController& app, UiDrawSession& d, GridPane& target,
                                                              const std::string& query,
                                                              const std::string* expectedQuery) {
    if (!target.backendKey.empty() && target.backendKey != ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType)) {
        // The loaded views are another tracker's: one of them can have the same id, and it must not get this query.
        return ApplyQueryResult::ViewUnavailable;
    }
    const ViewDefinition* active = ViewState.GetActiveView();
    if (active == nullptr || active->Id != target.viewId) {
        viewsActivateView(app, d, target.viewId, /*kickSync=*/false);
        active = ViewState.GetActiveView();
    }
    if (active == nullptr || active->Id != target.viewId) {
        // Activation fell back to a non-target view (or none) — never overwrite an unrelated
        // view's query.
        return ApplyQueryResult::ViewUnavailable;
    }
    ViewDefinition* mutableActive = ViewState.GetActiveViewMutable();
    if (mutableActive == nullptr || mutableActive->Id != target.viewId) {
        return ApplyQueryResult::ViewUnavailable;
    }
    // Checked after the activation above, so a refused edit may still have switched the active view to the
    // pane's own view. That is the view the pane already shows, so nothing the user sees changes.
    if (expectedQuery != nullptr && mutableActive->Jql != *expectedQuery) {
        return ApplyQueryResult::SourceChanged;
    }
    applyQueryToActiveView(app, d, *mutableActive, query);
    return ApplyQueryResult::Ok;
}

// The unsaved-edit half of applyQueryToPaneView, for a caller that already holds the active view.
void SmatchetUI::applyQueryToActiveView(AppController& app, UiDrawSession& d, ViewDefinition& active,
                                        const std::string& query) {
    // Snapshot BEFORE the mutation so the strip's Discard can restore the saved query.
    SmatchetViewsDashboardUiDetail::SnapshotActiveViewIfNeeded(d, active);
    active.Jql = query;
    ViewState.BumpRevision();
    d.viewsDirty = true;
    d.cfg.JqlQuery = query;
    // The search is the user's latest query action, so it replaces the Views editor's query as
    // a whole — box, draft and the draft's rebase base — never just the box, which would show one
    // query while Apply commits another.
    if (d.viewDraftId == active.Id) {
        d.viewDraft.Jql = query;
        d.viewDraftBase.Jql = query;
    }
    d.viewJqlEditor.buf = query;
    SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
}

// Enter in the Views editor (INPUT_UX_AUDIT.md #64): run the query the way the grid's search box does, as an unsaved
// edit with the Save / Discard strip, and leave the saved view alone. The query comes from the draft, which holds the
// id-canonical form of what the box shows.
void SmatchetUI::viewsRunEditorQuery(AppController& app, UiDrawSession& d) {
    ViewDefinition* const active = ViewState.GetActiveViewMutable();
    if (active == nullptr || active->Id != d.viewDraftId) {
        return;
    }
    const std::string typed = TrimCopyAsciiWhitespace(d.viewJqlEditor.buf);
    const std::string query = d.viewDraft.Jql;
    if (query == active->Jql) {
        // Nothing new to keep or discard: run it again.
        SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
    } else {
        applyQueryToActiveView(app, d, *active, query);
    }
    GridPane& pane = d.focusedPane();
    if (pane.viewId == active->Id) {
        pane.gridSearchRejection = TrackerParseExplain::ParseMessage();
        ArmGridSearchRejectWatch(app, pane, query);
    }
    if (!typed.empty()) {
        RecordRecentQuery(app.FocusedCacheBackendKey(), typed);
    }
}

// Puts the saved query back over an applied, unsaved one and re-runs it: the strip's Discard, the Views editor's
// Discard, and Clear or Esc in the search box. Only the query is restored. Layout (column width and order, sort,
// hide-parents, story-group) keeps autosaving into this same live view after the snapshot was taken, so putting the
// whole snapshot back would undo it.
void SmatchetUI::revertUnsavedQuery(AppController& app, UiDrawSession& d) {
    ViewDefinition* const active = ViewState.GetActiveViewMutable();
    if (active == nullptr) {
        return;
    }
    SmatchetViewsDashboardUiDetail::DropUnsavedQuery(app, d, ViewState);
    for (GridPane& pane : d.gridPanes) {
        if (pane.gridSearchAppliedViewId == active->Id) {
            pane.gridSearchAppliedQuery.clear(); // nothing left for Clear or Esc to take back
            pane.gridSearchAppliedViewId.clear();
        }
    }
    ViewState.BumpRevision(); // the grid rebuilds its columns and rows from the restored view
    if (d.cfg.JqlQuery != active->Jql) {
        d.cfg.JqlQuery = active->Jql;
        SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
    }
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.reverted_layout", "Reverted query"),
                                          active->Name, ToastType::Info, 1500);
}

bool GridSearchClearRevertsQuery(const UiDrawSession& d, const GridPane& pane) {
    const gs::UnsavedViewQuery now = {d.viewsDirty && d.viewsHasOriginalSnapshot, d.viewsOriginalSnapshot.Id,
                                      d.cfg.JqlQuery};
    return gs::ClearTakesBackQuery(pane.gridSearchAppliedQuery, pane.gridSearchAppliedViewId, pane.viewId, now);
}
