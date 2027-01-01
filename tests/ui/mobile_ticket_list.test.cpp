// mobile_ticket_list.test.cpp — bucket-E, the ticket list as a phone shows it right after the first connect
// (docs/plans/active/android-phone-shell-polish.md).
//
// The window is given the size of the Android emulator's app area in density-independent pixels (1080x1920 at 2.625,
// less the system bars), with the phone's defaults: mobile shell, comfortable touch density, 16 pt text. Every layout
// value scales with the density, so what fits here is what fits on the phone.
//
// Needs the grid-spreadsheet fixture (60 issues) named by SMATCHET_TEST_JIRA_BACKEND_FIXTURE;
// scripts/dev/test-ui-grid-spreadsheet.sh sets it. Skips cleanly without it.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "FakeNetworkSwitch.h"
#include "FilterDropdown.h"
#include "CachedTicketTypes.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "UiTestWriteScope.h"
#include "GridPane.h"
#include "SmatchetLocalizedImGui.h"
#include "SmatchetUiModeIds.h"
#include "SmatchetUiSession.h"
#include "SpreadsheetState.h"
#include "TicketGridModel.h"
#include "TouchCellEditGesture.h"
#include "Ui/SmatchetImGuiFonts.h"
#include "Ui/SmatchetFieldRender.h"
#include "Ui/SmatchetGridReadOnlyCue.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SmatchetTheme.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetViewSwitchTooltip.h"

#include "IconsFontAwesome6.h"
// Before the test engine: it brings in windows.h, whose Yield macro the engine header removes again.
#include <ghc/filesystem.hpp>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace {

const char* const kListWindow = "Issues###MobileGridList";
constexpr int kFixtureRows = 60;
constexpr float kPhoneWidth = 411.0f;
constexpr float kPhoneHeight = 659.0f;

#define PHONE_REQUIRE(cond)                                                                                            \
    do {                                                                                                               \
        const bool requireOk_ = static_cast<bool>(cond);                                                               \
        IM_CHECK_NO_RET(requireOk_);                                                                                   \
        if (!requireOk_) {                                                                                             \
            return;                                                                                                    \
        }                                                                                                              \
    } while (0)

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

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

void RequestWindowSize(float width, float height) {
    g_ui.requestWindowWidth = static_cast<int>(width);
    g_ui.requestWindowHeight = static_cast<int>(height);
    g_ui.requestWindowResize = true;
}

// Gives back the window size, the shell mode and everything else these tests change.
struct PhoneStateGuard {
    ImVec2 size = ImGui::GetIO().DisplaySize;
    UiMode uiMode = g_ui.cfg.UiMode;
    MobileTouchDensity density = g_ui.cfg.MobileTouchDensity;
    TouchInputMode touch = g_ui.cfg.TouchInput;
    int fontPt = g_ui.cfg.FontSizePt;
    bool reachable = g_ui.cfg.BackendHasBeenReachable;
    MobilePage page = g_ui.mobilePage;
    bool monitor = g_ui.cfg.TicketChangeMonitorEnabled;
    bool keyboard = SmatchetHostHasKeyboard();
    float viewsSidebar = g_ui.cfg.ViewsSidebarWidth;
    std::chrono::steady_clock::time_point okChipHideAt = g_ui.trackerOkChipHideAt;
    std::string draftName = g_ui.viewDraft.Name;
    ~PhoneStateGuard() {
        RequestWindowSize(size.x, size.y);
        g_ui.cfg.UiMode = uiMode;
        g_ui.cfg.MobileTouchDensity = density;
        g_ui.cfg.TouchInput = touch;
        g_ui.cfg.FontSizePt = fontPt;
        g_ui.cfg.BackendHasBeenReachable = reachable;
        g_ui.cfg.TicketChangeMonitorEnabled = monitor;
        g_ui.mobilePage = page;
        SmatchetSetHostHasKeyboard(keyboard);
        SmatchetSetHostKeyboardHeight(0.0f);
        g_ui.cfg.ViewsSidebarWidth = viewsSidebar;
        g_ui.trackerOkChipHideAt = okChipHideAt;
        g_ui.viewDraft.Name = draftName;
        g_ui.mobileDrawerOpen = false;
        if (!g_ui.gridPanes.empty()) {
            g_ui.gridPanes.front().gridState.ClearActiveCell();
            g_ui.gridPanes.front().gridState.ClearEditing();
        }
    }
};

GridPane& Pane() { return g_ui.gridPanes.front(); }

const ImGuiTable* ListTable() {
    ImGuiContext& g = *GImGui;
    for (int n = 0; n < g.Tables.GetMapSize(); ++n) {
        const ImGuiTable* table = g.Tables.TryGetMapData(n);
        if (table != nullptr && table->InnerWindow != nullptr && table->LastFrameActive >= g.FrameCount - 1 &&
            std::strstr(table->InnerWindow->Name, "/TicketGrid_") != nullptr &&
            std::strncmp(table->InnerWindow->Name, kListWindow, std::strlen(kListWindow)) == 0) {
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

std::string SummaryOf(const std::string& id) {
    if (Pane().ticketsSnapshot) {
        for (const CachedTicket& ticket : *Pane().ticketsSnapshot) {
            if (ticket.id == id) {
                return ticket.GetFieldValue("summary");
            }
        }
    }
    return std::string();
}

// The phone screen just after the first connect: the ticket list, scrolled to the top, nothing selected.
bool ShowTicketListAtPhoneSize(ImGuiTestContext* ctx) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogError("app not booted");
        return false;
    }
    g_ui.cfg.UiMode = UiMode::Mobile;
    g_ui.cfg.MobileTouchDensity = MobileTouchDensity::Comfortable;
    g_ui.cfg.TouchInput = TouchInputMode::On;
    g_ui.cfg.FontSizePt = 16;
    g_ui.cfg.BackendHasBeenReachable = true;
    g_ui.cfg.TicketChangeMonitorEnabled = false;
    g_ui.mobilePage = MobilePage::Grid;
    SmatchetToastManager::Instance().DismissAllLive();
    const float density = SmatchetTheme::HostDensityScale();
    const ImVec2 want(std::floor(kPhoneWidth * density), std::floor(kPhoneHeight * density));
    RequestWindowSize(want.x, want.y);
    const bool sized = YieldUntil(ctx, [&] {
        const ImVec2 have = ImGui::GetIO().DisplaySize;
        return std::fabs(have.x - want.x) < 2.0f && std::fabs(have.y - want.y) < 2.0f;
    });
    if (!sized) {
        ctx->LogError("window is %.0fx%.0f, the phone size is %.0fx%.0f", ImGui::GetIO().DisplaySize.x,
                      ImGui::GetIO().DisplaySize.y, want.x, want.y);
        return false;
    }
    app->SyncWithBackend();
    const bool live = YieldUntil(
        ctx,
        [&] {
            return !app->IsSyncPendingOrActive() && ListTable() != nullptr && !g_ui.gridPanes.empty() &&
                   Pane().ticketsSnapshot && static_cast<int>(Pane().filteredIndices.size()) == kFixtureRows;
        },
        900);
    if (!live) {
        ctx->LogError("the ticket list never showed the fixture's rows");
        return false;
    }
    Pane().gridState.ClearActiveCell();
    Pane().gridState.RectSel.ClearAll();
    Pane().gridState.ClearEditing();
    SmatchetToastManager::Instance().DismissAllLive(); // the sync's own toast would take a tap meant for a row
    ImGui::SetScrollY(ListTable()->InnerWindow, 0.0f);
    ImGui::SetScrollX(ListTable()->InnerWindow, 0.0f);
    ctx->Yield(12); // layout settles before any coordinate is read
    return ListTable() != nullptr;
}

// Rows drawn whole: the key cell with its padding lies inside the part of the table the user sees.
int CountFullRows(ImGuiTestContext* ctx) {
    const ImGuiTable* table = ListTable();
    if (table == nullptr) {
        return 0;
    }
    const float pad = ImGui::GetStyle().CellPadding.y;
    // The header row stays in place: what is scrolled under it is not visible. A selectable reaches half an item
    // spacing above the row it is in.
    const float top =
        table->OuterRect.Min.y + ImGui::TableGetInstanceData(const_cast<ImGuiTable*>(table), 0)->LastFrozenHeight;
    ImGuiTestItemList items;
    ctx->GatherItems(&items, (std::string("//") + kListWindow).c_str(), 99);
    int full = 0;
    for (int row = 0; row < kFixtureRows; ++row) {
        const std::string id = IdAtRow(row);
        for (const ImGuiTestItemInfo& item : items) {
            if (id == item.DebugLabel) {
                full += (item.RectFull.Min.y >= top - ImGui::GetStyle().ItemSpacing.y * 0.5f - 0.5f &&
                         item.RectFull.Max.y + pad <= table->InnerClipRect.Max.y + 0.5f)
                            ? 1
                            : 0;
                break;
            }
        }
    }
    return full;
}

// A first-time user must see a list of tickets, not one row between toolbars.
void RegisterFullRowsVisible(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "FullRowsVisibleAtPhoneSize");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        const int rows = CountFullRows(ctx);
        ctx->LogWarning("full ticket rows at %.0fx%.0f: %d", ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y,
                        rows);
        IM_CHECK_GE(rows, 8);
    };
}

int ColumnByField(const char* key) {
    const std::vector<std::string>& keys = Pane().lastDrawnColumnKeys;
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] == key) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// The screen centre of a row's key cell, or of the cell `column` in the same row. (0,0) when the row is not drawn.
ImVec2 CellCenter(ImGuiTestContext* ctx, int row, int column) {
    const ImGuiTable* table = ListTable();
    ImGuiTestItemList items;
    ctx->GatherItems(&items, (std::string("//") + kListWindow).c_str(), 99);
    const std::string id = IdAtRow(row);
    for (const ImGuiTestItemInfo& item : items) {
        if (table != nullptr && column >= 0 && column < table->ColumnsCount && id == item.DebugLabel) {
            const ImGuiTableColumn& c = table->Columns[column];
            const float left = ImMax(c.MinX, table->InnerClipRect.Min.x);
            const float right = ImMin(c.MaxX, table->InnerClipRect.Max.x);
            return ImVec2((left + right) * 0.5f, item.RectFull.GetCenter().y);
        }
    }
    return ImVec2(0.0f, 0.0f);
}

bool TapCell(ImGuiTestContext* ctx, int row, int column) {
    const ImVec2 at = CellCenter(ctx, row, column);
    if (at.x <= 0.0f) {
        ctx->LogError("row %d has no cell on screen", row);
        return false;
    }
    ctx->MouseMoveToPos(at);
    ctx->MouseDown(0);
    ctx->Yield(2);
    const bool openedUnderTheFinger = g_ui.mobileDetailsOpen;
    ctx->MouseUp(0);
    ctx->Yield(8);
    return !openedUnderTheFinger;
}

ImGuiWindow* ShownDetails() {
    ImGuiWindow* w = ImGui::FindWindowByName("Details###MobileGridDetail");
    return w != nullptr && w->WasActive ? w : nullptr;
}

// The ticket key and its title are what a list is read by: both are whole on the first screen, no sideways scroll.
void RegisterKeyAndSummaryFit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "KeyAndSummaryHeadersFit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        const ImGuiTable* table = ListTable();
        const int key = ColumnByField("id");
        const int summary = ColumnByField("field:summary");
        PHONE_REQUIRE(table != nullptr && key >= 0 && summary >= 0);
        const float keyWidth = ImGui::CalcTextSize(IdAtRow(0).c_str()).x;
        IM_CHECK_GE(table->Columns[key].WorkMaxX - table->Columns[key].WorkMinX, keyWidth);
        IM_CHECK_LE(table->Columns[summary].MaxX, table->InnerClipRect.Max.x + 1.0f);
        IM_CHECK_GE(table->Columns[summary].WidthGiven, ImGui::GetFontSize() * 8.0f);
    };
}

// Every toolbar button ends inside the screen, and the search box is wide enough to read a query in.
void RegisterToolbarFits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "ToolbarEndsInsideTheScreen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        for (int withText = 0; withText < 2; ++withText) {
            ImFormatString(Pane().gridSearchBuf, sizeof(Pane().gridSearchBuf), "%s", withText != 0 ? "a" : "");
            ctx->Yield(4);
            const ImGuiWindow* list = ImGui::FindWindowByName(kListWindow);
            const ImGuiTable* table = ListTable();
            PHONE_REQUIRE(list != nullptr);
            const float bottom = table != nullptr ? table->OuterRect.Min.y : list->Rect().Max.y;
            ImGuiTestItemList items;
            ctx->GatherItems(&items, (std::string("//") + kListWindow).c_str(), 1);
            int buttons = 0;
            float searchWidth = 0.0f;
            for (const ImGuiTestItemInfo& item : items) {
                if (item.Window != list || item.RectFull.Min.y >= bottom) {
                    continue;
                }
                ++buttons;
                ctx->LogInfo("'%s' %.0f..%.0f", item.DebugLabel, item.RectFull.Min.x, item.RectFull.Max.x);
                if (item.ID == Pane().gridSearchInputId) {
                    searchWidth = item.RectFull.GetWidth();
                }
                if (item.RectFull.Max.x > list->WorkRect.Max.x + 1.0f) {
                    ctx->LogError("'%s' ends at %.0f, the screen at %.0f", item.DebugLabel, item.RectFull.Max.x,
                                  list->WorkRect.Max.x);
                }
                IM_CHECK_NO_RET(item.RectFull.Max.x <= list->WorkRect.Max.x + 1.0f);
            }
            IM_CHECK_NO_RET(buttons >= 4); // refresh, search, sort, new issue
            IM_CHECK_NO_RET(searchWidth >= ImGui::GetFontSize() * 6.0f);
        }
        Pane().gridSearchBuf[0] = '\0';
        ctx->Yield(3);
    };
}

// Details never covers a cell editor in use. An edit whose row is gone from the list has no editor and must not
// keep the pane shut.
void RegisterDetailsAndOpenEdit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "DetailsWaitsForAnEditorNotForAStaleEdit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        SpreadsheetState& state = Pane().gridState;
        state.StartEditingField("NOT-A-ROW", "summary", "");
        state.EditJustStarted = false;
        PHONE_REQUIRE(TapCell(ctx, 1, ColumnByField("id")));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return ShownDetails() != nullptr; }));
        g_ui.mobileDetailsOpen = false;
        state.ClearEditing();
        ctx->Yield(4);
        PHONE_REQUIRE(ShownDetails() == nullptr);

        const std::string id = IdAtRow(1);
        state.StartEditingField(id, "summary", SummaryOf(id));
        PHONE_REQUIRE(YieldUntil(ctx, [&] { return ImGui::GetActiveID() != 0 && !state.EditJustStarted; }));
        g_ui.mobileDetailsRequested = true;
        ctx->Yield(6);
        IM_CHECK_NO_RET(state.IsEditingField(id, "summary"));
        IM_CHECK_NO_RET(ShownDetails() == nullptr);
        g_ui.mobileDetailsRequested = false;
        ImGui::ClearActiveID();
        state.ClearEditing();
        ctx->Yield(2);
    };
}

void RegisterDetailsOpensOnKeyTap(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "DetailsOpensOnKeyTapAndKeepsItsSlot");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        PHONE_REQUIRE(ShownDetails() == nullptr);
        const int lastFull = CountFullRows(ctx) - 1; // the pane will take the space this row is in
        const std::string id = IdAtRow(lastFull);
        PHONE_REQUIRE(TapCell(ctx, lastFull, ColumnByField("id")));
        PHONE_REQUIRE(YieldUntil(ctx, [] { return ShownDetails() != nullptr; }));
        ctx->Yield(6);
        IM_CHECK_STR_EQ(Pane().gridState.ActiveIssueId.c_str(), id.c_str());
        PHONE_REQUIRE(ShownDetails()->DockNode != nullptr);
        const ImGuiID slot = ShownDetails()->DockId;
        const ImVec2 cell = CellCenter(ctx, lastFull, ColumnByField("id"));
        IM_CHECK(ListTable()->InnerClipRect.Contains(cell)); // the tapped ticket did not disappear behind the pane
        ctx->LogWarning("Details takes %.0f%% of the screen, %d full rows stay",
                        100.0f * ShownDetails()->Size.y / ImGui::GetIO().DisplaySize.y, CountFullRows(ctx));
        IM_CHECK_LE(ShownDetails()->Size.y, ImGui::GetIO().DisplaySize.y * 0.45f);
        IM_CHECK_GE(CountFullRows(ctx), 3);

        ctx->ItemClick("//Details###MobileGridDetail/###MobileDetailClose");
        PHONE_REQUIRE(YieldUntil(ctx, [] { return ShownDetails() == nullptr; }));
        ctx->Yield(4);
        // The same ticket again: the pane returns to the slot it had.
        PHONE_REQUIRE(TapCell(ctx, lastFull, ColumnByField("id")));
        PHONE_REQUIRE(YieldUntil(ctx, [] { return ShownDetails() != nullptr; }));
        ctx->Yield(2);
        IM_CHECK_EQ(ShownDetails()->DockId, slot);
        IM_CHECK(ShownDetails()->DockNode != nullptr);
    };
}

// Details found without the key: holding any cell offers it first.
void RegisterHoldMenuOpensDetails(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "HoldMenuOfEveryCellOpensDetails");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        for (const char* field : {"field:summary", "id"}) {
            const std::string id = IdAtRow(2);
            ctx->MouseMoveToPos(CellCenter(ctx, 2, ColumnByField(field)));
            ctx->MouseClick(ImGuiMouseButton_Right); // what the router sends when a finger is held
            PHONE_REQUIRE(YieldUntil(ctx, [] { return GImGui->OpenPopupStack.Size > 0; }));
            ctx->Yield(2);
            ctx->ItemClick("//$FOCUSED/Open details");
            PHONE_REQUIRE(YieldUntil(ctx, [] { return ShownDetails() != nullptr; }));
            IM_CHECK_STR_EQ(Pane().gridState.ActiveIssueId.c_str(), id.c_str());
            ctx->ItemClick("//Details###MobileGridDetail/###MobileDetailClose");
            PHONE_REQUIRE(YieldUntil(ctx, [] { return ShownDetails() == nullptr; }));
            Pane().gridState.ClearActiveCell();
            ctx->Yield(4);
        }
    };
}

// The key takes a finger over the whole height of its row, not only on the letters.
void RegisterKeyTapTarget(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "KeyTakesATapAtTheEdgeOfItsRow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        const std::string id = IdAtRow(2);
        const ImVec2 here = CellCenter(ctx, 2, ColumnByField("id"));
        const float rowH = CellCenter(ctx, 3, ColumnByField("id")).y - here.y;
        ctx->LogInfo("a row is %.0f px high", rowH);
        IM_CHECK_GE(rowH, 36.0f); // the test's screen has one pixel per dp
        ctx->MouseMoveToPos(ImVec2(here.x, here.y + rowH * 0.5f - 2.0f));
        ctx->MouseClick(ImGuiMouseButton_Left);
        PHONE_REQUIRE(YieldUntil(ctx, [] { return ShownDetails() != nullptr; }));
        IM_CHECK_STR_EQ(Pane().gridState.ActiveIssueId.c_str(), id.c_str());
    };
}

void RegisterValueCellTap(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "ValueCellTapDoesNotOpenDetails");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        PHONE_REQUIRE(TapCell(ctx, 2, ColumnByField("field:summary")));
        ctx->Yield(10);
        IM_CHECK(!Pane().gridState.ActiveIssueId.empty());
        IM_CHECK(ShownDetails() == nullptr);
    };
}

// The phone draws columns larger than the desktop does. What the view stores stays in desktop pixels, so the same
// view on the desktop is not blown up, and a list nobody resized stores nothing.
void RegisterStoredWidths(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "DragWidthIsStoredInDesktopPixels");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        const auto saveUnset = std::chrono::steady_clock::time_point::max();
        g_ui.viewLayoutSaveAt = saveUnset;
        ctx->Yield(20);
        IM_CHECK(g_ui.viewLayoutSaveAt == saveUnset);

        const int summary = ColumnByField("field:summary");
        PHONE_REQUIRE(summary >= 0);
        const float before = ListTable()->Columns[summary].WidthRequest;
        const float scale = ImGui::GetFontSize() / 16.0f;
        const float grown = ImGui::GetFontSize() * 3.0f; // one step of the "wider" command
        Pane().columnRequest.Kind = GridColumnRequest::Op::Widen;
        Pane().columnRequest.Column = "field:summary";
        Pane().columnRequest.Frame = ImGui::GetFrameCount();
        ctx->Yield(4);
        const float after = ListTable()->Columns[summary].WidthRequest;
        IM_CHECK_GT(after, before + 1.0f);
        IM_CHECK_LT(after, before + grown);
        ctx->Yield(10);
        IM_CHECK_LT(ImFabs(ListTable()->Columns[summary].WidthRequest - after), 1.5f); // does not creep
        // Back to the desktop: the column is what the view stores.
        g_ui.cfg.UiMode = UiMode::Desktop;
        RequestWindowSize(1400.0f, 900.0f);
        const bool desktop = YieldUntil(ctx, [&] { return ListTable() == nullptr; });
        IM_CHECK(desktop);
        ctx->Yield(10);
        float stored = 0.0f;
        ImGuiContext& g = *GImGui;
        for (int n = 0; n < g.Tables.GetMapSize(); ++n) {
            const ImGuiTable* table = g.Tables.TryGetMapData(n);
            if (table != nullptr && table->LastFrameActive >= g.FrameCount - 1 && table->InnerWindow != nullptr &&
                std::strstr(table->InnerWindow->Name, "/TicketGrid_") != nullptr && summary < table->ColumnsCount) {
                stored = table->Columns[summary].WidthRequest;
            }
        }
        IM_CHECK_LT(ImFabs(stored - after / scale), 1.5f);
        Pane().columnRequest.Kind = GridColumnRequest::Op::Narrow;
        Pane().columnRequest.Column = "field:summary";
        Pane().columnRequest.Frame = ImGui::GetFrameCount();
        ctx->Yield(4);
    };
}

// ---- The phone's Back key ------------------------------------------------------------------------------------------

// Sends Back the way the host does and says whether the app used it; false when the system would get the key.
bool PressBack(ImGuiTestContext* ctx) {
    SmatchetUiTestRequestBack();
    const bool served = YieldUntil(ctx, [] { return SmatchetUiTestBackResult() >= 0; });
    IM_CHECK_NO_RET(served);
    const bool used = SmatchetUiTestBackResult() == 1;
    ctx->Yield(4);
    return used;
}

void RegisterBackClosesPopupFirst(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileBack", "ClosesPopupBeforeAnythingElse");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        PHONE_REQUIRE(TapCell(ctx, 1, ColumnByField("id")));
        PHONE_REQUIRE(YieldUntil(ctx, [] { return ShownDetails() != nullptr; }));
        ctx->ItemClick((std::string("//") + kListWindow + "/###SortByPhone").c_str());
        PHONE_REQUIRE(YieldUntil(ctx, [] { return GImGui->OpenPopupStack.Size > 0; }));
        IM_CHECK(PressBack(ctx));
        IM_CHECK_EQ(GImGui->OpenPopupStack.Size, 0);
        IM_CHECK(ShownDetails() != nullptr); // one press, one layer
    };
}

void RegisterBackEndsCellEdit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileBack", "EndsTypingAndKeepsTheText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        ctx->ItemClick((std::string("//") + kListWindow + "/##GridFilter").c_str());
        ctx->KeyChars("zz");
        ctx->Yield(2);
        PHONE_REQUIRE(ImGui::GetActiveID() == Pane().gridSearchInputId);
        IM_CHECK(PressBack(ctx));
        IM_CHECK_NE(ImGui::GetActiveID(), Pane().gridSearchInputId);
        IM_CHECK_STR_EQ(Pane().gridSearchBuf, "zz"); // Esc would have cleared it
        Pane().gridSearchBuf[0] = '\0';
        ctx->Yield(4);
    };
}

struct TouchRules {
    bool before = SmatchetTouchEdit::TouchRulesForTests();
    TouchRules() { SmatchetTouchEdit::TouchRulesForTests() = true; }
    ~TouchRules() { SmatchetTouchEdit::TouchRulesForTests() = before; }
};

// Back that ended typing in another field says nothing about the next cell edit: a tap beside that one still drops it.
void RegisterBackElsewhereSavesNoCell(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileBack", "InTheSearchBoxDoesNotSaveALaterCellEdit");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        BucketE::UiTestWriteScope writeScope;
        TouchRules touchRules;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        ctx->ItemClick((std::string("//") + kListWindow + "/##GridFilter").c_str());
        PHONE_REQUIRE(ImGui::GetActiveID() == Pane().gridSearchInputId);
        IM_CHECK_NO_RET(PressBack(ctx));
        PHONE_REQUIRE(ImGui::GetActiveID() == 0);
        SpreadsheetState& state = Pane().gridState;
        const std::string id = IdAtRow(1);
        const std::string before = SummaryOf(id);
        state.StartEditingField(id, "summary", before);
        PHONE_REQUIRE(YieldUntil(ctx, [&] { return ImGui::GetActiveID() != 0 && !state.EditJustStarted; }));
        ctx->KeyChars(" zz");
        ctx->Yield(2);
        PHONE_REQUIRE(state.EditText == before + " zz");
        ImGui::ClearActiveID(); // as a tap beside the editor
        PHONE_REQUIRE(YieldUntil(ctx, [&] { return !state.IsEditingField(id, "summary"); }));
        IM_CHECK_NO_RET(!g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty());
        ctx->Yield(10);
        IM_CHECK_STR_EQ_NO_RET(SummaryOf(id).c_str(), before.c_str());
        YieldUntil(ctx, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }, 900);
    };
}

// On a touch build a tap beside an open cell editor drops the text; Back must not.
void RegisterBackSavesCellEdit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileBack", "SavesWhatWasTypedInACell");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        BucketE::UiTestWriteScope writeScope;
        TouchRules touchRules;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        SpreadsheetState& state = Pane().gridState;
        const std::string id = IdAtRow(1);
        const std::string before = SummaryOf(id);
        const std::string typed = before + " zz";
        state.StartEditingField(id, "summary", before);
        PHONE_REQUIRE(YieldUntil(ctx, [&] { return ImGui::GetActiveID() != 0 && !state.EditJustStarted; }));
        ctx->KeyChars(" zz");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(state.EditText.c_str(), typed.c_str());
        IM_CHECK_NO_RET(PressBack(ctx));
        IM_CHECK_NO_RET(!state.IsEditingField(id, "summary"));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return SummaryOf(id) == typed; }));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !g_ui.hasInFlightEdit && g_ui.queuedFieldEdits.empty(); }, 900));
    };
}

// A dialog keeps its own answer to Esc, which is what Back gives it.
void RegisterBackOnDialog(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileBack", "CancelsADialog");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        g_ui.mobilePage = MobilePage::Views;
        ctx->Yield(3);
        g_ui.viewsDirty = true;
        g_ui.viewsPendingActivateId = "smatchet_test_other_view";
        g_ui.viewsShowDiscardConfirm = true;
        const auto dialogUp = [] { return ImGui::GetTopMostPopupModal() != nullptr; };
        IM_CHECK_NO_RET(YieldUntil(ctx, dialogUp));
        ctx->Yield(3);
        IM_CHECK_NO_RET(PressBack(ctx));
        IM_CHECK_NO_RET(SmatchetUiTestBackSentEscape());
        ctx->KeyPress(ImGuiKey_Escape); // that Esc, which the test engine took out of the queue
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !dialogUp(); }));
        IM_CHECK_NO_RET(g_ui.viewsDirty); // cancelled: the unsaved view is still there
        IM_CHECK_NO_RET(g_ui.mobilePage == MobilePage::Views);
        g_ui.viewsShowDiscardConfirm = false;
        g_ui.viewsPendingActivateId.clear();
        g_ui.viewsDirty = false;
        ctx->Yield(2);
    };
}

// What the shell finds in a new ImGui context: a settings file is attached and there is no dock layout.
void StartWithNewContextSettings(ImGuiTestContext* ctx) {
    const char* desktopIni = g_ui.savedDesktopIniFilename;
    static const std::string s_scratchIni =
        (ghc::filesystem::temp_directory_path() / "smatchet-mobile-relaunch-test.ini").string();
    ImGui::ClearIniSettings();
    ImGui::GetIO().IniFilename = s_scratchIni.c_str(); // never the user's desktop layout file
    ctx->Yield(8);
    g_ui.savedDesktopIniFilename = desktopIni;
    if (ImGui::GetIO().IniFilename == s_scratchIni.c_str()) {
        ImGui::GetIO().IniFilename = nullptr;
        ctx->LogError("the shell did not take over the settings file");
    }
    std::error_code ec;
    ghc::filesystem::remove(s_scratchIni, ec);
}

// The user can drag both panes into one slot: its tabs are then the only way to the second one.
void RegisterSharedSlotKeepsTabs(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "BothPanesInOneSlotKeepTheirTabs");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        PHONE_REQUIRE(TapCell(ctx, 1, ColumnByField("id")));
        PHONE_REQUIRE(YieldUntil(ctx, [] { return ShownDetails() != nullptr; }));
        const ImGuiWindow* list = ImGui::FindWindowByName(kListWindow);
        PHONE_REQUIRE(list != nullptr && list->DockNode != nullptr);
        IM_CHECK_NO_RET(list->DockNode->IsNoTabBar());
        ImGui::DockContextQueueUndockWindow(GImGui, ShownDetails()); // the list's slot is a new one after this
        ctx->Yield(2);
        PHONE_REQUIRE(ShownDetails() != nullptr && list->DockNode != nullptr);
        ImGui::DockContextQueueDock(GImGui, const_cast<ImGuiWindow*>(list), list->DockNode, ShownDetails(),
                                    ImGuiDir_None, 0.0f, false);
        ctx->Yield(6);
        IM_CHECK_NO_RET(list->DockNode != nullptr && list->DockNode->Windows.Size == 2);
        IM_CHECK_NO_RET(list->DockNode != nullptr && !list->DockNode->IsNoTabBar());
        g_ui.mobileDetailsOpen = false;
        StartWithNewContextSettings(ctx); // the phone layout again
    };
}

void RegisterBackOrder(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileBack", "ClosesDrawerThenDetailsThenLeaves");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        PHONE_REQUIRE(TapCell(ctx, 1, ColumnByField("id")));
        PHONE_REQUIRE(YieldUntil(ctx, [] { return ShownDetails() != nullptr; }));
        g_ui.mobileDrawerOpen = true;
        ctx->Yield(3);
        IM_CHECK(PressBack(ctx));
        IM_CHECK(!g_ui.mobileDrawerOpen);
        IM_CHECK(ShownDetails() != nullptr);
        IM_CHECK(PressBack(ctx));
        IM_CHECK(ShownDetails() == nullptr);
        IM_CHECK(g_ui.mobilePage == MobilePage::Grid);
        IM_CHECK(!PressBack(ctx)); // nothing left: the system takes the key and the app leaves the screen

        g_ui.mobilePage = MobilePage::Settings;
        ctx->Yield(3);
        IM_CHECK(PressBack(ctx));
        IM_CHECK(g_ui.mobilePage == MobilePage::Grid);
    };
}

void RegisterBackOnDesktop(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileBack", "NotConsumedOnDesktop");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        PhoneStateGuard guard;
        g_ui.cfg.UiMode = UiMode::Desktop;
        ctx->Yield(4);
        IM_CHECK(!PressBack(ctx));
    };
}

// ---- Settings, toasts and tooltips ---------------------------------------------------------------------------------

// Every page of Settings: a field starts clear of the screen edge and ends inside it, so its label (now above it) and
// its value can be read.
// The open Settings page itself, not a list inside it.
ImGuiWindow* SettingsPage() {
    for (ImGuiWindow* w : GImGui->Windows) {
        const char* name = std::strstr(w->Name, "/PrefsBody_");
        if (w->WasActive && name != nullptr && std::strchr(name + 1, '/') == nullptr) {
            return w;
        }
    }
    return nullptr;
}

void RegisterSettingsFit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileSettings", "FieldsStayInsideTheScreen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        g_ui.mobilePage = MobilePage::Settings;
        const PreferencesCategory before = g_ui.preferencesCategory;
        const PreferencesCategory pages[] = {PreferencesCategory::Tracker,    PreferencesCategory::General,
                                             PreferencesCategory::Appearance, PreferencesCategory::Connections,
                                             PreferencesCategory::AiVoice,    PreferencesCategory::Editing};
        bool holdSeen = false;
        float hideHeight = 0.0f;
        const auto note = [&](const ImGuiTestItemInfo& item) {
            holdSeen = holdSeen || std::strcmp(item.DebugLabel, "##Long-press delay") == 0;
            if (std::strcmp(item.DebugLabel, "Hide") == 0) {
                hideHeight = item.RectFull.GetHeight();
            }
        };
        bool fits = true;
        for (const PreferencesCategory page : pages) {
            g_ui.preferencesCategory = page;
            ctx->Yield(6);
            ImGuiWindow* body = SettingsPage();
            IM_CHECK_NO_RET(body != nullptr);
            if (body == nullptr) {
                continue;
            }
            IM_CHECK_GE(body->WorkRect.Min.x, 4.0f);
            ImGuiTestItemList items;
            ctx->GatherItems(&items, body->ID, 99);
            IM_CHECK_GT_NO_RET(items.GetSize(), 0);
            for (const ImGuiTestItemInfo& item : items) {
                note(item);
                // The voice page is left out: Android builds have no assistant, so no phone shows it.
                // The switch for the Windows CJK fonts is likewise not drawn where those fonts are missing.
                if (page != PreferencesCategory::AiVoice && item.Window == body &&
                    std::strncmp(item.DebugLabel, "Show Chinese", 12) != 0 &&
                    item.RectFull.Max.x > body->InnerRect.Max.x + 6.0f) {
                    ctx->LogWarning("page %d: '%s' 0x%08X (%.0f px down) runs from %.0f to %.0f, the page to %.0f",
                                    static_cast<int>(page), item.DebugLabel, item.ID, item.RectFull.Min.y,
                                    item.RectFull.Min.x, item.RectFull.Max.x, body->WorkRect.Max.x);
                    fits = false;
                }
            }
            // Only an item on the screen has its name recorded: look at the page a screen at a time.
            for (int step = 1;
                 page == PreferencesCategory::Appearance && (!holdSeen || hideHeight == 0.0f) && step < 12; ++step) {
                ImGui::SetScrollY(body, body->InnerRect.GetHeight() * 0.5f * static_cast<float>(step));
                ctx->Yield(3);
                ImGuiTestItemList below;
                ctx->GatherItems(&below, body->ID, 99);
                for (const ImGuiTestItemInfo& item : below) {
                    note(item);
                }
            }
        }
        IM_CHECK_NO_RET(fits);
        IM_CHECK_NO_RET(holdSeen); // the label is above the field, not beside it
        IM_CHECK_GE_NO_RET(hideHeight, ImGui::GetFrameHeight() - 1.0f);
        g_ui.preferencesCategory = before;
    };
}

void RegisterSettingsAboveTheKeyboard(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileSettings", "LastRowsScrollAboveTheKeyboard");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        struct KeyboardGuard {
            PreferencesCategory page = g_ui.preferencesCategory;
            ~KeyboardGuard() {
                SmatchetSetHostKeyboardHeight(0.0f);
                g_ui.preferencesCategory = page;
            }
        } keyboardGuard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        g_ui.mobilePage = MobilePage::Settings;
        g_ui.preferencesCategory = PreferencesCategory::Tracker;
        ctx->Yield(6);
        const ImGuiWindow* body = SettingsPage();
        PHONE_REQUIRE(body != nullptr);
        const float contentBefore = body->ContentSize.y;
        const float keyboard = std::floor(ImGui::GetIO().DisplaySize.y * 0.4f);
        SmatchetSetHostKeyboardHeight(keyboard);
        ctx->Yield(4);
        IM_CHECK_GE(body->ContentSize.y, contentBefore + keyboard);
    };
}

std::vector<char> FileBytes(const std::string& path) {
    /* PILLAR2_WORKER_ONLY */ // est-latency: 5ms - test harness (TestFunc coroutine), not the product UI thread
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A phone has no icon font file to open, so the host hands over the bytes. The icons must be in the text font, a blob
// that is no font must leave the text readable, and the bytes an atlas points into must never be replaced.
void RegisterInjectedIconFont(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFont", "InjectedIconsAreMergedOrRefused");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::vector<char> text = FileBytes(SmatchetSystemFontPath("arial.ttf"));
        const std::vector<char> icons = FileBytes(SmatchetAssetTtfPathForTests("fa-solid-900.ttf"));
        if (text.empty() || icons.empty()) {
            ctx->LogInfo("SKIP: no font files here");
            return;
        }
        const auto reload = [ctx] {
            SmatchetRequestFontReload(g_ui.cfg.SelectedFontName, static_cast<float>(g_ui.cfg.FontSizePt));
            ctx->Yield(3);
        };
        const std::vector<char> garbage(400, 'x');
        SmatchetForgetInjectedIconFontForTests();
        SmatchetSetInjectedFontBytes(text.data(), static_cast<int>(text.size()), 16.0f);
        SmatchetSetInjectedIconFontBytes(garbage.data(), static_cast<int>(garbage.size()));
        reload();
        IM_CHECK_NO_RET(!SmatchetAreFaIconsLoaded());
        IM_CHECK_NO_RET(ImGui::GetFont()->IsGlyphInFont('A'));
        IM_CHECK_NO_RET(!ImGui::GetFont()->IsGlyphInFont(0xF021));

        SmatchetForgetInjectedIconFontForTests(); // the refused bytes are in no atlas
        SmatchetSetInjectedIconFontBytes(icons.data(), static_cast<int>(icons.size()));
        reload();
        IM_CHECK_NO_RET(SmatchetAreFaIconsLoaded());
        IM_CHECK_NO_RET(ImGui::GetFont()->IsGlyphInFont('A'));
        IM_CHECK_NO_RET(ImGui::GetFont()->IsGlyphInFont(0xF021));

        SmatchetSetInjectedIconFontBytes(garbage.data(), static_cast<int>(garbage.size())); // a second call is ignored
        reload();
        IM_CHECK_NO_RET(SmatchetAreFaIconsLoaded());

        SmatchetSetInjectedFontBytes(nullptr, 0, 0.0f);
        reload();
        SmatchetForgetInjectedIconFontForTests();
    };
}

void RegisterToastFits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileToast", "FitsTheScreenAboveTheNav");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        SmatchetToastManager& toasts = SmatchetToastManager::Instance();
        toasts.Push("Sync failed", "The tracker did not answer in time. Your last tickets are still here to read.",
                    ToastType::Info, 60000);
        ctx->SleepNoSkip(1.0f, 1.0f / 30.0f); // it slides in from the right
        const ImGuiWindow* hit = ImGui::FindWindowByName(toasts.HitWindowName(0).c_str());
        const float screen = ImGui::GetIO().DisplaySize.x;
        float navTop = 0.0f;
        for (const ImGuiWindow* w : GImGui->Windows) {
            if (w->WasActive && std::strstr(w->Name, "/##MobileNav_") != nullptr) {
                navTop = w->Pos.y;
            }
        }
        const bool found = hit != nullptr && navTop > 0.0f;
        IM_CHECK_NO_RET(found);
        if (found) {
            IM_CHECK_GE_NO_RET(hit->Size.x, screen * 0.9f);
            IM_CHECK_GE_NO_RET(hit->Pos.x, 0.0f);
            IM_CHECK_LE_NO_RET(hit->Pos.x + hit->Size.x, screen);
            IM_CHECK_LE_NO_RET(hit->Pos.y + hit->Size.y, navTop);
        }
        toasts.DismissAllLive();
        g_ui.cfg.UiMode = UiMode::Desktop;
        toasts.Push("Saved", "", ToastType::Info, 60000);
        ctx->Yield(4);
        hit = ImGui::FindWindowByName(toasts.HitWindowName(0).c_str());
        IM_CHECK_NO_RET(hit != nullptr && hit->Size.x == 320.0f); // the desktop toast is what it was
        toasts.DismissAllLive();
    };
}

void RegisterTooltipWraps(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTooltip", "LongTextWraps");
    static bool s_drawCell = false;
    s_drawCell = false;
    t->GuiFunc = [](ImGuiTestContext*) {
        if (!s_drawCell) {
            return;
        }
        ImGui::SetNextWindowPos(ImVec2(20.0f, 300.0f));
        ImGui::SetNextWindowFocus();
        ImGui::Begin("##CellTooltipHost", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
        RenderClippedFieldText(
            "A ticket title that is far longer than the screen of a phone is wide, so it has to wrap", 100.0f, true,
            false);
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        const ImGuiID refresh =
            ctx->GetID((std::string("//") + kListWindow + "/" + ICON_FA_ARROWS_ROTATE + "##Refresh View").c_str());
        ctx->MouseMove(refresh);
        const auto tooltip = []() -> const ImGuiWindow* {
            for (const ImGuiWindow* w : GImGui->Windows) {
                if (w->WasActive && !w->Hidden && (w->Flags & ImGuiWindowFlags_Tooltip) != 0) {
                    return w;
                }
            }
            return nullptr;
        };
        PHONE_REQUIRE(YieldUntil(ctx, [&] { return tooltip() != nullptr; }));
        ctx->Yield(3);
        const ImGuiWindow* w = tooltip();
        PHONE_REQUIRE(w != nullptr);
        IM_CHECK_GE(w->Pos.x, 0.0f);
        IM_CHECK_LE(w->Pos.x + w->Size.x, ImGui::GetIO().DisplaySize.x);
        IM_CHECK_GT(w->Size.y, ImGui::GetFontSize() * 2.0f); // more than one line

        // The filter row draws with plain ImGui, so its tooltips ask for the wrapping themselves.
        const ImGuiWindow* filters = nullptr;
        for (const ImGuiWindow* candidate : GImGui->Windows) {
            if (candidate->WasActive && std::strstr(candidate->Name, "##PhoneFilterRow") != nullptr) {
                filters = candidate;
            }
        }
        PHONE_REQUIRE(filters != nullptr);
        ctx->MouseMoveToPos(ImVec2(ImGui::GetIO().DisplaySize.x * 0.5f, 1.0f));
        PHONE_REQUIRE(YieldUntil(ctx, [&] { return tooltip() == nullptr; }));
        // The chip for the conditions the filters cannot edit shows their text in its tooltip.
        const std::string keptLabel = Pane().facetOtherLabel;
        const std::string keptText = Pane().facetOtherText;
        Pane().facetOtherLabel = "+1 condition###test_other";
        Pane().facetOtherText =
            "issuetype in subTaskIssueTypes() AND created >= startOfMonth(-3) AND watcher = currentUser()";
        ctx->Yield(2);
        ctx->MouseMove(ImHashStr("###test_other", 0, ImHashStr("facet_row", 0, filters->ID)));
        const bool chipTip = YieldUntil(ctx, [&] { return tooltip() != nullptr; });
        ctx->Yield(3);
        w = tooltip();
        const bool chipInside = w != nullptr && w->Pos.x >= 0.0f &&
                                w->Pos.x + w->Size.x <= ImGui::GetIO().DisplaySize.x &&
                                w->ContentSize.x <= w->InnerRect.GetWidth() + 1.0f;
        Pane().facetOtherLabel = keptLabel;
        Pane().facetOtherText = keptText;
        IM_CHECK_NO_RET(chipTip);
        IM_CHECK_NO_RET(chipInside);

        // A cell's own tooltip (its whole text) goes through another path. The fixture's titles are never cut, so
        // GuiFunc draws one cell with a long text through the grid's own function.
        s_drawCell = true;
        ctx->Yield(2);
        const ImGuiWindow* host = ctx->GetWindowByRef("//##CellTooltipHost");
        const ImVec2 cell = host != nullptr ? host->DC.CursorStartPos : ImVec2(0.0f, 0.0f);
        ctx->MouseMoveToPos(ImVec2(cell.x + 20.0f, cell.y + ImGui::GetFontSize() * 0.6f));
        const bool shown = YieldUntil(ctx, [&] { return tooltip() != nullptr; });
        ctx->Yield(3);
        w = tooltip();
        const bool inside = w != nullptr && w->Pos.x >= 0.0f && w->Pos.x + w->Size.x <= ImGui::GetIO().DisplaySize.x &&
                            w->ContentSize.x <= w->InnerRect.GetWidth() + 1.0f;
        s_drawCell = false;
        IM_CHECK_NO_RET(shown);
        IM_CHECK_NO_RET(inside);
    };
}

// A popup's background comes from the theme on the desktop, also after the phone layout was shown.
void RegisterDesktopPopupBackground(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "DesktopKeepsTheThemesPopupBackground");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        g_ui.cfg.UiMode = UiMode::Desktop;
        ctx->Yield(4);
        const float themed = ImGui::GetStyle().Colors[ImGuiCol_PopupBg].w;
        IM_CHECK_LT(themed, 1.0f);
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        g_ui.cfg.UiMode = UiMode::Desktop;
        PHONE_REQUIRE(YieldUntil(ctx, [] { return g_ui.effectiveUiMode == EffectiveUiMode::Desktop; }));
        ctx->Yield(2);
        IM_CHECK_EQ(ImGui::GetStyle().Colors[ImGuiCol_PopupBg].w, themed);
    };
}

// The menu of a held cell names keys only where there is a keyboard, and the list does not show through it.
void RegisterHoldMenuKeyNames(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "HoldMenuNamesKeysOnlyWithAKeyboard");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        IM_CHECK_EQ(ImGui::GetStyle().Colors[ImGuiCol_PopupBg].w, 1.0f);
        IM_CHECK(SmatchetHostHasKeyboard()); // what every desktop host leaves it at
        for (const bool keyboard : {true, false}) {
            SmatchetSetHostHasKeyboard(keyboard);
            ctx->MouseMoveToPos(CellCenter(ctx, 2, ColumnByField("field:summary")));
            ctx->MouseClick(ImGuiMouseButton_Right);
            PHONE_REQUIRE(YieldUntil(ctx, [] { return GImGui->OpenPopupStack.Size > 0; }));
            ctx->Yield(2);
            IM_CHECK_EQ_NO_RET(ctx->ItemExists("//$FOCUSED/Paste (Ctrl+V)"), keyboard);
            IM_CHECK_EQ_NO_RET(ctx->ItemExists("//$FOCUSED/Paste"), !keyboard);
            IM_CHECK_EQ_NO_RET(ctx->ItemExists("//$FOCUSED/Fill down"), !keyboard);
            ctx->PopupCloseAll();
            ctx->Yield(3);
        }
    };
}

struct KeyNamesProbe {
    float HelpHeight = 0.0f;
    float ListHeight = 0.0f;
    bool HelpHovered = false;
    bool HeaderTip = false; ///< the column header's tooltip on the probe button instead of the view keys
};

// The helpers that the other key names of the app go through, the filter popup's key row and the view keys in a
// tooltip.
void RegisterKeyNamesFollowTheKeyboard(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "KeyNamesFollowTheKeyboard");
    t->SetVarsDataType<KeyNamesProbe>();
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        // One window per state: a menu keeps the widest shortcut column it has had.
        ImGui::Begin(SmatchetHostHasKeyboard() ? "KeyNames##with" : "KeyNames##without", nullptr,
                     ImGuiWindowFlags_NoSavedSettings);
        SmatchetLocalizedImGui::MenuItem("Copy", "Ctrl+C");
        smatchet::ui::KeyHintButton("KeyNamesProbe", "Ctrl+Enter");
        KeyNamesProbe& probe = ctx->GetVars<KeyNamesProbe>();
        float top = ImGui::GetCursorPosY();
        smatchet::ui::KeyHelpText("Esc closes");
        probe.HelpHeight = ImGui::GetCursorPosY() - top;
        top = ImGui::GetCursorPosY();
        smatchet::dropdown::Item item;
        item.Id = item.Label = "one";
        smatchet::dropdown::DrawBody(&item, 1, smatchet::dropdown::Options());
        probe.ListHeight = ImGui::GetCursorPosY() - top;
        ImGui::Button("HoverProbe");
        probe.HelpHovered = smatchet::ui::KeyHelpHovered();
        if (probe.HeaderTip) {
            TicketGridColumn column;
            column.FieldId = "summary";
            DrawGridHeaderTooltip(column);
        } else {
            SmatchetViewSwitchTooltip::Show("Lead", g_ui.cfg.Keybindings.Bindings);
        }
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        struct KeyboardGuard {
            bool keyboard = SmatchetHostHasKeyboard();
            ~KeyboardGuard() { SmatchetSetHostHasKeyboard(keyboard); }
        } guard;
        KeyNamesProbe& probe = ctx->GetVars<KeyNamesProbe>();
        float footer[2] = {};
        float headerTip[2] = {};
        for (const bool keyboard : {true, false}) {
            SmatchetSetHostHasKeyboard(keyboard);
            ctx->Yield(6);
            const ImGuiWindow* w = ImGui::FindWindowByName(keyboard ? "KeyNames##with" : "KeyNames##without");
            PHONE_REQUIRE(w != nullptr);
            IM_CHECK_EQ_NO_RET(w->DC.MenuColumns.Widths[2] > 0, keyboard); // the shortcut column
            IM_CHECK_STR_EQ_NO_RET(smatchet::ui::KeyHintDrawnForTest("KeyNamesProbe").c_str(),
                                   keyboard ? "Ctrl+Enter" : "");
            IM_CHECK_STR_EQ_NO_RET(smatchet::ui::ShownKeys("Ctrl+S").c_str(), keyboard ? "Ctrl+S" : "");
            IM_CHECK_STR_EQ_NO_RET(smatchet::ui::KeyNamedTail("Undo Time (Enter) (Ctrl+Z)").c_str(),
                                   keyboard ? "Undo Time (Enter) (Ctrl+Z)" : "Undo Time (Enter)");
            IM_CHECK_STR_EQ_NO_RET(smatchet::ui::ForKeyboard("with", "without"), keyboard ? "with" : "without");
            IM_CHECK_EQ_NO_RET(probe.HelpHeight > 0.0f, keyboard);
            footer[keyboard ? 1 : 0] = probe.ListHeight;
            const ImGuiWindow* tip = ImGui::FindWindowByName("##Tooltip_00");
            PHONE_REQUIRE(tip != nullptr);
            IM_CHECK_EQ_NO_RET(tip->ContentSize.y > ImGui::GetTextLineHeight() * 1.5f, keyboard);

            probe.HeaderTip = true;
            ctx->MouseMove(keyboard ? "//KeyNames##with/HoverProbe" : "//KeyNames##without/HoverProbe");
            ctx->Yield(3);
            IM_CHECK_EQ_NO_RET(probe.HelpHovered, keyboard);
            PHONE_REQUIRE(YieldUntil(ctx, [&] { return tip->WasActive; }, 600));
            ctx->Yield(3);
            headerTip[keyboard ? 1 : 0] = tip->ContentSize.x;
            probe.HeaderTip = false;
        }
        IM_CHECK_GT(headerTip[1], headerTip[0] * 2.0f); // "Shift+click adds a sort key." is gone
        IM_CHECK_GT(footer[1], footer[0] + 4.0f);
    };
}

// The ten seconds after a connect, when the desktop says "TRACKER OK": the phone's filters start at the edge.
void RegisterFiltersStartAtTheEdge(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "FiltersKeepTheirPlaceAfterAConnect");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        g_ui.trackerOkChipHideAt = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        ctx->Yield(4);
        IM_CHECK(g_ui.trackerOkChipHideTimerArmed); // the tracker is reachable: the desktop would show the chip
        const ImGuiWindow* row = nullptr;
        for (const ImGuiWindow* w : GImGui->Windows) {
            if (w->WasActive && std::strstr(w->Name, "/##PhoneFilterRow") != nullptr) {
                row = w;
            }
        }
        PHONE_REQUIRE(row != nullptr);
        const auto firstItem = [&] {
            ImGuiTestItemList items;
            ctx->GatherItems(&items, row->ID, 9);
            float left = FLT_MAX;
            for (const ImGuiTestItemInfo& item : items) {
                left = ImMin(left, item.RectFull.Min.x);
            }
            return left;
        };
        IM_CHECK_LT(firstItem() - row->Pos.x, ImGui::GetFontSize());

        // Trouble is news: without the tracker the chip is back, in front of the filters.
        smatchet_tests::ScopedFakeNetworkReset network;
        AppController* app = SmatchetActiveUiTestAppController();
        PHONE_REQUIRE(app != nullptr);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::TransportDown);
        const auto reaches = [&](AppController::TrackerConnectivityState want) {
            return YieldUntil(
                ctx,
                [&] {
                    app->RequestTrackerProbeNow();
                    return app->GetLastTrackerConnectivityState() == want;
                },
                600);
        };
        IM_CHECK_NO_RET(reaches(AppController::TrackerConnectivityState::TransportDown));
        ctx->Yield(4);
        IM_CHECK_GT_NO_RET(firstItem() - row->Pos.x, ImGui::GetFontSize() * 4.0f);
        smatchet_tests::GlobalFakeNetwork().Set(smatchet_tests::FakeNetworkMode::Up);
        IM_CHECK_NO_RET(reaches(AppController::TrackerConnectivityState::AuthenticatedReachable));
    };
}

ImGuiWindow* PageWindow(const char* part) {
    for (ImGuiWindow* w : GImGui->Windows) {
        const char* name = std::strstr(w->Name, part);
        if (w->WasActive && name != nullptr && std::strchr(name + 1, '/') == nullptr) {
            return w;
        }
    }
    return nullptr;
}

// The editor has the whole width, and every button and tab of it is on the screen. Nothing here writes the width of
// the desktop's view list.
void RegisterViewsPageFits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "ViewsPageFitsTheScreen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        SmatchetSetHostHasKeyboard(false);
        g_ui.cfg.ViewsSidebarWidth = 333.0f;
        g_ui.mobilePage = MobilePage::Views;
        ctx->Yield(6);
        for (const char* tab : {"Filter", "Fields", "Columns", "Sort"}) {
            const ImGuiWindow* editor = PageWindow("/ViewsEditor_");
            PHONE_REQUIRE(editor != nullptr);
            IM_CHECK_GE(editor->Size.x, ImGui::GetIO().DisplaySize.x * 0.9f);
            ctx->ItemClick((std::string("**/##ViewsEditorTabs/") + tab).c_str());
            ctx->Yield(4);
            ImGuiTestItemList items;
            ctx->GatherItems(&items, editor->ID, 99);
            IM_CHECK_GT_NO_RET(items.GetSize(), 7);
            for (const ImGuiTestItemInfo& item : items) {
                if (item.RectFull.Max.x > editor->InnerRect.Max.x + 1.0f) {
                    ctx->LogError("%s: '%s' ends at %.0f, the page at %.0f", tab, item.DebugLabel, item.RectFull.Max.x,
                                  editor->InnerRect.Max.x);
                }
                IM_CHECK_NO_RET(item.RectFull.Max.x <= editor->InnerRect.Max.x + 1.0f);
            }
        }
        IM_CHECK_NO_RET(ctx->ItemExists("**/+ Add sort key"));
        IM_CHECK_EQ_NO_RET(ctx->ItemInfo("**/Delete").RectFull.Min.y, ctx->ItemInfo("**/Discard").RectFull.Min.y);
        IM_CHECK_EQ_NO_RET(g_ui.cfg.ViewsSidebarWidth, 333.0f);

        // The header names keys only for a keyboard, so the tabs stand higher without one.
        const auto tabsAt = [&] { return ctx->ItemInfo("**/##ViewsEditorTabs/Filter").RectFull.Min.y; };
        const float without = tabsAt();
        SmatchetSetHostHasKeyboard(true);
        ctx->Yield(3);
        IM_CHECK_GT_NO_RET(tabsAt(), without + ImGui::GetTextLineHeight() * 0.9f);
        SmatchetSetHostHasKeyboard(false);

        // "unsaved" after a long name takes a row of its own at most, not one letter per row.
        const ImGuiStyle& style = ImGui::GetStyle();
        const float room = PageWindow("/ViewsEditor_")->WorkRect.GetWidth() - ImGui::CalcTextSize("Rename").x -
                           style.FramePadding.x * 2.0f - style.ItemSpacing.x;
        std::string name = "W";
        while (ImGui::CalcTextSize((name + "i").c_str()).x < room) {
            name += "i";
        }
        g_ui.viewDraft.Name = name;
        ctx->Yield(3);
        IM_CHECK_LE_NO_RET(tabsAt(), without + ImGui::GetFrameHeightWithSpacing() + 1.0f);

        // With the on-screen keyboard open, the editor ends above it and scrolls down to the whole field list. The
        // page around it must not scroll too: a swipe moves the inner of two scrollers only.
        ctx->ItemClick("**/##ViewsEditorTabs/Fields");
        const float keyboard = std::floor(ImGui::GetIO().DisplaySize.y * 0.35f);
        SmatchetSetHostKeyboardHeight(keyboard);
        ctx->Yield(4);
        const ImGuiWindow* fields = PageWindow("/ViewsFieldsAvailable_");
        const ImGuiWindow* page = PageWindow("/##MobilePage_");
        ImGuiWindow* editor = PageWindow("/ViewsEditor_");
        PHONE_REQUIRE(fields != nullptr && page != nullptr && editor != nullptr);
        IM_CHECK_EQ_NO_RET(page->ScrollMax.y, 0.0f);
        IM_CHECK_GT_NO_RET(editor->ScrollMax.y, 0.0f);
        IM_CHECK_LE_NO_RET(editor->Rect().Max.y, ImGui::GetIO().DisplaySize.y - keyboard + 1.0f);
        // A warning takes its room in the editor, where it scrolls away, not from the editor.
        const float top = editor->Pos.y;
        const float content = editor->ContentSize.y;
        const std::string warningBefore = g_ui.fieldCatalogWarning;
        g_ui.fieldCatalogWarning = "The field list could not be read.";
        ctx->Yield(4);
        IM_CHECK_GT_NO_RET(editor->ContentSize.y, content);
        IM_CHECK_EQ_NO_RET(editor->Pos.y, top);
        g_ui.fieldCatalogWarning = warningBefore;
        ctx->Yield(4);
        ImGui::SetScrollY(editor, editor->ScrollMax.y);
        ctx->Yield(4);
        IM_CHECK_LE(fields->Rect().Max.y, ImGui::GetIO().DisplaySize.y - keyboard + 1.0f);
        IM_CHECK_GE(fields->Size.y, ImGui::GetFrameHeight() * 4.0f);
    };
}

// The host lifts the picture until the caret's line is above the keyboard, so that line must be inside the editor.
void RegisterViewsPageCaret(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "ViewsPageKeepsTheCaretInSight");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        SmatchetSetHostHasKeyboard(false);
        g_ui.mobilePage = MobilePage::Views;
        ctx->Yield(6);
        ctx->ItemClick("**/##ViewsEditorTabs/Filter");
        ctx->ItemClick("**/##JQLEmbedded");
        ctx->Yield(3);
        ImGuiWindow* editor = PageWindow("/ViewsEditor_");
        const ImGuiPlatformImeData& ime = GImGui->PlatformImeData;
        PHONE_REQUIRE(editor != nullptr && ime.WantVisible);
        const float fullHeight = editor->Size.y;
        const float screen = ImGui::GetIO().DisplaySize.y;

        // The keyboard covers the field.
        SmatchetSetHostKeyboardHeight(std::floor(screen - ime.InputPos.y));
        ctx->Yield(4);
        IM_CHECK_LT_NO_RET(editor->Size.y, fullHeight);
        IM_CHECK_NO_RET(ime.WantVisible);
        IM_CHECK_GE_NO_RET(ime.InputPos.y, editor->InnerRect.Min.y);
        IM_CHECK_LE_NO_RET(ime.InputPos.y + ime.InputLineHeight, editor->InnerRect.Max.y);
        // A swipe away from the field is left alone.
        ImGui::SetScrollY(editor, 0.0f);
        ctx->Yield(4);
        IM_CHECK_EQ_NO_RET(editor->Scroll.y, 0.0f);

        // A phone on its side: hardly anything is left, so the editor stays as it is and the lift does the work.
        SmatchetSetHostKeyboardHeight(std::floor(screen - editor->Pos.y - ImGui::GetFrameHeight()));
        ctx->Yield(4);
        IM_CHECK_EQ_NO_RET(editor->Size.y, fullHeight);
        ctx->KeyPress(ImGuiKey_Escape);
        SmatchetSetHostKeyboardHeight(0.0f);

        // The search box of the Fields tab is in a list of its own. When the editor ends above that list, the list is
        // not drawn for a frame, which would take the caret out of the box and close the keyboard.
        struct WarningGuard {
            std::string before = g_ui.fieldCatalogWarning;
            ~WarningGuard() { g_ui.fieldCatalogWarning = before; }
        } warningGuard;
        g_ui.fieldCatalogWarning = "The field list could not be read.";
        ctx->ItemClick("**/##ViewsEditorTabs/Fields");
        ctx->ItemClick("**/##ViewFieldSearch");
        ctx->Yield(3);
        const ImGuiID search = GImGui->ActiveId;
        const ImGuiWindow* list = PageWindow("/ViewsFieldsAvailable_");
        PHONE_REQUIRE(search != 0 && ime.WantVisible && list != nullptr);
        PHONE_REQUIRE(list->Pos.y - 2.0f - editor->Pos.y > ImGui::GetFrameHeightWithSpacing() * 3.0f);
        SmatchetSetHostKeyboardHeight(std::floor(screen - list->Pos.y + 2.0f));
        ctx->Yield(6);
        IM_CHECK_LT_NO_RET(editor->Size.y, fullHeight);
        IM_CHECK_EQ_NO_RET(GImGui->ActiveId, search);
        IM_CHECK_NO_RET(ime.WantVisible);
        IM_CHECK_LE_NO_RET(ime.InputPos.y + ime.InputLineHeight, editor->InnerRect.Max.y);
        ctx->KeyPress(ImGuiKey_Escape);
    };
}

void RegisterLogLevelFits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileTicketList", "LogLevelEndsInsideThePage");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        g_ui.mobilePage = MobilePage::Log;
        ctx->Yield(6);
        const ImGuiWindow* page = PageWindow("/##MobilePage_");
        PHONE_REQUIRE(page != nullptr);
        ImGuiTestItemList items;
        ctx->GatherItems(&items, page->ID, 1);
        IM_CHECK_GT_NO_RET(items.GetSize(), 4); // the level list, two switches, the buttons
        for (const ImGuiTestItemInfo& item : items) {
            if (item.RectFull.Max.x > page->WorkRect.Max.x + 1.0f) {
                ctx->LogError("'%s' ends at %.0f, the page at %.0f", item.DebugLabel, item.RectFull.Max.x,
                              page->WorkRect.Max.x);
            }
            IM_CHECK_NO_RET(item.RectFull.Max.x <= page->WorkRect.Max.x + 1.0f);
        }
    };
}

// Back at the top level ends the activity but not the process. The next start has a new ImGui context (its settings
// file is attached and it holds no dock layout) while the UI session still says the phone layout is in place.
void RegisterListDockedInNewContext(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileBack", "ListIsDockedWhenTheAppIsStartedAgain");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!FixtureActive(ctx)) {
            return;
        }
        PhoneStateGuard guard;
        PHONE_REQUIRE(ShowTicketListAtPhoneSize(ctx));
        StartWithNewContextSettings(ctx);
        const ImGuiWindow* list = ImGui::FindWindowByName(kListWindow);
        PHONE_REQUIRE(list != nullptr);
        IM_CHECK_NO_RET(list->DockNode != nullptr);
        IM_CHECK_GE_NO_RET(list->Size.x, ImGui::GetIO().DisplaySize.x * 0.9f);
        IM_CHECK_NO_RET(ImGui::GetIO().IniFilename == nullptr);
    };
}

} // namespace

extern "C" void SmatchetRegisterMobileTicketListTests(ImGuiTestEngine* engine) {
    RegisterFullRowsVisible(engine);
    RegisterKeyAndSummaryFit(engine);
    RegisterToolbarFits(engine);
    RegisterDetailsOpensOnKeyTap(engine);
    RegisterDetailsAndOpenEdit(engine);
    RegisterHoldMenuOpensDetails(engine);
    RegisterKeyTapTarget(engine);
    RegisterValueCellTap(engine);
    RegisterStoredWidths(engine);
    RegisterBackClosesPopupFirst(engine);
    RegisterBackEndsCellEdit(engine);
    RegisterBackSavesCellEdit(engine);
    RegisterBackElsewhereSavesNoCell(engine);
    RegisterBackOnDialog(engine);
    RegisterBackOrder(engine);
    RegisterBackOnDesktop(engine);
    RegisterSettingsFit(engine);
    RegisterLogLevelFits(engine);
    RegisterViewsPageCaret(engine);
    RegisterSettingsAboveTheKeyboard(engine);
    RegisterInjectedIconFont(engine);
    RegisterSharedSlotKeepsTabs(engine);
    RegisterToastFits(engine);
    RegisterTooltipWraps(engine);
    RegisterDesktopPopupBackground(engine);
    RegisterHoldMenuKeyNames(engine);
    RegisterKeyNamesFollowTheKeyboard(engine);
    RegisterFiltersStartAtTheEdge(engine);
    RegisterViewsPageFits(engine);
    RegisterListDockedInNewContext(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
