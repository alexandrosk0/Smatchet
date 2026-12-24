// ai_composer.test.cpp — bucket-E coverage for the message box of the live "Smatchet Assistant" panel:
// what Enter does while a reply is coming in, prompt recall, and what happens to dictated text.
// The replies come from a stub client that answers only when the test says so: no network, no key.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_AI)

#include "AiClientFactory.h"
#include "AiTypes.h"
#include "AppController.h"
#include "AssistantPanelTestHelpers.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "ConfigManager.h"
#include "IAiClient.h"
#include "Ui/SmatchetToast.h"
#if defined(SMATCHET_WITH_WHISPER)
#include "WhisperPlugin.h"
#endif

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace {

using namespace assistant_ui_test;

/// What the stub client does with the turn it holds. Set on the UI thread, read on the worker.
enum class StubStep { Hold, Finish, Fail };
std::atomic<StubStep> g_stubStep{StubStep::Hold};
std::atomic<int> g_stubTurns{0};
std::mutex g_stubMutex;
std::string g_stubLastPrompt; // guarded by g_stubMutex

std::string StubLastPrompt() {
    std::lock_guard<std::mutex> lock(g_stubMutex);
    return g_stubLastPrompt;
}

class GatedStubAiClient : public IAiClient {
  public:
    std::string GetProviderName() const override { return "stub"; }
    std::string ProbeReachability(const AiClientConfig& /*cfg*/) override { return std::string(); }
    void SendStreaming(const AiClientConfig& /*cfg*/, const AiChatRequest& req, const DeltaCallback& onDelta,
                       const ErrorCallback& onError, const CancelToken& cancel) override {
        {
            std::lock_guard<std::mutex> lock(g_stubMutex);
            g_stubLastPrompt = req.History.empty() ? std::string() : req.History.back().Content;
        }
        g_stubTurns.fetch_add(1);
        AiStreamDelta token;
        token.TokenChunk = "stub reply";
        onDelta(token);
        while (g_stubStep.load() == StubStep::Hold && !(cancel && cancel->load())) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (cancel && cancel->load()) {
            AiStreamError err;
            err.WasCancelled = true;
            onError(err);
            return;
        }
        if (g_stubStep.load() == StubStep::Fail) {
            AiStreamError err;
            err.HttpStatus = 500;
            err.Message = "stub failure";
            onError(err);
            return;
        }
        AiStreamDelta done;
        done.IsFinal = true;
        done.FinishReason = "stop";
        onDelta(done);
    }
};

std::unique_ptr<IAiClient> MakeGatedStub(AiProvider /*provider*/) { return std::make_unique<GatedStubAiClient>(); }

/// The panel open with an empty message box and the stub behind it. Puts everything back on destruction.
class ComposerCase {
  public:
    explicit ComposerCase(ImGuiTestContext* ctx) : ctx_(ctx), savedDisk_(ConfigManager::Load()) {
        savedCfg_ = g_ui.cfg;
        g_stubStep.store(StubStep::Hold);
        AiClientFactory::SetTestOverride(&MakeGatedStub);
        TrackerConfig disk = savedDisk_;
        disk.AiProviderKind = 3; // no other case uses this one, so the controller builds the client anew
        disk.AiModelOllama = "stub-model";
        ConfigManager::Save(disk);
        // Opening the panel writes the live settings to disk, so they have to name the same provider.
        g_ui.cfg.AiProviderKind = disk.AiProviderKind;
        g_ui.cfg.AiModelOllama = disk.AiModelOllama;
        SmatchetToastManager::Instance().DismissAllLive(); // a startup notice can lie over the message box
        ready_ = StartMessageBoxCase(ctx_, saved_);
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantLastError.clear();
        g_ui.cfg.AssistantOutboundConsentShown = true; // the consent prompt has its own test
        turnsBefore_ = g_stubTurns.load();
    }
    ~ComposerCase() {
        g_stubStep.store(StubStep::Finish);
        YieldUntil(ctx_, [] { return !g_ui.assistantInFlight; }, 600);
        g_ui.assistantLastError.clear();
        FinishMessageBoxCase(ctx_, saved_, ready_);
        PurgePersistedChat(ctx_); // the turns sent here were saved like any other
        g_ui.cfg.AssistantOutboundConsentShown = savedCfg_.AssistantOutboundConsentShown;
        g_ui.cfg.AiProviderKind = savedCfg_.AiProviderKind;
        g_ui.cfg.AiModelOllama = savedCfg_.AiModelOllama;
#if defined(SMATCHET_WITH_WHISPER)
        g_ui.cfg.WhisperAutoSendOnPunctuation = savedCfg_.WhisperAutoSendOnPunctuation;
#endif
        ConfigManager::Save(savedDisk_);
        AiClientFactory::SetTestOverride(nullptr);
    }
    ComposerCase(const ComposerCase&) = delete;
    ComposerCase& operator=(const ComposerCase&) = delete;

    bool Ready() const { return ready_; }
    /// Turns that reached the client since the case started.
    int Turns() const { return g_stubTurns.load() - turnsBefore_; }

    /// Types `text`, presses Enter and waits until the stub holds the turn.
    bool SendAndHold(const char* text) {
        g_stubStep.store(StubStep::Hold);
        const int want = Turns() + 1;
        if (!TypeIntoMessageBox(ctx_, text)) {
            return false;
        }
        ctx_->KeyPress(ImGuiKey_Enter);
        const bool held = YieldUntil(ctx_, [&] { return Turns() == want && g_ui.assistantInFlight; }, 600);
        if (!held) {
            ctx_->LogWarning("not held: turns=%d inFlight=%d hydrated=%d consent=%d box='%s' error='%s'", Turns(),
                             g_ui.assistantInFlight ? 1 : 0, g_ui.assistantHistoryHydrated ? 1 : 0,
                             g_ui.cfg.AssistantOutboundConsentShown ? 1 : 0, g_ui.assistantInputBuf.c_str(),
                             g_ui.assistantLastError.c_str());
        }
        return held;
    }

  private:
    ImGuiTestContext* ctx_;
    TrackerConfig savedDisk_;
    MessageBoxCaseState saved_;
    TrackerConfig savedCfg_;
    bool ready_ = false;
    int turnsBefore_ = 0;
};

bool AssistantAvailable(ImGuiTestContext* ctx) {
    const AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr || !app->HasAiAssistantController()) {
        ctx->LogInfo("SKIP: no assistant controller in this boot");
        return false;
    }
    return true;
}

// Enter while a reply is coming in does nothing: the text stays in the box and is not sent afterwards.
void RegisterEnterWhileReplying(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "EnterWhileReplying_IsIgnored");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(c.SendAndHold("first"));
        IM_CHECK_STR_EQ(StubLastPrompt().c_str(), "first");
        IM_CHECK(TypeIntoMessageBox(ctx, "second"));
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(4);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "second");
        g_stubStep.store(StubStep::Finish);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.assistantInFlight; }, 600));
        ctx->Yield(10);
        IM_CHECK_EQ(c.Turns(), 1);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "second");
    };
}

// The Up arrow in the empty box does nothing.
void RegisterUpArrowInEmptyBox(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "UpArrowInEmptyBox_DoesNothing");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        ctx->ItemInput(kAiInputRef);
        ctx->KeyPress(ImGuiKey_UpArrow);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "");
    };
}

#if defined(SMATCHET_WITH_WHISPER)

/// Dictates `text` through the plugin's own press and release paths, with a canned transcription. False when
/// either command was refused.
bool Dictate(ImGuiTestContext* ctx, const char* text) {
    WhisperPlugin::MockTranscription mock;
    mock.text = text;
    mock.delay = std::chrono::milliseconds(1);
    WhisperPlugin::SetMockTranscription(mock);
    AppController* app = SmatchetActiveUiTestAppController();
    const smatchet::cmd::CommandContext caller;
    const bool pressed = app->Commands().Dispatch("whisper.simulate-press", nlohmann::json::object(), caller).Ok;
    ctx->Yield(2);
    const bool released = app->Commands().Dispatch("whisper.simulate-release", nlohmann::json::object(), caller).Ok;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    ctx->Yield(6);
    WhisperPlugin::ClearMockTranscription();
    return pressed && released;
}

void SaveAutoSend(bool on) {
    TrackerConfig disk = ConfigManager::Load();
    disk.WhisperAutoSendOnPunctuation = on;
    g_ui.cfg.WhisperAutoSendOnPunctuation = on;
    ConfigManager::Save(disk);
}

// Text dictated with the panel closed and the caret in no field is lost.
void RegisterDictationWithPanelClosed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictationWithPanelClosed_IsLost");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        g_ui.assistantPanelOpen = false;
        ctx->Yield(2);
        IM_CHECK(Dictate(ctx, "keep this"));
        IM_CHECK(!g_ui.assistantPanelOpen);
        // Text put aside for later would show up once the box is drawn again and has the caret.
        g_ui.assistantPanelOpen = true;
        IM_CHECK(YieldUntil(ctx, [] { return WindowIsLive("Smatchet Assistant"); }));
        ctx->SetRef("Smatchet Assistant");
        ctx->Yield(4);
        ctx->ItemInput(kAiInputRef);
        ctx->Yield(4);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "");
        // The same clip does land when the box has the caret, so the check above had something to lose.
        IM_CHECK(Dictate(ctx, "keep this"));
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "keep this");
    };
}

// With auto-send on, a dictated sentence is sent at once and then comes back into the box.
void RegisterDictatedSentenceAutoSend(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictatedSentence_IsSentAtOnceAndComesBack");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SaveAutoSend(true);
        ctx->ItemInput(kAiInputRef);
        IM_CHECK(Dictate(ctx, "Summarise this ticket."));
        IM_CHECK(YieldUntil(ctx, [&] { return c.Turns() == 1; }, 60));
        ctx->Yield(4);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "Summarise this ticket.");
    };
}

#endif // SMATCHET_WITH_WHISPER

} // namespace

extern "C" void SmatchetRegisterAiComposerTests(ImGuiTestEngine* engine) {
    RegisterEnterWhileReplying(engine);
    RegisterUpArrowInEmptyBox(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterDictationWithPanelClosed(engine);
    RegisterDictatedSentenceAutoSend(engine);
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_AI
