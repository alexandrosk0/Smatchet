#pragma once

#include "Sync/SyncMode.h"
#include "LocalCacheManager.h"
#include "SmatchetUiSession.h"
#include "SpreadsheetState.h"
#include "TicketGridModel.h"
#include "Tracker/NewIssueInheritFields.h"
#include "TrackerFieldSchema.h"
#include "Tracker/TrackerFieldValueParseExplain.h" // CivilDate

#include <chrono>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

class AppController;
class Views;

namespace smatchet {
namespace grid {
namespace paste {
struct CopyRecord;
}
} // namespace grid
} // namespace smatchet

/// Begin a new-issue draft seeded from the last visible ticket (defined in
/// SmatchetGridHeaderUi.cpp). Exposed so the pane-window host can replay a DEFERRED
/// "+ New Issue" click from a not-yet-focused pane after the focus/view switch lands
/// (multi-grid Slice 3, plan item 19 — the {paneId, kind} action latch).
void StartNewIssueDraft(AppController& app, UiDrawSession& d, ViewDefinition* activeViewForGrid,
                        const std::vector<CachedTicket>& tickets);

/// What a cell's right-click menu needs: the Key cell's "Copy N selected rows as CSV" and a data cell's
/// "Set <Field> for N rows...". The first six members must be set; `field` and `paneCacheKey` only by data cells.
/// Pointers, never owned strings: per-cell grid code allocates nothing (Ui AGENTS.md). The pane builds ONE ctx
/// before its row loop; each data cell then writes only `clickedRow` and `field`.
struct GridKeyCellMenuCtx {
    const std::vector<CachedTicket>* tickets;
    const std::vector<size_t>* sortedIdx;
    const std::vector<TicketGridColumn>* columns;
    const TrackerFieldCatalogIndex* catalog;
    const GridRectSelection* sel;
    int clickedRow;
    const TrackerField* field = nullptr;       ///< the clicked column's catalog field (data cells)
    const std::string* paneCacheKey = nullptr; ///< AppController::PaneCacheBackendKey of the pane (data cells)
    /// The project `catalog` (and so `field`) was fetched for, "" = unscoped (ActiveProjectDrawCtx::catalogProjectKey)
    const std::string* catalogProjectKey = nullptr;
    /// Drawn column of the clicked cell (data cells; -1 on the key cell). Last member: the pane builds the ctx
    /// positionally (SmatchetActiveProjectGridTable.cpp).
    int clickedCol = -1;
};

// SMATCHET_DEVIATION(rule=duplication; reason=declaration mirrors its definition's long parameter list, not a copy-paste clone; owner=grid-engine; revisit=2027-10-13)
void DrawGridCellRightClickPopups(const std::string& imguiStackId, const std::string& issueKey,
                                  const std::string& fieldId, const std::string& fieldLabel,
                                  const std::string& rawValue, const std::string& richValue, AppController* app,
                                  UiDrawSession* ui, bool readOnlyMode, const CachedTicket* rowForAnnotateMenu,
                                  const GridKeyCellMenuCtx* keyMenu = nullptr);

void DrawTicketGridHeaderContextMenu(const TicketGridColumn& col, const TrackerField* meta);

/// True when `pane`'s search box currently filters the LOADED rows: its text reads as plain title
/// words or a bare ticket key (which also jumps to the row on Enter). A structured query never
/// filters — it commits on Enter (GridSearchInputClassifier decides). Cheap: an empty box
/// short-circuits before the classifier runs. Defined in SmatchetGridSearchUi.cpp.
bool GridSearchFiltersRows(const GridPane& pane);

/// True when emptying `pane`'s search box also takes back the query its Enter applied: that query is still the view's
/// unsaved one. Defined in SmatchetGridSearchUi.cpp.
bool GridSearchClearRevertsQuery(const UiDrawSession& d, const GridPane& pane);

/// The text the row filter should match for `pane`: its trimmed search-box content when
/// GridSearchFiltersRows holds, otherwise empty (which TicketMatchesGridFilter treats as
/// "match everything"). Defined in SmatchetGridSearchUi.cpp.
/// `cfg` names this pane's site: an issue link to another site is kept as text and matches no row.
std::string GridSearchRowFilterText(const GridPane& pane, const TrackerConfig& cfg);

/// What the line under `pane`'s search box says about `input` read as a query: a structural fault (blocking), an
/// unknown field (Jira, against the pane's own catalog), or the part of the query a GitHub or Linear pane's
/// translator will ignore (QueryClausesDropped); a message with ParseMessageId::None when there is nothing to say.
/// Reads the pane's backend and catalog, never the focused pane's. Defined in SmatchetGridSearchUi.cpp.
TrackerParseExplain::ParseMessage ValidateGridSearchQuery(const AppController& app, const GridPane& pane,
                                                          const std::string& input);

std::string GetCellRawForCopy(const CachedTicket& ticket, const TicketGridColumn& column,
                              const TrackerField* fieldMeta);

void CopyGridRectAsTsv(const std::vector<CachedTicket>& tickets, const std::vector<size_t>& sortedIdx,
                       const std::vector<TicketGridColumn>& columns, const TrackerFieldCatalogIndex& catalog,
                       const GridRectSelection& sel);

/// AppController::CopyIssueTypeCreateMeta, for files that do not include AppController.h.
std::vector<TrackerIssueTypeCreateMeta> CopyIssueTypeCreateMeta(const AppController& app);

/// What the last CopyGridRectAsTsv put on the clipboard, with the stored date behind each date cell: a paste of that
/// very text reads the dates from here (the copied text shows them in display form). UI thread only.
const smatchet::grid::paste::CopyRecord& LastGridCopy();

/// CSV (RFC 4180 quoting, LF line endings) of the visible grid columns for the whole-row selection `rows`: a header
/// line of column labels, then one line per row in grid sort order, values as Ctrl+C copies them.
std::string BuildGridRowsCsv(const std::vector<CachedTicket>& tickets, const std::vector<size_t>& sortedIdx,
                             const std::vector<TicketGridColumn>& columns, const TrackerFieldCatalogIndex& catalog,
                             const std::set<int>& rows);

std::uint64_t ComputeGridSortSignature(const std::string& sortFingerprint, std::uint64_t ticketsRevision,
                                       std::size_t ticketCount);

/// Select every row in `pane`'s grid (filtered set if any, else all `tickets`),
/// seeding PrimaryRow / SortSignature / ActiveIssueId. Shared by the menu-bar
/// "Select All" item and the grid-local Ctrl+A handler so the two stay in sync.
void GridSelectAllRows(GridPane& pane, const std::vector<CachedTicket>& tickets);

/// True when `view`, resolved from the loaded views bucket, is `pane`'s own view and not a stand-in for it.
inline bool PaneOwnsView(const GridPane& pane, const ViewDefinition* view) {
    return view != nullptr && pane.viewBucketIsOwn && view->Id == pane.viewId;
}

/// Records the view and the query `pane` shows now. True when either differs from the last call's: an open new-issue
/// draft then belongs to a view or a query that is gone. Allocates only on a change.
inline bool UpdateDraftContext(GridPane& pane, const std::string& query) {
    if (pane.draftContextKnown && pane.draftContextViewId == pane.viewId && pane.draftContextQuery == query) {
        return false;
    }
    const bool changed = pane.draftContextKnown;
    pane.draftContextViewId = pane.viewId;
    pane.draftContextQuery = query;
    pane.draftContextKnown = true;
    return changed;
}

namespace smatchet {
namespace ui {
/// `changed` rewrote the sort rules of its view: every other pane showing that view applies them on its next draw, else
/// its table keeps the old order and its next header click writes its own rules over the new ones.
inline void FlagSortSpecsForPanesOnSameView(std::vector<GridPane>& panes, const GridPane& changed) {
    for (GridPane& other : panes) {
        if (&other != &changed && other.viewId == changed.viewId && other.backendKey == changed.backendKey) {
            other.forceApplySortSpecs = true;
        }
    }
}
} // namespace ui
} // namespace smatchet

std::string BuildGridContextSignature(const ViewDefinition* view, const std::string& jqlQuery);
/// Closes the new-issue row because the grid under it changes, and says what became of its text.
void CancelUnfinishedNewIssueForGridChange(UiDrawSession& d);
/// Keeps the open row with the pane it was opened in, or moves it when that pane is closed (#3178).
void FollowNewIssueRowPane(const AppController& app, UiDrawSession& d);
/// Whether a new view or query in the pane closes the open row: not a row of another pane, nor one waiting there for
/// its own tracker.
bool NewIssueRowClosesWithView(const AppController& app, const UiDrawSession& d, const std::string& paneId);
/// No new row can open now, since a create still runs (also one whose row has closed) or the open row is for another
/// tracker, or in another pane, than the focused one: says so in a toast and returns true.
bool TellNewIssueRowIsBusy(const AppController& app, const UiDrawSession& d);
/// Folds a finished "+ New Issue" create into the draft row, its kept draft and the grid banners; nothing while none is
/// ready. The focused pane calls it every frame; whoever replaces the row's draft calls it first.
void PollNewIssueCreateResult(UiDrawSession& d);
/// The app closes: waits for a "+ New Issue" create still running and settles the kept draft with its result, which no
/// frame reads any more. Draws and shows nothing. UI thread; needs no ImGui context.
void SettleNewIssueCreateAtShutdown(UiDrawSession& d);
/// True when the new-issue draft row holds user-entered work worth guarding: a
/// non-whitespace summary or description, or staged attachments (P2-H4). Inherited
/// seed fields (assignee, priority, ...) alone do not count as content.
bool NewIssueDraftHasUserContent(const UiDrawSession& d);

/// The kept new-issue draft (SmatchetNewIssueDraftUi.cpp, INPUT_UX_AUDIT.md #51). The draft-store scope of
/// the row's entry for the focused tracker connection.
std::string NewIssueRowDraftScope(const AppController& app);
/// What becomes of the new-issue row's text when something other than its own buttons closes it.
enum class RowCloseOutcome {
    Lost,         ///< a row the offline queue loaded, or an empty one
    Kept,         ///< "+ New Issue" brings it back
    StillCreating ///< its create runs on; the result settles the kept text and is told in a toast
};
/// Before a view change closes the row: stores its typed text one last time and says what becomes of it.
RowCloseOutcome KeepNewIssueRowDraftOnClose(const UiDrawSession& d);
/// The row was closed by something other than its own buttons: the next row decides afresh whether it is kept.
void ForgetNewIssueRowDraft();
/// Tests: the vertical extent of the file-drop zone the draft row registered on its last drawn frame. False before any.
bool NewIssueRowDropZoneForTests(float& minY, float& maxY);

// Consolidated Shared Utilities
bool ImGuiEffectiveKeyCtrl();
bool ImGuiEffectiveKeyShift();
std::string BuildCellKey(const std::string& issueId, const std::string& fieldId);

/// The cell a write targets, scoped by tracker site (`backendKey` is the pane's cache backend key): two sites can both
/// have an issue with the same key. Keys UiDrawSession::cellFeedbackByKey and the edit queue's latest-per-cell rule.
std::string CellWriteKey(const std::string& backendKey, const std::string& issueId, const std::string& fieldId);
/// `mode` Delta (default) downloads only changed tickets; Full forces the whole-view download (Shift+Refresh).
void SyncWithCurrentView(AppController& app, UiDrawSession& d, const ViewsStore& store, bool pushHistory,
                         smatchet::sync::SyncMode mode = smatchet::sync::SyncMode::Delta);

// --- Extracted Grid Panels & Pipelines ---

bool DrawUnifiedOfflineQueuesPanel(AppController& app, UiDrawSession& d);
/// TEST SEAM: true while the conflict resolver shows its "your resolution is not saved" line, the answer to an
/// Esc pressed around typed text. The line is plain text with no item id, so a UI test cannot find it by label.
bool SmatchetOfflineConflictUnsavedHintShownForTest();

void RenderNewIssueDraftRow(AppController& app, UiDrawSession& d, const std::vector<TicketGridColumn>& columns,
                            const TrackerConfig& cfg, const CachedTicket* lastVisibleTicket);

/// embedded (dual-ui): the mobile Grid page draws this toolbar too, but mobile is
/// single-pane and never applies pane-add requests — the "+" / "▾" pane controls
/// are suppressed there.
void DrawGridHeaderToolbar(AppController& app, UiDrawSession& d, ViewDefinition*& activeViewForGrid,
                           const std::vector<TicketGridColumn>& columns, const std::vector<CachedTicket>& tickets,
                           Views& viewState, const TrackerConnectivityBannerForUi& trackerBanner, bool embedded);

/// What the facet chip row reads from the app for one pane. The toolbar (SmatchetGridHeaderUi.cpp) adapts
/// AppController to it, so the chip row's TU does not include AppController.h.
class GridFacetPaneSource {
  public:
    /// The pane's own view as its tracker's views bucket holds it now, loaded or not, or null. Read it and drop it in
    /// the same frame: a store change moves it.
    virtual const ViewDefinition* StoredView(const GridPane& pane) const = 0;
    /// The pane's saved user roster.
    virtual const std::vector<TrackerUser>& Roster(const std::string& paneId) const = 0;
    /// The pane's field catalog, or null.
    virtual std::shared_ptr<const std::vector<TrackerField>> Catalog(const std::string& paneId) const = 0;
    /// The pane's cache backend key (tracker, site and account).
    virtual std::string CacheBackendKey(const std::string& paneId) const = 0;
    virtual bool TrackerOffline() const = 0;

  protected:
    ~GridFacetPaneSource() = default;
};

/// The facet chip row under the toolbar: one chip per condition of `pane`'s own view query, with "+ Filter". A chip
/// edit is latched as PaneDeferredActionKind::GridFacetApply, never applied here. `activeViewForGrid` is the focused
/// view; it is read only when it is the pane's own. Defined in SmatchetGridFacetChipsUi.cpp.
void DrawGridFacetChips(const GridFacetPaneSource& src, UiDrawSession& d, GridPane& pane,
                        const ViewDefinition* activeViewForGrid);

/// Notes on each long-text save without a rich value what its field shows now, when a refresh changed it while the
/// editor was open (PendingFieldEdit::ReplacedValue). An undo and the audit log then name the text the save really
/// replaced; the conflict check keeps comparing with the text the editor opened with. Each edit must name its pane
/// already.
void StampReplacedLongText(AppController& app, std::vector<PendingFieldEdit>& edits);

/// Enqueue half of the grid field-edit pipeline — called once per visible PANE per
/// frame; folds the pane's freshly committed edits into the session queue
/// (latest-per-cell). No dispatch / chip decay (review MEDIUM-1 split). Each edit should
/// carry its pane's target (AppController::LatchPendingActionTargetForPane) so it is sent
/// to, queued for and applied in that pane even if focus moves first (#2260).
void EnqueueGridFieldEdits(UiDrawSession& d, const std::vector<PendingFieldEdit>& pendingEdits, bool readOnlyMode);

/// Drop the queued, not-yet-dispatched grid edits that carry no pane target when the tracker backend
/// changes: the pump would bind those to the newly focused pane, i.e. send another backend's issue ids
/// to the new backend. An edit made in a pane keeps its own target and is kept (#2260). Sets a visible
/// error only when something was dropped.
void DiscardQueuedGridFieldEditsOnBackendSwitch(UiDrawSession& d);

/// Pump half — called ONCE per frame by the pane-window host: dispatches the next queued
/// edit to a worker, with the estimate / issue-type snapshots of the pane it was made in, and
/// decays success chips. An edit queued without a pane is bound to the focused pane here.
void PumpGridFieldEdits(AppController& app, UiDrawSession& d, bool readOnlyMode);

/// Shutdown, UI thread (#2448): hand every grid edit still waiting to be sent (bulk rows, single cells, undo
/// inverses), and an in-flight one whose commit worker never started, to AppController::StashUnsentFieldEdits, which
/// queues them offline after the commit workers are joined. Empties `d.queuedFieldEdits`. No SQLite here.
void StashUnsentGridFieldEditsForShutdown(AppController& app, UiDrawSession& d);

/// The app is about to be suspended and may be killed without a clean exit (Android's APP_CMD_SAVE_STATE). UI thread.
/// Every grid edit that waits to be sent, the ticks of a dropdown still open among them, is written to the offline
/// queue on a worker, without being sent, and leaves `d.queuedFieldEdits`. The call waits up to `budget` for that
/// worker and then applies the results as for any queued edit (local value, badge, undo history), so the saves that
/// follow hold the new values. An edit the queue refuses goes back to `d.queuedFieldEdits`; one whose request has
/// started is left to its own worker. True when nothing is left unwritten; false when the worker was still running
/// (its results are then applied by a later frame, and no edit is sent meanwhile) or could not be started.
bool SaveUnsentGridFieldEditsBeforeSuspend(AppController& app, UiDrawSession& d, std::chrono::milliseconds budget);

/// What a host's suspend callback saves besides the debounced view layout: the attached ImGui layout file (the mobile
/// shell's own when it is attached), the completions posted since the last frame, then the unsent grid edits through
/// SaveUnsentGridFieldEditsBeforeSuspend, whose result it returns. UI thread; never throws.
/// SmatchetUI::SaveBeforeSuspend is the host's entry.
bool SaveLayoutAndUnsentEditsBeforeSuspend(AppController& app, UiDrawSession& d, std::chrono::milliseconds budget);

/// Composed enqueue+pump for single-shot callers outside the pane-window loop
/// (perf.grid_edit_pump command, UI tests); their edits go to the focused pane.
void ProcessGridFieldEdits(AppController& app, UiDrawSession& d, const std::vector<PendingFieldEdit>& pendingEdits,
                           bool readOnlyMode);

// --- Bulk field edit (docs/plans/bulk-edit-rows.md) ---

/// Pre-flight and snapshot of a bulk edit: one row per distinct id of `issueIds` with its before-value (cached
/// display value and option ids), and a Skipped state for a row that is no longer in the pane's tickets, not
/// editable (AppController::CanEditFieldForIssue, a memory read) or, when `rowValues` is given, already holding
/// the result. `rowValues` receives the values to write per row (parallel to `Rows`); null builds a preview with
/// no values. Memory only: UI thread safe.
// SMATCHET_DEVIATION(rule=duplication; reason=a header declaration mirrors its definition signature; owner=grid-engine; revisit=2027-05-15)
smatchet::grid::bulk::BulkFieldEditJob
PrepareBulkFieldEditJob(AppController& app, const std::string& paneId, const TrackerField& field,
                        const std::vector<std::string>& issueIds, const std::vector<std::string>& values,
                        smatchet::grid::bulk::BulkMode mode, std::vector<std::vector<std::string>>* rowValues);

/// Starts a bulk edit: records the job in `d.bulkFieldEditJobs`, keeps the selection by issue id, and fans the
/// rows out into `d.queuedFieldEdits` through EnqueueGridFieldEdits (every row then commits through the one edit
/// pipeline). Returns the job id, or 0 when nothing was sent (read-only, or every row skipped; a toast says why).
// SMATCHET_DEVIATION(rule=duplication; reason=a header declaration mirrors its definition signature; owner=grid-engine; revisit=2027-05-15)
std::uint64_t StartBulkFieldEdit(AppController& app, UiDrawSession& d, const std::string& paneId,
                                 const TrackerField& field, const std::vector<std::string>& issueIds,
                                 const std::vector<std::string>& values, smatchet::grid::bulk::BulkMode mode,
                                 bool readOnlyMode);

/// What makes a per-row bulk job the inverse of a history entry (an undo's or a redo's write).
struct BulkInverseJob {
    PendingActionTarget Target; ///< where the entry was written: the rows go there, not to a fresh latch of the pane
    std::uint64_t EntryId = 0;  ///< the entry already recorded for this job, on the other history stack
    bool Redo = false;          ///< false: an undo, whose summary toast reads "Undone" and offers no Undo
};

/// Per-row bulk edit: every row gets its own values (a pasted column, or an undo that gives each row its own
/// before-value back, with the value we wrote as the row's ADR-0016 conflict base). Always Replace mode. An undo or
/// redo job passes `inverse`: it records no new history entry, and a row the pre-flight leaves out is dropped from
/// the one passed in.
std::uint64_t StartBulkFieldEdit(AppController& app, UiDrawSession& d, const std::string& paneId,
                                 const TrackerField& field, const std::vector<smatchet::grid::bulk::BulkRowInput>& rows,
                                 bool readOnlyMode, const BulkInverseJob* inverse = nullptr);

// SMATCHET_DEVIATION(rule=duplication; reason=a header declaration mirrors its definition signature; owner=grid-engine; revisit=2027-05-15)
smatchet::grid::bulk::BulkFieldEditJob
PrepareBulkFieldEditJob(AppController& app, const std::string& paneId, const TrackerField& field,
                        const std::vector<smatchet::grid::bulk::BulkRowInput>& rows,
                        std::vector<std::vector<std::string>>* rowValues);

/// One cell written from the keyboard bulk path (a paste onto one cell, a column of one row): pre-flighted like a bulk
/// row, then queued as an ordinary edit bound to `paneId`, so it gets the single-cell toast and history entry. False
/// when the row was skipped (not editable, gone, or already holding the value).
bool QueueSingleCellFieldEdit(AppController& app, UiDrawSession& d, const std::string& paneId,
                              const TrackerField& field, const smatchet::grid::bulk::BulkRowInput& row,
                              bool readOnlyMode);

/// Undo (docs/plans/shipped/input-ux-w3-grid-spreadsheet.md, S3). The toast's Undo button: takes history entry
/// `entryId` and queues its inverse as ordinary edits. A no-op when the entry is gone. An entry whose pane switched
/// tracker or site (or Jira account) since is dropped, with the "nothing to undo" toast and no write.
void UndoGridEntryById(AppController& app, UiDrawSession& d, std::uint64_t entryId);

/// Drops the pane's undo and redo entries that were written to a tracker, site or account it no longer shows.
void ReconcileUndoTargets(AppController& app, UiDrawSession& d, const std::string& paneId);

/// Grid Ctrl+Z: undoes the newest entry of `paneId`, after dropping the pane's entries written to a tracker it has
/// since left (so an older entry of the tracker shown now is next). An entry whose save has not landed yet answers with
/// an info toast and stays; an empty history answers with a quiet info toast. Returns true when an entry was taken.
bool UndoNewestGridEntry(AppController& app, UiDrawSession& d, const std::string& paneId);

/// Grid Ctrl+Y / Ctrl+Shift+Z: writes again what the pane's newest undo took back. Same answers as
/// UndoNewestGridEntry (still saving, nothing to redo, tracker switched). A new edit in the pane ends the redo chain.
bool RedoNewestGridEntry(AppController& app, UiDrawSession& d, const std::string& paneId);

/// Every keyboard bulk write (Ctrl+Enter, fill-down, a paste) goes through here: one entry per column, each row
/// with its own values. A column of one row is queued as an ordinary single-cell edit, a longer one as a per-row bulk
/// job (its own history entry and summary toast). More than kConfirmThreshold cells in all park the write on
/// `d.pendingBulkConfirm` until its dialog (DrawGridBulkDialogs) gets Apply. `skipped` counts the cells the caller
/// already left out, so the confirm (or a toast) can say how many were not written. `notUndoable` counts cells whose
/// old value Ctrl+Z could not write back: any of them parks the write on the confirm, however few cells there are.
/// Everything one call queues is one step for Ctrl+Z.
void RequestBulkFieldEdit(AppController& app, UiDrawSession& d, const std::string& paneId,
                          std::vector<smatchet::grid::bulk::BulkColumnWrite> columns, int skipped, bool readOnlyMode,
                          int notUndoable = 0);

/// Today's local calendar day for reading typed dates ("today", "+3d"); an empty CivilDate when the clock cannot say.
TrackerParseExplain::CivilDate GridToday();

/// Draws the pane's two bulk dialogs: the context menu's "Set <Field> for N rows" popup, and the "Apply to N rows?"
/// confirm of a parked keyboard write that came from `pane`. Call once per pane draw.
void DrawGridBulkDialogs(AppController& app, UiDrawSession& d, GridPane& pane, bool readOnlyMode);

/// Folds one row's result into its job (UI thread). An unknown job is ignored with a warning. When the last row
/// lands, the one summary toast is pushed.
void FoldBulkRowResult(UiDrawSession& d, std::uint64_t jobId, const std::string& issueId,
                       smatchet::grid::bulk::BulkRowState state, const std::string& message);

/// Selects exactly the rows of `paneId`'s grid that show `issueIds` (the summary toast's "failed rows" click).
/// Applied on the pane's next draw, against its current sort order.
void SelectGridRowsByIssueIds(UiDrawSession& d, const std::string& paneId, const std::set<std::string>& issueIds);

/// Brings `d.pendingOverlay` up to date with the offline-queue snapshots (in-memory, published by the queue
/// workers: no SQLite). One shared_ptr load per snapshot per call; the index is rebuilt only when a snapshot was
/// replaced. UI thread, once per pane window per frame.
void RefreshPendingOverlay(AppController& app, UiDrawSession& d);

/// Bucket-E probe of the grid's pending-edit cue: the key cell calls `NotePendingRowCueDrawn` when it draws the
/// "pending" / "not sent" label of a row; a test reads which rows showed it since the last reset. Bounded (the first
/// 64 distinct keys), UI thread only. Compiled only under SMATCHET_BUILD_UI_TESTS (PUBLIC on ImGuiLib): a
/// production build has no probe state and the call is an empty inline.
#if defined(SMATCHET_BUILD_UI_TESTS)
void NotePendingRowCueDrawn(const std::string& issueKey, bool needsAttention);
/// 0 when the row's cue was not drawn since the last reset, 1 for "pending", 2 for "not sent".
int PendingRowCueDrawnForTests(const std::string& issueKey);
void ResetPendingRowCuesDrawnForTests();
#else
inline void NotePendingRowCueDrawn(const std::string& /*issueKey*/, bool /*needsAttention*/) {}
#endif

void MaybeToastTrackerConnectivityBanner(const AppController& app, UiDrawSession& d,
                                         const TrackerConnectivityBannerForUi& banner);

void MaybeToastGridBannerFromSession(UiDrawSession& d);
