#ifndef SMATCHET_UI_SMATCHET_ACTIVE_PROJECT_GRID_UI_INTERNAL_H
#define SMATCHET_UI_SMATCHET_ACTIVE_PROJECT_GRID_UI_INTERNAL_H

// Private shared header for the SmatchetActiveProjectGridUi partition
// (SmatchetActiveProjectGridUi.cpp = window/orchestrator, SmatchetActiveProjectGridTable.cpp,
// SmatchetActiveProjectGridCells.cpp). Holds ActiveProjectDrawCtx, the per-frame draw context
// threaded by reference through every grid section helper. god-file-splits: byte-identical move
// of the struct out of the monolithic TU. Data-only (references + value snapshots), so every
// member type is forward-declared and the header pulls no heavy deps (notably NOT AppController.h,
// keeping the god-header fan-in flat). Not part of the public API.

#include "SmatchetGridUiSupport.h"   // GridKeyCellMenuCtx (the pane's shared right-click menu context, by value)
#include "Sync/PendingOverlayPure.h" // PendingRowCue (the row currently drawn)

#include <cstdint>
#include <string>
#include <vector>

class AppController;
struct UiDrawSession;
struct GridPane;
struct CachedTicket;
class TrackerFieldCatalogIndex;
struct TicketGridColumn;
struct TrackerConnectivityBannerForUi;
struct ViewDefinition;
struct PendingFieldEdit;

// Shared per-frame state for the drawActiveProjectWindow section helpers (monoliths
// Slice 1b). Constructed once at the top of drawActiveProjectWindow from orchestrator-
// owned stack locals; passed by reference into each section helper. Members are
// references / value-snapshots captured ONCE — helpers must not re-fetch them.
struct ActiveProjectDrawCtx {
    AppController& app;
    UiDrawSession& d;
    /// The pane this window renders — resolved ONCE per window (never per cell).
    /// All per-pane grid state (sort/filter caches, selection, filter buffer)
    /// routes through this reference; `pane.focused` gates the session-level
    /// mutation paths (view edits, new-issue draft, modals, toasts).
    GridPane& pane;
    const std::vector<CachedTicket>& tickets;
    const TrackerFieldCatalogIndex& catalogIndex;
    const std::vector<TicketGridColumn>& columns;
    const TrackerConnectivityBannerForUi& trackerBanner;
    ViewDefinition* activeViewForGrid;
    bool readOnlyMode;
    // Embedded (mobile Grid page) draw: the header toolbar suppresses the multi-pane
    // "+" / "▾" controls — mobile is single-pane and its shell never runs
    // ApplyPaneAddAndCloseRequests, so a latched paneAddRequest would go stale there.
    bool embedded;
    // Bound by reference to an orchestrator local assigned after the header toolbar
    // runs, so the view-switch bookkeeping observes any active-view change the toolbar
    // made. The sort helper reads it at table time.
    bool& gridSortEnvironmentChanged;
    // Mutable cross-section grid state (produced inside the table body, consumed by the
    // post-table rect-selection / clear logic). Owned by the orchestrator stack.
    std::vector<PendingFieldEdit>& pendingEdits;
    bool& rectCellClickedThisFrame;
    bool& ticketGridLeftClickInsideTableHit;
    std::uint64_t& gridSortSig;
    // Parent-hierarchy nesting depth of the row currently being drawn (set per row by
    // drawActiveProjectGridRows, read by the Id cell for its indent). 0 = root / feature off.
    int currentRowDepth = 0;
    // The width EACH column was asked to render at this frame (drawActiveProjectGridSetup's
    // TableSetupColumn argument, one entry per `columns[i]`) — set once at table setup, read
    // back by drawActiveProjectGridPost so a resize is captured only when the column's own width
    // (GridColumnWidthBeforeCap) actually diverges from what we requested, not from the stored/default value. On an
    // untouched column these are equal, which is the direct fix for the phantom "unsaved
    // layout" strip on every launch (column-view-save-simplification).
    std::vector<float> requestedColumnWidths{};
    // Screen pixels per stored column pixel (ViewColumnsPure.h): 1 except on the phone, where the text is larger.
    float columnScale = 1.0f;
    // The pane's cache namespace (AppController::PaneCacheBackendKey), resolved ONCE per window: the key every
    // offline-queue row of this pane's tracker is stored under, and so the first part of the pending-overlay lookup.
    std::string cacheBackendKey{};
    // The project the catalog this pane's cells read (`catalogIndex`) was fetched for, "" when unscoped: resolved ONCE
    // per window with the same routing decision as the index (the pane's own catalog when resolvePaneCatalog routed
    // to it, else the focused one). A components cell compares its row's project against it, so per-cell code does
    // no map lookup or lock (Ui AGENTS.md) and never offers another project's components.
    std::string catalogProjectKey{};
    // The pending-edit cue of the row currently being drawn (set per row by drawActiveProjectGridRows from
    // d.pendingOverlay, read by the Id cell and by that row's value cells). None = nothing unconfirmed.
    smatchet::sync::PendingRowCue currentRowPending{};
    // Set when the header menu's Remove item is clicked. Applied after EndTable, so the rest of this
    // frame's table still sees the column list it was laid out with.
    bool removeHeaderMenuColumn = false;
    // The right-click menu context every cell of this pane shares: built ONCE per frame before the row loop
    // (drawActiveProjectGridRows). A data cell writes only `clickedRow` and `field` before passing it on, so the
    // menu context costs no allocation per cell (Ui AGENTS.md: per-cell grid code allocates nothing per row).
    GridKeyCellMenuCtx cellMenu{};
};

// Scrolls the grid's table so the cell in drawn column `colIdx` on the row spanning screen y `minY`..`maxY` is fully
// visible, clear of the frozen header row and the frozen key column. The column may be scrolled out of view. Call from
// inside a cell's draw. Defined in SmatchetActiveProjectGridKeys.cpp.
void ScrollGridCellIntoView(float minY, float maxY, int colIdx);

// True while ImGui's keyboard cursor shows on a control of the grid window outside the table (Tab from the search box
// reaches the toolbar): Enter and Space then press that control, as its focus ring says, and do nothing in the grid. An
// Esc in the grid does not count: ImGui then puts the cursor on the table's own child window, which is still the grid.
// Call it with the grid window current. Defined in SmatchetActiveProjectGridKeys.cpp.
bool GridToolbarHasKeyboardCursor();

// Whether the cell at (shown row, drawn column) opens an editor for this user: the same test the cell draw makes. Used
// by the keys that start an edit and by commit-and-move, which skips cells that fail it. Defined in
// SmatchetActiveProjectGridCells.cpp (it needs the tracker permission check).
bool GridCellEditable(ActiveProjectDrawCtx& ctx, int row, int col);

// Runs and clears the pane's pending bulk command (SpreadsheetState::BulkCommand): a paste, a fill down, or an
// editor's Ctrl+Enter value for the selected rows. The writes go through RequestBulkFieldEdit. No-op when there is
// none. Defined in SmatchetActiveProjectGridPaste.cpp.
void RunGridBulkCommand(ActiveProjectDrawCtx& ctx);

// Logs each change of the pane's "every cell read-only because of the field catalog" state and, while it holds and
// neither the Read-only preference nor the error banner explains it, draws the cue above the table. Defined in
// SmatchetActiveProjectGridUi.cpp; drawn from drawActiveProjectTable once the welcome / loading / error states, which
// replace the table, are ruled out. `d` tells it whether the session's grid catalog fetch is loading this pane's
// catalog.
void NoteAndCueCatalogReadOnly(AppController& app, const UiDrawSession& d, GridPane& pane,
                               const std::vector<TicketGridColumn>& columns, bool readOnlyMode);

#endif // SMATCHET_UI_SMATCHET_ACTIVE_PROJECT_GRID_UI_INTERNAL_H
