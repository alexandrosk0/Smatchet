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

// Puts back every g_ui field these tests change. The Preferences buffers are dropped, not restored: the page
// loaded them, and a tracker choice left in them would read as an unsaved edit to the tests that follow.
struct FirstRunStateGuard {
    UiMode uiMode = g_ui.cfg.UiMode;
    bool reachable = g_ui.cfg.BackendHasBeenReachable;
    bool skipped = g_ui.trackerSetupSkipped;
    bool showPreferences = g_ui.showPreferences;
    MobilePage page = g_ui.mobilePage;
    ~FirstRunStateGuard() {
        g_ui.cfg.UiMode = uiMode;
        g_ui.cfg.BackendHasBeenReachable = reachable;
        g_ui.trackerSetupSkipped = skipped;
        g_ui.showPreferences = showPreferences;
        g_ui.requestPreferencesFocus = false;
        g_ui.mobilePage = page;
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

void RegisterPageReplacesTheShell(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "MobileFirstRun", "Page_ReplacesTheShellUntilSkipped");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        FirstRunStateGuard guard;
        IM_CHECK(EnterMobileShell(ctx, /*firstRun=*/true));
        IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/Linear"); }));
        IM_CHECK(ctx->ItemExists("**/Jira"));
        IM_CHECK(ctx->ItemExists("**/Plane"));
        IM_CHECK(ctx->ItemExists("**/GitHub"));
        IM_CHECK(ctx->ItemExists("**/Connect"));
        // The shell's own bands are not drawn under the page.
        IM_CHECK(!ctx->ItemExists("**/##MobileMenu"));

        // Connect and the tracker buttons stay inside the screen.
        const ImGuiWindow* shell = ImGui::FindWindowByName("##MobileShell");
        IM_CHECK(shell != nullptr);
        const float right = shell->Pos.x + shell->Size.x;
        IM_CHECK_LE(ctx->ItemInfo("**/Connect").RectFull.Max.x, right + 0.5f);
        IM_CHECK_LE(ctx->ItemInfo("**/Linear").RectFull.Max.x, right + 0.5f);

        // Choosing a tracker swaps the sign-in rows; the labels sit above the fields, so a field's id is "##label".
        ctx->ItemClick("**/Linear");
        IM_CHECK(YieldUntil(ctx, [&] { return std::strcmp(g_ui.trackerTypeBuf, "Linear") == 0; }));
        IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/##Team Key"); }));
        IM_CHECK(!ctx->ItemExists("**/##Domain"));
        ctx->ItemClick("**/Jira");
        IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/##Domain"); }));
        IM_CHECK(ctx->ItemExists("**/##Email"));
        IM_CHECK(ctx->ItemExists("**/##API Token"));

        // "Look around first" hands the shell back, for this session.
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
        IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/Linear"); }));
        // Linear's key is never prefilled, so its Connect is waiting for a field.
        ctx->ItemClick("**/Linear");
        IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/##Team Key"); }));
        g_ui.linearApiKeyBuf[0] = '\0';
        ctx->Yield(2);
        IM_CHECK((ctx->ItemInfo("**/Connect").ItemFlags & ImGuiItemFlags_Disabled) != 0);
        IM_CHECK(!g_ui.trackerPrefsTestInFlight);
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
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return ctx->ItemExists("**/Connect"); }));
        g_ui.trackerPrefsTestVerifiedFingerprint = "0000000000000000";
        g_ui.trackerPrefsConnectSavePending = true;
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.trackerPrefsConnectSavePending);
        IM_CHECK_NO_RET(!g_ui.cfg.BackendHasBeenReachable); // nothing was saved: still the first run
        IM_CHECK_NO_RET(ctx->ItemExists("**/Connect"));

        g_ui.trackerPrefsConnectAfterProbe = true;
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
        IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists("**/Connect"); }));
        g_ui.requestPreferencesFocus = true;
        ctx->Yield(3);
        IM_CHECK(!g_ui.requestPreferencesFocus);
        IM_CHECK_EQ(static_cast<int>(g_ui.mobilePage), static_cast<int>(MobilePage::Grid));
        IM_CHECK(ctx->ItemExists("**/Connect"));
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

} // namespace

// The app was opened once before the tracker was connected: the saved mobile layout exists, and it has no
// ticket list in it. The list and the detail pane must still come up docked, not as loose windows.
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
            const ImGuiWindow* detail = ImGui::FindWindowByName("Details###MobileGridDetail");
            return list != nullptr && detail != nullptr && list->DockNode != nullptr && detail->DockNode != nullptr;
        }));
        ctx->Yield(2);
        // The split is taken from the space the shell gives the panes: the list is the larger part, above the
        // detail pane, and both end inside the shell.
        const ImGuiWindow* list = ImGui::FindWindowByName("Issues###MobileGridList");
        const ImGuiWindow* detail = ImGui::FindWindowByName("Details###MobileGridDetail");
        const ImGuiWindow* shell = ImGui::FindWindowByName("##MobileShell");
        IM_CHECK(list != nullptr && detail != nullptr && shell != nullptr);
        IM_CHECK(list->DockNode != nullptr && detail->DockNode != nullptr);
        IM_CHECK_GT(list->DockNode->Size.y, detail->DockNode->Size.y);
        IM_CHECK_LT(list->DockNode->Pos.y, detail->DockNode->Pos.y);
        IM_CHECK_LE(detail->DockNode->Pos.y + detail->DockNode->Size.y, shell->Pos.y + shell->Size.y + 0.5f);
    };
}

extern "C" void SmatchetRegisterMobileFirstRunTests(ImGuiTestEngine* engine) {
    RegisterTicketPanesDockWithAnOlderLayout(engine);
    RegisterConnectLatchIsConsumedByThePage(engine);
    RegisterPreferencesRequestDuringFirstRun(engine);
    RegisterPageReplacesTheShell(engine);
    RegisterConnectDisabledUntilFilled(engine);
    RegisterOpenPreferencesGoesToSettings(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
