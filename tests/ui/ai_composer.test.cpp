// ai_composer.test.cpp — bucket-E coverage for the message box of the live
// "Smatchet Assistant" panel: the message that waits for a reply, prompt
// recall, the command list, and dictated text. The replies come from a stub
// client that answers only when the test says so: no network, no key.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_AI)

#include "AiClientFactory.h"
#include "AiTypes.h"
#include "AppController.h"
#include "AssistantPanelTestHelpers.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "ConfigManager.h"
#include "DictationInsertionRouter.h"
#include "DraftStore.h"
#include "IAiClient.h"
#include "Ui/SmatchetAiComposerUi.h"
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
using smatchet::ai::AiComposerStateForTest;

const char* const kQueueCancelRef = "**/Cancel##AiQueueCancel";
const char* const kReplyCancelRef = "**/Cancel";
const char* const kAutoSendCancelRef = "**/Cancel##AiAutoSendCancel";

/// What the stub client does with the turn it holds. Set on the UI thread, read
/// on the worker.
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

/// The panel open with an empty message box and the stub behind it. Puts
/// everything back on destruction.
class ComposerCase {
  public:
    explicit ComposerCase(ImGuiTestContext* ctx) : ctx_(ctx), savedDisk_(ConfigManager::Load()) {
        savedCfg_ = g_ui.cfg;
        g_stubStep.store(StubStep::Hold);
        AiClientFactory::SetTestOverride(&MakeGatedStub);
        TrackerConfig disk = savedDisk_;
        disk.AiProviderKind = 3; // no other case uses this one, so the controller
                                 // builds the client anew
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
        g_ui.assistantPanelOpen = false; // a message still waiting goes back into the box
        ctx_->Yield(2);
        YieldUntil(ctx_, [] { return !g_ui.assistantInFlight; }, 600);
        g_ui.assistantPanelOpen = true;
        ctx_->Yield(4);
        g_ui.assistantLastError.clear();
        FinishMessageBoxCase(ctx_, saved_, ready_);
        PurgePersistedChat(ctx_); // the turns sent here were saved like any other
        g_ui.cfg.AssistantOutboundConsentShown = savedCfg_.AssistantOutboundConsentShown;
        g_ui.cfg.AiProviderKind = savedCfg_.AiProviderKind;
        g_ui.cfg.AiModelOllama = savedCfg_.AiModelOllama;
#if defined(SMATCHET_WITH_WHISPER)
        g_ui.cfg.WhisperAutoSendOnPunctuation = savedCfg_.WhisperAutoSendOnPunctuation;
        g_ui.cfg.WhisperTapToToggle = savedCfg_.WhisperTapToToggle;
        g_ui.cfg.WhisperMaxClipSec = savedCfg_.WhisperMaxClipSec;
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

/// The answer ends normally, for this turn and any later one.
bool FinishReply(ImGuiTestContext* ctx) {
    g_stubStep.store(StubStep::Finish);
    return YieldUntil(ctx, [] { return !g_ui.assistantInFlight; }, 600);
}

/// Sends "first" and has "second" wait for its reply. The box is empty again
/// and has the caret.
bool QueueSecondMessage(ImGuiTestContext* ctx, ComposerCase& c) {
    if (!c.SendAndHold("first") || !TypeIntoMessageBox(ctx, "second")) {
        return false;
    }
    ctx->KeyPress(ImGuiKey_Enter);
    return YieldUntil(
        ctx, [] { return AiComposerStateForTest().Queued == "second" && g_ui.assistantInputBuf.empty(); }, 60);
}

// Enter during a reply queues one message; a second one stays in the box. The
// first goes out when the reply ends.
void RegisterQueueOneMessage(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "EnterWhileReplying_QueuesOneMessage");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(QueueSecondMessage(ctx, c));
        IM_CHECK_EQ(c.Turns(), 1);
        IM_CHECK(ctx->ItemExists(kQueueCancelRef));

        ctx->KeyChars("third"); // the caret is still in the box
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(4);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "third");
        IM_CHECK_STR_EQ(AiComposerStateForTest().Queued.c_str(), "second");

        g_stubStep.store(StubStep::Finish);
        IM_CHECK(YieldUntil(ctx, [&] { return c.Turns() == 2 && !g_ui.assistantInFlight; }, 600));
        IM_CHECK_STR_EQ(StubLastPrompt().c_str(), "second");
        IM_CHECK(AiComposerStateForTest().Queued.empty());
        ctx->Yield(10);
        IM_CHECK_EQ(c.Turns(), 2); // the third was never queued
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "third");
    };
}

// Each way a waiting message must not be sent: the text goes back into the box,
// in front of what is there.
void RegisterQueueGivenBack(ImGuiTestEngine* engine) {
    ImGuiTest* cancel = IM_REGISTER_TEST(engine, "AiComposer", "QueuedMessage_CancelPutsItBack");
    cancel->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(QueueSecondMessage(ctx, c));
        ctx->ItemClick(kQueueCancelRef);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "second");
        IM_CHECK(FinishReply(ctx));
        ctx->Yield(10);
        IM_CHECK_EQ(c.Turns(), 1);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "second");
    };

    ImGuiTest* stop = IM_REGISTER_TEST(engine, "AiComposer", "QueuedMessage_EscStopPutsItBack");
    stop->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(QueueSecondMessage(ctx, c));
        ctx->KeyChars("third");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.assistantInFlight; }, 600));
        ctx->Yield(10);
        IM_CHECK_EQ(c.Turns(), 1);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "second\nthird");
    };

    ImGuiTest* failed = IM_REGISTER_TEST(engine, "AiComposer", "QueuedMessage_FailedReplyPutsItBack");
    failed->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(QueueSecondMessage(ctx, c));
        g_stubStep.store(StubStep::Fail);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.assistantInFlight; }, 600));
        ctx->Yield(10);
        IM_CHECK_EQ(c.Turns(), 1);
        IM_CHECK(!g_ui.assistantLastError.empty());
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "second");
    };

    ImGuiTest* closed = IM_REGISTER_TEST(engine, "AiComposer", "QueuedMessage_PanelClosePutsItBack");
    closed->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(QueueSecondMessage(ctx, c));
        g_ui.assistantPanelOpen = false;
        ctx->Yield(3);
        IM_CHECK(FinishReply(ctx));
        g_ui.assistantPanelOpen = true;
        ctx->Yield(10);
        IM_CHECK_EQ(c.Turns(), 1);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "second");
    };
}

// Up in the empty box brings back earlier messages, Down later ones and then
// the empty box.
void RegisterPromptRecall(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "UpDownInEmptyBox_RecallsPrompts");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        AiMessage later;
        later.Role = "user";
        later.Content = "later question";
        g_ui.assistantHistory.push_back(later);
        g_ui.assistantHistoryRowIds.push_back(0);
        const auto press = [ctx](ImGuiKey key) {
            ctx->KeyPress(key);
            ctx->Yield(2);
            return g_ui.assistantInputBuf;
        };
        ctx->ItemInput(kAiInputRef);
        IM_CHECK_STR_EQ(press(ImGuiKey_UpArrow).c_str(), "later question");
        IM_CHECK_STR_EQ(press(ImGuiKey_UpArrow).c_str(), kFirstTurnContent);
        IM_CHECK_STR_EQ(press(ImGuiKey_UpArrow).c_str(), kFirstTurnContent);
        IM_CHECK_STR_EQ(press(ImGuiKey_DownArrow).c_str(), "later question");
        IM_CHECK_STR_EQ(press(ImGuiKey_DownArrow).c_str(), "");
    };
}

// In text of the user's own the arrows only move the caret.
void RegisterArrowsInMultilineText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "UpDownInTypedText_MovesTheCaret");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        IM_CHECK(TypeIntoMessageBox(ctx, "ab"));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->KeyChars("ab"); // as wide as the first line: Up keeps the x position
        ctx->KeyPress(ImGuiKey_UpArrow);
        ctx->KeyChars("X");
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyChars("Y");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "abX\nabY");
    };
}

// The command list: arrows move, Enter picks, Esc closes it, and no command is
// sent as a message.
void RegisterSlashCommands(ImGuiTestEngine* engine) {
    ImGuiTest* model = IM_REGISTER_TEST(engine, "AiComposer", "SlashModel_PicksFromTheList");
    model->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const std::string savedModel = g_ui.assistantPerTurnModel;
        g_ui.assistantPerTurnModel = "some-model";
        const auto settle = [ctx]() { ctx->Yield(3); };
        IM_CHECK(TypeIntoMessageBox(ctx, "/"));
        settle();
        IM_CHECK_EQ(AiComposerStateForTest().SlashRows, 2);
        ctx->KeyPress(ImGuiKey_DownArrow);
        settle();
        IM_CHECK_EQ(AiComposerStateForTest().SlashSelected, 1);
        ctx->KeyPress(ImGuiKey_Enter);
        settle();
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "/model ");
        IM_CHECK_GE(AiComposerStateForTest().SlashRows, 1);
        ctx->KeyChars("def"); // the caret is behind the space
        settle();
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "/model def");
        ctx->KeyPress(ImGuiKey_Tab);
        settle();
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "");
        IM_CHECK_STR_EQ(g_ui.assistantPerTurnModel.c_str(), "");
        IM_CHECK_EQ(c.Turns(), 0);
        g_ui.assistantPerTurnModel = savedModel;
    };

    ImGuiTest* clear = IM_REGISTER_TEST(engine, "AiComposer", "SlashClear_AsksFirst");
    clear->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        IM_CHECK(TypeIntoMessageBox(ctx, "/cl"));
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK(YieldUntil(ctx, [] { return WindowIsLive("##ConfirmClearChat"); }));
        IM_CHECK_EQ(static_cast<int>(g_ui.assistantHistory.size()),
                    2); // nothing happens before the answer
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "");
        ctx->SetRef("##ConfirmClearChat");
        ctx->ItemClick("Cancel");
        IM_CHECK(YieldUntil(ctx, [] { return !WindowIsLive("##ConfirmClearChat"); }));
        ctx->SetRef("Smatchet Assistant");
        IM_CHECK_EQ(c.Turns(), 0);
    };

    ImGuiTest* esc = IM_REGISTER_TEST(engine, "AiComposer", "SlashList_EscClosesItAndKeepsTheText");
    esc->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(TypeIntoMessageBox(ctx, "/mo"));
        ctx->Yield(2);
        IM_CHECK_EQ(AiComposerStateForTest().SlashRows, 1);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_EQ(AiComposerStateForTest().SlashRows, 0);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "/mo");
        ctx->KeyChars("x"); // the caret is still there
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "/mox");
    };

    ImGuiTest* escEnter = IM_REGISTER_TEST(engine, "AiComposer", "SlashList_EnterAfterEscStillRunsTheCommand");
    escEnter->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        IM_CHECK(TypeIntoMessageBox(ctx, "/clear"));
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_EQ(AiComposerStateForTest().SlashRows, 0);
        ctx->KeyPress(ImGuiKey_Enter);
        const bool asked = YieldUntil(ctx, [] { return WindowIsLive("##ConfirmClearChat"); });
        IM_CHECK_EQ(c.Turns(), 0); // not sent as a message
        IM_CHECK(asked);
        ctx->SetRef("##ConfirmClearChat");
        ctx->ItemClick("Cancel");
        IM_CHECK(YieldUntil(ctx, [] { return !WindowIsLive("##ConfirmClearChat"); }));
        ctx->SetRef("Smatchet Assistant");
    };

    ImGuiTest* escMany = IM_REGISTER_TEST(engine, "AiComposer", "SlashList_EnterAfterEscReopensAListOfSeveral");
    escMany->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        IM_CHECK(TypeIntoMessageBox(ctx, "/"));
        ctx->Yield(2);
        IM_CHECK_EQ(AiComposerStateForTest().SlashRows, 2); // /clear and /model
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_EQ(AiComposerStateForTest().SlashRows, 0);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(AiComposerStateForTest().SlashRows, 2); // shown again, nothing picked unseen
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "/");
        IM_CHECK(!WindowIsLive("##ConfirmClearChat"));
        IM_CHECK_EQ(c.Turns(), 0);
    };
}

#if defined(SMATCHET_WITH_WHISPER)

void PressDictationKey() {
    SmatchetActiveUiTestAppController()->Commands().Dispatch("whisper.simulate-press", nlohmann::json::object(),
                                                             smatchet::cmd::CommandContext());
}

void ReleaseDictationKey() {
    SmatchetActiveUiTestAppController()->Commands().Dispatch("whisper.simulate-release", nlohmann::json::object(),
                                                             smatchet::cmd::CommandContext());
}

/// A canned transcription for the plugin's own press and release paths.
class MockSpeech {
  public:
    explicit MockSpeech(const char* text, int delayMs = 1) {
        WhisperPlugin::MockTranscription mock;
        mock.text = text;
        mock.delay = std::chrono::milliseconds(delayMs);
        WhisperPlugin::SetMockTranscription(mock);
    }
    ~MockSpeech() { WhisperPlugin::ClearMockTranscription(); }
    MockSpeech(const MockSpeech&) = delete;
    MockSpeech& operator=(const MockSpeech&) = delete;
};

bool SpeechLanded(ImGuiTestContext* ctx) {
    return YieldUntil(ctx, [] { return !g_dictationRouter.IsTranscribing(); }, 2000);
}

/// Yields until `pred` holds or `seconds` of UI time went by.
template <typename Pred> bool YieldForSeconds(ImGuiTestContext* ctx, double seconds, Pred pred) {
    const double until = ImGui::GetTime() + seconds;
    while (ImGui::GetTime() < until) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

void SaveDictationSettings(bool autoSend, bool tapToToggle, int maxClipSec = 60) {
    TrackerConfig disk = ConfigManager::Load();
    disk.WhisperAutoSendOnPunctuation = autoSend;
    disk.WhisperTapToToggle = tapToToggle;
    disk.WhisperMaxClipSec = maxClipSec;
    g_ui.cfg.WhisperAutoSendOnPunctuation = autoSend;
    g_ui.cfg.WhisperTapToToggle = tapToToggle;
    g_ui.cfg.WhisperMaxClipSec = maxClipSec;
    ConfigManager::Save(disk); // ComposerCase puts the file back
}

// Text dictated with the panel closed and the caret in no field opens the panel
// and lands in its box, unsent.
void RegisterDictationWithPanelClosed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictationWithPanelClosed_OpensItWithTheText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
        IM_CHECK(TypeIntoMessageBox(ctx, "typed"));
        DropCaret(ctx);
        g_ui.assistantPanelOpen = false;
        ctx->Yield(2);
        MockSpeech speech("keep this.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(SpeechLanded(ctx));
        IM_CHECK(YieldUntil(ctx, [] { return WindowIsLive("Smatchet Assistant"); }));
        ctx->Yield(4);
        IM_CHECK(g_ui.assistantPanelOpen);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "typed keep this.");
        IM_CHECK(!AiComposerStateForTest().AutoSendWaiting);
        IM_CHECK_EQ(c.Turns(), 0);
    };
}

// A dictated sentence waits, visibly, then is sent; the box stays empty
// although it kept the caret (#3229).
void RegisterAutoSendWaits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictatedSentence_IsSentAfterAWaitAndLeavesTheBox");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
        ctx->ItemInput(kAiInputRef);
        MockSpeech speech("Summarise this ticket.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(YieldUntil(ctx, [] { return AiComposerStateForTest().AutoSendWaiting; }, 2000));
        const double started = ImGui::GetTime();
        ctx->Yield(2);
        IM_CHECK(ctx->ItemExists(kAutoSendCancelRef));
        IM_CHECK_EQ(c.Turns(), 0);
        IM_CHECK(YieldForSeconds(ctx, 6.0, [&] { return c.Turns() == 1; }));
        IM_CHECK_GE(ImGui::GetTime() - started, 1.4);
        IM_CHECK_STR_EQ(StubLastPrompt().c_str(), "Summarise this ticket.");
        ctx->Yield(6);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "");
        smatchet::drafts::DraftEntry draft;
        IM_CHECK(!smatchet::drafts::Get("assistant", std::string(), draft) || draft.Text.empty());
    };
}

// Esc ends the wait: nothing is sent, the text and the caret stay.
void RegisterAutoSendEsc(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictatedSentence_EscKeepsItUnsent");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
        ctx->ItemInput(kAiInputRef);
        MockSpeech speech("Not yet.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(YieldUntil(ctx, [] { return AiComposerStateForTest().AutoSendWaiting; }, 2000));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK(!AiComposerStateForTest().AutoSendWaiting);
        IM_CHECK(!YieldForSeconds(ctx, 2.0, [&] { return c.Turns() != 0; }));
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "Not yet.");
        ctx->KeyChars("!");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "Not yet.!");
    };
}

/// A reply is coming in and the caret is in the empty box: what is dictated now would wait for that reply.
bool ReplyComingAndBoxReady(ImGuiTestContext* ctx, ComposerCase& c) {
    SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
    if (!c.SendAndHold("first")) {
        return false;
    }
    ctx->ItemInput(kAiInputRef);
    return true;
}

// Stopping the reply is the user taking over: a sentence dictated for after it is not sent on its own.
void RegisterStopEndsAutoSend(ImGuiTestEngine* engine) {
    ImGuiTest* counting = IM_REGISTER_TEST(engine, "AiComposer", "StopReply_EndsTheAutoSendWait");
    counting->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(ReplyComingAndBoxReady(ctx, c));
        MockSpeech speech("Summarise this.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(YieldUntil(ctx, [] { return AiComposerStateForTest().AutoSendWaiting; }, 2000));
        ctx->ItemClick(kReplyCancelRef);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.assistantInFlight; }, 600));
        IM_CHECK(!YieldForSeconds(ctx, 2.0, [&] { return c.Turns() != 1; }));
        IM_CHECK(!AiComposerStateForTest().AutoSendWaiting);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "Summarise this.");
    };

    ImGuiTest* transcribing = IM_REGISTER_TEST(engine, "AiComposer", "StopReply_KeepsAClipStillTranscribedUnsent");
    transcribing->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(ReplyComingAndBoxReady(ctx, c));
        {
            MockSpeech speech("Late sentence.", /*delayMs=*/1500);
            PressDictationKey();
            ReleaseDictationKey();
            ctx->ItemClick(kReplyCancelRef);
            IM_CHECK(g_dictationRouter.IsTranscribing()); // Stop came before the text
            ctx->ItemInput(kAiInputRef);
            IM_CHECK(YieldForSeconds(ctx, 10.0, [] { return !g_dictationRouter.IsTranscribing(); }));
        }
        IM_CHECK(!YieldForSeconds(ctx, 2.0, [&] { return c.Turns() != 1; }));
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "Late sentence.");

        // Only that clip: the next sentence is sent as the setting says.
        MockSpeech speech("Next one.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(YieldForSeconds(ctx, 6.0, [&] { return c.Turns() == 2; }));
    };
}

// While a dialog covers the box, neither Esc nor the wait's Cancel can be reached: the wait stands still. A reply
// that started behind the clear question keeps the conversation.
void RegisterClearDialogHoldsAutoSend(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "ClearQuestion_HoldsTheAutoSendWait");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        ctx->ItemInput(kAiInputRef);
        MockSpeech speech("Hold on.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(YieldUntil(ctx, [] { return AiComposerStateForTest().AutoSendWaiting; }, 2000));
        IM_CHECK(OpenClearConfirm(ctx, "Smatchet Assistant"));
        const bool sent = YieldForSeconds(ctx, 2.5, [&] { return c.Turns() != 0; });
        const bool waiting = AiComposerStateForTest().AutoSendWaiting;

        g_ui.assistantInFlight = true; // as a turn started by a command would
        ctx->SetRef("##ConfirmClearChat");
        ctx->ItemClick("Clear");
        const bool closed = YieldUntil(ctx, [] { return !WindowIsLive("##ConfirmClearChat"); });
        const int turnsKept = static_cast<int>(g_ui.assistantHistory.size());
        g_ui.assistantInFlight = false;
        ctx->SetRef("Smatchet Assistant");
        IM_CHECK(!sent);
        IM_CHECK(waiting);
        IM_CHECK(closed);
        IM_CHECK_EQ(turnsKept, 2);
        IM_CHECK(YieldForSeconds(ctx, 6.0, [&] { return c.Turns() == 1; })); // and goes on afterwards
    };
}

// The tap setting: a tap keeps recording, the next press ends the clip. Cancel
// on the overlay ends it too.
void RegisterTapToToggle(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictationTap_KeepsRecordingUntilTheNextPress");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        ctx->ItemInput(kAiInputRef);
        MockSpeech speech("tapped");

        SaveDictationSettings(/*autoSend=*/false, /*tapToToggle=*/false);
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(!g_dictationRouter.IsRecording()); // off: today's push-to-talk
        IM_CHECK(SpeechLanded(ctx));
        ctx->Yield(4);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "tapped");

        SaveDictationSettings(/*autoSend=*/false, /*tapToToggle=*/true);
        PressDictationKey();
        ReleaseDictationKey();
        ctx->Yield(4);
        IM_CHECK(g_dictationRouter.IsRecording());
        IM_CHECK(g_dictationRouter.IsRecordingLatched());
        PressDictationKey();
        IM_CHECK(!g_dictationRouter.IsRecording());
        ReleaseDictationKey();
        IM_CHECK(SpeechLanded(ctx));
        ctx->Yield(4);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "tappedtapped");

        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(g_dictationRouter.IsRecordingLatched());
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Escape); // the overlay's cancel
        ctx->Yield(2);
        IM_CHECK(!g_dictationRouter.IsRecording());
        std::this_thread::sleep_for(std::chrono::milliseconds(100)); // the capture is ended on a worker
        ctx->Yield(6);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "tappedtapped");
        PressDictationKey();
        IM_CHECK(g_dictationRouter.IsRecording()); // a new clip can start
        g_dictationRouter.RequestDiscard();
        ReleaseDictationKey();
        ctx->Yield(2);
    };
}

// A tap made by accident must not leave the microphone on: the clip ends at the clip-length setting.
void RegisterTapClipLimit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictationTap_EndsAtTheLongestClip");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        ctx->ItemInput(kAiInputRef);
        MockSpeech speech("limited");
        SaveDictationSettings(/*autoSend=*/false, /*tapToToggle=*/true, /*maxClipSec=*/1);
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(g_dictationRouter.IsRecordingLatched());
        const auto started = std::chrono::steady_clock::now();
        while (g_dictationRouter.IsRecording() &&
               std::chrono::steady_clock::now() - started < std::chrono::seconds(10)) {
            ctx->Yield();
        }
        IM_CHECK(!g_dictationRouter.IsRecording());
        IM_CHECK(std::chrono::steady_clock::now() - started > std::chrono::milliseconds(800));
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.assistantInputBuf == "limited"; }, 2000));
    };
}

#endif // SMATCHET_WITH_WHISPER

} // namespace

extern "C" void SmatchetRegisterAiComposerTests(ImGuiTestEngine* engine) {
    RegisterQueueOneMessage(engine);
    RegisterQueueGivenBack(engine);
    RegisterPromptRecall(engine);
    RegisterArrowsInMultilineText(engine);
    RegisterSlashCommands(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterDictationWithPanelClosed(engine);
    RegisterAutoSendWaits(engine);
    RegisterAutoSendEsc(engine);
    RegisterStopEndsAutoSend(engine);
    RegisterClearDialogHoldsAutoSend(engine);
    RegisterTapToToggle(engine);
    RegisterTapClipLimit(engine);
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_AI
