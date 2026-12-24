// command_dispatch_notices.test.cpp — bucket-E coverage for what the user sees when a toolbar button or a shortcut runs
// something other than a plain command.
//
// These cases pin what happens today:
//   Failure_IsOnlyLogged           a command that fails raises no notice.
//   Destructive_DoesNothing        a destructive command neither asks nor runs.
//   Shortcut_OnSettingsDoesNothing a shortcut on ui.settings / ui.toolbar_customize opens nothing.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetToolbarUi.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <string>
#include <utility>
#include <vector>

extern UiDrawSession g_ui;

// Ui/SmatchetUI.cpp: rebuilds the live key dispatch cache from g_ui.cfg.
extern "C" void SmatchetUiTestMarkKeybindingsDirty();

namespace {

const char* const kFailing = "zztest.dispatch.fails";
const char* const kHarmless = "zztest.dispatch.harmless";
const char* const kDestructive = "zztest.dispatch.destructive";
const char* const kConfirmTitle = "Run this command?###CommandConfirm";
std::atomic<int> g_failingRuns{0};
std::atomic<int> g_harmlessRuns{0};
std::atomic<int> g_destructiveRuns{0};

bool WindowIsLive(const char* name) {
    const ImGuiWindow* w = ImGui::FindWindowByName(name);
    return w != nullptr && w->WasActive;
}

void RegisterProbes(AppController& app) {
    if (app.Commands().HasExact(kFailing)) {
        return;
    }
    smatchet::cmd::Command fails;
    fails.Name = kFailing;
    fails.Summary = "Test: always fails";
    fails.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
        ++g_failingRuns;
        return smatchet::cmd::CommandResult::Failure(smatchet::cmd::ErrorCode::HandlerError, "The probe failed.",
                                                     "Try another one.");
    };
    app.Commands().Register(std::move(fails));

    smatchet::cmd::Command harmless;
    harmless.Name = kHarmless;
    harmless.Summary = "Test: counts its runs";
    harmless.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
        ++g_harmlessRuns;
        return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
    };
    app.Commands().Register(std::move(harmless));

    smatchet::cmd::Command destructive;
    destructive.Name = kDestructive;
    destructive.Summary = "Test: destructive";
    destructive.Destructive = true;
    destructive.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
        ++g_destructiveRuns;
        return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
    };
    app.Commands().Register(std::move(destructive));
}

void Press(AppController& app, const char* commandId) {
    smatchet::ui::DispatchCommandWithArgsText(app, commandId, "{}", smatchet::ui::ArgsTextOrigin::ToolbarButton);
}

void CheckFailure(ImGuiTestContext* ctx, AppController& app) {
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    toasts.DismissAllLive();
    toasts.ClearHistory();
    g_failingRuns = 0;
    Press(app, kFailing);
    ctx->Yield(2);
    Press(app, kFailing);
    ctx->Yield(2);
    IM_CHECK_EQ_NO_RET(g_failingRuns.load(), 2);
    IM_CHECK_NO_RET(toasts.History().empty()); // today only the log says that it failed
    toasts.DismissAllLive();
    toasts.ClearHistory();
}

void CheckDestructive(ImGuiTestContext* ctx, AppController& app) {
    SmatchetToastManager::Instance().DismissAllLive();
    g_destructiveRuns = 0;
    Press(app, kDestructive);
    ctx->Yield(10);
    IM_CHECK_NO_RET(!WindowIsLive(kConfirmTitle));   // today nothing asks...
    IM_CHECK_EQ_NO_RET(g_destructiveRuns.load(), 0); // ...and nothing runs
}

// Restores the bindings and the windows the shortcuts opened.
class SessionGuard {
  public:
    SessionGuard()
        : bindings_(g_ui.cfg.Keybindings.Bindings), prefs_(g_ui.showPreferences), skipped_(g_ui.trackerSetupSkipped) {
        g_ui.appUpdateModalOpen = false;
        g_ui.trackerSetupSkipped = true;
    }
    ~SessionGuard() {
        g_ui.cfg.Keybindings.Bindings = bindings_;
        SmatchetUiTestMarkKeybindingsDirty();
        g_ui.showPreferences = prefs_;
        g_ui.trackerSetupSkipped = skipped_;
    }
    SessionGuard(const SessionGuard&) = delete;
    SessionGuard& operator=(const SessionGuard&) = delete;

  private:
    std::vector<Keybinding> bindings_;
    bool prefs_;
    bool skipped_;
};

void Bind(const char* commandId, const char* combo) {
    Keybinding b;
    b.CommandId = commandId;
    b.ArgsJson = "{}";
    b.Hotkeys.push_back(combo);
    g_ui.cfg.Keybindings.Bindings.push_back(b);
    SmatchetUiTestMarkKeybindingsDirty();
}

void CheckUiShortcuts(ImGuiTestContext* ctx, AppController&) {
    SessionGuard guard;
    Bind("ui.settings", "Ctrl+Alt+F9");
    Bind("ui.toolbar_customize", "Ctrl+Alt+F10");
    Bind(kHarmless, "Ctrl+Alt+F11");
    g_harmlessRuns = 0;
    const bool zen = g_ui.cfg.ZenMode;
    g_ui.cfg.ZenMode = true; // both work without the toolbar on screen
    g_ui.showPreferences = false;
    ctx->Yield(3);
    ImGui::ClearActiveID();
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F9);
    ctx->Yield(2);
    IM_CHECK_NO_RET(!g_ui.showPreferences); // today only the toolbar button opens it
    g_ui.showPreferences = false;
    ctx->Yield(3);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F10);
    const char* const editor = "Customize Toolbar###SmatchetToolbarEditor";
    ctx->Yield(10);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F11);
    ctx->Yield(2);
    g_ui.cfg.ZenMode = zen;
    IM_CHECK_EQ_NO_RET(g_harmlessRuns.load(), 1); // the shortcuts do reach the dispatch
    IM_CHECK_NO_RET(!WindowIsLive(editor));
}

using CheckFn = void (*)(ImGuiTestContext*, AppController&);

template <CheckFn Check> void RunWithApp(ImGuiTestContext* ctx) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo("SKIP: app not booted");
        return;
    }
    RegisterProbes(*app);
    Check(ctx, *app);
    ctx->Yield(2);
}

} // namespace

extern "C" void SmatchetRegisterCommandDispatchNoticesTests(ImGuiTestEngine* engine) {
    IM_REGISTER_TEST(engine, "CommandDispatch", "Failure_IsOnlyLogged")->TestFunc = RunWithApp<CheckFailure>;
    IM_REGISTER_TEST(engine, "CommandDispatch", "Destructive_DoesNothing")->TestFunc = RunWithApp<CheckDestructive>;
    IM_REGISTER_TEST(engine, "CommandDispatch", "Shortcut_OnSettingsDoesNothing")->TestFunc =
        RunWithApp<CheckUiShortcuts>;
}

#endif // SMATCHET_BUILD_UI_TESTS
