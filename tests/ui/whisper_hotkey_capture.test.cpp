// whisper_hotkey_capture.test.cpp — bucket-E coverage for the Whisper Preferences page: the push-to-talk hotkey
// capture (docs/audits/INPUT_UX_AUDIT.md #81), its hot rebind, and the two microphone probes.
//
// The page is drawn for real, through PluginHost::DrawPreferencesPages, into a floating replica window: ItemClick is
// unreliable inside the docked Preferences window in the headless suite. The replica draws a session of its own, so
// nothing here reaches g_ui.cfg or the profile on disk. A committed capture does re-register the process's global
// hotkey; the last step of each test that commits puts the default combo back through the same control.
//
// What is observable: the "Click to rebind" button is drawn only while no capture is armed, and a committed combo
// lands in the session's cfg.WhisperHotkey. The rebind and probe tests put stand-ins in place of the OS hook, the
// capture device and the transcription backend, and read the page's status lines from its drawn text.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_WHISPER)

#include "AppController.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IAppThreading.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h"
#include "DictationInsertionRouter.h"
#include "DictationNoticeTestHelpers.h"
#include "GlobalHotkey_Win32.h"
#include "PluginHost.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "SmatchetWhisperOverlayUi.h"
#include "Ui/SmatchetToast.h"
#include "WhisperConsentGate.h"
#include "WhisperPlugin.h"
#include "WindowsAudioCapture.h"

#include "imgui.h"
#include "imgui_internal.h" // LogToBuffer: the page as text
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <nlohmann/json.hpp> // UiDrawSession's vector<json> members need the complete type

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

std::unique_ptr<smatchet::cmd::IScenario> MakeWhisperDictationScenario();
std::unique_ptr<smatchet::cmd::IScenario> MakeWhisperAiAssistantAutosendScenario();

namespace {

using dictation_ui_test::NoticeCount;
using smatchet::whisper::feedback::DictationFailure;

const char* const kReplicaWindow = "SmatchetTest::WhisperHotkeyPage";
const char* const kElsewhereWindow = "SmatchetTest::WhisperElsewhere";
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
    InlineThreading inlineThreading;
    IAppThreading* threading = &inlineThreading; // the probe tests put the app here: a probe sleeps on its worker
    std::string pageText;                        // everything the page drew in the last frame
    bool drawElsewhere = false;                  // a second window, for a test that moves the keyboard to it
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
        ImGui::LogToBuffer();
        app->RuntimePluginHost()->DrawPreferencesPages(*g_replica->threading, g_replica->session, "ai_voice");
        g_replica->pageText = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
    }
    ImGui::End();
    if (g_replica->drawElsewhere) {
        ImGui::Begin(kElsewhereWindow);
        ImGui::TextUnformatted("elsewhere");
        ImGui::End();
    }
}

std::string RebindButtonRef() {
    return std::string("**/") + SmatchetLocalization::T("whisper.preferences.hotkeyRebindButton", "Click to rebind");
}

bool CaptureArmed(ImGuiTestContext* ctx) { return !ctx->ItemExists(RebindButtonRef().c_str()); }

const std::string& Hotkey() { return g_replica->session.cfg.WhisperHotkey; }

// Keeps the real Preferences window closed (the page's capture state is shared by every place that draws it) and
// owns the replica's session for the length of one test. On a first-run profile the main menu reopens that window
// every frame until the setup is skipped for the session. The page drops a capture left armed once it
// has not been drawn for a frame, so a test that fails with one armed does not spoil the next.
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

// The page went away with a capture armed (another category, a closed window): it comes back with nothing armed, and a
// combo pressed meanwhile or then is not written.
void RegisterPageAwayDropsCapture(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperHotkey", "CaptureEndsWhenThePageGoesAway");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed
        IM_CHECK(Arm(ctx));
        std::unique_ptr<ReplicaState> away = std::move(g_replica); // not drawn
        ctx->Yield(5);
        g_replica = std::move(away);
        ctx->Yield(3);
        IM_CHECK(!CaptureArmed(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F9);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
    };
}

// A capture left armed ends when the user goes on to something else. A combo typed there is not the new hotkey (#2907).
void RegisterLeavingTheRowEndsCapture(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperHotkey", "CaptureEndsWhenTheUserGoesElsewhere");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed

        // The caret goes into a field of the same page, and the user pastes.
        IM_CHECK(Arm(ctx));
        ctx->ItemClick("**/##WhisperApiKey");
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiKey_V);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
        IM_CHECK(!CaptureArmed(ctx));
        ImGui::ClearActiveID();
        ctx->Yield(2);

        // Another window gets the keyboard.
        g_replica->drawElsewhere = true;
        ctx->Yield(2);
        ctx->WindowFocus((std::string("//") + kReplicaWindow).c_str());
        IM_CHECK(Arm(ctx));
        ctx->WindowFocus((std::string("//") + kElsewhereWindow).c_str());
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F9);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
        IM_CHECK(!CaptureArmed(ctx));

        // Started with the keyboard, the button's own key press does not count as going elsewhere.
        g_replica->drawElsewhere = false;
        ctx->WindowFocus((std::string("//") + kReplicaWindow).c_str());
        ctx->NavMoveTo(RebindButtonRef().c_str());
        ctx->NavActivate();
        ctx->Yield(3);
        IM_CHECK(CaptureArmed(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F9);
        IM_CHECK_STR_EQ(Hotkey().c_str(), "Ctrl+Alt+F9");

        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_Space);
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
    };
}

bool PageShows(const std::string& text) { return g_replica->pageText.find(text) != std::string::npos; }

// Puts a recording stand-in in place of the OS hook. On the way out the default combo goes back on the real one.
struct FakeHookScope {
    FakeHookScope() : hook(std::make_shared<smatchet::whisper::GlobalHotkey_Win32::FakeHook>()) {
        smatchet::whisper::GlobalHotkey_Win32::SetFakeHookForTests(hook);
    }
    ~FakeHookScope() {
        smatchet::whisper::GlobalHotkey_Win32::SetFakeHookForTests(nullptr);
        if (WhisperPlugin* plugin = WhisperPlugin::InstanceForUi()) {
            std::string ignored; // off Windows there is no hook to put back
            plugin->ReregisterHotkey(kDefaultHotkey, ignored);
        }
    }
    FakeHookScope(const FakeHookScope&) = delete;
    FakeHookScope& operator=(const FakeHookScope&) = delete;

    std::shared_ptr<smatchet::whisper::GlobalHotkey_Win32::FakeHook> hook;
};

struct MockTranscriptionScope {
    explicit MockTranscriptionScope(const std::string& text) {
        WhisperPlugin::MockTranscription mock;
        mock.text = text;
        mock.delay = std::chrono::milliseconds(1);
        WhisperPlugin::SetMockTranscription(mock);
    }
    ~MockTranscriptionScope() { WhisperPlugin::ClearMockTranscription(); }
    MockTranscriptionScope(const MockTranscriptionScope&) = delete;
    MockTranscriptionScope& operator=(const MockTranscriptionScope&) = delete;
};

struct FakeDeviceScope {
    FakeDeviceScope() = default;
    ~FakeDeviceScope() { smatchet::whisper::WindowsAudioCapture::SetFakeDeviceForTests(nullptr); }
    FakeDeviceScope(const FakeDeviceScope&) = delete;
    FakeDeviceScope& operator=(const FakeDeviceScope&) = delete;

    static void Set(std::vector<std::int16_t> pcm, const std::string& startError = std::string()) {
        auto fake = std::make_shared<smatchet::whisper::WindowsAudioCapture::FakeDevice>();
        fake->pcm = std::move(pcm);
        fake->startError = startError;
        smatchet::whisper::WindowsAudioCapture::SetFakeDeviceForTests(std::move(fake));
    }
};

void RegisterHotRebind(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperHotkey", "HotRebindMovesTheHook");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed
        FakeHookScope fake;

        // The new combo is registered at once, without a restart, and the page reports no error.
        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F9);
        IM_CHECK_EQ(fake.hook->calls.size(), static_cast<std::size_t>(1));
        IM_CHECK_STR_EQ(fake.hook->calls[0].c_str(), "register Ctrl+Alt+F9");
        IM_CHECK(!PageShows("Hotkey rebind failed"));

        // The hook it left in place is the live one: its press records and its release ends the clip. The clip is
        // discarded, so nothing is transcribed or inserted.
        {
            MockTranscriptionScope mock("unused");
            IM_CHECK(fake.hook->onPress && fake.hook->onRelease);
            fake.hook->onPress();
            const bool recordingWhileHeld = g_dictationRouter.IsRecording();
            g_dictationRouter.RequestDiscard();
            fake.hook->onRelease();
            IM_CHECK(recordingWhileHeld);
            IM_CHECK(!g_dictationRouter.IsRecording());
            IM_CHECK(!g_dictationRouter.IsTranscribing());
        }

        // The next rebind takes the old combo off before the new one goes on. A refusal is shown on the page.
        fake.hook->registerError = "taken by another program";
        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_F10);
        IM_CHECK_EQ(fake.hook->calls.size(), static_cast<std::size_t>(3));
        IM_CHECK_STR_EQ(fake.hook->calls[1].c_str(), "unregister Ctrl+Alt+F9");
        IM_CHECK_STR_EQ(fake.hook->calls[2].c_str(), "register Ctrl+Alt+F10");
        IM_CHECK(!fake.hook->onPress);
        IM_CHECK(PageShows("Hotkey rebind failed"));
        IM_CHECK(PageShows("taken by another program"));

        // A combo that registers clears the error. Nothing was registered, so there is nothing to take off.
        fake.hook->registerError.clear();
        IM_CHECK(Arm(ctx));
        PressInto(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_Space);
        IM_CHECK_EQ(fake.hook->calls.size(), static_cast<std::size_t>(4));
        IM_CHECK_STR_EQ(fake.hook->calls[3].c_str(), "register Ctrl+Alt+Space");
        IM_CHECK(!PageShows("Hotkey rebind failed"));
        IM_CHECK_STR_EQ(Hotkey().c_str(), kDefaultHotkey);
    };
}

// Clicks a probe button and waits, in wall-clock time, for its status line to hold `expected`. The probes record for
// 3 and 4 seconds.
bool ProbeReports(ImGuiTestContext* ctx, const char* button, const std::string& expected) {
    ctx->ItemClick((std::string("**/") + button).c_str());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        ctx->Yield();
        if (PageShows(expected)) {
            return true;
        }
    }
    ctx->LogError("the page never showed \"%s\"; it reads:\n%s", expected.c_str(), g_replica->pageText.c_str());
    return false;
}

const char* const kMicButton = "Test microphone (3 s)";
const char* const kEndToEndButton = "Test end-to-end (capture 4 s + transcribe)";

void RegisterMicrophoneProbe(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperProbes", "MicrophoneTestReadsTheCapture");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed
        g_replica->threading = SmatchetActiveUiTestAppController();
        FakeDeviceScope device;

        device.Set({}, "no default device");
        IM_CHECK(ProbeReports(ctx, kMicButton, "Failed: no default device"));
        // The peak is the largest magnitude, a negative one included: 16384 / 32768.
        device.Set({0, 1200, -16384, 300});
        IM_CHECK(ProbeReports(ctx, kMicButton, "OK: 4 samples, peak=0.500"));
        // Samples that are all zero are a muted microphone or a broken format, not a working one.
        device.Set(std::vector<std::int16_t>(160, 0));
        IM_CHECK(ProbeReports(ctx, kMicButton, "Failed: 160 samples but peak=0"));
    };
}

void RegisterEndToEndProbe(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperProbes", "EndToEndTestShowsTheTranscript");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed
        g_replica->threading = SmatchetActiveUiTestAppController();
        FakeDeviceScope device;
        MockTranscriptionScope mock("ship the build");
        TrackerConfig& cfg = g_replica->session.cfg;
        cfg.WhisperMode = "cloud";
        cfg.WhisperApiKey.clear();
        cfg.AiApiKey.clear();

        // With no key the cloud route stops before it records.
        device.Set({}, "the probe must not reach the device");
        IM_CHECK(ProbeReports(ctx, kEndToEndButton, "Failed: Cloud mode requires an API key"));

        cfg.WhisperApiKey = "not-a-real-key";
        device.Set({}, "no default device");
        IM_CHECK(ProbeReports(ctx, kEndToEndButton, "Failed (capture): no default device"));

        device.Set({0, 1200, -16384, 300});
        IM_CHECK(ProbeReports(ctx, kEndToEndButton, "[3/3] OK (cloud, 4 samples): \"ship the build\""));
    };
}

template <typename Pred> bool YieldForMs(ImGuiTestContext* ctx, int ms, Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < deadline) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// An app that starts closing while a probe runs. Its tasks are joined at the end, as ~AppController does.
class ClosingThreading final : public IAppThreading {
  public:
    ~ClosingThreading() override { Join(); }
    bool IsOnUiThread() const override { return true; }
    bool AcceptsPosts() const override { return !closing_.load(); }
    void PostToMainThread(std::function<void()> fn) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        posted_.push_back(std::move(fn));
    }
    void LaunchBackgroundTask(std::function<void()> task) override { workers_.emplace_back(std::move(task)); }
    std::chrono::milliseconds CloseAndJoin() {
        const auto start = std::chrono::steady_clock::now();
        closing_.store(true);
        Join();
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    }
    // The app drops these once it closes. Here they run, so that the page's buttons work again for the next test.
    void RunPosted() {
        std::vector<std::function<void()>> run;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            run.swap(posted_);
        }
        for (const std::function<void()>& fn : run) {
            fn();
        }
    }

  private:
    void Join() {
        for (std::thread& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }
    std::atomic<bool> closing_{false};
    std::mutex mutex_;
    std::vector<std::function<void()>> posted_; // guarded by mutex_
    std::vector<std::thread> workers_;          // UI thread
};

// Closing the app while a probe records or transcribes does not wait for the probe's 3 or 4 seconds, nor for the
// transcription (#3124).
void RegisterClosingEndsAProbe(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperProbes", "ClosingTheAppEndsAProbeAtOnce");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        ReplicaScope scope(ctx);
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed
        FakeDeviceScope device;
        WhisperPlugin::MockTranscription slow;
        slow.text = "never shown";
        slow.delay = std::chrono::milliseconds(6000);
        TrackerConfig& cfg = g_replica->session.cfg;
        cfg.WhisperMode = "cloud";
        cfg.WhisperApiKey = "not-a-real-key";
        struct Step {
            const char* Button;
            const char* Shows; // while the probe runs
            int CloseAfterMs;  // 4500: the end-to-end test records for 4 s, then transcribes
        };
        for (const Step& step : {Step{kMicButton, "Capturing...", 200}, Step{kEndToEndButton, "Recording 4 s", 200},
                                 Step{kEndToEndButton, "Recording 4 s", 4500}}) {
            device.Set({0, 1200, -16384, 300});
            const MockTranscriptionScope mock("never shown");
            WhisperPlugin::SetMockTranscription(slow);
            ClosingThreading closing;
            g_replica->threading = &closing;
            ctx->ItemClick((std::string("**/") + step.Button).c_str());
            YieldForMs(ctx, step.CloseAfterMs, [] { return false; });
            const bool running = g_replica->pageText.find(step.Shows) != std::string::npos; // its posts are held back
            const auto waited = closing.CloseAndJoin();
            closing.RunPosted();
            g_replica->threading = &g_replica->inlineThreading;
            IM_CHECK_NO_RET(running);
            IM_CHECK_LT_NO_RET(static_cast<long long>(waited.count()), 1000LL);
            ctx->Yield(2);
        }
    };
}

// Dictation switched on in the settings file, with tap to start and stop. Put back at the end.
struct TapDictationScope {
    explicit TapDictationScope(int maxClipSec) : saved(ConfigManager::Load()) {
        TrackerConfig disk = saved;
        disk.WhisperEnabled = true;
        disk.WhisperSetupCompleted = true;
        disk.WhisperTapToToggle = true;
        disk.WhisperMaxClipSec = maxClipSec;
        ConfigManager::Save(disk);
    }
    ~TapDictationScope() { ConfigManager::Save(saved); }
    TapDictationScope(const TapDictationScope&) = delete;
    TapDictationScope& operator=(const TapDictationScope&) = delete;

    TrackerConfig saved;
};

// A capture device whose stop takes `stopFor`, as joining the real capture thread does. It holds no audio, so a clip
// that ends is never sent anywhere.
struct SlowStopDevice {
    explicit SlowStopDevice(std::chrono::milliseconds stopFor) {
        auto fake = std::make_shared<smatchet::whisper::WindowsAudioCapture::FakeDevice>();
        const std::shared_ptr<Counts> c = counts;
        fake->onStop = [c, stopFor]() {
            c->entered.fetch_add(1);
            std::this_thread::sleep_for(stopFor);
            c->left.fetch_add(1);
        };
        smatchet::whisper::WindowsAudioCapture::SetFakeDeviceForTests(std::move(fake));
    }
    ~SlowStopDevice() { smatchet::whisper::WindowsAudioCapture::SetFakeDeviceForTests(nullptr); }
    SlowStopDevice(const SlowStopDevice&) = delete;
    SlowStopDevice& operator=(const SlowStopDevice&) = delete;

    struct Counts {
        std::atomic<int> entered{0};
        std::atomic<int> left{0};
    };
    std::shared_ptr<Counts> counts = std::make_shared<Counts>();
};

// A clip kept recording by a tap is cancelled, which ends the microphone on a worker. The key pressed again meanwhile
// starts a new clip: it is not lost, and the end of the old one does not switch it off.
void RegisterPressDuringBackgroundRelease(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperCapture", "PressWhileACancelledClipEnds_StartsANewClip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx) || WhisperPlugin::InstanceForUi() == nullptr) {
            return;
        }
        FakeHookScope fake;
        std::string err;
        IM_CHECK(WhisperPlugin::InstanceForUi()->ReregisterHotkey(kDefaultHotkey, err));
        const TapDictationScope settings(/*maxClipSec=*/60);
        const SlowStopDevice device(std::chrono::milliseconds(300));
        const auto tap = [&fake]() {
            fake.hook->onPress();
            fake.hook->onRelease();
        };

        // First with the old clip's end under way, then with a press that can come before its worker runs at all.
        for (const bool stopUnderWay : {true, false}) {
            tap();
            IM_CHECK(g_dictationRouter.IsRecordingLatched());
            const int entered = device.counts->entered.load();
            const int left = device.counts->left.load();
            g_dictationRouter.RequestDiscard(); // Esc on the overlay
            IM_CHECK(!g_dictationRouter.IsRecording());
            if (stopUnderWay) {
                IM_CHECK(YieldForMs(ctx, 5000, [&] { return device.counts->entered.load() > entered; }));
            }
            std::thread hookThread(tap);
            hookThread.join();
            const bool oldEnded = YieldForMs(ctx, 5000, [&] { return device.counts->left.load() > left; });
            YieldForMs(ctx, 100, [] { return false; }); // whatever the old clip's end still does
            const bool recording = g_dictationRouter.IsRecordingLatched();
            const bool transcribing = g_dictationRouter.IsTranscribing();
            g_dictationRouter.RequestDiscard();
            IM_CHECK(oldEnded);
            IM_CHECK(recording);
            IM_CHECK(!transcribing);
            IM_CHECK(YieldForMs(ctx, 5000, [&] { return device.counts->left.load() >= left + 2; }));
            YieldForMs(ctx, 50, [] { return false; });
            IM_CHECK_EQ(device.counts->left.load(), left + 2); // each clip was ended once
        }
    };
}

// The key goes down and its key-up never comes, as when a remote session drops or a lock screen takes it. Esc on the
// overlay and the longest clip length both switch the microphone off, and the key works again afterwards.
void RegisterHeldKeyWithoutARelease(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperCapture", "HeldKeyWithoutARelease_StillEnds");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx) || WhisperPlugin::InstanceForUi() == nullptr) {
            return;
        }
        FakeHookScope fake;
        std::string err;
        IM_CHECK(WhisperPlugin::InstanceForUi()->ReregisterHotkey(kDefaultHotkey, err));
        const SlowStopDevice device(std::chrono::milliseconds(0));
        for (const bool cancel : {true, false}) {
            const TapDictationScope settings(/*maxClipSec=*/cancel ? 60 : 1);
            const int left = device.counts->left.load();
            fake.hook->onPress();
            const bool recording = g_dictationRouter.IsRecording();
            if (cancel) {
                g_dictationRouter.RequestDiscard();
            }
            const bool ended = YieldForMs(ctx, 10000, [&] { return device.counts->left.load() == left + 1; });
            const bool off = YieldForMs(ctx, 5000, [] { return !g_dictationRouter.IsRecording(); });
            fake.hook->onRelease(); // late: nothing is left for it to end
            YieldForMs(ctx, 50, [] { return false; });
            IM_CHECK(recording);
            IM_CHECK(ended);
            IM_CHECK(off);
            IM_CHECK_EQ(device.counts->left.load(), left + 1);
        }
        // Or the key comes down again before that: the old clip ends and the new press records.
        const TapDictationScope settings(/*maxClipSec=*/60);
        const int left = device.counts->left.load();
        fake.hook->onPress();
        fake.hook->onPress();
        const int leftByPress = device.counts->left.load();
        const bool recordsAgain = g_dictationRouter.IsRecording();
        g_dictationRouter.RequestDiscard();
        const bool off = YieldForMs(ctx, 5000, [&] { return device.counts->left.load() == left + 2; });
        fake.hook->onRelease();
        IM_CHECK_EQ(leftByPress, left + 1);
        IM_CHECK(recordsAgain);
        IM_CHECK(off);
    };
}

// The app closes while the clip limit is ending a clip on a worker: OnStop waits for it instead of taking the app away
// from under it.
void RegisterStopDuringBackgroundRelease(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperCapture", "PluginStopWhileTheClipLimitEndsAClip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WhisperPlugin* const plugin = WhisperPlugin::InstanceForUi();
        if (!CanRun(ctx) || plugin == nullptr) {
            return;
        }
        FakeHookScope fake;
        std::string err;
        IM_CHECK(plugin->ReregisterHotkey(kDefaultHotkey, err));
        const TapDictationScope settings(/*maxClipSec=*/1);
        const SlowStopDevice device(std::chrono::milliseconds(300));
        fake.hook->onPress();
        fake.hook->onRelease();
        IM_CHECK(g_dictationRouter.IsRecordingLatched());
        IM_CHECK(YieldForMs(ctx, 10000, [&] { return device.counts->entered.load() == 1; }));
        plugin->OnStop();
        const int endedAtStop = device.counts->left.load();
        std::this_thread::sleep_for(
            std::chrono::milliseconds(500)); // the worker runs on after a stop that did not wait
        plugin->OnStart(*SmatchetActiveUiTestAppController());
        IM_CHECK_EQ(endedAtStop, 1);
        IM_CHECK(!g_dictationRouter.IsRecording());
        IM_CHECK_EQ(device.counts->entered.load(), 1);
        fake.hook->onPress(); // started again, it still records
        const bool recording = g_dictationRouter.IsRecording();
        g_dictationRouter.RequestDiscard();
        fake.hook->onRelease();
        IM_CHECK(recording);
    };
}

void SetDictationEnabled(bool enabled) {
    TrackerConfig disk = ConfigManager::Load();
    disk.WhisperEnabled = enabled;
    ConfigManager::Save(disk);
}

// Dictation switched off while a tap keeps recording: the microphone goes off without a key press and the clip is
// dropped.
void RegisterSwitchedOffWhileLatched(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperCapture", "SwitchedOffWhileATapRecords_DropsTheClip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WhisperPlugin* const plugin = WhisperPlugin::InstanceForUi();
        if (!CanRun(ctx) || plugin == nullptr) {
            return;
        }
        FakeHookScope fake;
        std::string err;
        IM_CHECK(plugin->ReregisterHotkey(kDefaultHotkey, err));
        const TapDictationScope settings(/*maxClipSec=*/60);
        const SlowStopDevice device(std::chrono::milliseconds(1));
        fake.hook->onPress();
        fake.hook->onRelease();
        IM_CHECK(g_dictationRouter.IsRecordingLatched());
        IM_CHECK(!YieldForMs(ctx, 300, [] { return !g_dictationRouter.IsRecording(); }));
        SetDictationEnabled(false);
        const bool ended = YieldForMs(ctx, 5000, [&] { return device.counts->left.load() == 1; });
        g_dictationRouter.RequestDiscard();
        IM_CHECK(ended);
        IM_CHECK(!g_dictationRouter.IsRecording());
        IM_CHECK(!YieldForMs(ctx, 200, [] { return g_dictationRouter.IsTranscribing(); }));
        IM_CHECK_EQ(device.counts->entered.load(), 1);
    };
}

// Switched off while the key is held: the clip that the key-up ends is not transcribed, by the local model either.
void RegisterSwitchedOffWhileHeld(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperCapture", "SwitchedOffWhileHeld_TranscribesNothing");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WhisperPlugin* const plugin = WhisperPlugin::InstanceForUi();
        if (!CanRun(ctx) || plugin == nullptr) {
            return;
        }
        FakeHookScope fake;
        std::string err;
        IM_CHECK(plugin->ReregisterHotkey(kDefaultHotkey, err));
        const TapDictationScope settings(/*maxClipSec=*/60);
        FakeDeviceScope device;
        device.Set(std::vector<std::int16_t>(16000, 8000));
        const int before = NoticeCount(DictationFailure::ConsentOff);
        fake.hook->onPress();
        const bool recording = g_dictationRouter.IsRecording();
        YieldForMs(ctx, 400, [] { return false; }); // a hold, not a tap
        SetDictationEnabled(false);
        fake.hook->onRelease();
        IM_CHECK(recording);
        IM_CHECK(YieldForMs(ctx, 5000, [&] { return NoticeCount(DictationFailure::ConsentOff) == before + 1; }));
        IM_CHECK(!g_dictationRouter.IsTranscribing());
    };
}

struct LaunchFailsScope {
    LaunchFailsScope() { WhisperPlugin::SetLaunchFailsForTests(true); }
    ~LaunchFailsScope() { WhisperPlugin::SetLaunchFailsForTests(false); }
    LaunchFailsScope(const LaunchFailsScope&) = delete;
    LaunchFailsScope& operator=(const LaunchFailsScope&) = delete;
};

// No background thread can be started: at each step that needs one the clip ends, the microphone goes off and no
// indicator stays on.
void RegisterNoThreadForTheClip(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperCapture", "NoThreadLeft_TheMicrophoneGoesOff");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WhisperPlugin* const plugin = WhisperPlugin::InstanceForUi();
        if (!CanRun(ctx) || plugin == nullptr) {
            return;
        }
        FakeHookScope fake;
        std::string err;
        IM_CHECK(plugin->ReregisterHotkey(kDefaultHotkey, err));
        const TapDictationScope settings(/*maxClipSec=*/60);
        const auto idle = [] { return !g_dictationRouter.IsRecording() && !g_dictationRouter.IsTranscribing(); };
        {
            const SlowStopDevice device(std::chrono::milliseconds(1));
            {
                const LaunchFailsScope fails; // the tap's watch cannot start
                fake.hook->onPress();
                fake.hook->onRelease();
            }
            IM_CHECK_EQ(device.counts->left.load(), 1);
            IM_CHECK(idle());

            fake.hook->onPress();
            fake.hook->onRelease();
            IM_CHECK(g_dictationRouter.IsRecordingLatched());
            {
                const LaunchFailsScope fails; // nor can the end of a cancelled clip
                g_dictationRouter.RequestDiscard();
            }
            IM_CHECK_EQ(device.counts->left.load(), 2);
            IM_CHECK(idle());
        }
        {
            const MockTranscriptionScope mock("never typed");
            const LaunchFailsScope fails; // nor the transcription
            fake.hook->onPress();
            YieldForMs(ctx, 400, [] { return false; }); // a hold, not a tap
            fake.hook->onRelease();
            IM_CHECK(idle());
        }
        FakeDeviceScope device;
        device.Set(std::vector<std::int16_t>(16000, 8000));
        {
            const LaunchFailsScope fails;
            fake.hook->onPress();
            YieldForMs(ctx, 400, [] { return false; });
            fake.hook->onRelease();
        }
        IM_CHECK(idle());
        fake.hook->onPress(); // and the next press records again
        const bool recording = g_dictationRouter.IsRecording();
        g_dictationRouter.RequestDiscard();
        fake.hook->onRelease();
        IM_CHECK(recording);

        const MockTranscriptionScope silence(""); // and a clip is transcribed again, not refused as still busy
        const int noSpeech = NoticeCount(DictationFailure::NoSpeech);
        fake.hook->onPress();
        YieldForMs(ctx, 400, [] { return false; });
        fake.hook->onRelease();
        IM_CHECK(YieldForMs(ctx, 5000, [&] { return NoticeCount(DictationFailure::NoSpeech) == noSpeech + 1; }));
    };
}

struct OverlayText {
    bool draw = false;
    std::string text;
};
OverlayText g_overlay;

// The overlay names the key that ends the clip: let go of it, or press it again.
void RegisterOverlayHint(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperCapture", "OverlayHint_SaysHowTheClipEnds");
    t->GuiFunc = [](ImGuiTestContext*) {
        AppController* const app = SmatchetActiveUiTestAppController();
        if (!g_overlay.draw || app == nullptr) {
            return;
        }
        ImGui::LogToBuffer();
        smatchet::whisper::overlay::Render(*app);
        g_overlay.text = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WhisperPlugin* const plugin = WhisperPlugin::InstanceForUi();
        if (!CanRun(ctx) || plugin == nullptr) {
            return;
        }
        FakeHookScope fake;
        std::string err;
        IM_CHECK(plugin->ReregisterHotkey(kDefaultHotkey, err));
        const TapDictationScope settings(/*maxClipSec=*/60);
        const SlowStopDevice device(std::chrono::milliseconds(1));
        const auto shows = [](const char* key, const char* english) {
            return g_overlay.text.find(SmatchetLocalization::T(key, english)) != std::string::npos;
        };
        g_overlay.draw = true;
        fake.hook->onPress();
        ctx->Yield(3);
        const bool hold = shows("whisper.overlay.holdHint", "hold hotkey");
        fake.hook->onRelease(); // a tap: it keeps recording
        const bool latched = g_dictationRouter.IsRecordingLatched();
        ctx->Yield(3);
        const bool press = shows("whisper.overlay.latchedHint", "press hotkey to stop");
        g_overlay.draw = false;
        g_dictationRouter.RequestDiscard();
        IM_CHECK(hold);
        IM_CHECK(latched);
        IM_CHECK(press);
    };
}

// The setting that turns the tap mode on.
void RegisterTapToggleCheckbox(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperHotkey", "TapToStartAndStopIsASetting");
    t->GuiFunc = DrawReplica;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        const ReplicaScope scope(ctx);
        const std::string box =
            std::string("**/") + SmatchetLocalization::T("whisper.preferences.tapToggle.label",
                                                         "Tap the hotkey to start and stop recording");
        IM_CHECK(!g_replica->session.cfg.WhisperTapToToggle); // off unless the user asks for it
        ctx->ItemClick(box.c_str());
        IM_CHECK(g_replica->session.cfg.WhisperTapToToggle);
        ctx->ItemClick(box.c_str());
        IM_CHECK(!g_replica->session.cfg.WhisperTapToToggle);
    };
}

// A canned transcription armed while the real microphone records (a scenario does that): the clip still ends as a real
// one, by the key and by switching dictation off.
void RegisterMockArmedWhileRecording(ImGuiTestEngine* engine) {
    ImGuiTest* t =
        IM_REGISTER_TEST(engine, "WhisperCapture", "CannedTextArmedWhileRecording_TheMicrophoneStillGoesOff");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        WhisperPlugin* const plugin = WhisperPlugin::InstanceForUi();
        if (!CanRun(ctx) || plugin == nullptr) {
            return;
        }
        FakeHookScope fake;
        std::string err;
        IM_CHECK(plugin->ReregisterHotkey(kDefaultHotkey, err));
        const TapDictationScope settings(/*maxClipSec=*/60);
        const SlowStopDevice device(std::chrono::milliseconds(1));
        for (const bool byKey : {true, false}) {
            const int left = device.counts->left.load();
            fake.hook->onPress();
            fake.hook->onRelease();
            IM_CHECK(g_dictationRouter.IsRecordingLatched());
            const MockTranscriptionScope mock("never typed");
            if (byKey) {
                fake.hook->onPress();
                fake.hook->onRelease();
            } else {
                SetDictationEnabled(false);
            }
            const bool ended = YieldForMs(ctx, 5000, [&] { return device.counts->left.load() == left + 1; });
            g_dictationRouter.RequestDiscard();
            IM_CHECK(ended);
            IM_CHECK(!g_dictationRouter.IsRecording());
        }
    };
}

// A scenario presses the dictation key itself. It does not start over a clip of the user's, whose text it would take.
void RegisterScenarioLeavesAClipAlone(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperCapture", "Scenario_DoesNotStartWhileTheUserDictates");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!CanRun(ctx)) {
            return;
        }
        const std::unique_ptr<smatchet::cmd::IScenario> scenarios[] = {MakeWhisperDictationScenario(),
                                                                       MakeWhisperAiAssistantAutosendScenario()};
        const auto refused = [&scenarios]() {
            int count = 0;
            for (const auto& scenario : scenarios) {
                std::string err;
                scenario->OnStart(*SmatchetActiveUiTestAppController(), nlohmann::json::object(), err);
                count += err.empty() ? 0 : 1;
            }
            return count;
        };
        g_dictationRouter.SetRecording(true);
        const int whileRecording = refused();
        g_dictationRouter.SetRecording(false);
        g_dictationRouter.SetTranscribing(true);
        const int whileTranscribing = refused();
        g_dictationRouter.SetTranscribing(false);
        const bool armed = WhisperPlugin::MockTranscriptionActive();
        WhisperPlugin::ClearMockTranscription();
        IM_CHECK_EQ(whileRecording, 2);
        IM_CHECK_EQ(whileTranscribing, 2);
        IM_CHECK(!armed);
    };
}

// The test helpers that stand in for the key reach the microphone, and so does a recording asked for by command: an MCP
// client and a script get none of them.
void RegisterSimulatedKeyOverMcp(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperCapture", "MicrophoneCommands_AreRefusedToMcpAndScripts");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* const app = SmatchetActiveUiTestAppController();
        if (!CanRun(ctx)) {
            return;
        }
        for (const auto source : {smatchet::cmd::CommandSource::Mcp, smatchet::cmd::CommandSource::Lua}) {
            smatchet::cmd::CommandContext remote;
            remote.Source = source;
            for (const char* name : {"whisper.simulate-press", "whisper.simulate-release", "whisper.transcribe-once"}) {
                const smatchet::cmd::CommandResult result =
                    app->Commands().Dispatch(name, nlohmann::json::object(), remote);
                IM_CHECK(!result.Ok);
                IM_CHECK(result.Error.Code == smatchet::cmd::ErrorCode::ValidationError);
            }
            // The runner itself: scenario.run waits for the UI thread, which waits for this test.
            remote.ScenarioHost = app;
            for (const char* scenario : {"whisper-dictation-roundtrip", "whisper-ai-assistant-autosend"}) {
                const smatchet::cmd::CommandResult result =
                    app->Scenarios().Start(scenario, nlohmann::json::object(), remote);
                IM_CHECK(!result.Ok);
                IM_CHECK(result.Error.Code == smatchet::cmd::ErrorCode::Forbidden);
            }
        }
        IM_CHECK(!g_dictationRouter.IsRecording());

        // The recording command reads `seconds` as an int: 2^32 + 5 must not reach it as 5.
        const std::vector<smatchet::cmd::Command> commands = app->Commands().ByCategory("whisper");
        bool bounded = false;
        for (const smatchet::cmd::Command& command : commands) {
            for (const smatchet::cmd::ParamSpec& param : command.Params) {
                if (command.Name == "whisper.transcribe-once" && param.Name == "seconds") {
                    bounded = param.MinInt && *param.MinInt >= (std::numeric_limits<int>::min)() && param.MaxInt &&
                              *param.MaxInt <= (std::numeric_limits<int>::max)();
                }
            }
        }
        IM_CHECK(bounded);
    };
}

} // namespace

extern "C" void SmatchetRegisterWhisperHotkeyCaptureTests(ImGuiTestEngine* engine) {
    RegisterCommitAndCancel(engine);
    RegisterWeakCombos(engine);
    RegisterKeySet(engine);
    RegisterInAppDispatch(engine);
    RegisterPageAwayDropsCapture(engine);
    RegisterLeavingTheRowEndsCapture(engine);
    RegisterHotRebind(engine);
    RegisterMicrophoneProbe(engine);
    RegisterEndToEndProbe(engine);
    RegisterClosingEndsAProbe(engine);
    RegisterPressDuringBackgroundRelease(engine);
    RegisterHeldKeyWithoutARelease(engine);
    RegisterStopDuringBackgroundRelease(engine);
    RegisterSwitchedOffWhileLatched(engine);
    RegisterSwitchedOffWhileHeld(engine);
    RegisterNoThreadForTheClip(engine);
    RegisterOverlayHint(engine);
    RegisterTapToggleCheckbox(engine);
    RegisterMockArmedWhileRecording(engine);
    RegisterScenarioLeavesAClipAlone(engine);
    RegisterSimulatedKeyOverMcp(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_WHISPER
