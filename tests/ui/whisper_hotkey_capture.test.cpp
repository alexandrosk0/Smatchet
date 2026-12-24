// whisper_hotkey_capture.test.cpp — bucket-E coverage for the push-to-talk hotkey capture on the Whisper
// Preferences page (docs/audits/INPUT_UX_AUDIT.md #81).
//
// The page is drawn for real, through PluginHost::DrawPreferencesPages, into a floating replica window: ItemClick is
// unreliable inside the docked Preferences window in the headless suite. The replica draws a session of its own, so
// nothing here reaches g_ui.cfg or the profile on disk. A committed capture does re-register the process's global
// hotkey; the last step of each test that commits puts the default combo back through the same control.
//
// What is observable: the "Click to rebind" button is drawn only while no capture is armed, and a committed combo
// lands in the session's cfg.WhisperHotkey.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_WHISPER)

#include "AppController.h"
#include "Commands/IAppThreading.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h"
#include "PluginHost.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <nlohmann/json.hpp> // UiDrawSession's vector<json> members need the complete type

#include <functional>
#include <memory>
#include <string>

extern UiDrawSession g_ui;

namespace {

const char* const kReplicaWindow = "SmatchetTest::WhisperHotkeyPage";
const char* const kDefaultHotkey = "Ctrl+Alt+Space";

// The capture posts nothing and starts no task; running inline keeps the facet harmless.
class InlineThreading final : public IAppThreading {
  public:
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { fn(); }
    void LaunchBackgroundTask(std::function<void()> task) override { task(); }
};

struct ReplicaState {
    UiDrawSession session;
    InlineThreading threading;
};

// Non-null while a test runs; the GuiFunc draws nothing otherwise.
std::unique_ptr<ReplicaState> g_replica;

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 60) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

void DrawReplica(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (g_replica == nullptr || app == nullptr || app->RuntimePluginHost() == nullptr) {
        return;
    }
    g_ui.appUpdateModalOpen = false; // the update modal inhibits clicks on everything under it
    ImGui::SetNextWindowSize(ImVec2(760.0f, 640.0f), ImGuiCond_Appearing);
    if (ImGui::Begin(kReplicaWindow)) {
        app->RuntimePluginHost()->DrawPreferencesPages(g_replica->threading, g_replica->session, "ai_voice");
    }
    ImGui::End();
}

std::string RebindButtonRef() {
    return std::string("**/") + SmatchetLocalization::T("whisper.preferences.hotkeyRebindButton", "Click to rebind");
}

bool CaptureArmed(ImGuiTestContext* ctx) { return !ctx->ItemExists(RebindButtonRef().c_str()); }

const std::string& Hotkey() { return g_replica->session.cfg.WhisperHotkey; }

// Keeps the real Preferences window closed (the page's capture state is shared by every place that draws it) and
// owns the replica's session for the length of one test. On a first-run profile the main menu reopens that window
// every frame until the setup is skipped for the session. A check that fails while the capture is armed leaves it
// armed: the page has no reset, and the engine sends no keys once a test has failed. The tests after it then fail too.
struct ReplicaScope {
    explicit ReplicaScope(ImGuiTestContext* ctx)
        : prefsBackup(g_ui.showPreferences), skippedBackup(g_ui.trackerSetupSkipped) {
        g_ui.trackerSetupSkipped = true;
        g_ui.showPreferences = false;
        for (int i = 0; i < 60 && g_ui.preferencesBuffersLoaded; ++i) {
            ctx->Yield();
        }
        g_replica = std::make_unique<ReplicaState>();
        g_replica->session.cfg.WhisperHotkey = kDefaultHotkey;
        ctx->Yield(3);
        ctx->SetRef(kReplicaWindow);
    }
    ~ReplicaScope() {
        g_replica.reset();
        g_ui.showPreferences = prefsBackup;
        g_ui.trackerSetupSkipped = skippedBackup;
    }
    ReplicaScope(const ReplicaScope&) = delete;
    ReplicaScope& operator=(const ReplicaScope&) = delete;

    bool prefsBackup;
    bool skippedBackup;
};

// False (with a log line) when this boot has no app or no plugin host.
bool CanRun(ImGuiTestContext* ctx) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr || app->RuntimePluginHost() == nullptr) {
        ctx->LogInfo("SKIP: no booted app / plugin host");
        return false;
    }
    return true;
}

bool Arm(ImGuiTestContext* ctx) {
    ctx->ItemClick(RebindButtonRef().c_str());
    return YieldUntil(ctx, [ctx] { return CaptureArmed(ctx); });
}

// Presses `chord` into an armed capture and lets the page settle.
void PressInto(ImGuiTestContext* ctx, ImGuiKeyChord chord) {
    ctx->KeyPress(chord);
    ctx->Yield(3);
}

void RegisterCommitAndCancel(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperHotkey", "CaptureCommitsAComboAndEscCancels");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed
        IM_CHECK(!CaptureArmed(ctx));

        // Esc ends the capture and keeps the combo.
        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiKey_Escape);
        IM_CHECK(!CaptureArmed(ctx));
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);

        // A combo with Ctrl / Alt is written and ends the capture.
        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F9);
        IM_CHECK(!CaptureArmed(ctx));
        IM_CHECK_STR_EQ(Hotkey().c_str(), "Ctrl+Alt+F9");

        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_Space);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
    };
}

void RegisterWeakCombos(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperHotkey", "BareKeyAndShiftOnly");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed

        // A bare key is refused, and the capture stays armed for another try.
        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiKey_F9);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
        IM_CHECK(CaptureArmed(ctx));

        // Shift alone is not enough either (it would fire while typing capitals): refused, still armed.
        PressInto(ctx, ImGuiMod_Shift | ImGuiKey_F9);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
        IM_CHECK(CaptureArmed(ctx));

        // The next acceptable combo is written and ends the capture.
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_F9);
        IM_CHECK(!CaptureArmed(ctx));
        IM_CHECK_STR_EQ(Hotkey().c_str(), "Ctrl+Shift+F9");

        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_Space);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
    };
}

void RegisterKeySet(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperHotkey", "NavigationKeysAreCaptured");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed

        // The page reads the key set every shortcut capture reads, navigation keys included.
        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_Home);
        IM_CHECK(!CaptureArmed(ctx));
        IM_CHECK_STR_EQ(Hotkey().c_str(), "Ctrl+Alt+Home");

        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_Space);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
    };
}

void RegisterInAppDispatch(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperHotkey", "InAppShortcutDuringCapture");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed
        const bool dockDebugBefore = g_ui.showDockDebug;

        // Ctrl+Alt+D is the default combo of app.dock_debug.toggle: with no capture armed it runs.
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_D);
        const bool dockDebugToggled = g_ui.showDockDebug != dockDebugBefore;
        g_ui.showDockDebug = dockDebugBefore;
        IM_CHECK(dockDebugToggled);

        // Pressed into the capture it is only captured: the Shortcuts actions stand down while the page listens.
        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_D);
        const bool dockDebugAfter = g_ui.showDockDebug;
        g_ui.showDockDebug = dockDebugBefore;
        IM_CHECK_STR_EQ(Hotkey().c_str(), "Ctrl+Alt+D");
        IM_CHECK(!CaptureArmed(ctx));
        IM_CHECK_EQ(dockDebugAfter, dockDebugBefore);

        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_Space);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
    };
}

// #2907: a capture the user walked away from must not take the next shortcut typed elsewhere, such as Ctrl+V in the key
// field: the global hook would swallow it in every program.
void RegisterMovingOnEndsTheCapture(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperHotkey", "MovingOnEndsTheCapture");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed

        // A click into the API key field, then a paste.
        IM_CHECK(Arm(ctx));
        ctx->ItemClick("**/##WhisperApiKey");
        ctx->Yield(2);
        const bool armedInField = CaptureArmed(ctx);
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
        IM_CHECK(!armedInField);

        // Another window takes the focus.
        IM_CHECK(Arm(ctx));
        ctx->WindowFocus("//Smatchet - Active Project");
        ctx->Yield(2);
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F10);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
        ctx->WindowFocus((std::string("//") + kReplicaWindow).c_str());
        ctx->Yield(2);
        IM_CHECK(!CaptureArmed(ctx));
    };
}

} // namespace

extern "C" void SmatchetRegisterWhisperHotkeyCaptureTests(ImGuiTestEngine* engine) {
    RegisterCommitAndCancel(engine);
    RegisterWeakCombos(engine);
    RegisterKeySet(engine);
    RegisterInAppDispatch(engine);
    RegisterMovingOnEndsTheCapture(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_WHISPER
