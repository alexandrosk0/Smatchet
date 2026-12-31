// grid_spreadsheet_keys.test.cpp — bucket-E, the Active Project grid's keyboard cell cursor end to end (input UX Wave
// 3, docs/plans/shipped/input-ux-w3-grid-spreadsheet.md, slice S1; audit findings #29 navigation half, #30, #32).
//
// What this pins, driven with real key presses and real clicks on the real grid (deterministic Jira fixture backend):
//   1. A click on a row's ID cell makes it the active cell; an arrow key then moves exactly ONE cell (and ImGui's
//   generic
//      nav cursor does not move with it: the grid owns those keys); Home / End / Ctrl+Home stay on the row / jump to
//      the first cell; Up at the top row stays; Shift+arrow grows a range while the active cell stays put.
//   2. The active cell scrolls into view clear of the frozen header row: walking up with the arrow key never leaves the
//      active row under the header.
//   3. Dragging from one value cell to another selects a range and opens no editor. A same-cell click opens the editor
//      with single-click-to-edit on (the default) and only selects with it off, where a double-click opens it.
//   4. The active cell and the range are kept by id: a sync (a new snapshot revision) leaves them on their issues, and
//   a
//      search that narrows the grid moves the active cell with its row and back when the box is cleared.
//   5. (S2, audit #26 / #29 edit half) F2, Enter and a typed character open the active cell's editor (caret at the end,
//      value selected, value replaced); a dropdown cell opens its popup. Enter / Shift+Enter / Tab / Shift+Tab commit
//      and move the active cell down / up / right / left over editable cells, opening no editor; Esc reverts and stays;
//      an unchanged Enter writes nothing and still moves. On a clipped column, where the cell takes the request a
//      frame later, a second key extends the pending request: typed text is kept whole, and F2 then a character
//      appends to the value (#2514).
//   6. (S3, audit #28 undo / #31 / #33 / #34) Ctrl+Z puts a saved cell back: through the "saved" toast's Undo while it
//      is up, and through the grid's own history once it is gone. A bulk set undoes row by row (each row gets ITS
//      OWN old value back, not one shared value). A cell whose save was rejected reopens on the rejected value with the
//      message under it, and Esc drops it.
//   7. (S4, audit #27 rest / #28 paste) Ctrl+Enter in an editor writes its value to every row of the range, and one
//      Ctrl+Z gives each row its own value back. Ctrl+V pastes one value onto the active cell, a block from the active
//      cell (each cell read as its own field: an option name becomes its id, a name not in the list is skipped), and
//      one value over every cell of a range. Ctrl+D fills the top row of the range down. A write of more than 10
//      cells sends nothing until the confirm dialog's Apply; a one-row column skipped while the dialog is up is
//      reported by a "cells were skipped" toast on Apply (#2604).
//   8. (audit #154-#156) Ctrl+arrow jumps to that edge of the grid and Ctrl+Space selects the column. Ctrl+Y and
//      Ctrl+Shift+Z redo an undone edit until a new edit is made. Delete empties the selected cells and Ctrl+X copies
//      them first; a required value is kept, and one Ctrl+Z restores what one press cleared.
//   9. (audit #159) The Edit menu runs the same paths as those keys: Undo and Redo, Cut, Copy, Paste and Select All act
//      on the focused pane, are greyed out when they do not apply, and File > Exit is there with Select All and the
//      duplicate Copy Selection gone from Selection.
//  10. (review leftovers) A block over a range starts at the range's top-left cell whichever way it was grown, and a
//      blank last line writes nothing. Ctrl+Enter on a cell a filter hid still saves it. A parked write goes with its
//      pane. A typed character reaches a dropdown's filter; Space on a toolbar button presses the button; a click away
//      from an untouched rejected value does not send it again.
//
// Needs the grid-spreadsheet fixture (60 issues) named by SMATCHET_TEST_JIRA_BACKEND_FIXTURE;
// scripts/dev/test-ui-grid-spreadsheet.sh sets it and the GridSpreadsheet filter. Skips cleanly without it.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "GridPane.h"
#include "Json/BoundedJsonParse.h"
#include "SmatchetGridUiSupport.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "SpreadsheetState.h"
#include "TicketFieldEditor_detail.h"
#include "TicketGridModel.h"
#include "ToastHistoryTestHelpers.h"
#include "Ui/BulkFieldEditPure.h"
#include "Ui/SmatchetGridReadOnlyCue.h"
#include "ToastPressTestHelpers.h"
#include "UiTestWriteScope.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"
#include "imgui_te_internal.h" // ImGuiTestInput: a key and its character in one frame

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace {

const char* const kGridWindow = "Smatchet - Active Project";
constexpr int kFixtureRows = 60;

// A check whose failure must stop the test: later lines read what it guards.
#define SPREADSHEET_REQUIRE(cond)                                                                                      \
    do {                                                                                                               \
        const bool requireOk_ = static_cast<bool>(cond);                                                               \
        IM_CHECK_NO_RET(requireOk_);                                                                                   \
        if (!requireOk_) {                                                                                             \
            return;                                                                                                    \
        }                                                                                                              \
    } while (0)

GridPane& Pane() { return g_ui.gridPanes.front(); }
SpreadsheetState& State() { return Pane().gridState; }

bool FixtureActive(ImGuiTestContext* ctx) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform
#endif
    const char* fixture = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (fixture != nullptr && std::strstr(fixture, "grid-spreadsheet") != nullptr) {
        return true;
    }
    ctx->LogInfo("SKIP: grid-spreadsheet fixture not active");
    return false;
}

template <typename Done> bool StepUntil(ImGuiTestContext* ctx, int budget, Done done) {
    while (!done() && budget-- > 0) {
        ctx->Yield();
    }
    return done();
}

const ImGuiTable* GridTable() {
    ImGuiContext& g = *GImGui;
    for (int n = 0; n < g.Tables.GetMapSize(); ++n) {
        const ImGuiTable* table = g.Tables.TryGetMapData(n);
        if (table != nullptr && table->InnerWindow != nullptr && table->LastFrameActive >= g.FrameCount - 1 &&
            std::strstr(table->InnerWindow->Name, "/TicketGrid_") != nullptr &&
            std::strncmp(table->InnerWindow->Name, kGridWindow, std::strlen(kGridWindow)) == 0) {
            return table;
        }
    }
    return nullptr;
}

std::string IdAtRow(int row) {
    const GridPane& pane = Pane();
    if (!pane.ticketsSnapshot || row < 0 || static_cast<size_t>(row) >= pane.filteredIndices.size()) {
        return std::string();
    }
    const size_t idx = pane.filteredIndices[static_cast<size_t>(row)];
    return idx < pane.ticketsSnapshot->size() ? (*pane.ticketsSnapshot)[idx].id : std::string();
}

// The shown row of issue `id`, -1 when the grid does not show it.
int RowOf(const std::string& id) {
    for (int row = 0; row < static_cast<int>(Pane().filteredIndices.size()); ++row) {
        if (IdAtRow(row) == id) {
            return row;
        }
    }
    return -1;
}

int ColumnCount() { return static_cast<int>(Pane().lastDrawnColumnKeys.size()); }

// The on-screen rectangle of the cell (`row`, `col`): x from the table's column, y from the row's ID-cell item (named
// by the issue id). False when the row is not drawn.
bool CellRect(ImGuiTestContext* ctx, int row, int col, ImRect* out) {
    const ImGuiTable* table = GridTable();
    if (table == nullptr || col < 0 || col >= table->ColumnsCount) {
        return false;
    }
    const std::string id = IdAtRow(row);
    ImGuiTestItemList items;
    ctx->GatherItems(&items, (std::string("//") + kGridWindow).c_str(), 99);
    for (const ImGuiTestItemInfo& item : items) {
        if (id == item.DebugLabel) {
            const ImGuiTableColumn& column = table->Columns[col];
            *out = ImRect(column.MinX, item.RectFull.Min.y, column.MaxX, item.RectFull.Max.y);
            return true;
        }
    }
    return false;
}

bool ClickCell(ImGuiTestContext* ctx, int row, int col) {
    ImRect rect;
    if (!CellRect(ctx, row, col, &rect)) {
        return false;
    }
    ctx->MouseMoveToPos(rect.GetCenter());
    ctx->Yield();
    ctx->MouseClick(0);
    ctx->Yield(2);
    return true;
}

// Fixture gate, sync, and a drawn grid with every fixture row; clears the selection and the active cell.
bool PrepareGrid(ImGuiTestContext* ctx, AppController** app) {
    if (!FixtureActive(ctx)) {
        return false;
    }
    *app = SmatchetActiveUiTestAppController();
    IM_CHECK_NO_RET(*app != nullptr);
    if (*app == nullptr) {
        return false;
    }
    // The fixture accepts an edit but keeps answering with its own rows. The change check comes due after two minutes,
    // which this group reaches on a slow runner, and would put the old value back over an edit a test waits for.
    g_ui.cfg.TicketChangeMonitorEnabled = false;
    (*app)->SyncWithBackend();
    ctx->SetRef(kGridWindow);
    // The rows of an earlier test are on screen already, so the row count alone does not say this sync has ended. One
    // still running would put its answer over a cell the test edits (the fixture's issues carry no `updated` stamp).
    const bool live = StepUntil(ctx, 900, [&] {
        g_ui.requestActiveProjectFocus = true;
        return !(*app)->IsSyncPendingOrActive() && GridTable() != nullptr && !g_ui.gridPanes.empty() &&
               ColumnCount() > 2 && Pane().ticketsSnapshot &&
               static_cast<int>(Pane().filteredIndices.size()) == kFixtureRows;
    });
    IM_CHECK_NO_RET(live);
    if (!live) {
        return false;
    }
    State().RectSel.Clear();
    State().ClearActiveCell();
    // An earlier test may have left an editor or a dropdown open.
    State().ClearEditing();
    State().ClearKeyEdit();
    State().EditArmedKey.clear();
    State().EditBusyLastFrame = false;
    ImGui::ClosePopupsOverWindow(nullptr, false);
    // An earlier test may have left the grid scrolled: start every test from the top-left.
    const ImGuiTable* table = GridTable();
    if (table != nullptr) {
        ImGui::SetScrollY(table->InnerWindow, 0.0f);
        ImGui::SetScrollX(table->InnerWindow, 0.0f);
    }
    ctx->Yield(10); // layout settles before any coordinate is read
    return true;
}

// True when the active cell sits at (`row`, `col`) and names that row's issue.
bool ActiveAt(int row, int col) {
    const SpreadsheetState& gs = State();
    return gs.ActiveRow == row && gs.ActiveCol == col && gs.ActiveIssueId == IdAtRow(row);
}

// The press moved the active cell exactly where `ActiveAt` says, in one frame step, and ImGui's own nav cursor stayed.
bool PressMoves(ImGuiTestContext* ctx, ImGuiKeyChord chord, int row, int col) {
    const ImGuiID navBefore = GImGui->NavId;
    ctx->KeyPress(chord);
    ctx->Yield(2);
    return ActiveAt(row, col) && GImGui->NavId == navBefore;
}

// The cached summary of issue `id` (what a landed commit leaves), "" when the grid has no such issue.
std::string SummaryOf(AppController& app, const std::string& id) {
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.GetActiveTicketsSnapshot();
    if (!tickets) {
        return std::string();
    }
    for (const CachedTicket& ticket : *tickets) {
        if (ticket.id == id) {
            return ticket.GetFieldValue("summary");
        }
    }
    return std::string();
}

// The drawn column of field `fieldId`, -1 when the grid does not draw it.
int ColumnOf(const char* fieldId) {
    const std::vector<std::string>& keys = Pane().lastDrawnColumnKeys;
    const std::vector<std::string>::const_iterator it =
        std::find(keys.begin(), keys.end(), std::string("field:") + fieldId);
    return it == keys.end() ? -1 : static_cast<int>(it - keys.begin());
}

// The active cell is the summary cell of `row` (column 1 in the fixture's view) and its editor is open.
bool EditingSummaryAt(int row) {
    const SpreadsheetState& gs = State();
    return gs.EditingId == IdAtRow(row) && gs.EditingFieldId == "summary";
}

// Opens the editor of the summary cell at `row` from the keyboard: a click on the row's ID cell, then Right.
bool ActivateSummaryCell(ImGuiTestContext* ctx, int row) {
    return ClickCell(ctx, row, 0) && PressMoves(ctx, ImGuiKey_RightArrow, row, 1);
}

// The cached value of `fieldId` on issue `id`, "" when the grid has no such issue.
std::string ValueOf(AppController& app, const std::string& id, const char* fieldId) {
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.GetActiveTicketsSnapshot();
    if (tickets) {
        for (const CachedTicket& ticket : *tickets) {
            if (ticket.id == id) {
                return ticket.GetFieldValue(fieldId);
            }
        }
    }
    return std::string();
}

// The priority of issue `id` as an option id: a sync caches the option's name, a write caches its id.
std::string PriorityOf(AppController& app, const std::string& id) {
    const std::string value = ValueOf(app, id, "priority");
    const std::shared_ptr<const TrackerField> priority = app.FindFieldSnapshotById("priority");
    if (priority != nullptr) {
        for (const TrackerFieldOption& option : priority->AllowedValueOptions) {
            if (option.Value == value) {
                return option.Id;
            }
        }
    }
    return value;
}

// The issue ids shown at rows `first` .. `first + count - 1`, in that order.
std::vector<std::string> IdsFrom(int first, int count) {
    std::vector<std::string> ids;
    for (int row = first; row < first + count; ++row) {
        ids.push_back(IdAtRow(row));
    }
    return ids;
}

// The "saved" toasts with an Undo button come once the writes have reported back; a key pressed before that finds the
// history entry still on its way.
bool SavedToastsReach(ImGuiTestContext* ctx, std::size_t count) {
    return StepUntil(ctx, 900, [count] { return SmatchetToastManager::Instance().LiveUndoableCount() >= count; });
}

// True when every issue of `ids` holds `summary`.
bool AllSummariesAre(AppController& app, const std::vector<std::string>& ids, const std::string& summary) {
    return std::all_of(ids.begin(), ids.end(), [&](const std::string& id) { return SummaryOf(app, id) == summary; });
}

// Makes the summary cell of `row` active and grows the range down over `rows` rows (the active cell stays on `row`).
bool SelectSummaryRange(ImGuiTestContext* ctx, int row, int rows) {
    if (!ActivateSummaryCell(ctx, row)) {
        return false;
    }
    ctx->KeyPress(ImGuiKey_DownArrow | ImGuiMod_Shift, rows - 1);
    ctx->Yield(2);
    const GridRectSelection& sel = State().RectSel;
    return sel.Active && sel.MinRow() == row && sel.MaxRow() == row + rows - 1 && sel.MinCol() == 1 &&
           sel.MaxCol() == 1 && ActiveAt(row, 1);
}

// The ref of a button of the keyboard bulk confirm dialog, which is the focused window while it is up.
std::string ConfirmButtonRef(const char* key, const char* english, const char* stableId) {
    return std::string("//$FOCUSED/") + SmatchetLocalization::Label(key, english, stableId);
}

// Scrolls the grid fully right without moving the active cell, then says whether the summary column (column 1, the
// first one after the frozen ID column) is clipped out of view.
bool ScrollSummaryOutOfView(ImGuiTestContext* ctx) {
    const ImGuiTable* table = GridTable();
    if (table == nullptr) {
        return false;
    }
    ImGui::SetScrollX(table->InnerWindow, table->InnerWindow->ScrollMax.x);
    ctx->Yield(3);
    table = GridTable();
    return table != nullptr && table->ColumnsCount > 1 && !table->Columns[1].IsVisibleX;
}

// Narrows the Active Project window until its grid overflows by more than the summary column, for a layout where
// scrolling alone cannot clip that column. A docked window is undocked first (a docked window cannot be resized).
// Restore() docks the window back into its node, or gives a floating window its old size, yields, and says whether the
// window is back where Apply found it; each test calls it at its end. The destructor only puts the layout back for a
// test that returned early, without checking it.
class NarrowGridWindow {
  public:
    explicit NarrowGridWindow(ImGuiTestContext* ctx) : ctx_(ctx) {}
    ~NarrowGridWindow() {
        if (applied_) {
            PutLayoutBack();
        }
    }
    NarrowGridWindow(const NarrowGridWindow&) = delete;
    NarrowGridWindow& operator=(const NarrowGridWindow&) = delete;

    bool Restore() {
        if (!applied_) {
            return true;
        }
        applied_ = false;
        PutLayoutBack();
        ctx_->Yield(3);
        const ImGuiWindow* window = ImGui::FindWindowByName(kGridWindow);
        if (window == nullptr) {
            return false;
        }
        if (savedDockId_ != 0) {
            return window->DockId == savedDockId_;
        }
        return window->Size.x == savedSize_.x && window->Size.y == savedSize_.y;
    }

    bool Apply() {
        ImGuiWindow* window = ImGui::FindWindowByName(kGridWindow);
        if (window == nullptr || applied_) { // a second narrowing would overwrite the layout Restore puts back
            return false;
        }
        applied_ = true;
        savedSize_ = window->Size;
        savedDockId_ = window->DockIsActive ? window->DockId : 0;
        if (window->DockIsActive) {
            ImGui::DockContextQueueUndockWindow(GImGui, window);
            ctx_->Yield(3);
        }
        const ImGuiTable* table = GridTable();
        window = ImGui::FindWindowByName(kGridWindow);
        if (table == nullptr || window == nullptr || window->DockIsActive) {
            return false;
        }
        // The frozen ID column plus a strip of the scrolled columns: far narrower than the summary column.
        const float width = (table->Columns[0].MaxX - window->Pos.x) + 80.0f;
        ctx_->WindowResize((std::string("//") + kGridWindow).c_str(), ImVec2(width, 0.0f));
        ctx_->Yield(3);
        return true;
    }

  private:
    void PutLayoutBack() {
        ImGuiWindow* window = ImGui::FindWindowByName(kGridWindow);
        if (window == nullptr) {
            return;
        }
        if (savedDockId_ != 0 && ImGui::DockBuilderGetNode(savedDockId_) != nullptr) {
            ImGui::DockBuilderDockWindow(kGridWindow, savedDockId_);
        } else {
            ImGui::SetWindowSize(window, savedSize_, ImGuiCond_Always);
        }
    }

    ImGuiTestContext* ctx_;
    bool applied_ = false;
    ImVec2 savedSize_;
    ImGuiID savedDockId_ = 0;
};

// Clips the summary column while the summary cell of `row` stays the active cell: by scrolling, or, when the layout
// is too narrow for that, by narrowing the window first. False when the column cannot be clipped.
bool ClipSummaryColumn(ImGuiTestContext* ctx, NarrowGridWindow& narrow, int row) {
    if (ScrollSummaryOutOfView(ctx)) {
        return ActiveAt(row, 1);
    }
    ctx->LogInfo("the summary column stays in view at full scroll: narrowing the grid window");
    if (!narrow.Apply()) {
        return false;
    }
    ctx->SetRef(kGridWindow);
    return ScrollSummaryOutOfView(ctx) && ActiveAt(row, 1);
}

} // namespace

// GridSpreadsheet/Keys_ArrowsMoveOneCellAndShiftExtends
static void RegisterArrowKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Keys_ArrowsMoveOneCellAndShiftExtends");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const int lastCol = ColumnCount() - 1;

        SPREADSHEET_REQUIRE(ClickCell(ctx, 2, 0)); // the ID cell of the third row
        IM_CHECK_NO_RET(ActiveAt(2, 0));

        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_DownArrow, 3, 0));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 3, 1));
        IM_CHECK_NO_RET(State().RectSel.Active);
        IM_CHECK_NO_RET(!State().RectSel.RangeMulti); // one cell: the focus ring, no fill
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_End, 3, lastCol));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 3, lastCol)); // the edge holds
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_Home, 3, 0));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_Home | ImGuiMod_Ctrl, 0, 0));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_UpArrow, 0, 0)); // the top holds

        // Shift+arrow grows a range from the anchor; the active cell stays where it is.
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 0, 1));
        ctx->KeyPress(ImGuiKey_DownArrow | ImGuiMod_Shift);
        ctx->KeyPress(ImGuiKey_DownArrow | ImGuiMod_Shift);
        ctx->Yield(2);
        const GridRectSelection& sel = State().RectSel;
        IM_CHECK_NO_RET(ActiveAt(0, 1));
        IM_CHECK_NO_RET(sel.RangeMulti);
        IM_CHECK_NO_RET(sel.RectContains(0, 1) && sel.RectContains(1, 1) && sel.RectContains(2, 1));
        IM_CHECK_NO_RET(!sel.RectContains(3, 1) && !sel.RectContains(1, 0) && !sel.RectContains(1, 2));
        IM_CHECK_NO_RET(sel.RectContains(1, 1) && sel.Rows.empty());

        // Ctrl+Shift+End grows the range to the last cell too (it does not collapse it); the active cell stays.
        ctx->KeyPress(ImGuiKey_End | ImGuiMod_Ctrl | ImGuiMod_Shift);
        ctx->Yield(2);
        IM_CHECK_NO_RET(ActiveAt(0, 1));
        IM_CHECK_NO_RET(sel.RectContains(0, 1) && sel.RectContains(kFixtureRows - 1, lastCol));
    };
}

// GridSpreadsheet/Keys_ActiveCellScrollsClearOfFrozenHeader
static void RegisterScrollIntoView(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Keys_ActiveCellScrollsClearOfFrozenHeader");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ClickCell(ctx, 0, 0));
        ctx->KeyPress(ImGuiKey_End | ImGuiMod_Ctrl); // the last cell: scrolls to the bottom
        ctx->Yield(4);
        IM_CHECK_NO_RET(ActiveAt(kFixtureRows - 1, ColumnCount() - 1));
        const ImGuiTable* table = GridTable();
        SPREADSHEET_REQUIRE(table != nullptr);
        ImRect rect;
        SPREADSHEET_REQUIRE(CellRect(ctx, kFixtureRows - 1, 0, &rect));
        IM_CHECK_NO_RET(rect.Max.y <= table->InnerClipRect.Max.y + 1.0f); // the last row is not below the window

        // Walk up past the top of the viewport: every step keeps the active row below the frozen header row.
        for (int step = 0; step < 40; ++step) {
            ctx->KeyPress(ImGuiKey_UpArrow);
            ctx->Yield(2);
            table = GridTable();
            SPREADSHEET_REQUIRE(table != nullptr);
            SPREADSHEET_REQUIRE(CellRect(ctx, State().ActiveRow, 0, &rect));
            // The ID cell's selectable reaches half an item spacing past the cell; a row hidden by the header is a
            // whole row (24 px) off, far beyond that.
            const float headerBottom = table->BgClipRect.Min.y - ImGui::GetStyle().ItemSpacing.y;
            if (rect.Min.y < headerBottom) {
                ctx->LogError("row %d sits under the frozen header (top %.1f < %.1f)", State().ActiveRow, rect.Min.y,
                              headerBottom);
                IM_CHECK_NO_RET(false);
                return;
            }
        }
        IM_CHECK_NO_RET(State().ActiveRow == kFixtureRows - 1 - 40);

        // The same sideways: from the last column, every step left keeps the active column clear of the frozen ID
        // column.
        ctx->KeyPress(ImGuiKey_End);
        ctx->Yield(4);
        for (int step = 0; step < ColumnCount() - 1; ++step) {
            ctx->KeyPress(ImGuiKey_LeftArrow);
            ctx->Yield(2);
            table = GridTable();
            SPREADSHEET_REQUIRE(table != nullptr);
            const int col = State().ActiveCol;
            if (col > 0 && table->Columns[col].MinX < table->Columns[0].MaxX - ImGui::GetStyle().ItemSpacing.x) {
                ctx->LogError("column %d sits under the frozen ID column (left %.1f < %.1f)", col,
                              table->Columns[col].MinX, table->Columns[0].MaxX);
                IM_CHECK_NO_RET(false);
                return;
            }
        }
        IM_CHECK_NO_RET(State().ActiveCol == 0);
    };
}

// GridSpreadsheet/Gesture_DragBetweenCellsSelectsRangeWithoutEditor
static void RegisterDragSelects(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Gesture_DragBetweenCellsSelectsRangeWithoutEditor");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        ImRect from;
        ImRect to;
        SPREADSHEET_REQUIRE(CellRect(ctx, 1, 1, &from) && CellRect(ctx, 3, 2, &to)); // summary column to the next one
        ctx->MouseMoveToPos(from.GetCenter());
        ctx->Yield();
        ctx->MouseDown(0);
        ctx->Yield(2);
        ctx->MouseMoveToPos(to.GetCenter());
        ctx->Yield(2);
        ctx->MouseUp(0);
        ctx->Yield(3);
        const SpreadsheetState& gs = State();
        IM_CHECK_NO_RET(gs.EditingId.empty()); // no editor opened under the drag
        IM_CHECK_NO_RET(gs.RectSel.RangeMulti);
        IM_CHECK_NO_RET(gs.RectSel.RectContains(1, 1) && gs.RectSel.RectContains(3, 2) &&
                        gs.RectSel.RectContains(2, 1));
        IM_CHECK_NO_RET(!gs.RectSel.RectContains(0, 1) && !gs.RectSel.RectContains(4, 2));
        IM_CHECK_NO_RET(gs.ActiveRow == 1 && gs.ActiveCol == 1); // the press cell stays the active cell
    };
}

// GridSpreadsheet/Gesture_ClickOverHiddenCellsLeavesThemAlone (#3219)
// The part of a cell that is scrolled under the frozen key column or the header row takes no press: Ctrl+click on two
// keys selects both rows, and a click on a header does not make the cell behind it active.
static void RegisterClickOverHiddenCells(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Gesture_ClickOverHiddenCellsLeavesThemAlone");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const ImGuiTable* table = GridTable();
        SPREADSHEET_REQUIRE(table != nullptr);
        ImGuiWindow* body = table->InnerWindow;
        ImGui::SetScrollX(body, (table->Columns[1].MaxX - table->Columns[1].MinX) * 0.5f);
        ImGui::SetScrollY(body, 5.0f); // the first row is partly under the header
        ctx->Yield(3);
        table = GridTable();
        SPREADSHEET_REQUIRE(table != nullptr && body->Scroll.x > 0.0f && body->Scroll.y > 0.0f);
        SPREADSHEET_REQUIRE(table->Columns[1].MinX < table->Columns[0].MaxX); // half hidden under the key column

        ImRect key;
        SPREADSHEET_REQUIRE(CellRect(ctx, 2, 0, &key));
        // The right end of the key column, over the hidden part of the summary cell.
        const float x = table->Columns[0].MaxX - 6.0f;
        ctx->KeyDown(ImGuiMod_Ctrl);
        for (int row = 2; row <= 3; ++row) {
            SPREADSHEET_REQUIRE(CellRect(ctx, row, 0, &key));
            ctx->MouseMoveToPos(ImVec2(x, key.GetCenter().y));
            ctx->MouseClick(0);
            ctx->Yield(2);
        }
        ctx->KeyUp(ImGuiMod_Ctrl);
        const std::set<int> rows(State().RectSel.Rows.begin(), State().RectSel.Rows.end());
        IM_CHECK_NO_RET(rows.count(2) == 1 && rows.count(3) == 1);
        IM_CHECK_NO_RET(State().ActiveCol <= 0); // the hidden summary cell did not become the active one

        State().RectSel.Clear();
        State().ClearActiveCell();
        ctx->Yield(2);
        // The lower edge of the header, over the hidden part of the first row; a press only, so the order stays.
        table = GridTable();
        SPREADSHEET_REQUIRE(table != nullptr);
        const ImGuiTableInstanceData* instance = ImGui::TableGetInstanceData(const_cast<ImGuiTable*>(table), 0);
        const float headerBottom = table->OuterRect.Min.y + instance->LastTopHeadersRowHeight;
        ctx->MouseMoveToPos(ImVec2(table->Columns[2].MinX + 12.0f, headerBottom - 2.0f));
        ctx->MouseDown(0);
        ctx->Yield(2);
        IM_CHECK_NO_RET(State().ActiveIssueId.empty());
        // Let go straight above the header: a release on it would sort, and a sideways move would reorder the columns.
        ctx->MouseMoveToPos(ImVec2(ImGui::GetIO().MousePos.x, table->OuterRect.Min.y - 30.0f));
        ctx->MouseUp(0);
        ImGui::SetScrollX(body, 0.0f);
        ImGui::SetScrollY(body, 0.0f);
        ctx->Yield(3);
    };
}

// GridSpreadsheet/Keys_PageStepIsTheSameScrolledDown (#3224): also when the rows are scrolled by more than the grid
// shows at once, as in a short window. The row height is set from the grid's own height, so any window size does.
static void RegisterPageStepWhenScrolled(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Keys_PageStepIsTheSameScrolledDown");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        ctx->SetRef(kGridWindow);
        const ImGuiTable* table = GridTable();
        SPREADSHEET_REQUIRE(table != nullptr);
        ImGuiWindow* body = table->InnerWindow;
        ImGuiStyle& style = ImGui::GetStyle();
        const float padding = style.CellPadding.y;
        ImRect first;
        ImRect second;
        SPREADSHEET_REQUIRE(CellRect(ctx, 0, 0, &first) && CellRect(ctx, 1, 0, &second));
        const float rowHeight = second.Min.y - first.Min.y;
        // The rows fill at least this many grid heights: scrolled by less than one, then by more than two.
        for (const float pages : {1.4f, 3.5f}) {
            const float wanted = body->InnerRect.GetHeight() * pages / static_cast<float>(kFixtureRows);
            style.CellPadding.y = padding + std::ceil(std::max(0.0f, wanted - rowHeight) * 0.5f);
            ctx->Yield(3);
            const int atTop = State().PageRows;
            IM_CHECK_GT_NO_RET(atTop, 1);
            IM_CHECK_GT_NO_RET(body->ScrollMax.y, body->InnerRect.GetHeight() * (pages > 2.0f ? 2.0f : 0.1f));
            ImGui::SetScrollY(body, body->ScrollMax.y);
            ctx->Yield(3);
            IM_CHECK_EQ_NO_RET(State().PageRows, atTop);
            ImGui::SetScrollY(body, 0.0f);
            ctx->Yield(3);
            IM_CHECK_EQ_NO_RET(State().PageRows, atTop);
        }
        style.CellPadding.y = padding;
        ctx->Yield(3);
    };
}

// GridSpreadsheet/Identity_ActiveCellAndRangeSurviveASyncAndASearch
static void RegisterIdentity(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Identity_ActiveCellAndRangeSurviveASyncAndASearch");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        // SMAT-5 .. SMAT-7 in the summary column, active on SMAT-5.
        SPREADSHEET_REQUIRE(ClickCell(ctx, 4, 0));
        SPREADSHEET_REQUIRE(PressMoves(ctx, ImGuiKey_RightArrow, 4, 1));
        ctx->KeyPress(ImGuiKey_DownArrow | ImGuiMod_Shift);
        ctx->KeyPress(ImGuiKey_DownArrow | ImGuiMod_Shift);
        ctx->Yield(2);
        SPREADSHEET_REQUIRE(ActiveAt(4, 1) && State().RectSel.RectContains(6, 1));
        SPREADSHEET_REQUIRE(IdAtRow(4) == "SMAT-5");

        // A sync republishes the snapshot (a new revision, so a new sort signature): the range stays on its issues.
        const std::uint64_t revisionBefore = Pane().snapshotRevision;
        app->SyncWithBackend();
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return Pane().snapshotRevision != revisionBefore; }));
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return !app->IsSyncPendingOrActive(); }));
        ctx->Yield(4);
        IM_CHECK_NO_RET(ActiveAt(4, 1));
        IM_CHECK_NO_RET(State().RectSel.Active && State().RectSel.RangeMulti);
        IM_CHECK_NO_RET(State().RectSel.RectContains(4, 1) && State().RectSel.RectContains(6, 1));
        IM_CHECK_NO_RET(!State().RectSel.RectContains(3, 1) && !State().RectSel.RectContains(7, 1));

        // A search that narrows the grid moves the rows without a new signature: the active cell follows SMAT-5, and
        // comes back at its row when the box is cleared.
        ctx->ItemInput("##GridFilter");
        ctx->KeyCharsReplace("issue 5");
        ctx->Yield(3);
        const int shown = static_cast<int>(Pane().filteredIndices.size());
        IM_CHECK_NO_RET(shown > 0 && shown < kFixtureRows);
        const int row5 = RowOf("SMAT-5");
        SPREADSHEET_REQUIRE(row5 >= 0);
        IM_CHECK_NO_RET(ActiveAt(row5, 1));
        IM_CHECK_NO_RET(!State().RectSel.Active); // a search clears the range (and the row selection) as before
        // The box owns the keys while it is being typed in: an arrow there must not move the grid cursor.
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield(2);
        IM_CHECK_NO_RET(ActiveAt(row5, 1));

        ctx->ItemInput("##GridFilter");
        ctx->KeyPress(ImGuiKey_A | ImGuiMod_Ctrl);
        ctx->KeyPress(ImGuiKey_Delete);
        ctx->Yield(3);
        IM_CHECK_NO_RET(static_cast<int>(Pane().filteredIndices.size()) == kFixtureRows);
        IM_CHECK_NO_RET(ActiveAt(4, 1));

        // A selected row (key column) is cleared by a search too, not brought back by the identity remap.
        SPREADSHEET_REQUIRE(ClickCell(ctx, 8, 0));
        SPREADSHEET_REQUIRE(State().RectSel.Rows.count(8) == 1);
        ctx->ItemInput("##GridFilter");
        ctx->KeyCharsReplace("issue 5");
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().RectSel.Rows.empty());
        ctx->ItemInput("##GridFilter");
        ctx->KeyPress(ImGuiKey_A | ImGuiMod_Ctrl);
        ctx->KeyPress(ImGuiKey_Delete);
        ctx->Yield(3);
    };
}

// GridSpreadsheet/Order_ACacheReadKeepsTheTrackersRowOrder
static void RegisterCacheReadOrder(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Order_ACacheReadKeepsTheTrackersRowOrder");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        // The read the app starts at launch, which a slow machine can finish after the first sync. No column is
        // sorted, so the grid must go on showing the order the tracker listed, not the order of the cached keys' text.
        const std::uint64_t revisionBefore = Pane().snapshotRevision;
        app->RefreshLocalDataAsync();
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return Pane().snapshotRevision != revisionBefore; }));
        ctx->Yield(4);
        for (int row = 0; row < kFixtureRows; ++row) {
            const std::string expected = "SMAT-" + std::to_string(row + 1);
            if (IdAtRow(row) != expected) {
                ctx->LogError("row %d shows %s, the tracker listed %s", row, IdAtRow(row).c_str(), expected.c_str());
                IM_CHECK_NO_RET(false);
                return;
            }
        }
    };
}

// GridSpreadsheet/Gesture_SameCellClickOpensEditorOnlyInSingleClickMode
static void RegisterSingleClickPreference(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Gesture_SameCellClickOpensEditorOnlyInSingleClickMode");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        struct RestorePreference {
            bool Saved = g_ui.cfg.SingleClickToEditGridCells;
            ~RestorePreference() { g_ui.cfg.SingleClickToEditGridCells = Saved; }
        } restore;

        // Single-click off: a click only selects (the cell becomes active, no editor), a double-click opens the editor.
        g_ui.cfg.SingleClickToEditGridCells = false;
        SPREADSHEET_REQUIRE(ClickCell(ctx, 2, 1));
        IM_CHECK_NO_RET(ActiveAt(2, 1) && State().EditingId.empty());
        ImRect rect;
        SPREADSHEET_REQUIRE(CellRect(ctx, 2, 1, &rect));
        ctx->MouseMoveToPos(rect.GetCenter());
        ctx->MouseDoubleClick(0);
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().EditingId == IdAtRow(2));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        SPREADSHEET_REQUIRE(State().EditingId.empty());

        // Single-click on (the default): the same click opens the editor on release over the same cell.
        g_ui.cfg.SingleClickToEditGridCells = true;
        SPREADSHEET_REQUIRE(ClickCell(ctx, 3, 1));
        IM_CHECK_NO_RET(State().EditingId == IdAtRow(3));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().EditingId.empty());
    };
}

// GridSpreadsheet/Edit_KeysOpenTheEditorOfTheActiveCell
static void RegisterEditOpens(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_KeysOpenTheEditorOfTheActiveCell");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        const std::string original = SummaryOf(*app, IdAtRow(2));
        SPREADSHEET_REQUIRE(!original.empty());

        // F2: the editor opens with the whole value in the buffer, the caret at its end.
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        IM_CHECK_NO_RET(EditingSummaryAt(2));
        IM_CHECK_NO_RET(original == State().EditText);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().EditingId.empty());
        IM_CHECK_NO_RET(ActiveAt(2, 1)); // Esc ends the edit; the active cell stays
        IM_CHECK_NO_RET(SummaryOf(*app, IdAtRow(2)) == original);

        // Enter: the editor opens, and the next typed text replaces the (selected) value.
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(4);
        IM_CHECK_NO_RET(EditingSummaryAt(2));
        ctx->KeyChars("zz");
        ctx->Yield(2);
        IM_CHECK_NO_RET(State().EditText == "zz");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().EditingId.empty() && SummaryOf(*app, IdAtRow(2)) == original);

        // A typed character: the buffer starts as that text (type-to-edit replaces the value), the original stays the
        // dirty baseline so an edit that ends equal to it never writes.
        // Both characters arrive in one frame, so this covers a multi-character seed, not the hand-over between frames:
        // the clipped-column cases (Edit_*OnAClippedColumn*) cover a second key that arrives while the request waits.
        ctx->KeyChars("qr");
        ctx->Yield(4);
        IM_CHECK_NO_RET(EditingSummaryAt(2));
        IM_CHECK_NO_RET(State().EditText == "qr");
        IM_CHECK_NO_RET(State().EditInitialValue == original);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().EditingId.empty() && SummaryOf(*app, IdAtRow(2)) == original);

        // A read-only cell (the key column) does not open anything.
        SPREADSHEET_REQUIRE(PressMoves(ctx, ImGuiKey_LeftArrow, 2, 0));
        ctx->KeyPress(ImGuiKey_F2);
        ctx->KeyChars("q");
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditingId.empty() && State().EditArmedKey.empty());
    };
}

// Presses `key` with its character `c` in one frame, as the platform layer delivers it, and lets it go.
static void PressCharacterKey(ImGuiTestContext* ctx, ImGuiKey key, ImWchar c) {
    ctx->Inputs->Queue.push_back(ImGuiTestInput::ForKeyChord(key, true));
    ctx->Inputs->Queue.push_back(ImGuiTestInput::ForChar(c));
    ctx->Yield(3);
    ctx->Inputs->Queue.push_back(ImGuiTestInput::ForKeyChord(key, false));
    ctx->Yield(4);
}

// GridSpreadsheet/Edit_SearchKeyOpensNoEditor — "/" is the search shortcut: the press focuses the search box, and its
// character starts no edit in the active cell, also when the mouse moves in the same frame (ImGui then hands the
// character over one frame after the key).
static void RegisterSearchKeyOpensNoEditor(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_SearchKeyOpensNoEditor");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        for (const bool mouseMoves : {false, true}) {
            ctx->SetRef(kGridWindow);
            SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
            const std::string original = SummaryOf(*app, IdAtRow(2));
            if (mouseMoves) {
                ctx->Inputs->MousePosValue.x += 3.0f;
            }
            PressCharacterKey(ctx, ImGuiKey_Slash, '/');
            IM_CHECK_NO_RET(State().EditingId.empty());
            IM_CHECK_NO_RET(State().KeyEditKind == GridEditStart::None);
            IM_CHECK_NO_RET(Pane().gridSearchInputId != 0 && ImGui::GetActiveID() == Pane().gridSearchInputId);
            IM_CHECK_STR_EQ_NO_RET(Pane().gridSearchBuf, "");
            IM_CHECK_NO_RET(SummaryOf(*app, IdAtRow(2)) == original);
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(3);
            State().ClearEditing();
            State().ClearKeyEdit();
        }
    };
}

// GridSpreadsheet/Edit_ReboundSearchKeyOpensNoEditor — the same on the backslash, a character key ImGui does not list
// as one.
static void RegisterReboundSearchKeyOpensNoEditor(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_ReboundSearchKeyOpensNoEditor");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        const KeybindingsConfig originalBindings = g_ui.cfg.Keybindings;
        g_ui.cfg.Keybindings.SetBindingHotkey("grid.search.focus", "{}", "\\");
        SmatchetUiTestMarkKeybindingsDirty();
        ctx->Yield(2);
        ctx->SetRef(kGridWindow);
        if (ActivateSummaryCell(ctx, 2)) {
            PressCharacterKey(ctx, ImGuiKey_Backslash, '\\');
            IM_CHECK_NO_RET(State().EditingId.empty());
            IM_CHECK_NO_RET(State().KeyEditKind == GridEditStart::None);
            IM_CHECK_NO_RET(Pane().gridSearchInputId != 0 && ImGui::GetActiveID() == Pane().gridSearchInputId);
            IM_CHECK_STR_EQ_NO_RET(Pane().gridSearchBuf, "");
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(3);
        }
        State().ClearEditing();
        State().ClearKeyEdit();
        g_ui.cfg.Keybindings = originalBindings;
        SmatchetUiTestMarkKeybindingsDirty();
        ctx->Yield(2);
    };
}

static bool g_slashReachedFrameEnd = false;

// GridSpreadsheet/SearchKeyLeavesItsCharacterToAnOpenPopup — a popup may read typed text, so the character of a
// shortcut pressed over one stays in ImGui's queue for the whole frame.
static void RegisterSearchKeyKeepsCharacterForPopup(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "SearchKeyLeavesItsCharacterToAnOpenPopup");
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        ImGui::SetNextWindowSize(ImVec2(200.0f, 80.0f), ImGuiCond_Appearing);
        ImGui::Begin("Shortcut popup host", nullptr, ImGuiWindowFlags_NoSavedSettings);
        if (ImGui::Button("Open")) {
            ImGui::OpenPopup("shortcut popup");
        }
        if (ImGui::BeginPopup("shortcut popup")) {
            ctx->GenericVars.Bool1 = true;
            ImGui::TextUnformatted("popup");
            ImGui::EndPopup();
        }
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        ImGuiContextHook hook;
        hook.Type = ImGuiContextHookType_EndFramePre;
        hook.Callback = [](ImGuiContext* g, ImGuiContextHook*) {
            for (const ImWchar c : g->IO.InputQueueCharacters) {
                g_slashReachedFrameEnd = g_slashReachedFrameEnd || c == '/';
            }
        };
        const ImGuiID hookId = ImGui::AddContextHook(GImGui, &hook);
        g_slashReachedFrameEnd = false;
        ctx->GenericVars.Bool1 = false;
        ctx->ItemClick("//Shortcut popup host/Open");
        ctx->Yield(2);
        IM_CHECK_NO_RET(ctx->GenericVars.Bool1);
        PressCharacterKey(ctx, ImGuiKey_Slash, '/');
        IM_CHECK_NO_RET(g_slashReachedFrameEnd);
        ImGui::RemoveContextHook(GImGui, hookId);
        ctx->PopupCloseAll();
        State().ClearEditing();
        State().ClearKeyEdit();
    };
}

// GridSpreadsheet/Edit_UndoRestoresTheReplacedValue
// A refresh can replace the value under an open editor. An undo of that edit puts back the value the edit replaced, not
// the older one it opened on. The opening value is set apart from the live one here, as such a refresh leaves them.
static void RegisterEditUndoRestoresReplaced(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_UndoRestoresTheReplacedValue");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 5));
        const std::string id = IdAtRow(5);
        const std::string live = SummaryOf(*app, id);
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == id);
        State().EditInitialValue = "Opened on this";
        ctx->KeyChars("!");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return SummaryOf(*app, id) == live + "!"; }));
        const smatchet::grid::undo::Entry* entry = g_ui.gridUndo.PeekNewest(Pane().id);
        SPREADSHEET_REQUIRE(entry != nullptr && entry->Changes.size() == 1);
        IM_CHECK_STR_EQ_NO_RET(entry->Changes.front().BeforeDisplay.c_str(), live.c_str());

        ctx->Yield(4);
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return SummaryOf(*app, id) == live; }));
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/LongTextSave_UndoRestoresTheReplacedValue (#3370)
// The same for a save from the long-text editor: it opened with an older text than the ticket shows by then. The
// conflict check still gets the text it opened with.
static void RegisterLongTextUndoRestoresReplaced(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "LongTextSave_UndoRestoresTheReplacedValue");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        const std::string id = IdAtRow(5);
        const std::string live = SummaryOf(*app, id);
        TrackerField field;
        field.Id = "summary";
        field.Name = "Summary";
        field.Family = TrackerFieldFamily::Text;
        const PendingActionTarget target = app->LatchPendingActionTargetForPane(Pane().id);
        OpenLongTextEditor(*app, target, {target.BackendKey}, id, field, "Summary", "Opened on this", std::string());
        SPREADSHEET_REQUIRE(StepUntil(ctx, 60, [] { return SmatchetTest_GetLongTextEditorSnapshot().Active; }));
        ctx->Yield(4);
        ctx->KeyChars("Mine ");
        SPREADSHEET_REQUIRE(StepUntil(ctx, 60, [] { return SmatchetTest_GetLongTextEditorSnapshot().Dirty; }));
        const std::string wanted = SmatchetTest_GetLongTextEditorSnapshot().Buffer;
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return SummaryOf(*app, id) == wanted; }));
        const smatchet::grid::undo::Entry* entry = g_ui.gridUndo.PeekNewest(Pane().id);
        SPREADSHEET_REQUIRE(entry != nullptr && entry->Changes.size() == 1);
        IM_CHECK_STR_EQ_NO_RET(entry->Changes.front().BeforeDisplay.c_str(), live.c_str());

        ctx->Yield(4);
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 5));
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return SummaryOf(*app, id) == live; }));
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Edit_KeysOpenADropdownCell
static void RegisterEditOpensDropdown(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_KeysOpenADropdownCell");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        // A dropdown cell (Priority): F2 and a typed character arm and open its popup; Esc closes it and the cell
        // stays.
        const int priorityCol = ColumnOf("priority");
        SPREADSHEET_REQUIRE(priorityCol > 1);
        for (int col = 1; col < priorityCol; ++col) {
            ctx->KeyPress(ImGuiKey_RightArrow);
        }
        ctx->Yield(3);
        SPREADSHEET_REQUIRE(ActiveAt(2, priorityCol));
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        IM_CHECK_NO_RET(!State().EditArmedKey.empty());
        IM_CHECK_NO_RET(ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditArmedKey.empty());
        IM_CHECK_NO_RET(ActiveAt(2, priorityCol));
        ctx->KeyChars("h");
        ctx->Yield(5);
        IM_CHECK_NO_RET(!State().EditArmedKey.empty());
        IM_CHECK_NO_RET(ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditArmedKey.empty() && ActiveAt(2, priorityCol));
        // An arm whose popup is gone and whose cell is not drawn must not leave the keys dead.
        State().EditArmedKey = "stale::arm";
        State().EditArmedJustOpened = false;
        ctx->Yield(2);
        IM_CHECK_NO_RET(State().EditArmedKey.empty());
        ctx->KeyPress(ImGuiKey_LeftArrow);
        ctx->Yield(3);
        IM_CHECK_NO_RET(ActiveAt(2, priorityCol - 1));
    };
}

// GridSpreadsheet/Edit_TypedKeysOnAClippedColumnKeepEveryCharacter
// A clipped column's cell takes a key's request a frame late (the first frame scrolls it into view), so a second key
// arrives while the request waits; it must extend the request, not replace it (#2514).
static void RegisterEditOnClippedColumn(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_TypedKeysOnAClippedColumnKeepEveryCharacter");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        const std::string original = SummaryOf(*app, IdAtRow(2));
        SPREADSHEET_REQUIRE(!original.empty());
        NarrowGridWindow narrow(ctx);
        SPREADSHEET_REQUIRE(ClipSummaryColumn(ctx, narrow, 2));

        // In the fast run speed each KeyChars queues its characters and yields once: 'a' lands in one frame and 'b'
        // in the next, while the first frame's request still waits for its cell.
        ctx->KeyChars("a");
        ctx->KeyChars("b");
        ctx->Yield(6);
        IM_CHECK_NO_RET(EditingSummaryAt(2));
        IM_CHECK_NO_RET(State().EditText == "ab");
        IM_CHECK_NO_RET(State().EditInitialValue == original);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().EditingId.empty() && SummaryOf(*app, IdAtRow(2)) == original);
        IM_CHECK_NO_RET(narrow.Restore());
    };
}

// GridSpreadsheet/Edit_F2ThenTypedOnAClippedColumnAppends
// F2 in one frame and a character in the next, on a clipped column: the character is appended to the value (F2's
// caret at the end) instead of replacing it. A character then F2 keeps the character.
static void RegisterEditF2ThenTypedOnClippedColumn(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_F2ThenTypedOnAClippedColumnAppends");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        const std::string original = SummaryOf(*app, IdAtRow(2));
        SPREADSHEET_REQUIRE(!original.empty());
        NarrowGridWindow narrow(ctx);
        SPREADSHEET_REQUIRE(ClipSummaryColumn(ctx, narrow, 2));

        // KeySetEx queues the key-down with no yield, so F2 is pressed in the next frame and the character, queued
        // after one Yield, in the frame after it. F2 and the character in the same frame would test something else:
        // the key handler reads F2 first and spends the frame on it.
        ctx->KeySetEx(ImGuiKey_F2, true, 0.0f);
        ctx->Yield();
        ctx->KeyChars("b");
        ctx->KeySetEx(ImGuiKey_F2, false, 0.0f);
        ctx->Yield(6);
        IM_CHECK_NO_RET(EditingSummaryAt(2));
        IM_CHECK_NO_RET(State().EditText == original + "b");
        IM_CHECK_NO_RET(State().EditInitialValue == original);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().EditingId.empty() && SummaryOf(*app, IdAtRow(2)) == original);

        // The reverse order: a character, then F2 in the next frame. F2 is spent and the typed text stays.
        SPREADSHEET_REQUIRE(ClipSummaryColumn(ctx, narrow, 2));
        ctx->KeyChars("a");
        ctx->KeySetEx(ImGuiKey_F2, true, 0.0f);
        ctx->Yield();
        ctx->KeySetEx(ImGuiKey_F2, false, 0.0f);
        ctx->Yield(6);
        IM_CHECK_NO_RET(EditingSummaryAt(2));
        IM_CHECK_NO_RET(State().EditText == "a");
        IM_CHECK_NO_RET(State().EditInitialValue == original);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().EditingId.empty() && SummaryOf(*app, IdAtRow(2)) == original);
        IM_CHECK_NO_RET(narrow.Restore());
    };
}

// GridSpreadsheet/Edit_EnterAndTabCommitAndMoveEscRevertsAndStays
static void RegisterEditFinishes(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_EnterAndTabCommitAndMoveEscRevertsAndStays");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        // A landed write can re-sort the grid (the active cell follows its issue), so every position below is read
        // from the order at the moment of the key press, and every expectation names an issue, not a row.
        const auto activeOn = [](const std::string& id, int col) {
            const SpreadsheetState& gs = State();
            return !id.empty() && gs.ActiveIssueId == id && gs.ActiveCol == col && gs.ActiveRow == RowOf(id);
        };
        const auto landed = [&](ImGuiTestContext* c, const std::string& id, const char* summary) {
            const bool ok = StepUntil(c, 600, [&] { return SummaryOf(*app, id) == summary; });
            c->Yield(3);
            return ok;
        };
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 3));
        const std::string a = IdAtRow(3);
        const std::string b = IdAtRow(4);
        const std::string originalB = SummaryOf(*app, b);

        // Enter commits and moves the active cell down; the next cell's editor stays closed.
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == a);
        ctx->KeyCharsReplace("Renamed A");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditingId.empty());
        IM_CHECK_NO_RET(activeOn(b, 1));
        SPREADSHEET_REQUIRE(landed(ctx, a, "Renamed A"));
        IM_CHECK_NO_RET(activeOn(b, 1)); // the write landed and re-sorted the grid: the cell stayed on its issue

        // Esc reverts and stays: nothing is written, the active cell stays on the cell that was being edited.
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == b);
        ctx->KeyCharsReplace("never saved");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditingId.empty() && activeOn(b, 1));
        IM_CHECK_NO_RET(SummaryOf(*app, b) == originalB);

        // Enter on an unchanged value writes nothing, and still moves down.
        const std::string below = IdAtRow(RowOf(b) + 1);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == b);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditingId.empty() && activeOn(below, 1));
        IM_CHECK_NO_RET(SummaryOf(*app, b) == originalB);

        // Shift+Enter commits and moves up.
        const std::string above = IdAtRow(RowOf(below) - 1);
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == below);
        ctx->KeyCharsReplace("Renamed B");
        ctx->KeyPress(ImGuiKey_Enter | ImGuiMod_Shift);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditingId.empty() && activeOn(above, 1));
        SPREADSHEET_REQUIRE(landed(ctx, below, "Renamed B"));

        // Tab commits and moves right to the next EDITABLE cell (read-only columns are skipped); no focus jump.
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == above);
        const ImGuiID navBefore = GImGui->NavId;
        ctx->KeyCharsReplace("Renamed C");
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditingId.empty());
        IM_CHECK_NO_RET(State().ActiveIssueId == above && State().ActiveCol > 1 && GImGui->NavId == navBefore);
        IM_CHECK_NO_RET(landed(ctx, above, "Renamed C"));
    };
}

// GridSpreadsheet/Undo_CtrlZRestoresASavedCellThroughTheToastAndTheGrid
static void RegisterUndoSingle(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_CtrlZRestoresASavedCellThroughTheToastAndTheGrid");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const auto editActiveTo = [&](const std::string& id, const char* text) {
            ctx->KeyPress(ImGuiKey_F2);
            ctx->Yield(4);
            IM_CHECK_NO_RET(State().EditingId == id);
            ctx->KeyCharsReplace(text);
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(4);
            const bool ok = StepUntil(ctx, 600, [&] { return SummaryOf(*app, id) == text; });
            ctx->Yield(3);
            return ok;
        };
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 5));
        SmatchetToastManager::Instance().DismissAllLive();
        const std::string a = IdAtRow(5);
        const std::string originalA = SummaryOf(*app, a);
        SPREADSHEET_REQUIRE(editActiveTo(a, "Undo A"));

        // The saved toast is up and the grid has the keyboard: Ctrl+Z undoes the pane's newest edit, which is the
        // toast's own, and takes the Undo button off it.
        SPREADSHEET_REQUIRE(
            StepUntil(ctx, 600, [] { return SmatchetToastManager::Instance().LiveUndoableCount() == 1; }));
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return SummaryOf(*app, a) == originalA; }));

        // No toast left: Ctrl+Z on the focused grid undoes the pane's newest edit from the history just the same.
        const std::string b = State().ActiveIssueId;
        SPREADSHEET_REQUIRE(!b.empty() && b != a);
        const std::string originalB = SummaryOf(*app, b);
        SPREADSHEET_REQUIRE(editActiveTo(b, "Undo B"));
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 0);
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return SummaryOf(*app, b) == originalB; }));
        IM_CHECK_NO_RET(SummaryOf(*app, a) == originalA); // the first undo is not undone again
    };
}

// GridSpreadsheet/Undo_CtrlZOnTheGridNeverRunsAnotherSurfacesToast: another surface's undoable toast is the newest on
// screen; Ctrl+Z on the focused grid undoes the pane's own edit and leaves that toast (and its action) alone.
static void RegisterUndoForeignToast(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_CtrlZOnTheGridNeverRunsAnotherSurfacesToast");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 5));
        SmatchetToastManager::Instance().DismissAllLive();
        const std::string id = IdAtRow(5);
        const std::string original = SummaryOf(*app, id);
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditingId == id);
        ctx->KeyCharsReplace("Undo Foreign");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 600, [&] { return SummaryOf(*app, id) == "Undo Foreign"; }));
        SPREADSHEET_REQUIRE(SavedToastsReach(ctx, 1));

        // A toast from some other surface, pushed after the grid's, so it is the newest undoable one.
        // Shared flags: a callback that runs after the test body (an expiry commit) must not write into a dead frame.
        const std::shared_ptr<bool> foreignUndoneFlag = std::make_shared<bool>(false);
        const std::shared_ptr<bool> foreignCommittedFlag = std::make_shared<bool>(false);
        SmatchetToastManager::Instance().PushUndoable(
            "Foreign", "Something else you can undo", 6000, [foreignUndoneFlag] { *foreignUndoneFlag = true; },
            [foreignCommittedFlag] { *foreignCommittedFlag = true; });
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 2);

        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return SummaryOf(*app, id) == original; }));
        ctx->Yield(3);
        IM_CHECK_NO_RET(!*foreignUndoneFlag);
        IM_CHECK_NO_RET(!*foreignCommittedFlag);
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 1); // only the grid's toast lost Undo

        // Its own button still works.
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().UndoNewest());
        IM_CHECK_NO_RET(*foreignUndoneFlag);
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// An older toast that ends while the mouse is down on a newer one's Undo button does not lose the click.
static void RegisterToastUndoClickSurvivesAnOlderToastEnding(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_ToastButtonClickSurvivesAnOlderToastEnding");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        const toast_ui_test::ToastTestScope toastScope(ctx);
        const std::shared_ptr<int> undone = std::make_shared<int>(0);
        const std::uint64_t older =
            toasts.PushUndoable("Older", "Ends first", 60000, [undone] { *undone += 100; }, std::function<void()>());
        toasts.PushUndoable("Newer", "Undo this one", 60000, [undone] { *undone += 1; }, std::function<void()>());
        const std::string newer = toast_ui_test::NewestToastWindow();
        toast_ui_test::FinishToastSlideIn(ctx);
        SPREADSHEET_REQUIRE(toast_ui_test::PressToast(ctx, newer, "/**/undo"));
        ctx->Yield(2);
        IM_CHECK_NO_RET(toasts.DismissUndoable(older));
        ctx->Yield(2);
        ctx->MouseUp();
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(*undone, 1);
    };
}

// Presses the Undo button of the toast window `window`, runs `during` while the mouse is down, and releases. False when
// the press did not land.
static bool PressUndoDuring(ImGuiTestContext* ctx, const std::string& window, const std::function<void()>& during) {
    if (!toast_ui_test::PressToast(ctx, window, "/**/undo")) {
        return false;
    }
    during();
    ctx->Yield(2);
    ctx->MouseUp();
    ctx->Yield(2);
    return true;
}

// A toast that arrives while the mouse is down (the 30 s background sync pushes one) lifts the pressed toast away from
// the mouse. The click still counts, and only for the button it was pressed on.
static void RegisterToastClickSurvivesANewToast(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_ToastButtonClickSurvivesANewToast");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        const toast_ui_test::ToastTestScope toastScope(ctx);
        const std::shared_ptr<int> undone = std::make_shared<int>(0);
        const auto pushUndoable = [&toasts, undone] {
            toasts.PushUndoable("Saved", "Undo this one", 60000, [undone] { *undone += 1; }, std::function<void()>());
        };
        const auto pushOther = [&toasts] { toasts.Push("Other", "Arrives", ToastType::Info, 60000); };
        pushUndoable();
        std::string saved = toast_ui_test::NewestToastWindow();
        toast_ui_test::FinishToastSlideIn(ctx);
        SPREADSHEET_REQUIRE(PressUndoDuring(ctx, saved, pushOther));
        IM_CHECK_EQ_NO_RET(*undone, 1);

        // Moving the mouse off the button before the release still takes the click back.
        toasts.DismissAllLive();
        pushUndoable();
        saved = toast_ui_test::NewestToastWindow();
        toast_ui_test::FinishToastSlideIn(ctx);
        SPREADSHEET_REQUIRE(PressUndoDuring(ctx, saved, [&] {
            pushOther();
            ctx->MouseMoveToPos(ImVec2(ImGui::GetIO().MousePos.x - 200.0f, ImGui::GetIO().MousePos.y));
        }));
        IM_CHECK_EQ_NO_RET(*undone, 1);
        IM_CHECK_EQ_NO_RET(static_cast<int>(toasts.LiveUndoableCount()), 1);
    };
}

// A click on an error toast closes it, and opens the Notification Center unless it was on the close cross. That goes by
// where the press was, also when a toast that arrives during the click moves the pressed one.
static void RegisterErrorToastClickKeepsItsMeaning(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Toast_ErrorClickKeepsItsMeaningWhenItMoves");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        const toast_ui_test::ToastTestScope toastScope(ctx);
        struct CenterRestore {
            const bool WasOpen = g_ui.showNotificationCenterWindow;
            ~CenterRestore() { g_ui.showNotificationCenterWindow = WasOpen; }
        } const centerRestore;
        for (int variant = 0; variant < 4; ++variant) {
            const bool onCross = (variant & 1) != 0;
            const bool moves = (variant & 2) != 0;
            toasts.DismissAllLive();
            g_ui.showNotificationCenterWindow = false;
            ctx->Yield(2);
            toasts.Push("Failed", "Close this one", ToastType::Error);
            const std::string failed = toast_ui_test::NewestToastWindow();
            toast_ui_test::FinishToastSlideIn(ctx);
            SPREADSHEET_REQUIRE(toast_ui_test::PressToast(
                ctx, failed, "/body", onCross ? toast_ui_test::ToastAim::CloseCross : toast_ui_test::ToastAim::Center));
            if (moves) {
                toasts.Push("Other", "Arrives", ToastType::Info, 60000);
            }
            ctx->Yield(2);
            ctx->MouseUp();
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(g_ui.showNotificationCenterWindow, !onCross);
            IM_CHECK_NO_RET(!toasts.HasLive("Failed", "Close this one"));
            // The click is for the pressed toast only; the center, when it opens, takes every toast down.
            IM_CHECK_EQ_NO_RET(toasts.HasLive("Other", "Arrives"), moves && onCross);
        }
    };
}

// Two toasts that arrive during a click at the live cap: the first pushes the pressed toast out, the second takes its
// slot. The click was not meant for that one.
static void RegisterToastClickIsNotForTheNextInItsSlot(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Toast_ClickIsNotForTheNextInItsSlot");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        const toast_ui_test::ToastTestScope toastScope(ctx);
        for (std::size_t i = 0; i < SmatchetToastManager::MaxLiveToasts(); ++i) {
            toasts.Push("Old", "Number " + std::to_string(i), ToastType::Info, 60000);
        }
        toast_ui_test::FinishToastSlideIn(ctx);
        std::string pressed;
        bool oldestPressed = false;
        // At the cap a toast from elsewhere pushes the oldest one out, also in the frame of the press: then the next.
        for (int attempt = 0; attempt < 10 && !oldestPressed; ++attempt) {
            SPREADSHEET_REQUIRE(toasts.LiveCount() > 0);
            pressed = toasts.HitWindowName(0);
            if (toast_ui_test::PressToast(ctx, pressed, "/body")) {
                oldestPressed = toasts.LiveCount() > 0 && toasts.HitWindowName(0) == pressed;
                if (!oldestPressed) {
                    ctx->MouseUp();
                }
            }
        }
        SPREADSHEET_REQUIRE(oldestPressed);
        while (toasts.LiveCount() < SmatchetToastManager::MaxLiveToasts()) { // one from elsewhere ended
            toasts.Push("Old", "Fills up", ToastType::Info, 60000);
        }
        toasts.Push("New", "First", ToastType::Info, 60000);
        toasts.Push("New", "Second", ToastType::Info, 60000);
        IM_CHECK_NO_RET(toasts.HitWindowName(toasts.LiveCount() - 1) == pressed ||
                        toasts.HitWindowName(toasts.LiveCount() - 2) == pressed);
        ctx->Yield(2);
        ctx->MouseUp();
        ctx->Yield(2);
        IM_CHECK_NO_RET(toasts.HasLive("New", "First"));
        IM_CHECK_NO_RET(toasts.HasLive("New", "Second"));
    };
}

// A click that starts while the toast slides in counts, although the button moves away under the mouse.
static void RegisterToastUndoClickSurvivesTheSlideIn(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_ToastButtonClickSurvivesTheSlideIn");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        const toast_ui_test::ToastTestScope toastScope(ctx);
        const std::shared_ptr<int> undone = std::make_shared<int>(0);
        float& fixedDelta = ctx->EngineIO->ConfigFixedDeltaTime;
        const float fixedDeltaBefore = fixedDelta;
        fixedDelta = 0.001f; // the slide takes 0.25 s: it has barely begun at the press
        toasts.PushUndoable("Saved", "Undo this one", 60000, [undone] { *undone += 1; }, std::function<void()>());
        const std::string saved = toast_ui_test::NewestToastWindow();
        ctx->Yield(2);
        // The rest of the slide in one frame.
        const bool landed = PressUndoDuring(ctx, saved, [&fixedDelta] { fixedDelta = 0.25f; });
        fixedDelta = fixedDeltaBefore;
        IM_CHECK_NO_RET(landed);
        IM_CHECK_EQ_NO_RET(*undone, 1);
    };
}

// A press on Undo that ends after the toast took over a newer save undoes neither: the user meant the older one.
static void RegisterToastUndoClickIsForThePressedEdit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_ToastButtonClickIsForThePressedEdit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        const toast_ui_test::ToastTestScope toastScope(ctx);
        const std::shared_ptr<int> undone = std::make_shared<int>(0);
        const std::uint64_t first =
            toasts.PushUndoable("Saved", "First edit", 60000, [undone] { *undone += 1; }, std::function<void()>());
        const std::string saved = toast_ui_test::NewestToastWindow(); // keeps its name when the text is replaced
        toast_ui_test::FinishToastSlideIn(ctx);
        SPREADSHEET_REQUIRE(toast_ui_test::PressToast(ctx, saved, "/**/undo"));
        ctx->Yield(2);
        IM_CHECK_NO_RET(toasts.ReplaceUndoable(first, "Saved", "Second edit", 60000, [undone] { *undone += 100; }) !=
                        0);
        ctx->Yield(2);
        ctx->MouseUp();
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(*undone, 0);

        // The button works for the newer edit once it is pressed anew.
        SPREADSHEET_REQUIRE(toast_ui_test::PressToast(ctx, saved, "/**/undo"));
        ctx->MouseUp();
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(*undone, 100);
    };
}

// GridSpreadsheet/Undo_BulkSetUndoesEachRowToItsOwnValue
static void RegisterUndoBulk(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_BulkSetUndoesEachRowToItsOwnValue");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::shared_ptr<const TrackerField> priority = app->FindFieldSnapshotById("priority");
        SPREADSHEET_REQUIRE(priority != nullptr);
        std::string trivialId;
        for (const TrackerFieldOption& option : priority->AllowedValueOptions) {
            if (option.Value == "Trivial") {
                trivialId = option.Id;
            }
        }
        SPREADSHEET_REQUIRE(!trivialId.empty());
        const auto priorityOf = [&](const std::string& id) {
            const std::shared_ptr<const std::vector<CachedTicket>> snapshot = app->GetActiveTicketsSnapshot();
            if (snapshot) {
                for (const CachedTicket& ticket : *snapshot) {
                    if (ticket.id == id) {
                        return ticket.GetFieldValue("priority");
                    }
                }
            }
            return std::string();
        };
        // One issue of each priority the fixture holds: High and Medium differ, so a shared undo would be visible.
        std::string high;
        std::string medium;
        const std::shared_ptr<const std::vector<CachedTicket>> tickets = app->GetActiveTicketsSnapshot();
        SPREADSHEET_REQUIRE(tickets != nullptr);
        for (const CachedTicket& ticket : *tickets) {
            const std::string value = ticket.GetFieldValue("priority");
            if (high.empty() && value == "High") {
                high = ticket.id;
            } else if (medium.empty() && value == "Medium") {
                medium = ticket.id;
            }
        }
        SPREADSHEET_REQUIRE(!high.empty() && !medium.empty());
        SmatchetToastManager::Instance().DismissAllLive();

        const std::vector<std::string> ids = {high, medium};
        SPREADSHEET_REQUIRE(StartBulkFieldEdit(*app, g_ui, Pane().id, *priority, ids,
                                               std::vector<std::string>{trivialId},
                                               smatchet::grid::bulk::BulkMode::Replace, false) != 0);
        const auto isTrivial = [&](const std::string& id) {
            const std::string value = priorityOf(id);
            return value == trivialId || value == "Trivial";
        };
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return isTrivial(high) && isTrivial(medium); }));
        SPREADSHEET_REQUIRE(
            StepUntil(ctx, 600, [] { return SmatchetToastManager::Instance().LiveUndoableCount() == 1; }));

        SmatchetToastManager::Instance().ClearHistory();
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        const auto isOneOf = [&](const std::string& id, const char* name, const char* optionId) {
            const std::string value = priorityOf(id);
            return value == name || value == optionId;
        };
        IM_CHECK_NO_RET(
            StepUntil(ctx, 900, [&] { return isOneOf(high, "High", "2") && isOneOf(medium, "Medium", "3"); }));
        // Every toast of the undo's own job names it as an undo, never as a new bulk edit.
        const auto toasted = [](const std::string& title) {
            const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
            return std::any_of(history.begin(), history.end(),
                               [&](const ToastHistoryEntry& entry) { return entry.Title == title; });
        };
        IM_CHECK_NO_RET(StepUntil(ctx, 600, [&] { return toasted("Undone: Priority"); }));
        IM_CHECK_NO_RET(!toasted("Bulk edit: Priority"));
    };
}

// GridSpreadsheet/Undo_RejectedValueComesBackInTheEditorUntilEsc
static void RegisterRejectedValue(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_RejectedValueComesBackInTheEditorUntilEsc");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 7));
        const std::string a = IdAtRow(7);
        const std::string original = SummaryOf(*app, a);
        const std::string key = CellWriteKey(app->PaneCacheBackendKey(Pane().id), a, "summary");
        // The state a commit the tracker rejected leaves (SmatchetGridFieldEditPipeline.cpp).
        CellWriteFeedback rejected;
        rejected.State = CellWriteState::Error;
        rejected.Message = "Summary is too long.";
        rejected.RejectedValue = "a title the tracker refused";
        g_ui.cellFeedbackByKey[key] = rejected;

        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == a);
        IM_CHECK_NO_RET(State().EditText == "a title the tracker refused");
        IM_CHECK_NO_RET(State().EditRejectedMessage == "Summary is too long.");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditingId.empty());
        IM_CHECK_NO_RET(SummaryOf(*app, a) == original); // nothing was sent
        IM_CHECK_NO_RET(g_ui.cellFeedbackByKey[key].RejectedValue.empty());

        // Esc dropped it: the editor opens on the cell's own value again, with no message.
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == a);
        IM_CHECK_NO_RET(State().EditText == original);
        IM_CHECK_NO_RET(State().EditRejectedMessage.empty());
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
        g_ui.cellFeedbackByKey.erase(key);

        // The same issue key on another tracker site is another issue (#3000): its rejected value is not offered here.
        const std::string otherSite = CellWriteKey("jira|other-site.invalid", a, "summary");
        g_ui.cellFeedbackByKey[otherSite] = rejected;
        g_ui.cellFeedbackByKey[BuildCellKey(a, "summary")] = rejected; // the key without a site is not read either
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == a);
        IM_CHECK_NO_RET(std::string(State().EditBuffer) == original);
        IM_CHECK_NO_RET(State().EditRejectedMessage.empty());
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
        g_ui.cellFeedbackByKey.erase(otherSite);
        g_ui.cellFeedbackByKey.erase(BuildCellKey(a, "summary"));
    };
}

// GridSpreadsheet/Bulk_CtrlEnterAppliesTheEditorValueToTheRange
static void RegisterApplyToSelection(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_CtrlEnterAppliesTheEditorValueToTheRange");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        SPREADSHEET_REQUIRE(SelectSummaryRange(ctx, 1, 3));
        const std::vector<std::string> ids = IdsFrom(1, 3);
        std::vector<std::string> before;
        for (const std::string& id : ids) {
            before.push_back(SummaryOf(*app, id));
        }
        SPREADSHEET_REQUIRE(before[0] != before[1] && before[1] != before[2]);

        // The editor opens on the active cell; the range stays.
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == ids[0]);
        ctx->KeyCharsReplace("Applied to three");
        ctx->KeyPress(ImGuiKey_Enter | ImGuiMod_Ctrl);
        ctx->Yield(4);
        IM_CHECK_NO_RET(State().EditingId.empty());
        IM_CHECK_NO_RET(State().ActiveIssueId == ids[0]); // Ctrl+Enter does not move the active cell
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return AllSummariesAre(*app, ids, "Applied to three"); }));

        // The three rows were one job: one Ctrl+Z gives each row its own summary back.
        SPREADSHEET_REQUIRE(
            StepUntil(ctx, 600, [] { return SmatchetToastManager::Instance().LiveUndoableCount() == 1; }));
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] {
            return SummaryOf(*app, ids[0]) == before[0] && SummaryOf(*app, ids[1]) == before[1] &&
                   SummaryOf(*app, ids[2]) == before[2];
        }));
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Bulk_CtrlVPastesACellABlockAndOverARange
static void RegisterPaste(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_CtrlVPastesACellABlockAndOverARange");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        const int priorityCol = ColumnOf("priority");
        SPREADSHEET_REQUIRE(priorityCol == 3); // ID, summary, status, priority: the block below spans all three

        // One value, no range: it lands on the active cell.
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        const std::string one = IdAtRow(2);
        ImGui::SetClipboardText("Pasted one");
        ctx->KeyPress(ImGuiKey_V | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return SummaryOf(*app, one) == "Pasted one"; }));
        ctx->Yield(3);

        // A block is placed from the active cell. Each cell is read as its own field: "Low" becomes the priority's
        // option, a name that is not a priority is skipped, and the status column (no catalog field here) is skipped.
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 4));
        const std::vector<std::string> block = IdsFrom(4, 2);
        const std::string priorityB = ValueOf(*app, block[1], "priority");
        const std::string statusA = ValueOf(*app, block[0], "status");
        SPREADSHEET_REQUIRE(ValueOf(*app, block[0], "priority") != "Low");
        ImGui::SetClipboardText("Block A\tignored\tLow\nBlock B\tignored\tNo such priority\n");
        ctx->KeyPress(ImGuiKey_V | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] {
            const std::string priority = ValueOf(*app, block[0], "priority");
            return SummaryOf(*app, block[0]) == "Block A" && SummaryOf(*app, block[1]) == "Block B" &&
                   (priority == "Low" || priority == "4");
        }));
        ctx->Yield(10);
        IM_CHECK_NO_RET(ValueOf(*app, block[1], "priority") == priorityB);
        IM_CHECK_NO_RET(ValueOf(*app, block[0], "status") == statusA);

        // One value over a range fills every cell of the range.
        SPREADSHEET_REQUIRE(SelectSummaryRange(ctx, 6, 3));
        const std::vector<std::string> range = IdsFrom(6, 3);
        const std::string outside = IdAtRow(9);
        const std::string outsideBefore = SummaryOf(*app, outside);
        ImGui::SetClipboardText("Filled range\n");
        ctx->KeyPress(ImGuiKey_V | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return AllSummariesAre(*app, range, "Filled range"); }));
        IM_CHECK_NO_RET(SummaryOf(*app, outside) == outsideBefore);
        IM_CHECK_NO_RET(!g_ui.pendingBulkConfirm.Active); // three cells: no confirm step
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Bulk_CtrlDFillsTheTopRowOfTheRangeDown
static void RegisterFillDown(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_CtrlDFillsTheTopRowOfTheRangeDown");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();

        // One cell is no range to fill: nothing is written.
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 3));
        const std::string lone = IdAtRow(4);
        const std::string loneBefore = SummaryOf(*app, lone);
        ctx->KeyPress(ImGuiKey_D | ImGuiMod_Ctrl);
        ctx->Yield(20);
        IM_CHECK_NO_RET(SummaryOf(*app, lone) == loneBefore);
        SmatchetToastManager::Instance().DismissAllLive();

        SPREADSHEET_REQUIRE(SelectSummaryRange(ctx, 3, 3));
        const std::vector<std::string> ids = IdsFrom(3, 3);
        const std::string top = SummaryOf(*app, ids[0]);
        SPREADSHEET_REQUIRE(SummaryOf(*app, ids[1]) != top && SummaryOf(*app, ids[2]) != top);
        ctx->KeyPress(ImGuiKey_D | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return AllSummariesAre(*app, ids, top); }));
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Bulk_MoreThanTenCellsWaitForApply
static void RegisterBulkConfirm(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_MoreThanTenCellsWaitForApply");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        constexpr int kRows = 11;
        const auto noneWritten = [&](const std::vector<std::string>& ids, const char* summary) {
            return std::none_of(ids.begin(), ids.end(),
                                [&](const std::string& id) { return SummaryOf(*app, id) == summary; });
        };

        // Eleven cells: the write is parked on the confirm, and Cancel drops it.
        SPREADSHEET_REQUIRE(SelectSummaryRange(ctx, 0, kRows));
        std::vector<std::string> ids = IdsFrom(0, kRows);
        ImGui::SetClipboardText("Eleven at once");
        ctx->KeyPress(ImGuiKey_V | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 60, [] { return g_ui.pendingBulkConfirm.Active; }));
        IM_CHECK_NO_RET(g_ui.pendingBulkConfirm.ToWrite == kRows);
        ctx->Yield(30);
        IM_CHECK_NO_RET(noneWritten(ids, "Eleven at once")); // nothing is sent before Apply
        const std::string cancelRef = ConfirmButtonRef("grid.bulk.cancel", "Cancel", "kbd_bulk_cancel");
        SPREADSHEET_REQUIRE(ctx->ItemInfo(cancelRef.c_str(), ImGuiTestOpFlags_NoError).ID != 0);
        ctx->ItemClick(cancelRef.c_str());
        ctx->Yield(30);
        IM_CHECK_NO_RET(!g_ui.pendingBulkConfirm.Active);
        IM_CHECK_NO_RET(noneWritten(ids, "Eleven at once"));

        // Again, and Apply writes all eleven. The range grew past the first screen, so the grid is scrolled back first.
        ctx->SetRef(kGridWindow);
        const ImGuiTable* table = GridTable();
        SPREADSHEET_REQUIRE(table != nullptr);
        ImGui::SetScrollY(table->InnerWindow, 0.0f);
        ctx->Yield(10);
        SPREADSHEET_REQUIRE(SelectSummaryRange(ctx, 0, kRows));
        ids = IdsFrom(0, kRows);
        ctx->KeyPress(ImGuiKey_V | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 60, [] { return g_ui.pendingBulkConfirm.Active; }));
        const std::string applyRef = ConfirmButtonRef("grid.bulk.apply", "Apply", "kbd_bulk_apply");
        SPREADSHEET_REQUIRE(ctx->ItemInfo(applyRef.c_str(), ImGuiTestOpFlags_NoError).ID != 0);
        ctx->ItemClick(applyRef.c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.pendingBulkConfirm.Active);
        IM_CHECK_NO_RET(StepUntil(ctx, 1500, [&] { return AllSummariesAre(*app, ids, "Eleven at once"); }));
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Bulk_ConfirmThatClearsOpensOnCancel (#3302): Enter straight away in a confirm that empties cells, or
// that Ctrl+Z could not take back, must change nothing. A confirm that only sets values still opens on Apply.
static void RegisterBulkConfirmSafeDefault(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_ConfirmThatClearsOpensOnCancel");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        constexpr int kRows = 11;
        const int priorityCol = ColumnOf("priority");
        SPREADSHEET_REQUIRE(priorityCol == 3);
        const auto confirmUp = [] { return g_ui.pendingBulkConfirm.Active; };
        const auto pressEnter = [&] {
            ctx->Yield(10);
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(30);
        };

        // Delete over eleven priorities, then Enter: cancelled, every value kept.
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 0));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 0, 2));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 0, priorityCol));
        ctx->KeyPress(ImGuiKey_DownArrow | ImGuiMod_Shift, kRows - 1);
        ctx->Yield(2);
        const std::vector<std::string> ids = IdsFrom(0, kRows);
        std::vector<std::string> before;
        for (const std::string& id : ids) {
            before.push_back(ValueOf(*app, id, "priority"));
        }
        SPREADSHEET_REQUIRE(std::none_of(before.begin(), before.end(), [](const std::string& v) { return v.empty(); }));
        const auto kept = [&] {
            for (std::size_t i = 0; i < ids.size(); ++i) {
                if (ValueOf(*app, ids[i], "priority") != before[i]) {
                    return false;
                }
            }
            return true;
        };
        ctx->KeyPress(ImGuiKey_Delete);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 60, confirmUp));
        pressEnter();
        IM_CHECK_NO_RET(!confirmUp());
        IM_CHECK_NO_RET(kept());

        // One cell that Ctrl+Z could not restore: the same.
        TrackerField priority;
        priority.Id = "priority";
        priority.Name = "Priority";
        smatchet::grid::bulk::BulkColumnWrite write;
        write.Field = priority;
        smatchet::grid::bulk::BulkRowInput row;
        row.IssueId = ids[0];
        row.Values.push_back(before[0] == "Low" || before[0] == "4" ? "High" : "Low");
        write.Rows.push_back(row);
        RequestBulkFieldEdit(*app, g_ui, Pane().id, std::vector<smatchet::grid::bulk::BulkColumnWrite>{write}, 0, false,
                             /*notUndoable=*/1);
        SPREADSHEET_REQUIRE(confirmUp());
        pressEnter();
        IM_CHECK_NO_RET(!confirmUp());
        IM_CHECK_NO_RET(kept());

        // Eleven summaries set to a value: Enter applies.
        ctx->SetRef(kGridWindow);
        const ImGuiTable* table = GridTable();
        SPREADSHEET_REQUIRE(table != nullptr);
        ImGui::SetScrollY(table->InnerWindow, 0.0f);
        ctx->Yield(10);
        SPREADSHEET_REQUIRE(SelectSummaryRange(ctx, 0, kRows));
        ImGui::SetClipboardText("Enter applies this");
        ctx->KeyPress(ImGuiKey_V | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 60, confirmUp));
        pressEnter();
        IM_CHECK_NO_RET(!confirmUp());
        IM_CHECK_NO_RET(StepUntil(ctx, 1500, [&] { return AllSummariesAre(*app, ids, "Enter applies this"); }));
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// Presses "Copy to clipboard" in the Bulk export window and returns how many tickets it wrote; -1 when the clipboard
// holds no list. The window is closed and the grid is in front again afterwards.
static int ExportedTickets(ImGuiTestContext* ctx) {
    const int formatBefore = g_ui.bulkExportFormatSel;
    g_ui.bulkExportFormatSel = 2; // JSON: one object per ticket, whatever the values hold
    ImGui::SetClipboardText("");
    g_ui.showBulkExport = true;
    g_ui.requestBulkExportFocus = true;
    ctx->Yield(4);
    ctx->ItemClick("//Bulk export tickets/Copy to clipboard");
    ctx->Yield(2);
    g_ui.showBulkExport = false;
    g_ui.bulkExportFormatSel = formatBefore;
    g_ui.requestActiveProjectFocus = true;
    ctx->Yield(4);
    ctx->SetRef(kGridWindow);
    const char* const text = ImGui::GetClipboardText();
    std::string parseErr;
    const nlohmann::json doc = smatchet::json_safe::ParseBounded(text != nullptr ? text : "", parseErr);
    return doc.is_array() ? static_cast<int>(doc.size()) : -1;
}

// GridSpreadsheet/Export_WritesTheSelectedRowsOrAll: every row with nothing selected, else the rows of a cell range or
// the whole-row picks.
static void RegisterExportSelection(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Export_WritesTheSelectedRowsOrAll");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        SPREADSHEET_REQUIRE(!State().RectSel.HasAnySelection());
        IM_CHECK_EQ_NO_RET(ExportedTickets(ctx), kFixtureRows);

        SPREADSHEET_REQUIRE(SelectSummaryRange(ctx, 1, 3));
        IM_CHECK_EQ_NO_RET(ExportedTickets(ctx), 3);

        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 4));
        ctx->KeyPress(ImGuiKey_Space | ImGuiMod_Shift);
        ctx->Yield(2);
        SPREADSHEET_REQUIRE(State().RectSel.Rows.size() == 1);
        IM_CHECK_EQ_NO_RET(ExportedTickets(ctx), 1);
        State().RectSel.Clear();
    };
}

// GridSpreadsheet/Export_OneCellIsTheCursorNotASelection (#3238): a clicked cell is a one-cell range, which only shows
// the focus ring, so the bulk export still writes every row. The window says how many tickets it wrote.
static void RegisterExportOneCell(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Export_OneCellIsTheCursorNotASelection");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        const auto feedbackNames = [](const char* tickets) {
            return g_ui.bulkExportFeedback.find(tickets) != std::string::npos;
        };
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        SPREADSHEET_REQUIRE(State().RectSel.Active && !State().RectSel.RangeMulti);
        IM_CHECK_EQ_NO_RET(ExportedTickets(ctx), kFixtureRows);
        IM_CHECK_NO_RET(feedbackNames(" 60 tickets "));

        ctx->KeyPress(ImGuiKey_Space | ImGuiMod_Shift);
        ctx->Yield(2);
        SPREADSHEET_REQUIRE(State().RectSel.Rows.size() == 1);
        IM_CHECK_EQ_NO_RET(ExportedTickets(ctx), 1);
        IM_CHECK_NO_RET(feedbackNames(" 1 ticket "));
        State().RectSel.Clear();
    };
}

static std::size_t CountToasts(const std::string& title, const std::string& message, ToastType type) {
    std::size_t count = 0;
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        if (entry.Title == title && entry.Message == message && entry.Type == type) {
            ++count;
        }
    }
    return count;
}

// GridSpreadsheet/Bulk_OneRowColumnSkippedWhileParkedIsToasted (#2604): a paste whose priority column is one row is
// parked on the confirm; the row leaves the pane before Apply, so that cell is skipped. A one-row column is queued as a
// single edit, with no job summary toast, so Apply itself says a cell was skipped.
static void RegisterBulkConfirmSingleCellSkip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_OneRowColumnSkippedWhileParkedIsToasted");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        SPREADSHEET_REQUIRE(ColumnOf("priority") == 3); // ID, summary, status, priority
        const ImGuiTable* table = GridTable();
        SPREADSHEET_REQUIRE(table != nullptr);
        ImGui::SetScrollY(table->InnerWindow, 0.0f);
        ctx->Yield(10);
        constexpr int kRows = 11;
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 0));
        const std::vector<std::string> ids = IdsFrom(0, kRows);
        const std::string priority = ValueOf(*app, ids[0], "priority");
        const char* const pasted = (priority == "Low" || priority == "4") ? "High" : "Low";

        // Eleven summaries, a skipped status, and one priority: twelve cells, so the write waits for Apply.
        std::string clip = std::string("Parked eleven\tignored\t") + pasted + "\n";
        for (int row = 1; row < kRows; ++row) {
            clip += "Parked eleven\n";
        }
        ImGui::SetClipboardText(clip.c_str());
        ctx->KeyPress(ImGuiKey_V | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 60, [] { return g_ui.pendingBulkConfirm.Active; }));
        smatchet::grid::bulk::BulkRowInput* single = nullptr;
        for (smatchet::grid::bulk::BulkColumnWrite& column : g_ui.pendingBulkConfirm.Columns) {
            if (column.Rows.size() == 1) {
                single = &column.Rows.front();
            }
        }
        SPREADSHEET_REQUIRE(single != nullptr);
        single->IssueId = "NO-SUCH-ISSUE-2604"; // the row left the pane while the dialog was up

        const std::string title = SmatchetLocalization::T("grid.bulk.toast_title", "Bulk edit");
        const std::string skippedOne =
            SmatchetLocalization::Format("grid.bulk.cells_skipped", "%d cells were skipped.", 1);
        SmatchetToastManager::Instance().ClearHistory(); // counts from here: the bounded history drops old entries
        const std::size_t before = CountToasts(title, skippedOne, ToastType::Warning);
        const std::string applyRef = ConfirmButtonRef("grid.bulk.apply", "Apply", "kbd_bulk_apply");
        SPREADSHEET_REQUIRE(ctx->ItemInfo(applyRef.c_str(), ImGuiTestOpFlags_NoError).ID != 0);
        ctx->ItemClick(applyRef.c_str());
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.pendingBulkConfirm.Active);
        IM_CHECK_NO_RET(CountToasts(title, skippedOne, ToastType::Warning) == before + 1);
        IM_CHECK_NO_RET(StepUntil(ctx, 1500, [&] { return AllSummariesAre(*app, ids, "Parked eleven"); }));
        IM_CHECK_NO_RET(ValueOf(*app, ids[0], "priority") == priority); // the skipped cell was not written
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Keys_CtrlArrowsJumpToTheEdgeAndCtrlSpaceSelectsTheColumn (#156)
static void RegisterEdgeJumps(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "GridSpreadsheet", "Keys_CtrlArrowsJumpToTheEdgeAndCtrlSpaceSelectsTheColumn");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const int lastCol = ColumnCount() - 1;
        const int lastRow = kFixtureRows - 1;
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));

        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_DownArrow | ImGuiMod_Ctrl, lastRow, 1));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_UpArrow | ImGuiMod_Ctrl, 0, 1));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow | ImGuiMod_Ctrl, 0, lastCol));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_LeftArrow | ImGuiMod_Ctrl, 0, 0));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 0, 1));

        const GridRectSelection& sel = State().RectSel;
        ctx->KeyPress(ImGuiKey_DownArrow | ImGuiMod_Ctrl | ImGuiMod_Shift);
        ctx->Yield(2);
        IM_CHECK_NO_RET(ActiveAt(0, 1));
        IM_CHECK_NO_RET(sel.MinRow() == 0 && sel.MaxRow() == lastRow && sel.MinCol() == 1 && sel.MaxCol() == 1);

        // Ctrl+Space from a cell in the middle: its whole column, the active cell where it was, no editor.
        ImGui::SetScrollY(GridTable()->InnerWindow, 0.0f); // the range above scrolled to the last row
        ctx->Yield(3);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 3));
        ctx->KeyPress(ImGuiKey_Space | ImGuiMod_Ctrl);
        ctx->Yield(3);
        IM_CHECK_NO_RET(ActiveAt(3, 1));
        IM_CHECK_NO_RET(sel.MinRow() == 0 && sel.MaxRow() == lastRow && sel.MinCol() == 1 && sel.MaxCol() == 1);
        IM_CHECK_NO_RET(sel.Rows.empty());
        IM_CHECK_NO_RET(State().EditingId.empty());
    };
}

// GridSpreadsheet/Keys_CellMoveForgetsTheSelectedRows (#2912): a key that drops the whole-row selection drops the
// remembered issues with it, so a sync landing on the next frame has nothing to select again.
static bool g_forgottenRowsStillKept = false;

static void RegisterCellMoveForgetsRows(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Keys_CellMoveForgetsTheSelectedRows");
    t->GuiFunc = [](ImGuiTestContext*) { // before the app's draw: what the last frame left for this one
        if (!g_ui.gridPanes.empty()) {
            const GridRectSelection& sel = State().RectSel;
            g_forgottenRowsStillKept = g_forgottenRowsStillKept || (sel.Rows.empty() && !sel.KeepIssueIds.empty());
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        ctx->SetRef(kGridWindow);
        const ImGuiKeyChord moves[] = {ImGuiKey_Space | ImGuiMod_Ctrl, ImGuiKey_DownArrow,
                                       ImGuiKey_DownArrow | ImGuiMod_Shift};
        for (const ImGuiKeyChord move : moves) {
            SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 3));
            GridRectSelection& sel = State().RectSel;
            sel.Rows = {3, 4};
            sel.PrimaryRow = 3;
            ctx->Yield(2);
            SPREADSHEET_REQUIRE(sel.Rows.size() == 2 && sel.KeepIssueIds.size() == 2);
            g_forgottenRowsStillKept = false;
            ctx->KeyPress(move);
            ctx->Yield(2);
            IM_CHECK_NO_RET(sel.Rows.empty());
            IM_CHECK_NO_RET(!g_forgottenRowsStillKept);
        }
        State().RectSel.Clear();
    };
}

// GridSpreadsheet/Undo_CtrlZOnAnEmptyGridLeavesOtherToasts (#2920): with no row shown, Ctrl+Z still belongs to the
// grid, so the newest toast, an edit made elsewhere, is not undone.
static void RegisterUndoOnEmptyGrid(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_CtrlZOnAnEmptyGridLeavesOtherToasts");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ClickCell(ctx, 1, 0));
        SmatchetToastManager::Instance().DismissAllLive();
        std::snprintf(Pane().gridSearchBuf, sizeof(Pane().gridSearchBuf), "%s", "zzqqxx no such title");
        SPREADSHEET_REQUIRE(StepUntil(ctx, 120, [] { return Pane().filteredIndices.empty(); }));
        ctx->Yield(2);

        const std::shared_ptr<bool> undone = std::make_shared<bool>(false);
        SmatchetToastManager::Instance().PushUndoable(
            "Another pane", "An edit made there", 6000, [undone] { *undone = true; }, nullptr);
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!*undone);
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 1);

        SmatchetToastManager::Instance().DismissAllLive();
        Pane().gridSearchBuf[0] = '\0';
        IM_CHECK_NO_RET(
            StepUntil(ctx, 120, [] { return static_cast<int>(Pane().filteredIndices.size()) == kFixtureRows; }));
    };
}

// GridSpreadsheet/Bulk_DeleteKeepsAFieldTheIssueTypeRequires (#2910): Jira says per issue type which fields must hold a
// value; Delete leaves such a cell alone and says why.
static void RegisterDeleteKeepsRequiredByType(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_DeleteKeepsAFieldTheIssueTypeRequires");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        const std::vector<TrackerField> fields = *app->GetAvailableFields();
        TrackerIssueTypeCreateMeta task;
        task.ProjectKey = "SMAT";
        task.IssueTypeName = "Task";
        task.RequiredFieldIds.insert("priority");
        app->SetFieldCatalog(fields, {}, {task}, std::string());
        ctx->Yield(5);

        const int priorityCol = ColumnOf("priority");
        SPREADSHEET_REQUIRE(priorityCol > 1);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 1));
        for (int col = 2; col <= priorityCol; ++col) {
            IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 1, col));
        }
        const std::string id = IdAtRow(1);
        const std::string priority = ValueOf(*app, id, "priority");
        SPREADSHEET_REQUIRE(!priority.empty());
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetToastManager::Instance().ClearHistory();
        ctx->KeyPress(ImGuiKey_Delete);
        ctx->Yield(30);
        IM_CHECK_NO_RET(ValueOf(*app, id, "priority") == priority);
        const ToastHistoryEntry* kept =
            toast_ui_test::FindToast(SmatchetLocalization::T("grid.clear.title", "Clear cells"));
        SPREADSHEET_REQUIRE(kept != nullptr);
        IM_CHECK_NO_RET(kept->Message.find("Priority") != std::string::npos); // it names the field that was kept

        app->SetFieldCatalog(fields, {}, {}, std::string());
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(5);
    };
}

// GridSpreadsheet/Undo_CtrlYAndCtrlShiftZRedo (#154)
static void RegisterRedo(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_CtrlYAndCtrlShiftZRedo");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 10));
        const std::string id = IdAtRow(10);
        const std::string original = SummaryOf(*app, id);
        // Waits for the value to land, then drops the toasts so the next chord is the grid's.
        const auto landed = [&](const std::string& summary) {
            const bool ok = StepUntil(ctx, 900, [&] { return SummaryOf(*app, id) == summary; });
            ctx->Yield(3);
            SmatchetToastManager::Instance().DismissAllLive();
            ctx->Yield(2);
            return ok;
        };
        const auto edit = [&](const char* text) {
            SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 10));
            ctx->KeyPress(ImGuiKey_F2);
            ctx->Yield(4);
            ctx->KeyCharsReplace(text);
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(4);
        };
        edit("Redo me");
        SPREADSHEET_REQUIRE(landed("Redo me"));

        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(landed(original));
        ctx->KeyPress(ImGuiKey_Y | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(landed("Redo me"));
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(landed(original));
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl | ImGuiMod_Shift);
        SPREADSHEET_REQUIRE(landed("Redo me"));

        // A new edit ends the redo chain.
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(landed(original));
        edit("Something else");
        SPREADSHEET_REQUIRE(landed("Something else"));
        ctx->KeyPress(ImGuiKey_Y | ImGuiMod_Ctrl);
        ctx->Yield(20);
        IM_CHECK_NO_RET(SummaryOf(*app, id) == "Something else");
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(landed(original));
    };
}

// GridSpreadsheet/Bulk_DeleteClearsAndCtrlXCutsThroughTheEditPipeline (#155)
static void RegisterClearAndCut(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_DeleteClearsAndCtrlXCutsThroughTheEditPipeline");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        const int priorityCol = ColumnOf("priority");
        SPREADSHEET_REQUIRE(priorityCol == 3);
        const auto settle = [&] {
            ctx->Yield(3);
            SmatchetToastManager::Instance().DismissAllLive();
            ctx->Yield(2);
        };

        // A summary must hold a value: Delete keeps it and says so.
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 1));
        const std::string kept = IdAtRow(1);
        const std::string keptSummary = SummaryOf(*app, kept);
        SmatchetToastManager::Instance().ClearHistory();
        ctx->KeyPress(ImGuiKey_Delete);
        ctx->Yield(20);
        IM_CHECK_NO_RET(SummaryOf(*app, kept) == keptSummary);
        const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
        IM_CHECK_NO_RET(std::any_of(history.begin(), history.end(), [](const ToastHistoryEntry& entry) {
            return entry.Title == SmatchetLocalization::T("grid.clear.title", "Clear cells") &&
                   entry.Message.find("these were kept") != std::string::npos;
        }));

        // Delete empties an emptiable cell, and Ctrl+Z puts it back.
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 1, 2));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 1, priorityCol));
        const std::string priority = PriorityOf(*app, kept);
        SPREADSHEET_REQUIRE(!priority.empty());
        ctx->KeyPress(ImGuiKey_Delete);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return ValueOf(*app, kept, "priority").empty(); }));
        SPREADSHEET_REQUIRE(SavedToastsReach(ctx, 1));
        settle();
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return PriorityOf(*app, kept) == priority; }));
        settle();

        // Ctrl+X copies, then clears.
        const std::string copied = ValueOf(*app, kept, "priority"); // the text the cell holds now
        ImGui::SetClipboardText("not copied yet");
        ctx->KeyPress(ImGuiKey_X | ImGuiMod_Ctrl);
        ctx->Yield(2);
        IM_CHECK_NO_RET(std::string(ImGui::GetClipboardText()) == copied + "\n");
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return ValueOf(*app, kept, "priority").empty(); }));
        SPREADSHEET_REQUIRE(SavedToastsReach(ctx, 1));
        settle();
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return PriorityOf(*app, kept) == priority; }));
        settle();

        // A range of two rows is cleared as one step: one Ctrl+Z gives each row its own value back.
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 4));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 4, 2));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 4, priorityCol));
        ctx->KeyPress(ImGuiKey_DownArrow | ImGuiMod_Shift);
        ctx->Yield(2);
        const std::vector<std::string> ids = IdsFrom(4, 2);
        const std::string first = PriorityOf(*app, ids[0]);
        const std::string second = PriorityOf(*app, ids[1]);
        SPREADSHEET_REQUIRE(!first.empty() && !second.empty() && first != second);
        ctx->KeyPress(ImGuiKey_Delete);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] {
            return ValueOf(*app, ids[0], "priority").empty() && ValueOf(*app, ids[1], "priority").empty();
        }));
        SPREADSHEET_REQUIRE(SavedToastsReach(ctx, 1));
        settle();
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(
            ctx, 900, [&] { return PriorityOf(*app, ids[0]) == first && PriorityOf(*app, ids[1]) == second; }));
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Undo_OneCtrlZAndCtrlYTakeATwoColumnPasteWhole (#154): a paste over two columns is two bulk jobs in
// one group. One Ctrl+Z takes both back, one Ctrl+Y redoes both, and the redo can be undone again.
static void RegisterGroupedBulkRedo(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_OneCtrlZAndCtrlYTakeATwoColumnPasteWhole");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        SPREADSHEET_REQUIRE(ColumnOf("priority") == 3); // ID, summary, status, priority

        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 8));
        const std::vector<std::string> ids = IdsFrom(8, 2);
        const std::vector<std::string> summaries = {SummaryOf(*app, ids[0]), SummaryOf(*app, ids[1])};
        const std::vector<std::string> priorities = {PriorityOf(*app, ids[0]), PriorityOf(*app, ids[1])};
        const auto pasted = [&] {
            return SummaryOf(*app, ids[0]) == "Group A" && SummaryOf(*app, ids[1]) == "Group B" &&
                   PriorityOf(*app, ids[0]) != priorities[0] && PriorityOf(*app, ids[1]) != priorities[1];
        };
        const auto restored = [&] {
            return SummaryOf(*app, ids[0]) == summaries[0] && SummaryOf(*app, ids[1]) == summaries[1] &&
                   PriorityOf(*app, ids[0]) == priorities[0] && PriorityOf(*app, ids[1]) == priorities[1];
        };
        // Both jobs have to finish before the next key: a group with a write still on its way is refused.
        const auto settle = [&] {
            IM_CHECK_NO_RET(StepUntil(ctx, 900, [] {
                return std::all_of(g_ui.bulkFieldEditJobs.begin(), g_ui.bulkFieldEditJobs.end(),
                                   [](const auto& job) { return job.second.Reported; });
            }));
            ctx->Yield(5);
            SmatchetToastManager::Instance().DismissAllLive();
            ctx->Yield(2);
        };

        ImGui::SetClipboardText("Group A\tignored\tTrivial\nGroup B\tignored\tTrivial\n");
        ctx->KeyPress(ImGuiKey_V | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, pasted));
        settle();

        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, restored));
        settle();

        ctx->KeyPress(ImGuiKey_Y | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, pasted));
        settle();

        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, restored));
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Bulk_BlockOverAnUpwardRangeStartsAtItsTop
// A range grown upwards leaves the active cell at its bottom: a block still starts at the range's top-left cell. The
// blank line another app ends its text with is not a row, so the cell below the block keeps its value.
static void RegisterPasteOverUpwardRange(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_BlockOverAnUpwardRangeStartsAtItsTop");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 5));
        ctx->KeyPress(ImGuiKey_UpArrow | ImGuiMod_Shift, 2);
        ctx->Yield(2);
        SPREADSHEET_REQUIRE(ActiveAt(5, 1) && State().RectSel.MinRow() == 3 && State().RectSel.MaxRow() == 5);
        const std::vector<std::string> ids = IdsFrom(3, 4);
        const std::string thirdBefore = SummaryOf(*app, ids[2]);
        const std::string belowBefore = SummaryOf(*app, ids[3]);
        SPREADSHEET_REQUIRE(!thirdBefore.empty() && !belowBefore.empty());
        ImGui::SetClipboardText("Upward A\r\nUpward B\r\n\r\n");
        ctx->KeyPress(ImGuiKey_V | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(
            ctx, 900, [&] { return SummaryOf(*app, ids[0]) == "Upward A" && SummaryOf(*app, ids[1]) == "Upward B"; }));
        ctx->Yield(10);
        IM_CHECK_NO_RET(SummaryOf(*app, ids[2]) == thirdBefore);
        IM_CHECK_NO_RET(SummaryOf(*app, ids[3]) == belowBefore);
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Bulk_CtrlEnterOnACellFilteredAwayStillSaves
// The edited row left the view between Ctrl+Enter and the frame that runs it: its value is sent for that issue alone.
static void RegisterApplyToHiddenCell(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_CtrlEnterOnACellFilteredAwayStillSaves");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        const std::string hidden = IdAtRow(8);
        ctx->ItemInput("##GridFilter");
        ctx->KeyCharsReplace("SMAT-5");
        ctx->Yield(3);
        const int shown = static_cast<int>(Pane().filteredIndices.size());
        SPREADSHEET_REQUIRE(shown > 0 && shown < kFixtureRows && RowOf(hidden.c_str()) < 0);
        const std::string shownId = IdAtRow(0);
        const std::string shownBefore = SummaryOf(*app, shownId);
        State().ClearBulkCommand();
        State().BulkCommand = GridBulkCommand::ApplyValue;
        State().BulkIssueId = hidden;
        State().BulkFieldId = "summary";
        State().BulkValue = "Saved while hidden";
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return SummaryOf(*app, hidden) == "Saved while hidden"; }));
        IM_CHECK_NO_RET(SummaryOf(*app, shownId) == shownBefore);

        // A filter that leaves no row at all.
        ctx->ItemInput("##GridFilter");
        ctx->KeyCharsReplace("nothing matches this text");
        ctx->Yield(3);
        SPREADSHEET_REQUIRE(Pane().filteredIndices.empty());
        State().BulkCommand = GridBulkCommand::ApplyValue;
        State().BulkIssueId = hidden;
        State().BulkFieldId = "summary";
        State().BulkValue = "Saved with no row shown";
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return SummaryOf(*app, hidden) == "Saved with no row shown"; }));
        ctx->ItemInput("##GridFilter");
        ctx->KeyPress(ImGuiKey_A | ImGuiMod_Ctrl);
        ctx->KeyPress(ImGuiKey_Delete);
        ctx->Yield(3);
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Bulk_ParkedWriteOfAClosedPaneIsDropped
static void RegisterParkedWriteOfClosedPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_ParkedWriteOfAClosedPaneIsDropped");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        g_ui.pendingBulkConfirm = PendingBulkConfirm();
        g_ui.pendingBulkConfirm.Active = true;
        g_ui.pendingBulkConfirm.PaneId = "a pane that was closed";
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.pendingBulkConfirm.Active);
        g_ui.pendingBulkConfirm = PendingBulkConfirm();
    };
}

// GridSpreadsheet/Bulk_ValuesUndoCannotWriteBackAreNotRecorded: a bulk row follows a single edit's rule. A date that is
// set is not recorded, nor is a user field without an option list (its display name is not what the tracker takes).
static void RegisterBulkDateNotRecorded(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Bulk_ValuesUndoCannotWriteBackAreNotRecorded");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        TrackerField due;
        due.Id = "duedate";
        due.Name = "Due date";
        const std::vector<std::string> ids = IdsFrom(10, 2);
        const std::size_t recorded = g_ui.gridUndo.Size();
        SPREADSHEET_REQUIRE(StartBulkFieldEdit(*app, g_ui, Pane().id, due, ids, std::vector<std::string>{"2027-01-05"},
                                               smatchet::grid::bulk::BulkMode::Replace, false) != 0);
        IM_CHECK_NO_RET(g_ui.gridUndo.Size() == recorded);
        // The rows were really sent, so the unchanged history is the rule's doing.
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] {
            return ValueOf(*app, ids[0], "duedate") == "2027-01-05" && ValueOf(*app, ids[1], "duedate") == "2027-01-05";
        }));
        TrackerField reviewer;
        reviewer.Id = "customfield_reviewer";
        reviewer.Name = "Reviewer";
        reviewer.Type = "user";
        SPREADSHEET_REQUIRE(StartBulkFieldEdit(*app, g_ui, Pane().id, reviewer, ids,
                                               std::vector<std::string>{"someone"},
                                               smatchet::grid::bulk::BulkMode::Replace, false) != 0);
        IM_CHECK_NO_RET(g_ui.gridUndo.Size() == recorded);
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Undo_CtrlZIsLeftToAnOpenPopup: while a popup is open Ctrl+Z undoes no toast.
static void RegisterUndoLeftToPopup(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_CtrlZIsLeftToAnOpenPopup");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        const std::shared_ptr<bool> undone = std::make_shared<bool>(false);
        SmatchetToastManager::Instance().PushUndoable(
            "Kept", "Something you can undo", 60000, [undone] { *undone = true; }, [] {});
        ctx->ItemClick("Sort By \xE2\x86\x95");
        ctx->Yield(2);
        SPREADSHEET_REQUIRE(ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!*undone);
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().LiveUndoableCount() == 1);
        ctx->PopupCloseAll();
        ctx->Yield(2);
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// GridSpreadsheet/Edit_TypingRightAfterEscStillEditsTheCell: Esc in the grid moves ImGui's keyboard cursor onto the
// table itself, which is not a toolbar control, so the next typed character still starts an edit. Characters that come
// in the frames the editor opens in are kept in order.
static void RegisterTypingAfterEsc(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_TypingRightAfterEscStillEditsTheCell");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        SPREADSHEET_REQUIRE(ActiveAt(2, 1));
        for (const char* key : {"a", "b", "c", "d", "e"}) {
            ctx->KeyChars(key); // one frame each
        }
        ctx->Yield(4);
        IM_CHECK_NO_RET(EditingSummaryAt(2));
        IM_CHECK_STR_EQ_NO_RET(State().EditText.c_str(), "abcde");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);

        // Enter opens on the whole value selected; a character in the next frame replaces it.
        SPREADSHEET_REQUIRE(ActiveAt(2, 1));
        ctx->KeySetEx(ImGuiKey_Enter, true, 0.0f);
        ctx->Yield();
        ctx->KeyChars("x");
        ctx->KeySetEx(ImGuiKey_Enter, false, 0.0f);
        ctx->KeyChars("y");
        ctx->Yield(4);
        IM_CHECK_NO_RET(EditingSummaryAt(2));
        IM_CHECK_STR_EQ_NO_RET(State().EditText.c_str(), "xy");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
    };
}

// GridSpreadsheet/Edit_ATypedKeyReachesTheDropdownFilter
static void RegisterTypedKeyFiltersDropdown(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_ATypedKeyReachesTheDropdownFilter");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        const int priorityCol = ColumnOf("priority");
        SPREADSHEET_REQUIRE(priorityCol > 1);
        ctx->KeyPress(ImGuiKey_RightArrow, priorityCol - 1);
        ctx->Yield(3);
        SPREADSHEET_REQUIRE(ActiveAt(2, priorityCol));
        ctx->KeyChars("h");
        ctx->Yield(6);
        SPREADSHEET_REQUIRE(!State().EditArmedKey.empty());
        // The dropdown's filter box is the active text field and holds the character that opened it.
        const ImGuiInputTextState* text = ImGui::GetInputTextState(GImGui->ActiveId);
        SPREADSHEET_REQUIRE(text != nullptr);
        IM_CHECK_STR_EQ_NO_RET(text->TextA.Data, "h");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
    };
}

// GridSpreadsheet/Edit_SpaceOnAToolbarButtonPressesItAndStartsNoEdit
// ImGui's keyboard cursor is on a toolbar button (Tab from the search box gets there): Space presses the button. An
// arrow key puts the keyboard back on the grid, and a typed character edits the active cell again.
static void RegisterToolbarKeepsSpace(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_SpaceOnAToolbarButtonPressesItAndStartsNoEdit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        const char* const kSortBy = "Sort By \xE2\x86\x95";
        ctx->NavMoveTo(kSortBy);
        ImGui::SetNavCursorVisible(true);
        ctx->Yield(2);
        SPREADSHEET_REQUIRE(GImGui->NavId == ctx->ItemInfo(kSortBy).ID);
        ctx->KeyPress(ImGuiKey_Space);
        ctx->Yield(3);
        IM_CHECK_NO_RET(ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
        IM_CHECK_NO_RET(State().EditingId.empty() && State().KeyEditKind == GridEditStart::None);
        ImGui::ClosePopupsOverWindow(nullptr, false);
        ctx->Yield(3);
        // Shift+Space there selects no row either.
        ctx->NavMoveTo(kSortBy);
        ImGui::SetNavCursorVisible(true);
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Space | ImGuiMod_Shift);
        ctx->Yield(3);
        IM_CHECK_NO_RET(State().RectSel.Rows.empty());
        ImGui::ClosePopupsOverWindow(nullptr, false);
        ctx->Yield(3);

        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield(3);
        SPREADSHEET_REQUIRE(ActiveAt(3, 1));
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(4);
        IM_CHECK_NO_RET(EditingSummaryAt(3));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
    };
}

// GridSpreadsheet/Undo_ClickAwayFromAnUntouchedRejectedValueSendsNothing
static void RegisterRejectedClickAway(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_ClickAwayFromAnUntouchedRejectedValueSendsNothing");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 6));
        const std::string id = IdAtRow(6);
        const std::string original = SummaryOf(*app, id);
        const std::string key = CellWriteKey(app->PaneCacheBackendKey(Pane().id), id, "summary");
        CellWriteFeedback rejected;
        rejected.State = CellWriteState::Error;
        rejected.Message = "Summary is too long.";
        rejected.RejectedValue = "refused once";
        g_ui.cellFeedbackByKey[key] = rejected;
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == id && State().EditText == "refused once");
        SPREADSHEET_REQUIRE(ClickCell(ctx, 2, 0));
        ctx->Yield(60);
        IM_CHECK_NO_RET(State().EditingId.empty());
        IM_CHECK_NO_RET(SummaryOf(*app, id) == original);
        IM_CHECK_NO_RET(g_ui.cellFeedbackByKey[key].RejectedValue == "refused once"); // still there for the next open

        // Enter is the user's decision to try again: the value is sent.
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 6));
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == id);
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return SummaryOf(*app, id) == "refused once"; }));
        g_ui.cellFeedbackByKey.erase(key);
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// ---- Edit menu (audit #159) ----------------------------------------------------------------------------------------

const char* const kMainMenuBar = "//##MainMenuBar";

// Opens a top-level menu of the main menu bar; its items resolve under `//$FOCUSED/` until it closes.
static void OpenMainMenu(ImGuiTestContext* ctx, const char* menu) {
    ctx->MenuClick((std::string(kMainMenuBar) + "/" + menu).c_str());
    ctx->Yield();
}

static void CloseOpenMenu(ImGuiTestContext* ctx) {
    ctx->KeyPress(ImGuiKey_Escape);
    ctx->Yield(2);
}

// The items of the open menu, found by their label. A one-by-one `ItemInfo` lookup only sees an item a frame after it
// is first asked for; gathering the popup's items once sees them all in the current frame.
static bool OpenMenuItem(ImGuiTestContext* ctx, const char* name, ImGuiTestItemInfo* out) {
    ImGuiTestItemList items;
    ctx->GatherItems(&items, "//$FOCUSED", 2);
    for (const ImGuiTestItemInfo& item : items) {
        if (std::strcmp(item.DebugLabel, name) == 0) {
            *out = item;
            return true;
        }
    }
    return false;
}

static bool OpenMenuItemExists(ImGuiTestContext* ctx, const char* name) {
    ImGuiTestItemInfo item;
    return OpenMenuItem(ctx, name, &item);
}

// True when item `name` of the open menu is drawn and not greyed out.
static bool OpenMenuItemOn(ImGuiTestContext* ctx, const char* name) {
    ImGuiTestItemInfo item;
    return OpenMenuItem(ctx, name, &item) && (item.ItemFlags & ImGuiItemFlags_Disabled) == 0;
}

static void ClickMenuItem(ImGuiTestContext* ctx, const char* menu, const char* item) {
    ctx->MenuClick((std::string(kMainMenuBar) + "/" + menu + "/" + item).c_str());
    ctx->Yield(2);
}

// GridSpreadsheet/Menu_EditItemsRunTheSamePathsAsTheKeys (#159).
static void RegisterEditMenu(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Menu_EditItemsRunTheSamePathsAsTheKeys");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        struct ReachableRestore {
            bool Previous;
            ~ReachableRestore() { g_ui.cfg.BackendHasBeenReachable = Previous; }
        } restoreReachable{g_ui.cfg.BackendHasBeenReachable};
        g_ui.cfg.BackendHasBeenReachable = true; // a first-launch lock would grey out the menus
        ctx->SetRef(kGridWindow);
        SmatchetToastManager::Instance().DismissAllLive();
        g_ui.gridUndo = smatchet::grid::undo::History(); // an earlier test's entries are not this test's
        g_ui.gridUndoContext.clear();
        const auto settle = [&] {
            ctx->Yield(3);
            SmatchetToastManager::Instance().DismissAllLive();
            ctx->Yield(2);
        };

        // Items: Edit holds the six in order, Selection keeps only Clear Selection, File ends with Exit.
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        OpenMainMenu(ctx, "Edit");
        const char* const editItems[] = {"Undo", "Redo", "Cut", "Copy", "Paste", "Select All"};
        float lastY = -1.0f;
        for (const char* name : editItems) {
            ImGuiTestItemInfo item;
            IM_CHECK_NO_RET(OpenMenuItem(ctx, name, &item));
            IM_CHECK_NO_RET(item.RectFull.Min.y > lastY);
            lastY = item.RectFull.Min.y;
        }
        // Nothing to undo or redo, and a cell is active (a move makes it the selection): everything else is on.
        IM_CHECK_NO_RET(!OpenMenuItemOn(ctx, "Undo"));
        IM_CHECK_NO_RET(!OpenMenuItemOn(ctx, "Redo"));
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Cut"));
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Copy"));
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Paste"));
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Select All"));
        CloseOpenMenu(ctx);
        // Esc drops the selection and keeps the active cell: Copy goes off, Cut and Paste stay on the active cell.
        State().RectSel.ClearAll();
        ctx->Yield(2);
        OpenMainMenu(ctx, "Edit");
        IM_CHECK_NO_RET(!OpenMenuItemOn(ctx, "Copy"));
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Cut"));
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Paste"));
        CloseOpenMenu(ctx);
        OpenMainMenu(ctx, "Selection");
        IM_CHECK_NO_RET(OpenMenuItemExists(ctx, "Clear Selection"));
        IM_CHECK_NO_RET(!OpenMenuItemExists(ctx, "Select All"));
        IM_CHECK_NO_RET(!OpenMenuItemExists(ctx, "Copy Selection"));
        CloseOpenMenu(ctx);
        OpenMainMenu(ctx, "File");
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Exit")); // not clicked: that would end the run
        CloseOpenMenu(ctx);

        // Paste writes the clipboard onto the active cell; Undo takes it back, Redo puts it back.
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 2));
        const std::string issue = IdAtRow(2);
        const std::string before = SummaryOf(*app, issue);
        ImGui::SetClipboardText("Menu paste");
        ClickMenuItem(ctx, "Edit", "Paste");
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return SummaryOf(*app, issue) == "Menu paste"; }));
        SPREADSHEET_REQUIRE(SavedToastsReach(ctx, 1));
        settle();
        OpenMainMenu(ctx, "Edit");
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Undo"));
        IM_CHECK_NO_RET(!OpenMenuItemOn(ctx, "Redo"));
        CloseOpenMenu(ctx);
        ClickMenuItem(ctx, "Edit", "Undo");
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return SummaryOf(*app, issue) == before; }));
        settle();
        OpenMainMenu(ctx, "Edit");
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Redo"));
        CloseOpenMenu(ctx);
        ClickMenuItem(ctx, "Edit", "Redo");
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return SummaryOf(*app, issue) == "Menu paste"; }));
        SPREADSHEET_REQUIRE(SavedToastsReach(ctx, 1));
        settle();
        ClickMenuItem(ctx, "Edit", "Undo");
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return SummaryOf(*app, issue) == before; }));
        settle();

        // Cut copies the cell, clears it through the pipeline and one Undo restores it.
        const int priorityCol = ColumnOf("priority");
        SPREADSHEET_REQUIRE(priorityCol == 3);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 1));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 1, 2));
        IM_CHECK_NO_RET(PressMoves(ctx, ImGuiKey_RightArrow, 1, priorityCol));
        const std::string kept = IdAtRow(1);
        const std::string priority = PriorityOf(*app, kept);
        const std::string shown = ValueOf(*app, kept, "priority");
        SPREADSHEET_REQUIRE(!priority.empty());
        ImGui::SetClipboardText("not copied yet");
        ClickMenuItem(ctx, "Edit", "Cut");
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return ValueOf(*app, kept, "priority").empty(); }));
        IM_CHECK_NO_RET(std::string(ImGui::GetClipboardText()) == shown + "\n");
        SPREADSHEET_REQUIRE(SavedToastsReach(ctx, 1));
        settle();
        ClickMenuItem(ctx, "Edit", "Undo");
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return PriorityOf(*app, kept) == priority; }));
        settle();

        // Copy needs a selection and fills the clipboard with it.
        SPREADSHEET_REQUIRE(SelectSummaryRange(ctx, 3, 2));
        const std::vector<std::string> ids = IdsFrom(3, 2);
        OpenMainMenu(ctx, "Edit");
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Copy"));
        CloseOpenMenu(ctx);
        ImGui::SetClipboardText("not copied yet");
        ClickMenuItem(ctx, "Edit", "Copy");
        const std::string copied = ImGui::GetClipboardText();
        IM_CHECK_NO_RET(copied.find(SummaryOf(*app, ids[0])) != std::string::npos);
        IM_CHECK_NO_RET(copied.find(SummaryOf(*app, ids[1])) != std::string::npos);

        // Select All selects every row.
        ClickMenuItem(ctx, "Edit", "Select All");
        IM_CHECK_NO_RET(static_cast<int>(State().RectSel.Rows.size()) == kFixtureRows);

        // Read-only mode greys out the write items.
        g_ui.cfg.ReadOnlyMode = true;
        ctx->Yield(2);
        OpenMainMenu(ctx, "Edit");
        IM_CHECK_NO_RET(!OpenMenuItemOn(ctx, "Cut"));
        IM_CHECK_NO_RET(!OpenMenuItemOn(ctx, "Paste"));
        IM_CHECK_NO_RET(!OpenMenuItemOn(ctx, "Undo"));
        IM_CHECK_NO_RET(OpenMenuItemOn(ctx, "Select All"));
        CloseOpenMenu(ctx);
        g_ui.cfg.ReadOnlyMode = false;
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

// ---- Text longer than the editor's old 512-byte buffer (audit #36) --------------------------------------------------

// GridSpreadsheet/Edit_LongTextStaysWhole: a rejected value comes back whole, a long value saves whole, and a character
// typed right after F2 is not dropped because the value is long.
static void RegisterLongText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Edit_LongTextStaysWhole");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 4));
        const std::string a = IdAtRow(4);
        const std::string original = SummaryOf(*app, a);
        const std::string key = CellWriteKey(app->PaneCacheBackendKey(Pane().id), a, "summary");
        const std::string refused(600, 'r');
        CellWriteFeedback rejected;
        rejected.State = CellWriteState::Error;
        rejected.Message = "Summary is too long.";
        rejected.RejectedValue = refused;
        g_ui.cellFeedbackByKey[key] = rejected;
        ctx->KeyPress(ImGuiKey_F2);
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == a);
        IM_CHECK_NO_RET(State().EditText == refused);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
        g_ui.cellFeedbackByKey.erase(key);

        const std::string value(700, 'v');
        ctx->KeyPress(ImGuiKey_Enter); // the value is selected, so the paste replaces it
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == a);
        ImGui::SetClipboardText(value.c_str());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->KeyPress(ImGuiKey_Enter);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 600, [&] { return SummaryOf(*app, a) == value; }));
        ctx->Yield(4);

        State().RequestKeyEdit(GridEditStart::CaretAtEnd, a, "summary", "x");
        ctx->Yield(4);
        SPREADSHEET_REQUIRE(State().EditingId == a);
        IM_CHECK_NO_RET(State().EditText == value + "x");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        IM_CHECK_NO_RET(StepUntil(ctx, 900, [&] { return SummaryOf(*app, a) == original; }));
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetToastManager::Instance().ClearHistory();
    };
}

// ---- One toast for a run of saved edits (audit #34) ----------------------------------------------------------------

// Edits the active summary cell and waits until the tracker has it. The active cell moves down.
static bool EditActiveSummary(ImGuiTestContext* ctx, AppController& app, const std::string& id, const char* text) {
    ctx->KeyPress(ImGuiKey_F2);
    ctx->Yield(4);
    if (State().EditingId != id) {
        return false;
    }
    ctx->KeyCharsReplace(text);
    ctx->KeyPress(ImGuiKey_Enter);
    ctx->Yield(4);
    const bool saved = StepUntil(ctx, 600, [&] { return SummaryOf(app, id) == text; });
    ctx->Yield(3);
    return saved;
}

// The text of the newest toast, from the notification history.
static std::string NewestToastMessage() {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    return history.empty() ? std::string() : history.back().Message; // whole history: for the log
}

// The texts of the toasts in the history that say an edit was saved, oldest first. A background sync adds its own
// toasts.
static std::vector<std::string> SavedToastMessages() {
    std::vector<std::string> messages;
    for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
        if (entry.Message.find("saved to Tracker") != std::string::npos) {
            messages.push_back(entry.Message);
        }
    }
    return messages;
}

// GridSpreadsheet/Undo_ARunOfEditsKeepsOneToast
static void RegisterSavedRunToast(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "Undo_ARunOfEditsKeepsOneToast");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope;
        ctx->SetRef(kGridWindow);
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        SPREADSHEET_REQUIRE(ActivateSummaryCell(ctx, 5));
        toasts.DismissAllLive();
        toasts.ClearHistory();
        const std::string a = IdAtRow(5);
        const std::string originalA = SummaryOf(*app, a);
        SPREADSHEET_REQUIRE(EditActiveSummary(ctx, *app, a, "Run A"));
        SPREADSHEET_REQUIRE(SavedToastsReach(ctx, 1));
        const std::vector<std::string> single = SavedToastMessages();
        SPREADSHEET_REQUIRE(single.size() == 1);
        const std::string b = State().ActiveIssueId;
        SPREADSHEET_REQUIRE(!b.empty() && b != a);
        const std::string originalB = SummaryOf(*app, b);
        SPREADSHEET_REQUIRE(EditActiveSummary(ctx, *app, b, "Run B"));
        SPREADSHEET_REQUIRE(StepUntil(ctx, 600, [&] { return SavedToastMessages() != single; }));

        // The second save updated the first toast: it counts both and names the one its Undo takes back.
        IM_CHECK_EQ_NO_RET(static_cast<int>(toasts.LiveUndoableCount()), 1);
        IM_CHECK_NO_RET(!toasts.HasLive(SmatchetLocalization::T("toast.success", "Success"), single.front()));
        const std::vector<std::string> run = SavedToastMessages();
        SPREADSHEET_REQUIRE(run.size() == 1);
        IM_CHECK_NO_RET(run.front().find('2') != std::string::npos);
        IM_CHECK_NO_RET(run.front().find(b + ", Summary") != std::string::npos);

        // Undo takes back exactly that one, and the toast that described it goes.
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        SPREADSHEET_REQUIRE(StepUntil(ctx, 900, [&] { return SummaryOf(*app, b) == originalB; }));
        IM_CHECK_NO_RET(SummaryOf(*app, a) == "Run A");
        IM_CHECK_EQ_NO_RET(static_cast<int>(toasts.LiveUndoableCount()), 0);
        ctx->Yield(5);

        // The edits before it are still in the grid's own undo history.
        ctx->KeyPress(ImGuiKey_Z | ImGuiMod_Ctrl);
        const bool undone = StepUntil(ctx, 900, [&] { return SummaryOf(*app, a) == originalA; });
        if (!undone) {
            ctx->LogError("newest toast: %s", NewestToastMessage().c_str()); // says why an undo was refused, if it was
        }
        IM_CHECK_NO_RET(undone);
        toasts.DismissAllLive();
        toasts.ClearHistory();
    };
}

// ---- Read-only cells and columns (audit #35) -----------------------------------------------------------------------

static ImGuiMouseCursor s_cursorShown = ImGuiMouseCursor_Arrow;

// The cursor the frame asked for: a test body runs after the next frame has already reset it.
class CursorWatch {
  public:
    CursorWatch() {
        ImGuiContextHook hook;
        hook.Type = ImGuiContextHookType_EndFramePre;
        hook.Callback = [](ImGuiContext*, ImGuiContextHook*) { s_cursorShown = ImGui::GetMouseCursor(); };
        m_Id = ImGui::AddContextHook(GImGui, &hook);
    }
    ~CursorWatch() { ImGui::RemoveContextHook(GImGui, m_Id); }
    CursorWatch(const CursorWatch&) = delete;
    CursorWatch& operator=(const CursorWatch&) = delete;

  private:
    ImGuiID m_Id = 0;
};

// Rests the mouse near the left edge of a cell, over its text, until a tooltip had time to come up. Scrolls the column
// into view first: on a narrow window the later columns start past the right edge.
static bool HoverCell(ImGuiTestContext* ctx, int row, int col) {
    const ImGuiTable* table = GridTable();
    if (table == nullptr || col < 0 || col >= table->ColumnsCount) {
        return false;
    }
    ImGui::SetScrollX(table->InnerWindow, 0.0f);
    ctx->Yield(2);
    const float past = table->Columns[col].MaxX - table->InnerClipRect.Max.x;
    if (past > 0.0f) {
        ImGui::SetScrollX(table->InnerWindow, past);
        ctx->Yield(2);
    }
    ImRect rect;
    if (!CellRect(ctx, row, col, &rect)) {
        return false;
    }
    ctx->MouseMoveToPos(ImVec2(rect.Min.x + 14.0f, rect.GetCenter().y));
    ctx->SleepNoSkip(1.0f, 1.0f / 30.0f);
    return true;
}

// GridSpreadsheet/ReadOnly_CellsShowTheCursorAndTheReason
static void RegisterReadOnlyCells(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridSpreadsheet", "ReadOnly_CellsShowTheCursorAndTheReason");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = nullptr;
        if (!PrepareGrid(ctx, &app)) {
            return;
        }
        BucketE::UiTestWriteScope writeScope; // read-only mode off for the span of the test
        SmatchetToastManager::Instance().DismissAllLive();
        const CursorWatch watch;
        const int status = ColumnOf("status"); // not in the fixture's field catalog
        SPREADSHEET_REQUIRE(status > 0);
        SPREADSHEET_REQUIRE(HoverCell(ctx, 2, status));
        IM_CHECK_EQ_NO_RET(s_cursorShown, ImGuiMouseCursor_NotAllowed);
        IM_CHECK_STR_EQ_NO_RET(ReadOnlyReasonDrawnForTest().c_str(),
                               "Read-only: this field's details are not loaded from the tracker.");

        SPREADSHEET_REQUIRE(HoverCell(ctx, 2, 1));
        IM_CHECK_NE_NO_RET(s_cursorShown, ImGuiMouseCursor_NotAllowed);
        IM_CHECK_STR_EQ_NO_RET(ReadOnlyReasonDrawnForTest().c_str(), "");

        // The same cell in read-only mode names the mode.
        g_ui.cfg.ReadOnlyMode = true;
        ctx->Yield(2);
        SPREADSHEET_REQUIRE(HoverCell(ctx, 3, 1));
        IM_CHECK_EQ_NO_RET(s_cursorShown, ImGuiMouseCursor_NotAllowed);
        IM_CHECK_STR_EQ_NO_RET(ReadOnlyReasonDrawnForTest().c_str(),
                               "Read-only: Read-Only Mode is on. Turn it off in the File menu or Preferences.");
        g_ui.cfg.ReadOnlyMode = false;
        ctx->Yield(2);
    };
}

static TicketGridColumn HeaderColumn(const char* label, bool readOnly) {
    TicketGridColumn column;
    column.ColumnKind = TicketGridColumn::Kind::FieldValue;
    column.Label = label;
    column.FieldId = label;
    column.CatalogResolved = true;
    column.CatalogReadOnly = readOnly;
    column.Plan = readOnly ? TicketGridColumn::RenderPlan::PlainText : TicketGridColumn::RenderPlan::TextEditor;
    column.NeedsAllowEditsCheck = !readOnly;
    return column;
}

static ImRect s_headerRect[2];
static ImGuiID s_headerId[2];

// GridReadOnlyHeader/LockOnReadOnlyColumnsOnly: the header row as the grid draws it, over a read-only and an editable
// column (the fixture's catalog has no read-only field).
static void RegisterReadOnlyHeader(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GridReadOnlyHeader", "LockOnReadOnlyColumnsOnly");
    t->GuiFunc = [](ImGuiTestContext*) {
        ImGui::SetNextWindowSize(ImVec2(420, 120), ImGuiCond_Appearing);
        if (ImGui::Begin("SmatchetTest::ReadOnlyHeader", nullptr,
                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings) &&
            ImGui::BeginTable("t", 2, ImGuiTableFlags_Sortable)) {
            const TicketGridColumn columns[] = {HeaderColumn("Created", true), HeaderColumn("Summary", false)};
            ImGui::TableSetupColumn("Created");
            ImGui::TableSetupColumn("Summary");
            ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
            for (int i = 0; i < 2; ++i) {
                ImGui::TableSetColumnIndex(i);
                ImGui::PushID(columns[i].Label.c_str());
                ImGui::TableHeader(columns[i].Label.c_str());
                const ImVec2 min = ImGui::GetItemRectMin();
                const ImVec2 max = ImGui::GetItemRectMax();
                s_headerRect[i] = ImRect(min, max);
                s_headerId[i] = ImGui::GetItemID();
                DrawGridHeaderTooltip(columns[i]);
                DrawGridHeaderLock(columns[i], min.x, min.y, max.x, max.y);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ctx->Yield(3);
        ImGuiTestItemList items;
        ctx->GatherItems(&items, "//SmatchetTest::ReadOnlyHeader", 99);
        std::vector<ImRect> locks;
        for (const ImGuiTestItemInfo& item : items) {
            if (item.RectFull.GetWidth() > 0.0f && item.RectFull.GetWidth() < ImGui::GetFontSize()) {
                locks.push_back(item.RectFull);
            }
        }
        IM_CHECK_EQ(static_cast<int>(locks.size()), 1);
        IM_CHECK_NO_RET(s_headerRect[0].Contains(locks.front()));

        // The lock takes no click: the header under it sorts.
        ctx->MouseMoveToPos(locks.front().GetCenter());
        ctx->Yield();
        IM_CHECK_EQ(GImGui->HoveredId, s_headerId[0]);
    };
}

extern "C" void SmatchetRegisterGridSpreadsheetKeysTests(ImGuiTestEngine* engine) {
    RegisterArrowKeys(engine);
    RegisterEdgeJumps(engine);
    RegisterCellMoveForgetsRows(engine);
    RegisterUndoOnEmptyGrid(engine);
    RegisterDeleteKeepsRequiredByType(engine);
    RegisterRedo(engine);
    RegisterClearAndCut(engine);
    RegisterGroupedBulkRedo(engine);
    RegisterEditMenu(engine);
    RegisterScrollIntoView(engine);
    RegisterClickOverHiddenCells(engine);
    RegisterPageStepWhenScrolled(engine);
    RegisterDragSelects(engine);
    RegisterIdentity(engine);
    RegisterCacheReadOrder(engine);
    RegisterSingleClickPreference(engine);
    RegisterEditOpens(engine);
    RegisterSearchKeyOpensNoEditor(engine);
    RegisterReboundSearchKeyOpensNoEditor(engine);
    RegisterSearchKeyKeepsCharacterForPopup(engine);
    RegisterEditUndoRestoresReplaced(engine);
    RegisterLongTextUndoRestoresReplaced(engine);
    RegisterEditOpensDropdown(engine);
    RegisterEditOnClippedColumn(engine);
    RegisterEditF2ThenTypedOnClippedColumn(engine);
    RegisterEditFinishes(engine);
    RegisterUndoSingle(engine);
    RegisterUndoForeignToast(engine);
    RegisterToastUndoClickSurvivesAnOlderToastEnding(engine);
    RegisterToastClickSurvivesANewToast(engine);
    RegisterErrorToastClickKeepsItsMeaning(engine);
    RegisterToastClickIsNotForTheNextInItsSlot(engine);
    RegisterToastUndoClickSurvivesTheSlideIn(engine);
    RegisterToastUndoClickIsForThePressedEdit(engine);
    RegisterUndoBulk(engine);
    RegisterRejectedValue(engine);
    RegisterApplyToSelection(engine);
    RegisterPaste(engine);
    RegisterFillDown(engine);
    RegisterBulkConfirm(engine);
    RegisterBulkConfirmSafeDefault(engine);
    RegisterExportSelection(engine);
    RegisterExportOneCell(engine);
    RegisterBulkConfirmSingleCellSkip(engine);
    RegisterPasteOverUpwardRange(engine);
    RegisterApplyToHiddenCell(engine);
    RegisterParkedWriteOfClosedPane(engine);
    RegisterBulkDateNotRecorded(engine);
    RegisterUndoLeftToPopup(engine);
    RegisterTypingAfterEsc(engine);
    RegisterTypedKeyFiltersDropdown(engine);
    RegisterToolbarKeepsSpace(engine);
    RegisterRejectedClickAway(engine);
    RegisterLongText(engine);
    RegisterSavedRunToast(engine);
    RegisterReadOnlyCells(engine);
    RegisterReadOnlyHeader(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
