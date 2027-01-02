// mobile_first_run.test.cpp — bucket-E coverage for the mobile shell's first-run page
// (SmatchetUI::drawMobileFirstRunPage, SmatchetMobileFirstRunUi.cpp) and for "Open Preferences" in the mobile
// shell.
//
// DRIVE SEAM (same as mobile_view_quick_switcher.test.cpp): cfg.UiMode == UiMode::Mobile pins the mobile shell
// whatever the window width. The first-run page shows while TrackerSetupPure::FirstRunMenuLocked reads true:
// cfg.BackendHasBeenReachable == false and trackerSetupSkipped == false.
//
// Cases:
//   Page_ReplacesTheShellUntilSkipped — the page shows the four trackers, the chosen tracker's sign-in rows and a
//     Connect that stays inside the screen; the bottom nav is not drawn; choosing a tracker swaps the rows;
//     "Look around first" hands the shell back.
//   Connect_DisabledUntilTheFieldsAreFilled — Connect is disabled while a field is blank.
//   Connect_LatchIsConsumedByThePage — the page consumes a green check's "save now" latch and saves nothing for
//     a pin of other values; "Look around first" drops a check that is still running.
//   PreferencesRequest_DroppedOnTheSetupPage — a Preferences request during first run does not pick a later page.
//   TicketPanes_DockWhenTheSavedLayoutHasNone — a saved layout with no ticket list still gets the docked split.
//   OpenPreferences_GoesToTheSettingsPage — the request the grid's welcome and error states make (the desktop
//     Preferences window, which the shell never draws) lands on the Settings page and is consumed.
//   SettingsPage_LabelsAreAboveTheFields — the Tracker sign-in rows of the Settings page use the phone layout.
//   Page_ScrollsToEveryControlInLandscape — on a short screen with large text the user can scroll to every control.
//   BottomNav_LabelsFitTheirButtons — every letter of the longest tab label is drawn on a narrow screen.
//   WelcomeBlock_TakesTheWholeWidth — the grid's welcome text is as wide as the page, not a desktop-width column.
//
// No backend and no network: nothing here starts a probe.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h" // where the mobile layout is saved
#include "SmatchetUiModeIds.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetToast.h" // a toast left by an earlier test would cover the tracker buttons

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

namespace {

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 300) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

void RequestWindowSize(float width, float height) {
    g_ui.requestWindowWidth = static_cast<int>(width);
    g_ui.requestWindowHeight = static_cast<int>(height);
    g_ui.requestWindowResize = true;
}

// Puts back every g_ui field these tests change. The Preferences buffers are dropped, not restored: the page
// loaded them, and a tracker choice left in them would read as an unsaved edit to the tests that follow.
struct FirstRunStateGuard {
    UiMode uiMode = g_ui.cfg.UiMode;
    bool reachable = g_ui.cfg.BackendHasBeenReachable;
    bool skipped = g_ui.trackerSetupSkipped;
    bool showPreferences = g_ui.showPreferences;
    MobilePage page = g_ui.mobilePage;
    PreferencesCategory category = g_ui.preferencesCategory;
    ImVec2 windowSize = ImGui::GetIO().DisplaySize;
    float fontScale = ImGui::GetStyle().FontScaleMain;
    ~FirstRunStateGuard() {
        g_ui.cfg.UiMode = uiMode;
        g_ui.cfg.BackendHasBeenReachable = reachable;
        g_ui.trackerSetupSkipped = skipped;
        g_ui.showPreferences = showPreferences;
        g_ui.requestPreferencesFocus = false;
        g_ui.mobilePage = page;
        g_ui.preferencesCategory = category;
        ImGui::GetStyle().FontScaleMain = fontScale;
        if (ImGui::GetIO().DisplaySize.x != windowSize.x || ImGui::GetIO().DisplaySize.y != windowSize.y) {
            RequestWindowSize(windowSize.x, windowSize.y);
        }
        g_ui.mobileDrawerOpen = false;
        g_ui.preferencesBuffersLoaded = false;
    }
};

bool EnterMobileShell(ImGuiTestContext* ctx, bool firstRun) {
    g_ui.cfg.UiMode = UiMode::Mobile;
    g_ui.cfg.BackendHasBeenReachable = !firstRun;
    g_ui.trackerSetupSkipped = false;
    g_ui.mobilePage = MobilePage::Grid;
    g_ui.preferencesBuffersLoaded = false;
    SmatchetToastManager::Instance().DismissAllLive();
    ctx->SetRef("##MobileShell");
    return YieldUntil(ctx, [&] {
        const ImGuiWindow* w = ImGui::FindWindowByName("##MobileShell");
        return w != nullptr && w->Active;
    });
}

// Scrolls the setup page until the control is in view, as a user on a short screen does. An item outside the view has
// no label for the test engine to find.
bool ShowOnPage(ImGuiTestContext* ctx, const char* path) {
    ImGuiWindow* page = nullptr;
    for (ImGuiWindow* w : GImGui->Windows) {
        if (w->WasActive && std::strstr(w->Name, "/##MobileFirstRun_") != nullptr) {
            page = w;
        }
    }
    if (page == nullptr) {
        return ctx->ItemExists(path);
    }
    for (float y = 0.0f;; y += page->InnerRect.GetHeight() * 0.4f) {
        ImGui::SetScrollY(page, ImMin(y, page->ScrollMax.y));
        ctx->Yield(3);
        if (ctx->ItemExists(path)) {
            const ImRect item = ctx->ItemInfo(path).RectFull;
            if (item.Min.y >= page->InnerRect.Min.y && item.Max.y <= page->InnerRect.Max.y) {
                return true;
            }
        }
        if (y >= page->ScrollMax.y) {
            return false;
        }
    }
}

void RegisterPageReplacesTheShell(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "Page_ReplacesTheShellUntilSkipped");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/true));
        IM_CHECK(YieldUntil(ctx, [&] { return ShowOnPage(ctx, "**/Linear"); }, 20));
        IM_CHECK(ShowOnPage(ctx, "**/Jira"));
        IM_CHECK(ShowOnPage(ctx, "**/Plane"));
        IM_CHECK(ShowOnPage(ctx, "**/GitHub"));
        IM_CHECK(ShowOnPage(ctx, "**/Connect"));
        // The shell's own bands are not drawn under the page.
        IM_CHECK(!ctx->ItemExists("**/##MobileMenu"));

        // Connect and the tracker buttons stay inside the screen.
        const ImGuiWindow* shell = ImGui::FindWindowByName("##MobileShell");
        IM_CHECK(shell != nullptr);
        const float right = shell->Pos.x + shell->Size.x;
        IM_CHECK(ShowOnPage(ctx, "**/Connect"));
        IM_CHECK_LE(ctx->ItemInfo("**/Connect").RectFull.Max.x, right + 0.5f);
        IM_CHECK(ShowOnPage(ctx, "**/Linear"));
        IM_CHECK_LE(ctx->ItemInfo("**/Linear").RectFull.Max.x, right + 0.5f);

        // Choosing a tracker swaps the sign-in rows; the labels sit above the fields, so a field's id is "##label".
        IM_CHECK_NO_RET(ShowOnPage(ctx, "**/Linear"));
        ctx->ItemClick("**/Linear");
        IM_CHECK(YieldUntil(ctx, [&] { return std::strcmp(g_ui.trackerTypeBuf, "Linear") == 0; }));
        IM_CHECK(YieldUntil(ctx, [&] { return ShowOnPage(ctx, "**/##Team Key"); }, 20));
        IM_CHECK(!ShowOnPage(ctx, "**/##Domain"));
        IM_CHECK_NO_RET(ShowOnPage(ctx, "**/Jira"));
        ctx->ItemClick("**/Jira");
        IM_CHECK(YieldUntil(ctx, [&] { return ShowOnPage(ctx, "**/##Domain"); }, 20));
        IM_CHECK(ShowOnPage(ctx, "**/##Email"));
        IM_CHECK(ShowOnPage(ctx, "**/##API Token"));

        // "Look around first" hands the shell back, for this session.
        IM_CHECK_NO_RET(ShowOnPage(ctx, "**/Look around first (read-only)"));
        ctx->ItemClick("**/Look around first (read-only)");
        IM_CHECK(YieldUntil(ctx, [&] { return g_ui.trackerSetupSkipped; }));
        IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/##MobileMenu"); }));
        IM_CHECK(!ctx->ItemExists("**/Look around first (read-only)"));
    };
}

void RegisterConnectDisabledUntilFilled(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "Connect_DisabledUntilTheFieldsAreFilled");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/true));
        IM_CHECK(YieldUntil(ctx, [&] { return ShowOnPage(ctx, "**/Linear"); }, 20));
        // Linear's key is never prefilled, so its Connect is waiting for a field.
        IM_CHECK_NO_RET(ShowOnPage(ctx, "**/Linear"));
        ctx->ItemClick("**/Linear");
        IM_CHECK(YieldUntil(ctx, [&] { return ShowOnPage(ctx, "**/##Team Key"); }, 20));
        g_ui.linearApiKeyBuf[0] = '\0';
        ctx->Yield(2);
        IM_CHECK(ShowOnPage(ctx, "**/Connect"));
        IM_CHECK((ctx->ItemInfo("**/Connect").ItemFlags & ImGuiItemFlags_Disabled) != 0);
        IM_CHECK(!g_ui.trackerPrefsTestInFlight);
    };
}

// A phone held sideways with large text shows a small part of the page: the user can scroll to every control.
void RegisterPageInLandscape(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "Page_ScrollsToEveryControlInLandscape");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/true));
        RequestWindowSize(730.0f, 340.0f);
        ImGui::GetStyle().FontScaleMain = 1.5f;
        IM_CHECK(YieldUntil(ctx, [&] { return ImGui::GetIO().DisplaySize.y < 400.0f; }));
        ctx->Yield(6);
        IM_CHECK(ShowOnPage(ctx, "**/Jira"));
        ctx->ItemClick("**/Jira");
        for (const char* control :
             {"**/Linear", "**/Plane", "**/GitHub", "**/##Domain", "**/##Email", "**/##API Token", "**/Connect"}) {
            const bool reached = ShowOnPage(ctx, control);
            if (!reached) {
                ctx->LogError("%s cannot be scrolled into view", control);
            }
            IM_CHECK(reached);
        }
        IM_CHECK(ShowOnPage(ctx, "**/Look around first (read-only)"));
        ctx->ItemClick("**/Look around first (read-only)");
        IM_CHECK(YieldUntil(ctx, [&] { return g_ui.trackerSetupSkipped; }));
    };
}

// A green Connect check leaves a "save now" latch for the page to consume. The page consumes it (a latch left
// standing would save later, from another screen); with a verified pin for other values than the fields hold it
// saves nothing. "Look around first" drops a check that is still running.
void RegisterConnectLatchIsConsumedByThePage(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "Connect_LatchIsConsumedByThePage");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        const std::string pinBefore = g_ui.trackerPrefsTestVerifiedFingerprint;
        IM_CHECK_NO_RET(EnterMobileShell(ctx, /*firstRun=*/true));
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return ShowOnPage(ctx, "**/Connect"); }, 20));
        g_ui.trackerPrefsTestVerifiedFingerprint = "0000000000000000";
        g_ui.trackerPrefsConnectSavePending = true;
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.trackerPrefsConnectSavePending);
        IM_CHECK_NO_RET(!g_ui.cfg.BackendHasBeenReachable); // nothing was saved: still the first run
        IM_CHECK_NO_RET(ShowOnPage(ctx, "**/Connect"));

        g_ui.trackerPrefsConnectAfterProbe = true;
        IM_CHECK_NO_RET(ShowOnPage(ctx, "**/Look around first (read-only)"));
        ctx->ItemClick("**/Look around first (read-only)");
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return g_ui.trackerSetupSkipped; }));
        IM_CHECK_NO_RET(!g_ui.trackerPrefsConnectAfterProbe);
        IM_CHECK_NO_RET(!g_ui.trackerPrefsConnectSavePending);
        g_ui.trackerPrefsConnectAfterProbe = false;
        g_ui.trackerPrefsConnectSavePending = false;
        g_ui.trackerPrefsTestVerifiedFingerprint = pinBefore;
    };
}

// A Preferences request that arrives while the setup page is up (a shortcut, a command) is dropped: it must not
// choose the page the user lands on after connecting.
void RegisterPreferencesRequestDuringFirstRun(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "PreferencesRequest_DroppedOnTheSetupPage");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/true));
        IM_CHECK(YieldUntil(ctx, [&] { return ShowOnPage(ctx, "**/Connect"); }, 20));
        g_ui.requestPreferencesFocus = true;
        ctx->Yield(3);
        IM_CHECK(!g_ui.requestPreferencesFocus);
        IM_CHECK_EQ(static_cast<int>(g_ui.mobilePage), static_cast<int>(MobilePage::Grid));
        IM_CHECK(ShowOnPage(ctx, "**/Connect"));
    };
}

void RegisterOpenPreferencesGoesToSettings(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "OpenPreferences_GoesToTheSettingsPage");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/false));
        IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/##MobileMenu"); }));
        // What "Open Preferences" in the grid's welcome and error states does.
        g_ui.showPreferences = true;
        g_ui.requestPreferencesFocus = true;
        IM_CHECK(YieldUntil(ctx, [&] { return g_ui.mobilePage == MobilePage::Settings; }));
        IM_CHECK(!g_ui.requestPreferencesFocus);
        IM_CHECK(!g_ui.showPreferences);
        // The Settings page is the one drawn: only the Preferences body loads these buffers.
        IM_CHECK(YieldUntil(ctx, [&] { return g_ui.preferencesBuffersLoaded; }));
    };
}

// On a phone a label beside its field leaves the field no room: the Settings page puts it above, so a field's id is
// "##label".
void RegisterSettingsLabelsAboveFields(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "SettingsPage_LabelsAreAboveTheFields");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/false));
        g_ui.preferencesCategory = PreferencesCategory::Tracker;
        g_ui.mobilePage = MobilePage::Settings;
        IM_CHECK(YieldUntil(ctx, [&] { return g_ui.preferencesBuffersLoaded; }));
        std::snprintf(g_ui.trackerTypeBuf, sizeof(g_ui.trackerTypeBuf), "%s", "Jira");
        IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/##Domain"); }));
        IM_CHECK(!ctx->ItemExists("**/Domain"));
    };
}

// The letters drawn inside `rect`: every glyph is four vertices with a texture coordinate of its own, while the
// button's fill uses the atlas' white pixel.
int GlyphsDrawnIn(const ImGuiWindow& window, const ImRect& rect) {
    const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
    int vertices = 0;
    for (const ImDrawVert& v : window.DrawList->VtxBuffer) {
        const bool inside =
            v.pos.x >= rect.Min.x && v.pos.x <= rect.Max.x && v.pos.y >= rect.Min.y && v.pos.y <= rect.Max.y;
        vertices += (inside && (v.uv.x != white.x || v.uv.y != white.y)) ? 1 : 0;
    }
    return vertices / 4;
}

void RegisterBottomNavLabelsFit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "BottomNav_LabelsFitTheirButtons");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/false));
        RequestWindowSize(360.0f, 700.0f);
        ImGui::GetStyle().FontScaleMain = 1.5f;
        IM_CHECK(YieldUntil(ctx, [&] { return ImGui::GetIO().DisplaySize.x < 500.0f; }));
        ctx->Yield(6);
        const ImGuiTestItemInfo tab = ctx->ItemInfo("**/Settings");
        IM_CHECK(tab.ID != 0 && tab.Window != nullptr);
        // At the base size the word is wider than its button, so the row has to use smaller letters.
        IM_CHECK_GT(ImGui::CalcTextSize("Settings").x, tab.RectFull.GetWidth());
        IM_CHECK_EQ(GlyphsDrawnIn(*tab.Window, tab.RectFull), 8);

        // The row keeps the same distance from both screen edges.
        ImGuiTestItemList buttons;
        ctx->GatherItems(&buttons, tab.Window->ID, 2);
        float left = FLT_MAX;
        float right = 0.0f;
        for (const ImGuiTestItemInfo& button : buttons) {
            left = ImMin(left, button.RectFull.Min.x);
            right = ImMax(right, button.RectFull.Max.x);
        }
        const ImRect bar = tab.Window->Rect();
        IM_CHECK_GE(left - bar.Min.x, 4.0f);
        IM_CHECK_LT(std::fabs((left - bar.Min.x) - (bar.Max.x - right)), 1.5f);
    };
}

// The block is given a width in desktop pixels; the phone's larger text needs all the width there is. The window is
// wider than that desktop width, or both layouts would look the same.
void RegisterWelcomeBlockWidth(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "WelcomeBlock_TakesTheWholeWidth");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/true));
        g_ui.trackerSetupSkipped = true;
        RequestWindowSize(900.0f, 800.0f);
        const ImGuiWindow* block = nullptr;
        const bool shown = YieldUntil(ctx, [&] {
            for (const ImGuiWindow* w : GImGui->Windows) {
                if (w->WasActive && std::strstr(w->Name, "/##GridWelcomeState_") != nullptr) {
                    block = w;
                }
            }
            return block != nullptr;
        });
        IM_CHECK(shown);
        ctx->Yield(6);
        IM_CHECK_GT(block->ParentWindow->WorkRect.GetWidth(), 600.0f);
        IM_CHECK_GE(block->Size.x, block->ParentWindow->WorkRect.GetWidth() - 1.0f);
    };
}

} // namespace

// The app was opened once before the tracker was connected: the saved mobile layout exists, and it has no
// ticket list in it. The list must still come up docked and hold the whole page, and the detail pane must take its
// own slot below it once a ticket is asked for, not come up as a loose window.
void RegisterTicketPanesDockWithAnOlderLayout(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "TicketPanes_DockWhenTheSavedLayoutHasNone");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        g_ui.cfg.UiMode = UiMode::Desktop;
        ctx->Yield(3); // the desktop layout is back before the mobile one is replaced on disk
        {
            std::ofstream layout(ConfigManager::GetMobileImGuiSettingsPath(), std::ios::trunc);
            layout << "[Window][##MobileShell]\nPos=0,0\nSize=400,800\nCollapsed=0\n\n";
            IM_CHECK(layout.good());
        }
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/false));
        IM_CHECK(YieldUntil(ctx, [&] {
            const ImGuiWindow* list = ImGui::FindWindowByName("Issues###MobileGridList");
            return list != nullptr && list->DockNode != nullptr && !g_ui.gridPanes.empty();
        }));
        ctx->Yield(2);
        const float aloneHeight = ImGui::FindWindowByName("Issues###MobileGridList")->DockNode->Size.y;
        SpreadsheetState& cells = g_ui.gridPanes.front().gridState;
        cells.SetActiveCell("UI-TEST-1", "id", 0, 0, 0);
        g_ui.mobileDetailsRequested = true; // what a tap on the ticket's key cell leaves behind
        const bool docked = YieldUntil(ctx, [&] {
            const ImGuiWindow* detail = ImGui::FindWindowByName("Details###MobileGridDetail");
            return detail != nullptr && detail->DockNode != nullptr;
        });
        if (!docked) {
            cells.ClearActiveCell();
        }
        IM_CHECK(docked);
        ctx->Yield(2);
        // The split is taken from the space the shell gives the panes: the list is at least half of it, above
        // the detail pane, and both end inside the shell.
        const ImGuiWindow* list = ImGui::FindWindowByName("Issues###MobileGridList");
        const ImGuiWindow* detail = ImGui::FindWindowByName("Details###MobileGridDetail");
        const ImGuiWindow* shell = ImGui::FindWindowByName("##MobileShell");
        IM_CHECK(list != nullptr && detail != nullptr && shell != nullptr);
        IM_CHECK(list->DockNode != nullptr && detail->DockNode != nullptr);
        IM_CHECK_LT(list->DockNode->Size.y, aloneHeight);
        IM_CHECK_GE(list->DockNode->Size.y, detail->DockNode->Size.y);
        IM_CHECK_LT(list->DockNode->Pos.y, detail->DockNode->Pos.y);
        IM_CHECK_LE(detail->DockNode->Pos.y + detail->DockNode->Size.y, shell->Pos.y + shell->Size.y + 0.5f);
        cells.ClearActiveCell();
        ctx->Yield(3);
        IM_CHECK(!g_ui.mobileDetailsOpen);
        list = ImGui::FindWindowByName("Issues###MobileGridList");
        IM_CHECK(list != nullptr && list->DockNode != nullptr);
        IM_CHECK_GT(list->DockNode->Size.y, aloneHeight - 1.0f);
    };
}

// With the keyboard over the bottom of the screen, scrolling down brings Connect above it.
void RegisterConnectAboveTheKeyboard(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "Connect_ReachableAboveTheKeyboard");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        struct KeyboardGuard {
            ~KeyboardGuard() { SmatchetSetHostKeyboardHeight(0.0f); }
        } keyboardGuard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/true));
        IM_CHECK(YieldUntil(ctx, [&] { return ShowOnPage(ctx, "**/Connect"); }, 20));
        const float screen = ImGui::GetIO().DisplaySize.y;
        const float keyboard = screen * 0.6f;
        SmatchetSetHostKeyboardHeight(keyboard);
        ctx->Yield(3);
        ImGuiWindow* page = ctx->ItemInfo("**/Connect").Window;
        IM_CHECK(page != nullptr);
        ImGui::SetScrollY(page, page->ScrollMax.y);
        ctx->Yield(3);
        IM_CHECK_LE(ctx->ItemInfo("**/Connect").RectFull.Max.y, screen - keyboard);
    };
}

extern "C" void SmatchetRegisterMobileFirstRunTests(ImGuiTestEngine* engine) {
    RegisterTicketPanesDockWithAnOlderLayout(engine);
    RegisterConnectLatchIsConsumedByThePage(engine);
    RegisterPreferencesRequestDuringFirstRun(engine);
    RegisterPageReplacesTheShell(engine);
    RegisterConnectDisabledUntilFilled(engine);
    RegisterConnectAboveTheKeyboard(engine);
    RegisterPageInLandscape(engine);
    RegisterOpenPreferencesGoesToSettings(engine);
    RegisterSettingsLabelsAboveFields(engine);
    RegisterBottomNavLabelsFit(engine);
    RegisterWelcomeBlockWidth(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
