// lua_approve_loaded_version.test.cpp — "Approve and run" runs only the version the Scripting editor shows (#2901).
// The refusal rules are bucket A (LuaScriptLibraryService.test.cpp). This drives the real window, so it also covers
// what only the plugin does: fingerprint the file on the load worker and send that fingerprint with the click.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_LUA_AUTOMATION)

#include "AppController.h"
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

AppController* SmatchetActiveUiTestAppController();

namespace {

constexpr const char* kScript = "zz_approve_loaded_version.lua";
// Each version registers a ticket action with its own name: scripts run in separate sandboxes, so a global would not
// show.
// A's lone '\r' ends the comment for Lua; the editor must show a line break there, not one long comment.
constexpr const char* kVersionA = "-- note\rui.register_ticket_action('zz_probe_AAA', 'none')\r\n";
constexpr const char* kVersionB = "ui.register_ticket_action('zz_probe_BBB', 'none')\r\n";
constexpr const char* kVersionC = "ui.register_ticket_action('zz_probe_CCC', 'none')";

// Wall clock, not frames: a worker reads the file and writes the config while the run is not frame-limited.
template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

bool WriteScript(const std::string& path, const char* bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
    return out.good();
}

bool IsPending(const AppController& app) {
    const std::vector<std::string> pending = app.PendingLuaScriptApprovals();
    return std::find(pending.begin(), pending.end(), kScript) != pending.end();
}

bool IsApproved(const AppController& app, const std::string& path) {
    const std::vector<std::string> approved = app.ListApprovedLuaScriptPaths();
    return std::find(approved.begin(), approved.end(), path) != approved.end();
}

bool Ran(const AppController& app, const char* version) {
    const std::vector<std::string> names = app.GetLuaTicketActionNames();
    return std::find(names.begin(), names.end(), std::string("zz_probe_") + version) != names.end();
}

ImGuiWindow* EditorWindow() {
    for (ImGuiWindow* w : GImGui->Windows) {
        if (w->Active && std::strstr(w->Name, "##lua_text_editor") != nullptr) {
            return w;
        }
    }
    return nullptr;
}

// The editor belongs to the plugin, so read it the way a user would: focus it, select all, copy.
bool EditorShows(ImGuiTestContext* ctx, const char* text) {
    return YieldUntil(ctx, [&] {
        const ImGuiWindow* editor = EditorWindow();
        if (editor == nullptr) {
            return false;
        }
        ctx->WindowFocus(editor->ID); // not a click: the approval row can push the editor below the visible pane
        ImGui::SetClipboardText("");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_C);
        const char* clip = ImGui::GetClipboardText();
        return clip != nullptr && std::strstr(clip, text) != nullptr;
    });
}

void PickScript(ImGuiTestContext* ctx, const char* name) {
    // BeginCombo does not report its label to the test engine, so a wildcard ref cannot find it: hash the path from the
    // editor's parent window (##lua_script_pane) down to the combo.
    const ImGuiWindow* editor = EditorWindow();
    IM_CHECK(editor != nullptr);
    const ImGuiID tabs = ImHashStr("##lua_main_tabs", 0, editor->ParentWindow->ID);
    ctx->ItemClick(ImHashStr("##script_pick", 0, ImHashStr("Scripts", 0, tabs)));
    ctx->ItemClick((std::string("//$FOCUSED/") + name).c_str());
}

void ApproveFlow(ImGuiTestContext* ctx, AppController& app, const std::string& path) {
    // Version A is held back, and the editor loads it.
    IM_CHECK(WriteScript(path, kVersionA));
    app.RunLuaSetupScript(kScript);
    IM_CHECK(IsPending(app));
    ctx->SleepNoSkip(0.5f, 0.05f); // the file list rescans at most every 0.35 s
    PickScript(ctx, kScript);
    IM_CHECK(EditorShows(ctx, "-- note\nui.register_ticket_action('zz_probe_AAA'"));

    // Another program writes B and the hooks reload: B is the version held back, the editor still shows A.
    IM_CHECK(WriteScript(path, kVersionB));
    app.RunLuaSetupScript(kScript);
    for (int click = 0; click < 2; ++click) {
        ctx->ItemClick("**/Approve and run");
        IM_CHECK(YieldUntil(ctx, [&] { return IsPending(app); })); // the refusal brings the row back
        IM_CHECK(!IsApproved(app, path));
        IM_CHECK(!Ran(app, "AAA") && !Ran(app, "BBB"));
    }

    // Reload shows B, so the same click now approves and runs it.
    ctx->ItemClick("**/Reload from disk");
    IM_CHECK(EditorShows(ctx, "BBB"));
    ctx->ItemClick("**/Approve and run");
    IM_CHECK(YieldUntil(ctx, [&] { return Ran(app, "BBB"); }));
    IM_CHECK(IsApproved(app, path));
    IM_CHECK(!IsPending(app));

    // The user's own Save needs no Reload: the editor shows exactly what it wrote.
    IM_CHECK(EditorShows(ctx, "BBB")); // leaves the editor focused with all its text selected
    ImGui::SetClipboardText(kVersionC);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
    ctx->ItemClick("**/Save");
    app.RunLuaSetupScript(kScript);
    IM_CHECK(IsPending(app));
    ctx->Yield(2);
    ctx->ItemClick("**/Approve and run");
    IM_CHECK(YieldUntil(ctx, [&] { return Ran(app, "CCC"); }));
}

void RegisterApproveLoadedVersion(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "LuaConsole", "ApproveAndRun_OnlyTheVersionTheEditorShows");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted under UiTestScenario");
            return;
        }
        const std::string path = app->ResolveLuaScriptPath(kScript);
        IM_CHECK(!path.empty());
        // A run that was killed can leave the file (this folder is the repo's scripts/) or its approval behind.
        std::remove(path.c_str());
        IM_CHECK(app->RevokeLuaScript(kScript).has_value());
        const bool wasOpen = g_ui.showLuaAutomationWindow;
        const char* clip = ImGui::GetClipboardText();
        const std::string clipboard = clip != nullptr ? clip : "";
        // One row, so the button's wildcard ref has one match. Any other held-back script comes back at the end.
        const std::vector<std::string> others = app->PendingLuaScriptApprovals();
        for (const std::string& name : others) {
            app->ClearPendingLuaScriptApproval(name);
        }

        g_ui.showLuaAutomationWindow = true;
        const bool live = YieldUntil(ctx, [] {
            g_ui.requestLuaAutomationFocus = true;
            return EditorWindow() != nullptr;
        });
        IM_CHECK_NO_RET(live);
        if (live) {
            ctx->Yield(5);
            ctx->SetRef("Scripting");
            ApproveFlow(ctx, *app, path);
            if (!ctx->IsError()) {
                PickScript(ctx, "Automation.lua");
                ctx->Yield(5);
            }
        }

        // The approved script stays in the setup scripts of this process; later automation jobs log that it is gone.
        std::remove(path.c_str());
        app->ClearPendingLuaScriptApproval(kScript);
        (void)app->RevokeLuaScript(kScript);
        std::string err;
        std::string summary;
        // An empty callback unregisters the action.
        IM_CHECK_NO_RET(app->ExecuteLuaConsoleSnippet("for _, v in ipairs({'AAA', 'BBB', 'CCC'}) do "
                                                      "ui.register_ticket_action('zz_probe_' .. v, '') end",
                                                      err, summary));
        for (const std::string& name : others) {
            app->NotePendingLuaScriptApproval(name);
        }
        ImGui::SetClipboardText(clipboard.c_str());
        g_ui.showLuaAutomationWindow = wasOpen;
        ctx->Yield(2);
    };
}

} // namespace

extern "C" void SmatchetRegisterLuaApproveLoadedVersionTests(ImGuiTestEngine* engine) {
    RegisterApproveLoadedVersion(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_LUA_AUTOMATION
