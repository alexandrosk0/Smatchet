// global_action_keys.test.cpp — bucket-E (ImGui Test Engine) coverage for the app-wide action keys
// (docs/plans/shipped/global-action-keys.md, INPUT_UX_AUDIT.md #147-#151, #157). Each case presses the real key
// through SmatchetUI::dispatchKeybindings -> command registry -> the window that consumes it; none calls a
// handler directly.
//
//   A. RefreshKeys_RerunTheViewQuery       F5, Ctrl+R, Ctrl+Shift+R and Ctrl+F5 re-run the active view's query
//                                          (seen through the navigation history, which only a sync pushes to).
//   B. RefreshKey_F5_StaysWithScripts      with the Scripts window holding the keyboard, plain F5 does not refresh.
//   C. NewIssue_CtrlN                      Ctrl+N starts the new-issue draft; read-only mode refuses it.
//   D. SaveKeys_NeedTheUnsavedStrip        Ctrl+S saves and Ctrl+Shift+S opens "Save view as new" while the strip
//                                          shows over a focused pane; neither acts from the Views dashboard.
//   E. DashboardKeys_AltN_OnlyAltN         Alt+N creates a view in the Views dashboard; Ctrl+N and Ctrl+Shift+N
//                                          do not (#151).
//   F. Palette_CtrlK                       Ctrl+K opens the command palette; Ctrl+Shift+V does not.
//   G. PasteAsPlainText_CtrlShiftV         Ctrl+Shift+V pastes into a text field and opens no palette (#150);
//                                          held down, it repeats.
//   H. DashboardKeys_WorkOnTheMobileViewsPage
//                                          the mobile shell's Views page is the dashboard too: Alt+N creates a view
//                                          there while the desktop window's show flag is off.
//   I. TrackerKeys_WaitForAFirstConnection a key whose menu item is greyed out until a tracker connection has worked
//                                          once does nothing then either.
//   J. ZenMode_CountsOnlyItsOwnEscapes     an Esc that closes the palette is not the first of the two that leave Zen
//                                          mode.
//   K. SaveAsNew_KeepsALongName            the name box of "Save view as new" keeps a name of any length.
//
// Each case puts back what it touched through a scope guard, red or green.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "SmatchetUiModeIds.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <future>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace {

const char* const kPaletteWindow = "##cmdpalette";
const char* const kGridWindow = "Smatchet - Active Project";
const char* const kStaleQuery = "zz stale global key query";

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 120) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// Command handlers hop to the UI thread and wait for it, so they run on a worker while the test steps frames.
smatchet::cmd::CommandResult RunCommand(ImGuiTestContext* ctx, AppController* app, const std::string& name,
                                        const nlohmann::json& args) {
    std::future<smatchet::cmd::CommandResult> pending = std::async(std::launch::async, [app, name, args] {
        smatchet::cmd::CommandContext cmdCtx;
        cmdCtx.ConfirmedDestructive = true; // view.delete, for the clean-up
        return app->Commands().Dispatch(name, args, cmdCtx);
    });
    while (pending.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
        ctx->Yield();
    }
    return pending.get();
}

std::vector<std::string> ViewIdsInOrder(ImGuiTestContext* ctx, AppController* app) {
    nlohmann::json args;
    args["limit"] = 500;
    const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.list", args);
    std::vector<std::string> ids;
    if (r.Ok && r.Data && r.Data->contains("items")) {
        for (const auto& item : (*r.Data)["items"]) {
            ids.push_back(item.value("id", std::string()));
        }
    }
    return ids;
}

std::string CurrentViewId(ImGuiTestContext* ctx, AppController* app) {
    const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.current", nlohmann::json::object());
    return r.Ok && r.Data ? r.Data->value("id", std::string()) : std::string();
}

std::string ViewJqlOf(ImGuiTestContext* ctx, AppController* app, const std::string& id) {
    nlohmann::json args;
    args["limit"] = 500;
    const smatchet::cmd::CommandResult r = RunCommand(ctx, app, "view.list", args);
    if (r.Ok && r.Data && r.Data->contains("items")) {
        for (const auto& item : (*r.Data)["items"]) {
            if (item.value("id", std::string()) == id) {
                return item.value("jql", std::string());
            }
        }
    }
    return std::string();
}

// What a case changes in the shared session, put back red or green.
struct ActionKeysGuard {
    UiMode uiMode = g_ui.cfg.UiMode;
    bool reachable = g_ui.cfg.BackendHasBeenReachable;
    bool readOnly = g_ui.cfg.ReadOnlyMode;
    bool zen = g_ui.cfg.ZenMode;
    bool setupSkipped = g_ui.trackerSetupSkipped;
    std::string jql = g_ui.cfg.JqlQuery;
    bool showViews = g_ui.showViewsDashboard;
    ActionKeysGuard() {
        g_ui.cfg.UiMode = UiMode::Desktop;
        g_ui.cfg.BackendHasBeenReachable = true;
    }
    ~ActionKeysGuard() {
        g_ui.scriptsKeyboard.Frame = -1;
        g_ui.viewsDirty = false;
        g_ui.requestViewsDashboardFocus = false;
        g_ui.requestActiveProjectFocus = false;
        g_ui.showViewsDashboard = showViews;
        g_ui.cfg.ReadOnlyMode = readOnly;
        g_ui.cfg.ZenMode = zen;
        g_ui.trackerSetupSkipped = setupSkipped;
        g_ui.cfg.JqlQuery = jql;
        g_ui.cfg.BackendHasBeenReachable = reachable;
        g_ui.cfg.UiMode = uiMode;
        SmatchetToastManager::Instance().DismissAllLive();
    }
};

AppController* BootedApp(ImGuiTestContext* ctx) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo("SKIP: app not booted");
    }
    return app;
}

// Brings the grid pane window to the front and waits until it holds the keyboard as dispatch sees it: a pane
// window reported focus on the last frame and it is the focused pane.
bool FocusGridPane(ImGuiTestContext* ctx) {
    return YieldUntil(ctx, [&] {
        g_ui.requestActiveProjectFocus = true;
        return !g_ui.lastPaneFocusReport.empty() && g_ui.lastPaneFocusReport == g_ui.focusedPaneId;
    });
}

bool PaletteOpen() {
    const ImGuiWindow* palette = ImGui::FindWindowByName(kPaletteWindow);
    return palette != nullptr && palette->Active;
}

// ---- A. Refresh ----------------------------------------------------------------------------------------

void CheckRefreshChord(ImGuiTestContext* ctx, AppController* app, ImGuiKeyChord chord, const char* name,
                       const std::string& viewJql) {
    // The history's current entry is the stale query; only a sync (SyncWithCurrentView) pushes the view's.
    g_ui.cfg.JqlQuery = kStaleQuery;
    g_ui.navHistory.Push(NavigationEntry{kStaleQuery});
    ImGui::ClearActiveID();
    ctx->KeyPress(chord);
    const bool ran = YieldUntil(ctx, [&] {
        const NavigationEntry* cur = g_ui.navHistory.Current();
        return cur != nullptr && cur->Jql == viewJql;
    });
    if (!ran) {
        ctx->LogError("%s did not re-run the active view's query", name);
    }
    IM_CHECK_NO_RET(ran);
    (void)app;
}

void RegisterRefreshKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "RefreshKeys_RerunTheViewQuery");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        const std::string viewId = CurrentViewId(ctx, app);
        const std::string viewJql = ViewJqlOf(ctx, app, viewId);
        IM_CHECK_NO_RET(!viewId.empty());
        IM_CHECK_NO_RET(viewJql != kStaleQuery);
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        CheckRefreshChord(ctx, app, ImGuiKey_F5, "F5", viewJql);
        CheckRefreshChord(ctx, app, ImGuiMod_Ctrl | ImGuiKey_R, "Ctrl+R", viewJql);
        CheckRefreshChord(ctx, app, ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_R, "Ctrl+Shift+R", viewJql);
        CheckRefreshChord(ctx, app, ImGuiMod_Ctrl | ImGuiKey_F5, "Ctrl+F5", viewJql);
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

void RegisterRefreshStaysWithScripts(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "RefreshKey_F5_StaysWithScripts");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        const std::string viewJql = ViewJqlOf(ctx, app, CurrentViewId(ctx, app));
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        g_ui.cfg.JqlQuery = kStaleQuery;
        g_ui.navHistory.Push(NavigationEntry{kStaleQuery});
        // The stamp the Scripts window leaves while it has the keyboard, held for the whole press.
        g_ui.scriptsKeyboard.Frame = ImGui::GetFrameCount() + 1000000;
        ctx->KeyPress(ImGuiKey_F5);
        ctx->Yield(10);
        const NavigationEntry* cur = g_ui.navHistory.Current();
        IM_CHECK_NO_RET(cur != nullptr && cur->Jql == kStaleQuery);
        // The same press with the stamp gone does refresh.
        g_ui.scriptsKeyboard.Frame = -1;
        ctx->KeyPress(ImGuiKey_F5);
        const bool ran = YieldUntil(ctx, [&] {
            const NavigationEntry* now = g_ui.navHistory.Current();
            return now != nullptr && now->Jql == viewJql;
        });
        IM_CHECK_NO_RET(ran);
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

// ---- C. New issue --------------------------------------------------------------------------------------

void RegisterNewIssue(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "NewIssue_CtrlN");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        const bool hadDraft = g_ui.newIssueDraftActive;
        g_ui.newIssueDraftActive = false;

        // Read-only mode: the key does nothing, and the command says why.
        g_ui.cfg.ReadOnlyMode = true;
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_N);
        ctx->Yield(10);
        IM_CHECK_NO_RET(!g_ui.newIssueDraftActive);
        IM_CHECK_NO_RET(!RunCommand(ctx, app, "issue.new_draft", nlohmann::json::object()).Ok);

        g_ui.cfg.ReadOnlyMode = false;
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_N);
        const bool started = YieldUntil(ctx, [] { return g_ui.newIssueDraftActive; });
        if (!started) {
            ctx->LogError("Ctrl+N did not start the new-issue draft");
        }
        IM_CHECK_NO_RET(started);
        g_ui.newIssueDraftActive = hadDraft;
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

// ---- D. Save keys --------------------------------------------------------------------------------------

void RegisterSaveKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "SaveKeys_NeedTheUnsavedStrip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);

        // From the Views dashboard the strip is not the window that has the keyboard: nothing is saved.
        g_ui.viewsDirty = true;
        g_ui.showViewsDashboard = true;
        YieldUntil(ctx, [&] {
            g_ui.requestViewsDashboardFocus = true;
            return ImGui::FindWindowByName("###SmatchetViewsDashboard") != nullptr;
        });
        ctx->Yield(3);
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
        ctx->Yield(10);
        IM_CHECK_NO_RET(g_ui.viewsDirty);
        g_ui.showViewsDashboard = false;
        g_ui.requestViewsDashboardFocus = false;

        // Over the focused grid pane with the strip up, Ctrl+Shift+S opens the Save as new dialog.
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        ctx->Yield(3);
        // The strip's buttons print the keys (test window is wide enough for the hints).
        IM_CHECK_NO_RET(smatchet::ui::KeyHintDrawnForTest("Save") == "Ctrl+S");
        IM_CHECK_NO_RET(smatchet::ui::KeyHintDrawnForTest("Save as new...") == "Ctrl+Shift+S");
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S);
        const bool dialog = YieldUntil(ctx, [] { return smatchet::ui::AnyModalDialogOpen(); });
        if (!dialog) {
            ctx->LogError("Ctrl+Shift+S did not open the Save as new dialog");
        }
        IM_CHECK_NO_RET(dialog);
        ctx->KeyPress(ImGuiKey_Escape);
        YieldUntil(ctx, [] { return !smatchet::ui::AnyModalDialogOpen(); });
        IM_CHECK_NO_RET(g_ui.viewsDirty);

        // And Ctrl+S saves the view: the strip goes away.
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_S);
        const bool saved = YieldUntil(ctx, [] { return !g_ui.viewsDirty; });
        if (!saved) {
            ctx->LogError("Ctrl+S did not save the view");
        }
        IM_CHECK_NO_RET(saved);
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

// A long view name is kept whole (INPUT_UX_AUDIT.md #1): the name box used to stop at 127 bytes.
void RegisterSaveAsNewKeepsLongName(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "SaveAsNew_KeepsALongName");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        const std::string startView = CurrentViewId(ctx, app);
        const std::vector<std::string> before = ViewIdsInOrder(ctx, app);
        g_ui.viewsDirty = true;
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        ctx->Yield(3);
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_S);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return smatchet::ui::AnyModalDialogOpen(); }));
        ctx->Yield(2);

        // The suggested name is selected, so typing replaces it.
        const std::string name = "zqx" + std::string(200, 'n');
        ctx->KeyCharsReplaceEnter(name.c_str());
        std::string created;
        YieldUntil(ctx, [&] {
            for (const std::string& id : ViewIdsInOrder(ctx, app)) {
                if (std::find(before.begin(), before.end(), id) == before.end()) {
                    created = id;
                }
            }
            return !created.empty();
        });
        IM_CHECK_NO_RET(!created.empty());
        const smatchet::cmd::CommandResult current = RunCommand(ctx, app, "view.current", nlohmann::json::object());
        const std::string shown =
            current.Ok && current.Data ? current.Data->value("name", std::string()) : std::string();
        IM_CHECK_STR_EQ_NO_RET(shown.c_str(), name.c_str());
        if (!created.empty()) {
            nlohmann::json del;
            del["id"] = created;
            RunCommand(ctx, app, "view.delete", del);
            nlohmann::json back;
            back["id"] = startView;
            RunCommand(ctx, app, "view.activate", back);
        }
        ctx->PopupCloseAll(); // the dialog is still open when a check above failed
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

// ---- E. Views dashboard keys ---------------------------------------------------------------------------

void RegisterDashboardKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "DashboardKeys_AltN_OnlyAltN");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        const std::string startView = CurrentViewId(ctx, app);
        g_ui.showViewsDashboard = true;
        const std::vector<std::string> before = ViewIdsInOrder(ctx, app);
        const bool holding = YieldUntil(ctx, [&] {
            g_ui.requestViewsDashboardFocus = true;
            return g_ui.viewsDashboardKeyboard.HeldAt(ImGui::GetFrameCount());
        });
        IM_CHECK_NO_RET(holding);

        // The old fixed key (Ctrl+N) and the loose modifier test (Ctrl+Shift+N) no longer create a view.
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_N);
        ctx->Yield(10);
        const bool shiftN = g_ui.showViewsDashboard;
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_N);
        ctx->Yield(10);
        IM_CHECK_NO_RET(shiftN);
        IM_CHECK_NO_RET(ViewIdsInOrder(ctx, app).size() == before.size());

        g_ui.requestViewsDashboardFocus = true;
        ctx->Yield(3);
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Alt | ImGuiKey_N);
        const bool created = YieldUntil(ctx, [&] { return ViewIdsInOrder(ctx, app).size() == before.size() + 1; }, 60);
        if (!created) {
            ctx->LogError("Alt+N in the Views dashboard did not create a view");
        }
        IM_CHECK_NO_RET(created);
        for (const std::string& id : ViewIdsInOrder(ctx, app)) {
            if (std::find(before.begin(), before.end(), id) == before.end()) {
                nlohmann::json del;
                del["id"] = id;
                RunCommand(ctx, app, "view.delete", del);
            }
        }
        if (!startView.empty()) {
            nlohmann::json activate;
            activate["id"] = startView;
            RunCommand(ctx, app, "view.activate", activate);
        }
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

// ---- F. Palette ----------------------------------------------------------------------------------------

void RegisterPaletteKey(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "Palette_CtrlK");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        IM_CHECK_NO_RET(!PaletteOpen());
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_V);
        ctx->Yield(10);
        IM_CHECK_NO_RET(!PaletteOpen()); // Ctrl+Shift+V opens nothing now
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_K);
        const bool opened = YieldUntil(ctx, [] { return PaletteOpen(); });
        if (!opened) {
            ctx->LogError("Ctrl+K did not open the command palette");
        }
        IM_CHECK_NO_RET(opened);
        ctx->KeyPress(ImGuiKey_Escape);
        YieldUntil(ctx, [] { return !PaletteOpen(); });
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

// ---- G. Paste as plain text ----------------------------------------------------------------------------

void RegisterPasteAsPlainText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "PasteAsPlainText_CtrlShiftV");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        // The Views dashboard's sidebar search is a plain text field that is always there.
        g_ui.showViewsDashboard = true;
        const bool live = YieldUntil(ctx, [&] {
            g_ui.requestViewsDashboardFocus = true;
            return ImGui::FindWindowByName("###SmatchetViewsDashboard") != nullptr;
        });
        IM_CHECK_NO_RET(live);
        ctx->Yield(3);
        const std::string savedSearch = g_ui.viewsSidebarSearchBuf;
        g_ui.viewsSidebarSearchBuf[0] = '\0';
        ImGui::SetClipboardText("zzpasted");
        ctx->SetInputMode(ImGuiInputSource_Mouse);
        const ImGuiWindow* host = ImGui::FindWindowByName("###SmatchetViewsDashboard");
        ImGuiTestItemInfo field = ctx->ItemInfo("**/##ViewsSidebarSearch", ImGuiTestOpFlags_NoError);
        (void)host;
        IM_CHECK_NO_RET(field.ID != 0);
        ctx->ItemClick("**/##ViewsSidebarSearch");
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_V);
        const bool pasted =
            YieldUntil(ctx, [] { return std::strstr(g_ui.viewsSidebarSearchBuf, "zzpasted") != nullptr; }, 30);
        if (!pasted) {
            ctx->LogError("Ctrl+Shift+V did not paste into the text field");
        }
        IM_CHECK_NO_RET(pasted);
        IM_CHECK_NO_RET(!PaletteOpen());
        // Held down, the chord pastes again and again, as Ctrl+V does. Dear ImGui stops the repeat when the modifiers
        // it saw at the end of the last frame differ from the keys that are down, so this also pins that Shift is put
        // back at the end of the frame. A build with asserts off has no other sign of that.
        ctx->KeyHold(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_V, 0.6f);
        int pastes = 0;
        for (const char* at = g_ui.viewsSidebarSearchBuf; (at = std::strstr(at, "zzpasted")) != nullptr; ++at) {
            ++pastes;
        }
        IM_CHECK_GE_NO_RET(pastes, 3); // the press above, the press of the hold, and at least one repeat
        std::snprintf(g_ui.viewsSidebarSearchBuf, sizeof(g_ui.viewsSidebarSearchBuf), "%s", savedSearch.c_str());
        ImGui::ClearActiveID();
        ctx->SetInputMode(ImGuiInputSource_Mouse);
        (void)app;
    };
}

// ---- H. The mobile Views page --------------------------------------------------------------------------

void RegisterDashboardKeysMobile(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "DashboardKeys_WorkOnTheMobileViewsPage");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        const MobilePage savedPage = g_ui.mobilePage;
        const std::string startView = CurrentViewId(ctx, app);
        const std::vector<std::string> before = ViewIdsInOrder(ctx, app);
        g_ui.showViewsDashboard = false; // the desktop window is closed
        g_ui.cfg.UiMode = UiMode::Mobile;
        const bool shown = YieldUntil(ctx, [] {
            const ImGuiWindow* shell = ImGui::FindWindowByName("##MobileShell");
            return shell != nullptr && shell->Active;
        });
        IM_CHECK_NO_RET(shown);
        g_ui.mobilePage = MobilePage::Views; // after the first mobile frame, which seeds the page from the config
        ctx->Yield(3);
        ctx->WindowFocus("##MobileShell");
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        const bool holding = YieldUntil(ctx, [] { return g_ui.viewsDashboardKeyboard.HeldAt(ImGui::GetFrameCount()); });
        IM_CHECK_NO_RET(holding);
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiMod_Alt | ImGuiKey_N);
        const bool created = YieldUntil(ctx, [&] { return ViewIdsInOrder(ctx, app).size() == before.size() + 1; }, 60);
        if (!created) {
            ctx->LogError("Alt+N on the mobile Views page did not create a view");
        }
        IM_CHECK_NO_RET(created);
        for (const std::string& id : ViewIdsInOrder(ctx, app)) {
            if (std::find(before.begin(), before.end(), id) == before.end()) {
                nlohmann::json del;
                del["id"] = id;
                RunCommand(ctx, app, "view.delete", del);
            }
        }
        if (!startView.empty()) {
            nlohmann::json activate;
            activate["id"] = startView;
            RunCommand(ctx, app, "view.activate", activate);
        }
        g_ui.mobilePage = savedPage;
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

// ---- I. Keys that need a tracker -----------------------------------------------------------------------

void RegisterTrackerKeysGate(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "TrackerKeys_WaitForAFirstConnection");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        const std::string viewJql = ViewJqlOf(ctx, app, CurrentViewId(ctx, app));
        IM_CHECK_NO_RET(!viewJql.empty());
        g_ui.trackerSetupSkipped = true; // the first-run setup stays away while the flag below is off
        g_ui.cfg.BackendHasBeenReachable = false;
        ctx->Yield(2);

        g_ui.cfg.JqlQuery = kStaleQuery;
        g_ui.navHistory.Push(NavigationEntry{kStaleQuery});
        ImGui::ClearActiveID();
        ctx->KeyPress(ImGuiKey_F5);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_K);
        ctx->Yield(20);
        IM_CHECK_NO_RET(!g_ui.cfg.BackendHasBeenReachable); // no sync of the app's own turned it on meanwhile
        const NavigationEntry* cur = g_ui.navHistory.Current();
        IM_CHECK_NO_RET(cur != nullptr && cur->Jql == kStaleQuery);
        IM_CHECK_NO_RET(!PaletteOpen());

        g_ui.cfg.BackendHasBeenReachable = true;
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        CheckRefreshChord(ctx, app, ImGuiKey_F5, "F5", viewJql);
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

// ---- J. Zen mode ---------------------------------------------------------------------------------------

void RegisterZenEscapes(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "GlobalActionKeys", "ZenMode_CountsOnlyItsOwnEscapes");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = BootedApp(ctx);
        if (app == nullptr) {
            return;
        }
        ActionKeysGuard guard;
        ctx->SetInputMode(ImGuiInputSource_Keyboard);
        IM_CHECK_NO_RET(FocusGridPane(ctx));
        ImGui::ClearActiveID();
        g_ui.cfg.ZenMode = true;
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_K);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return PaletteOpen(); }));
        ctx->Yield(3);

        // Down-up-down of Esc well inside the half second the two presses may be apart: closes the palette, then
        // counts as the first of two.
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(!PaletteOpen());
        IM_CHECK_NO_RET(g_ui.cfg.ZenMode);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.cfg.ZenMode);
        ctx->SetInputMode(ImGuiInputSource_Mouse);
    };
}

} // namespace

extern "C" void SmatchetRegisterGlobalActionKeysTests(ImGuiTestEngine* engine) {
    RegisterRefreshKeys(engine);
    RegisterRefreshStaysWithScripts(engine);
    RegisterNewIssue(engine);
    RegisterSaveKeys(engine);
    RegisterSaveAsNewKeepsLongName(engine);
    RegisterDashboardKeys(engine);
    RegisterPaletteKey(engine);
    RegisterPasteAsPlainText(engine);
    RegisterDashboardKeysMobile(engine);
    RegisterTrackerKeysGate(engine);
    RegisterZenEscapes(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
