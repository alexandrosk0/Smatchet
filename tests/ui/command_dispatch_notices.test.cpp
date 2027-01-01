// command_dispatch_notices.test.cpp — bucket-E coverage for what the user sees when a toolbar button or a shortcut runs
// something other than a plain command.
//
//   A. Failure_IsShownOnce          a command that fails raises one notice with its reason, however often it is
//   pressed. B. Destructive_AsksFirst        a destructive command runs only after Run; Cancel, the default, runs
//   nothing. C. Shortcut_OpensSettings       a shortcut on ui.settings / ui.toolbar_customize does what the button
//   does. D. MenuExit_AsksTheAppToQuit   a click on File > Exit closes the app, without a second question.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "PendingActionTypes.h"
#include "SmatchetUiSession.h"
#include "ToastHistoryTestHelpers.h"
#include "Ui/SmatchetToast.h"
#include "Ui/SmatchetToolbarUi.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Ui/SmatchetUI.cpp: rebuilds the live key dispatch cache from g_ui.cfg.
extern "C" void SmatchetUiTestMarkKeybindingsDirty();
// AppController_HostIntegration.cpp: while on, a quit request is counted instead of carried out.
extern "C" int SmatchetUiTestHoldQuitRequests(bool on);

namespace {

const char* const kFailing = "zztest.dispatch.fails";
const char* const kDestructive = "zztest.dispatch.destructive";
const char* const kConfirmTitle = "Run this command?###CommandConfirm";
std::atomic<int> g_destructiveRuns{0};
std::atomic<bool> g_ranOnUiThread{false};
std::atomic<bool> g_paneWasConfirmed{false}; // the probe was given the pane focused when Run was clicked
std::string g_paneAtRun;                     // set before Run
std::thread::id g_uiThread;
nlohmann::json g_destructiveData; // set while no run is in flight

bool WindowIsLive(const char* name) {
    const ImGuiWindow* w = ImGui::FindWindowByName(name);
    return w != nullptr && w->WasActive;
}

bool WaitForWindow(ImGuiTestContext* ctx, const char* name, bool live) {
    for (int i = 0; i < 60 && WindowIsLive(name) != live; ++i) {
        ctx->Yield();
    }
    return WindowIsLive(name) == live;
}

void RegisterProbes(AppController& app) {
    if (app.Commands().HasExact(kFailing)) {
        return;
    }
    smatchet::cmd::Command fails;
    fails.Name = kFailing;
    fails.Summary = "Test: always fails";
    fails.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
        return smatchet::cmd::CommandResult::Failure(smatchet::cmd::ErrorCode::HandlerError, "The probe failed.",
                                                     "Try another one.");
    };
    app.Commands().Register(std::move(fails));

    smatchet::cmd::Command destructive;
    destructive.Name = kDestructive;
    destructive.Summary = "Test: destructive";
    destructive.Destructive = true;
    destructive.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext& ctx) {
        g_ranOnUiThread = std::this_thread::get_id() == g_uiThread;
        g_paneWasConfirmed = ctx.ConfirmedTarget != nullptr && ctx.ConfirmedTarget->PaneId == g_paneAtRun;
        ++g_destructiveRuns;
        return smatchet::cmd::CommandResult::Success(g_destructiveData);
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
    Press(app, kFailing);
    ctx->Yield(2);
    Press(app, kFailing);
    ctx->Yield(2);
    IM_CHECK_EQ(static_cast<int>(toast_ui_test::CountToasts(kFailing)), 1);
    const ToastHistoryEntry shown = *toast_ui_test::FindToast(kFailing);
    IM_CHECK_STR_EQ_NO_RET(shown.Title.c_str(), "Toolbar button not run");
    IM_CHECK_STR_EQ_NO_RET(shown.Message.c_str(), "zztest.dispatch.fails: The probe failed.");
    toasts.DismissAllLive();
    toasts.ClearHistory();
}

void CheckDestructive(ImGuiTestContext* ctx, AppController& app) {
    SmatchetToastManager::Instance().DismissAllLive();
    g_destructiveRuns = 0;
    g_uiThread = std::this_thread::get_id();
    Press(app, kDestructive);
    IM_CHECK(WaitForWindow(ctx, kConfirmTitle, true));
    ctx->Yield(3);
    ctx->KeyPress(ImGuiKey_Enter); // straight away: the keyboard starts on Cancel
    IM_CHECK(WaitForWindow(ctx, kConfirmTitle, false));
    ctx->Yield(2);
    IM_CHECK_EQ(g_destructiveRuns.load(), 0);

    g_paneAtRun = app.LatchPendingActionTarget().PaneId;
    IM_CHECK(!g_paneAtRun.empty());
    Press(app, kDestructive);
    IM_CHECK(WaitForWindow(ctx, kConfirmTitle, true));
    ctx->Yield(3);
    ctx->SetRef(kConfirmTitle);
    ctx->ItemClick("Run");
    IM_CHECK_NO_RET(WaitForWindow(ctx, kConfirmTitle, false));
    for (int i = 0; i < 300 && g_destructiveRuns.load() == 0; ++i) {
        ctx->Yield();
    }
    IM_CHECK_EQ_NO_RET(g_destructiveRuns.load(), 1);
    IM_CHECK_NO_RET(g_paneWasConfirmed.load());
    IM_CHECK_NO_RET(!g_ranOnUiThread.load()); // such a command may wait for the tracker
}

// Says Run to the destructive probe, which then returns `data`; the newest toast is how it ended.
void CheckEnding(ImGuiTestContext* ctx, AppController& app, const nlohmann::json& data, const char* title,
                 const char* message, ToastType type) {
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    toasts.DismissAllLive();
    toasts.ClearHistory();
    g_destructiveData = data;
    Press(app, kDestructive);
    IM_CHECK(WaitForWindow(ctx, kConfirmTitle, true));
    ctx->Yield(3);
    ctx->SetRef(kConfirmTitle);
    ctx->ItemClick("Run");
    for (int i = 0; i < 300 && toast_ui_test::CountToasts(kDestructive) < 2; ++i) { // "Running command", then the end
        ctx->Yield();
    }
    IM_CHECK_EQ(static_cast<int>(toast_ui_test::CountToasts(kDestructive)), 2);
    const ToastHistoryEntry end = *toast_ui_test::FindToast(kDestructive);
    IM_CHECK_STR_EQ_NO_RET(end.Title.c_str(), title);
    IM_CHECK_STR_EQ_NO_RET(end.Message.c_str(), message);
    IM_CHECK_NO_RET(end.Type == type);
    toasts.DismissAllLive();
    toasts.ClearHistory();
}

void CheckEndings(ImGuiTestContext* ctx, AppController& app) {
    using nlohmann::json;
    CheckEnding(ctx, app, json::object(), "Command finished", kDestructive, ToastType::Success);
    CheckEnding(ctx, app, json{{"ok", true}, {"queued", true}}, "Queued", kDestructive, ToastType::Info);
    CheckEnding(ctx, app, json{{"ok", true}, {"queued", true}, {"message", "Waits for its server."}}, "Queued",
                "zztest.dispatch.destructive: Waits for its server.", ToastType::Warning);
    CheckEnding(ctx, app, json{{"saved", 1}, {"queued", 0}, {"failed", 2}, {"skipped", 3}}, "Command finished",
                "zztest.dispatch.destructive: 2 failed, 0 queued, 3 skipped", ToastType::Error);
    json results = json::object(); // one entry per field
    results["a"] = json{{"ok", false}, {"error", "no"}};
    results["b"] = json{{"ok", true}, {"queued", true}};
    results["c"] = json{{"ok", true}};
    json perField = json::object();
    perField["results"] = results;
    CheckEnding(ctx, app, perField, "Command finished", "zztest.dispatch.destructive: 1 failed, 1 queued, 0 skipped",
                ToastType::Error);
    perField["failed"] = 1; // ticket.set_fields gives the totals too: nothing is counted twice
    perField["queued"] = 1;
    CheckEnding(ctx, app, perField, "Command finished", "zztest.dispatch.destructive: 1 failed, 1 queued, 0 skipped",
                ToastType::Error);
    CheckEnding(ctx, app, json{{"ok", true}, {"queued", true}, {"needsReview", true}}, "Check whether it was done",
                "zztest.dispatch.destructive: The tracker did not answer. Check the issue, then send or discard it in "
                "the Offline Queue panel.",
                ToastType::Warning);
    g_destructiveData = json::object();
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
    const bool zen = g_ui.cfg.ZenMode;
    g_ui.cfg.ZenMode = true; // both work without the toolbar on screen
    g_ui.showPreferences = false;
    ctx->Yield(3);
    ImGui::ClearActiveID();
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F9);
    ctx->Yield(2);
    IM_CHECK_NO_RET(g_ui.showPreferences);
    g_ui.showPreferences = false;
    ctx->Yield(3);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F10);
    const char* const editor = "Customize Toolbar###SmatchetToolbarEditor";
    const bool editorOpened = WaitForWindow(ctx, editor, true);
    g_ui.cfg.ZenMode = zen;
    IM_CHECK(editorOpened);
    ctx->KeyPress(ImGuiKey_Escape);
    if (!WaitForWindow(ctx, editor, false)) {
        ctx->KeyPress(ImGuiKey_Escape);
    }
    IM_CHECK_NO_RET(WaitForWindow(ctx, editor, false));
}

// #3470: Exit was refused for want of a confirmation, and only the debug log said so.
void CheckMenuExit(ImGuiTestContext* ctx, AppController&) {
    const SessionGuard guard; // without a tracker set up or skipped, the File menu is locked
    ctx->Yield(2);
    IM_CHECK(WaitForWindow(ctx, "##MainMenuBar", true));
    SmatchetUiTestHoldQuitRequests(true);
    ctx->SetRef("##MainMenuBar");
    ctx->MenuClick("File/Exit");
    ctx->Yield(3);
    IM_CHECK_EQ_NO_RET(SmatchetUiTestHoldQuitRequests(false), 1);
    IM_CHECK_NO_RET(!WindowIsLive(kConfirmTitle)); // the click is the answer
}

// The installer starts before the app is asked to quit, so while a test holds quit requests (the UI monkey) an update
// must not get that far. The refusal comes before anything is fetched.
void CheckUpdateUnderHold(ImGuiTestContext*, AppController& app) {
    SmatchetUiTestHoldQuitRequests(true);
    const VoidResult result =
        app.DownloadAndLaunchInstallerUpdate("https://example.invalid/x-windows-setup.exe", "x-windows-setup.exe");
    IM_CHECK_EQ_NO_RET(SmatchetUiTestHoldQuitRequests(false), 1);
    IM_CHECK_NO_RET(!result.has_value());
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
    IM_REGISTER_TEST(engine, "CommandDispatch", "Failure_IsShownOnce")->TestFunc = RunWithApp<CheckFailure>;
    IM_REGISTER_TEST(engine, "CommandDispatch", "Destructive_AsksFirst")->TestFunc = RunWithApp<CheckDestructive>;
    IM_REGISTER_TEST(engine, "CommandDispatch", "Destructive_SaysHowItEnded")->TestFunc = RunWithApp<CheckEndings>;
    IM_REGISTER_TEST(engine, "CommandDispatch", "Shortcut_OpensSettings")->TestFunc = RunWithApp<CheckUiShortcuts>;
    IM_REGISTER_TEST(engine, "CommandDispatch", "MenuExit_AsksTheAppToQuit")->TestFunc = RunWithApp<CheckMenuExit>;
    IM_REGISTER_TEST(engine, "CommandDispatch", "Update_IsNotStartedWhileATestHoldsTheApp")->TestFunc =
        RunWithApp<CheckUpdateUnderHold>;
}

#endif // SMATCHET_BUILD_UI_TESTS
