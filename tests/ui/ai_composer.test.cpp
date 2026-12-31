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
#include "Logger.h"
#include "SmatchetLocalizedImGui.h"
#include "Ui/SmatchetAiComposerUi.h"
#include "Ui/SmatchetToast.h"
#if defined(SMATCHET_WITH_WHISPER)
#include "DictationNoticeTestHelpers.h"
#include "WhisperPlugin.h"
#endif

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"
#include <SQLiteCpp/SQLiteCpp.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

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
        smatchet::ai::AiComposerSetFocusForTest(smatchet::ai::AiComposerFocusForTest::Focused);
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
        QueuePersistedChatPurge(); // the turns sent here were saved like any other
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
        smatchet::ai::AiComposerSetFocusForTest(smatchet::ai::AiComposerFocusForTest::Real);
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

constexpr std::size_t kBoxBytes = 8 * 1024 - 1; // what the message box can hold

/// Empties the box with the keyboard and waits until it holds `then`, which moves in by itself.
bool EmptyBoxAndWaitFor(ImGuiTestContext* ctx, const std::string& then) {
    ctx->ItemInput(kAiInputRef);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
    ctx->KeyPress(ImGuiKey_Delete);
    return YieldUntil(ctx, [&] { return g_ui.assistantInputBuf == then; }, 60);
}

// A waiting message that does not fit back into the box is kept beside it, and nothing is cut.
void RegisterQueueHeldWhenBoxIsFull(ImGuiTestEngine* engine) {
    ImGuiTest* full = IM_REGISTER_TEST(engine, "AiComposer", "QueuedMessage_FullBoxKeepsItUntilThereIsRoom");
    full->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(QueueSecondMessage(ctx, c));
        const std::string big(kBoxBytes - 3, 'x');
        smatchet::ai::AiComposerSetText(g_ui, big);
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Escape); // stops the reply
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.assistantInFlight; }, 600));
        ctx->Yield(4);
        IM_CHECK(AiComposerStateForTest().QueueHeld);
        IM_CHECK_STR_EQ(AiComposerStateForTest().Queued.c_str(), "second");
        IM_CHECK(g_ui.assistantInputBuf == big);
        IM_CHECK_EQ(c.Turns(), 1);
        IM_CHECK(EmptyBoxAndWaitFor(ctx, "second"));
        IM_CHECK(!AiComposerStateForTest().QueueHeld);
        IM_CHECK(AiComposerStateForTest().Queued.empty());
        IM_CHECK_EQ(c.Turns(), 1);
    };

    ImGuiTest* draft = IM_REGISTER_TEST(engine, "AiComposer", "RestoredDraft_LongerThanTheBoxIsKeptWhole");
    draft->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const std::string text = std::string(kBoxBytes, 'a') + "the end of it";
        smatchet::ai::AiComposerRestoreDraft(g_ui, text);
        const std::string start = g_ui.assistantInputBuf;
        IM_CHECK_EQ(start.size(), kBoxBytes);
        smatchet::ai::AiComposerSetText(g_ui, start); // the panel copies it into the box when it first opens
        ctx->Yield(4);
        IM_CHECK(AiComposerStateForTest().QueueHeld);
        IM_CHECK_STR_EQ(AiComposerStateForTest().Queued.c_str(), "the end of it");
        smatchet::drafts::DraftEntry stored;
        IM_CHECK(smatchet::drafts::Get("assistant", std::string(), stored));
        IM_CHECK(stored.Text == text); // in the order it was written
        IM_CHECK(EmptyBoxAndWaitFor(ctx, "the end of it"));
        IM_CHECK(!AiComposerStateForTest().QueueHeld);
        IM_CHECK_EQ(c.Turns(), 0);
    };

    ImGuiTest* rest = IM_REGISTER_TEST(engine, "AiComposer", "HeldText_LongerThanTheBoxComesBackInParts");
    rest->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const std::string head(kBoxBytes, 'a');
        const std::string next(kBoxBytes, 'b');
        smatchet::ai::AiComposerRestoreDraft(g_ui, head + next + "last");
        smatchet::ai::AiComposerSetText(g_ui, head);
        ctx->Yield(4);
        IM_CHECK(AiComposerStateForTest().QueueHeld);
        IM_CHECK(EmptyBoxAndWaitFor(ctx, next));
        IM_CHECK(AiComposerStateForTest().QueueHeld);
        IM_CHECK_STR_EQ(AiComposerStateForTest().Queued.c_str(), "last");
        IM_CHECK(EmptyBoxAndWaitFor(ctx, "last"));
        IM_CHECK(!AiComposerStateForTest().QueueHeld);
    };

    ImGuiTest* discard = IM_REGISTER_TEST(engine, "AiComposer", "HeldMessage_CancelDropsItAndUndoBringsItBack");
    discard->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const std::string head(kBoxBytes, 'a');
        smatchet::ai::AiComposerRestoreDraft(g_ui, head + "the end of it");
        smatchet::ai::AiComposerSetText(g_ui, head);
        ctx->Yield(4);
        IM_CHECK(AiComposerStateForTest().QueueHeld);
        const auto storedText = [] {
            smatchet::drafts::DraftEntry stored;
            return smatchet::drafts::Get("assistant", std::string(), stored) ? stored.Text : std::string();
        };
        ctx->ItemClick(kQueueCancelRef);
        ctx->Yield(2);
        IM_CHECK(AiComposerStateForTest().Queued.empty());
        IM_CHECK(!AiComposerStateForTest().QueueHeld);
        IM_CHECK(g_ui.assistantInputBuf == head);
        IM_CHECK(storedText() == head);
        IM_CHECK(SmatchetToastManager::Instance().UndoNewest());
        ctx->Yield(2);
        IM_CHECK(AiComposerStateForTest().QueueHeld);
        IM_CHECK_STR_EQ(AiComposerStateForTest().Queued.c_str(), "the end of it");
        IM_CHECK(storedText() == head + "the end of it");
        IM_CHECK_EQ(c.Turns(), 0);
    };

    ImGuiTest* undoLater = IM_REGISTER_TEST(engine, "AiComposer", "HeldMessage_UndoKeepsAMessageThatWaitsByThen");
    undoLater->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const std::string head(kBoxBytes, 'a');
        const auto discardTheEnd = [&]() {
            smatchet::ai::AiComposerRestoreDraft(g_ui, head + "the end of it");
            smatchet::ai::AiComposerSetText(g_ui, head);
            ctx->Yield(4);
            ctx->ItemClick(kQueueCancelRef);
            ctx->Yield(2);
            return AiComposerStateForTest().Queued.empty() && EmptyBoxAndWaitFor(ctx, "");
        };
        IM_CHECK(discardTheEnd());
        ctx->KeyChars("hello"); // no longer the text that the discarded one continued
        ctx->Yield(2);
        IM_CHECK(SmatchetToastManager::Instance().UndoNewest());
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.assistantInputBuf == "the end of it\nhello"; }, 60));
        IM_CHECK(!AiComposerStateForTest().QueueHeld); // it fits by now
        smatchet::drafts::DraftEntry stored;
        IM_CHECK(smatchet::drafts::Get("assistant", std::string(), stored));
        IM_CHECK_STR_EQ(stored.Text.c_str(), "the end of it\nhello"); // a line of its own, not glued to the new text

        IM_CHECK(discardTheEnd());
        IM_CHECK(QueueSecondMessage(ctx, c));
        IM_CHECK(SmatchetToastManager::Instance().UndoNewest());
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.assistantInputBuf == "the end of it\nsecond"; }, 60));
        IM_CHECK(FinishReply(ctx));
        ctx->Yield(10);
        IM_CHECK_EQ(c.Turns(), 1); // the user takes over: neither is sent
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "the end of it\nsecond");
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

float BoxHeight(ImGuiTestContext* ctx) { return ctx->ItemInfo(kAiInputRef).RectFull.GetHeight(); }

/// Where the box ends. It stays put while the panel reserves just what the rows above the box and the box take.
float BoxBottom(ImGuiTestContext* ctx) { return ctx->ItemInfo(kAiInputRef).RectFull.Max.y; }

/// Text of `lines` lines in the message box.
void PutLinesInBox(ImGuiTestContext* ctx, int lines) {
    smatchet::ai::AiComposerSetText(g_ui, std::string(static_cast<std::size_t>(lines - 1), '\n') + "end");
    ctx->Yield(3);
}

// The box is 4 lines tall while its text takes no more.
void RegisterShortTextKeepsTheBoxSmall(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "ShortText_BoxIsFourLinesTall");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK_LT(std::fabs(BoxHeight(ctx) - ImGui::GetFontSize() * 4.0f), 1.0f);
        PutLinesInBox(ctx, 3);
        IM_CHECK_LT(std::fabs(BoxHeight(ctx) - ImGui::GetFontSize() * 4.0f), 1.0f);
    };
}

// The box grows with its text up to 10 lines and shrinks again.
void RegisterBoxGrowsWithItsText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "LongText_BoxGrowsToTenLines");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const float line = ImGui::GetFontSize();
        const float padding = ImGui::GetStyle().FramePadding.y * 2.0f;
        IM_CHECK(TypeIntoMessageBox(ctx, "one"));
        for (int i = 0; i < 6; ++i) {
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        }
        ctx->Yield(3);
        IM_CHECK_LT(std::fabs(BoxHeight(ctx) - (line * 7.0f + padding)), 1.0f);
        PutLinesInBox(ctx, 1);
        const float bottom = BoxBottom(ctx);
        PutLinesInBox(ctx, 40);
        IM_CHECK_LT(std::fabs(BoxHeight(ctx) - (line * 10.0f + padding)), 1.0f);
        IM_CHECK_LT(std::fabs(BoxBottom(ctx) - bottom), 1.0f);
        IM_CHECK(ClearMessageBox(ctx));
        ctx->Yield(3);
        IM_CHECK_LT(std::fabs(BoxHeight(ctx) - line * 4.0f), 1.0f);
    };

    // In a short panel the box takes nothing that the buttons below it need.
    ImGuiTest* shortPanel = IM_REGISTER_TEST(engine, "AiComposer", "LongText_ShortPanelKeepsItsButtons");
    shortPanel->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const ImGuiWindow* panel = ImGui::FindWindowByName("Smatchet Assistant");
        IM_CHECK(panel != nullptr);
        for (const float height : {360.0f, 420.0f, 500.0f}) {
            ctx->WindowResize("//Smatchet Assistant", ImVec2(520.0f, height));
            PutLinesInBox(ctx, 1);
            IM_CHECK_EQ(panel->Size.y, height);
            const float scrollBefore = panel->ScrollMax.y;
            PutLinesInBox(ctx, 40);
            IM_CHECK_LE(panel->ScrollMax.y, scrollBefore);
        }
    };

    // The same with pinned messages above the conversation and a long error below it.
    ImGuiTest* strips = IM_REGISTER_TEST(engine, "AiComposer", "LongText_PinsAndErrorKeepTheButtons");
    strips->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const ImGuiWindow* panel = ImGui::FindWindowByName("Smatchet Assistant");
        IM_CHECK(panel != nullptr);
        AiMessage pinned;
        pinned.Role = "user";
        pinned.Content = "pinned";
        pinned.Pinned = true;
        g_ui.assistantHistory.assign(4, pinned);
        g_ui.assistantHistoryRowIds.assign(4, -1);
        g_ui.assistantLastError = "one\ntwo\nthree\nfour\nfive";
        for (float height = 520.0f; height <= 660.0f; height += 20.0f) {
            ctx->WindowResize("//Smatchet Assistant", ImVec2(520.0f, height));
            PutLinesInBox(ctx, 1);
            const float scrollBefore = panel->ScrollMax.y;
            PutLinesInBox(ctx, 40);
            IM_CHECK_LE(panel->ScrollMax.y, scrollBefore);
        }
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
    };
}

// How full the box is shows only when it is nearly full.
void RegisterSizeShownWhenNearlyFull(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "NearlyFullBox_ShowsItsSize");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const auto put = [ctx](std::size_t bytes) {
            smatchet::ai::AiComposerSetText(g_ui, std::string(bytes, 'x'));
            ctx->Yield(3);
            return AiComposerStateForTest().SizeShown;
        };
        IM_CHECK(!put(6 * 1024));
        const float bottom = BoxBottom(ctx);
        IM_CHECK(put(7 * 1024));
        IM_CHECK_LT(std::fabs(BoxBottom(ctx) - bottom), 1.0f); // its row is drawn, not only reserved
        IM_CHECK(!put(10));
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

    ImGuiTest* clear = IM_REGISTER_TEST(engine, "AiComposer", "SlashClear_ClearsAtOnceWithUndo");
    clear->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        IM_CHECK(TypeIntoMessageBox(ctx, "/cl"));
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.assistantHistory.empty(); }));
        IM_CHECK_EQ(GImGui->OpenPopupStack.Size, 0); // nothing is asked
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "");
        ctx->KeyChars("n"); // the caret is back in the box
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.assistantInputBuf == "n"; }, 30));
        IM_CHECK(SmatchetToastManager::Instance().UndoNewest());
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.assistantHistory.size() == 2; }, 30));
        IM_CHECK_EQ(c.Turns(), 0);
    };

    ImGuiTest* busy = IM_REGISTER_TEST(engine, "AiComposer", "SlashClear_DuringAReplyOnlySaysWhyNot");
    busy->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(c.SendAndHold("first"));
        const std::size_t turnsShown = g_ui.assistantHistory.size();
        IM_CHECK(TypeIntoMessageBox(ctx, "/clear"));
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(AiComposerStateForTest().ClearBusyShown);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "/clear");
        IM_CHECK(AiComposerStateForTest().Queued.empty());
        IM_CHECK_EQ(g_ui.assistantHistory.size(), turnsShown);
        IM_CHECK(FinishReply(ctx));
        ctx->Yield(2);
        IM_CHECK(!AiComposerStateForTest().ClearBusyShown);
        IM_CHECK_EQ(c.Turns(), 1);
    };

    ImGuiTest* mouse = IM_REGISTER_TEST(engine, "AiComposer", "SlashList_ClickPicksTheRow");
    mouse->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(TypeIntoMessageBox(ctx, "/"));
        ctx->Yield(3);
        IM_CHECK_EQ(AiComposerStateForTest().SlashRows, 2);
        const ImGuiWindow* list = nullptr;
        for (const ImGuiWindow* w : GImGui->Windows) {
            if (w->Active && std::string(w->Name).find("##AiSlashList") != std::string::npos) {
                list = w;
            }
        }
        IM_CHECK(list != nullptr);
        // A row's label starts with "/", which a test reference reads as a path: the second row by its place.
        const ImVec2 row(list->Pos.x + 30.0f,
                         list->Pos.y + list->WindowPadding.y + ImGui::GetTextLineHeightWithSpacing() * 1.5f);
        ctx->MouseMoveToPos(row);
        ctx->MouseClick(0);
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.assistantInputBuf == "/model "; }, 60));
        ctx->Yield(3);
        ctx->KeyChars("def"); // the click left the caret in the box
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "/model def");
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
        const bool cleared = YieldUntil(ctx, [] { return g_ui.assistantHistory.empty(); });
        IM_CHECK_EQ(c.Turns(), 0); // not sent as a message
        IM_CHECK(cleared);
        SmatchetToastManager::Instance().DismissAllLive();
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
        IM_CHECK_EQ(static_cast<int>(g_ui.assistantHistory.size()), 2); // and nothing cleared
        IM_CHECK_EQ(c.Turns(), 0);
    };
}

// Stores one more turn and waits for it. The worker keeps its order, so whatever was asked of it before is done then.
// Returns how many turns are stored, or -1 when this start has no store to write to.
int StoredTurnsAfterOneMore(ImGuiTestContext* ctx, const AppController& app, const char* text) {
    AiMessage msg;
    msg.Role = "user";
    msg.Content = text;
    smatchet::ai::chat_persist::EnqueueAppendAndTrim(msg, /*messageIndex=*/1000, /*maxRowsCfg=*/500);
    std::vector<AiMessage> stored;
    const bool landed = YieldUntil(
        ctx,
        [&] {
            std::vector<std::int64_t> ids;
            app.LoadAiChatMessages(500, stored, ids);
            return !stored.empty() && stored.back().Content == text;
        },
        300);
    return landed ? static_cast<int>(stored.size()) : -1;
}

// Clear asks nothing, so it must not delete stored messages that Undo could not bring back: while they still load, and
// after a read that failed.
void RegisterClearKeepsUnreadHistory(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "Clear_KeepsStoredMessagesItCouldNotShow");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        QueuePersistedChatPurge();
        const int first = StoredTurnsAfterOneMore(ctx, *app, "stored one");
        if (first < 0) {
            ctx->LogInfo("SKIP: no writable chat store in this start");
            return;
        }
        const std::string clearRef =
            SmatchetAreFaIconsLoaded() ? std::string("**/") + ICON_FA_TRASH : std::string("**/Clear");

        g_ui.assistantHistoryHydrated = false; // still loading
        ctx->Yield(2);
        ctx->SetRef("Smatchet Assistant");
        const bool offered = (ctx->ItemInfo(clearRef.c_str()).ItemFlags & ImGuiItemFlags_Disabled) == 0;
        ctx->ItemClick(clearRef.c_str());
        const bool typed = TypeIntoMessageBox(ctx, "/clear");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        const bool said = AiComposerStateForTest().ClearBusyShown;
        const std::string kept = g_ui.assistantInputBuf;
        g_ui.assistantHistoryHydrated = true;
        ctx->Yield(2);
        const bool saidAfter = AiComposerStateForTest().ClearBusyShown;
        const int second = StoredTurnsAfterOneMore(ctx, *app, "stored two");

        g_ui.assistantHistoryLoadFailed = true;
        ctx->SetRef("Smatchet Assistant");
        ctx->ItemClick(clearRef.c_str()); // nothing shown
        const std::size_t undoable = SmatchetToastManager::Instance().LiveUndoableCount();
        const int third = StoredTurnsAfterOneMore(ctx, *app, "stored three");
        SmatchetToastManager::Instance().DismissAllLive();
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        ctx->Yield(2);
        const bool cleared = ClickClearChat(ctx, "Smatchet Assistant"); // with new turns on screen
        SmatchetToastManager::Instance().DismissAllLive();              // the undo is over
        const int fourth = StoredTurnsAfterOneMore(ctx, *app, "stored four");
        g_ui.assistantHistoryLoadFailed = false;

        IM_CHECK_EQ(first, 1);
        IM_CHECK(!offered);
        IM_CHECK(typed);
        IM_CHECK(said);
        IM_CHECK_STR_EQ(kept.c_str(), "/clear");
        IM_CHECK(!saidAfter);
        IM_CHECK_EQ(second, 2);
        IM_CHECK_EQ(static_cast<int>(undoable), 0);
        IM_CHECK_EQ(third, 3);
        IM_CHECK(cleared);
        IM_CHECK_EQ(fourth, 4);
    };
}

// Renames a column of the stored messages over a connection of its own, on a worker. Throws when that fails.
void RenameChatColumn(const std::string& path, const std::string& from, const std::string& to) {
    std::async(std::launch::async, [&] {
        /* PILLAR2_WORKER_ONLY */ // est-latency: 5ms
        SQLite::Database db(path, SQLite::OPEN_READWRITE, /*aBusyTimeoutMs=*/5000);
        db.exec("ALTER TABLE ai_chat_messages RENAME COLUMN " + from + " TO " + to);
    }).get();
}

// Makes the stored messages unreadable for as long as it lives: the read asks for a column that has another name, while
// a delete still works.
class UnreadableChatStore {
  public:
    explicit UnreadableChatStore(std::string path) : path_(std::move(path)) {
        RenameChatColumn(path_, "pinned", "pinned_away");
    }
    UnreadableChatStore(const UnreadableChatStore&) = delete;
    UnreadableChatStore& operator=(const UnreadableChatStore&) = delete;
    ~UnreadableChatStore() {
        try {
            RenameChatColumn(path_, "pinned_away", "pinned");
        } catch (const std::exception& ex) {
            LOG_ERROR("UnreadableChatStore: %s", ex.what()); // the checks that follow fail on it
        }
    }

  private:
    std::string path_;
};

// "Retry opening" in Preferences after a start without the file, and the read of the messages that follows it.
bool ReopenChatStore(ImGuiTestContext* ctx, AppController& app) {
    g_ui.assistantHistory.clear();
    g_ui.assistantHistoryRowIds.clear();
    smatchet::persistence::LocalCacheStatus sessionOnly = app.GetLocalCacheStatus();
    sessionOnly.State = smatchet::persistence::LocalCacheState::SessionOnly;
    app.SetLocalCacheStatusForTest(sessionOnly);
    if (!app.StartReopenLocalCache().has_value()) {
        return false;
    }
    g_ui.assistantHistoryHydrated = false;
    return YieldUntil(ctx, [&] { return !app.IsLocalCacheOpening() && g_ui.assistantHistoryHydrated; }, 900);
}

// The panel's own read fails: Clear leaves the stored messages alone. Once a later read brings them, Clear deletes
// them.
void RegisterClearAfterAFailedRead(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "Clear_AfterAFailedReadKeepsTheStoredMessages");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const auto opened = [&] { return !app->IsLocalCacheOpening(); };
        if (app == nullptr || !YieldUntil(ctx, opened, 900) ||
            app->GetLocalCacheStatus().State != smatchet::persistence::LocalCacheState::Ready) {
            ctx->LogInfo("SKIP: no local cache file in this start");
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        const smatchet::persistence::LocalCacheStatus before = app->GetLocalCacheStatus();
        QueuePersistedChatPurge();
        IM_CHECK_EQ(StoredTurnsAfterOneMore(ctx, *app, "saved earlier"), 1);

        {
            const UnreadableChatStore unreadable(before.Path);
            IM_CHECK_NO_RET(ReopenChatStore(ctx, *app));
            IM_CHECK_NO_RET(g_ui.assistantHistory.empty());
            IM_CHECK_NO_RET(ClickClearChat(ctx, "Smatchet Assistant")); // nothing shown: no undo to wait for
            SeedHistory(/*turnCount=*/1, /*pinFirst=*/false);
            ctx->Yield(2);
            IM_CHECK_NO_RET(ClickClearChat(ctx, "Smatchet Assistant"));
            SmatchetToastManager::Instance().DismissAllLive(); // the undo is over
        }
        IM_CHECK_EQ_NO_RET(StoredTurnsAfterOneMore(ctx, *app, "after the clear"), 2);

        IM_CHECK_NO_RET(ReopenChatStore(ctx, *app));
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_ui.assistantHistory.size()), 2);
        IM_CHECK_NO_RET(ClickClearChat(ctx, "Smatchet Assistant"));
        SmatchetToastManager::Instance().DismissAllLive();
        IM_CHECK_EQ_NO_RET(StoredTurnsAfterOneMore(ctx, *app, "after the read"), 1);

        if (app->GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::SessionOnly) {
            app->SetLocalCacheStatusForTest(before); // it never opened: later tests need the file
        }
        QueuePersistedChatPurge();
        // An opened file starts a refresh; it must not run into the cases after this one.
        YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }, 600);
    };
}

// A clear in a session that could not open the chat file must not reach the file that "Retry opening" then opens: not
// when the undo runs out while it opens, and not after.
void RegisterClearSparesAFileOpenedLater(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "Clear_SparesTheFileThatOpensDuringTheUndo");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        const auto opened = [&] { return !app->IsLocalCacheOpening(); };
        if (app == nullptr || !YieldUntil(ctx, opened, 900) ||
            app->GetLocalCacheStatus().State != smatchet::persistence::LocalCacheState::Ready) {
            ctx->LogInfo("SKIP: no local cache file in this start");
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        QueuePersistedChatPurge();
        int expected = StoredTurnsAfterOneMore(ctx, *app, "in the file");
        IM_CHECK_EQ(expected, 1);
        const smatchet::persistence::LocalCacheStatus before = app->GetLocalCacheStatus();
        for (const bool settleWhileOpening : {true, false}) {
            smatchet::persistence::LocalCacheStatus sessionOnly = before;
            sessionOnly.State = smatchet::persistence::LocalCacheState::SessionOnly;
            app->SetLocalCacheStatusForTest(sessionOnly);
            SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
            ctx->Yield(2);
            IM_CHECK_NO_RET(ClickClearChat(ctx, "Smatchet Assistant"));
            IM_CHECK_NO_RET(app->StartReopenLocalCache().has_value()); // "Retry opening"
            const bool opening = app->IsLocalCacheOpening();
            if (settleWhileOpening) {
                IM_CHECK_NO_RET(opening);
                SmatchetToastManager::Instance().DismissAllLive(); // the undo is over
            }
            IM_CHECK_NO_RET(YieldUntil(ctx, opened, 900));
            SmatchetToastManager::Instance().DismissAllLive();
            const int stored = StoredTurnsAfterOneMore(ctx, *app, settleWhileOpening ? "after one" : "after two");
            ++expected;
            IM_CHECK_EQ_NO_RET(stored, expected);
            IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.assistantHistoryHydrated; }, 300)); // read again
        }
        if (app->GetLocalCacheStatus().State == smatchet::persistence::LocalCacheState::SessionOnly) {
            app->SetLocalCacheStatusForTest(before); // it never opened: later tests need the file
        }
        // An opened file starts a refresh; it must not run into the cases after this one.
        YieldUntil(ctx, [&] { return !app->IsSyncPendingOrActive(); }, 600);
    };
}

bool g_replyAfterClear = false; // latched by the test: a reply starts on the frame after /clear emptied the box

// A reply that starts between /clear and the frame that acts on it keeps the conversation.
void RegisterClearMeetsANewReply(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "SlashClear_AReplyThatStartsFirstKeepsTheTurns");
    t->GuiFunc = [](ImGuiTestContext*) {
        if (g_replyAfterClear && g_ui.assistantInputBuf.empty()) {
            g_replyAfterClear = false;
            g_ui.assistantInFlight = true; // before the panel is drawn, as a turn started by a command would
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        IM_CHECK(TypeIntoMessageBox(ctx, "/clear"));
        g_replyAfterClear = true;
        ctx->KeyPress(ImGuiKey_Enter);
        const bool started = YieldUntil(ctx, [] { return g_ui.assistantInFlight; }, 30);
        ctx->Yield(2);
        const bool said = AiComposerStateForTest().ClearBusyShown;
        const std::size_t turns = g_ui.assistantHistory.size();
        g_replyAfterClear = false;
        g_ui.assistantInFlight = false;
        IM_CHECK(started);
        IM_CHECK(said);
        IM_CHECK_EQ(static_cast<int>(turns), 2);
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
// and lands in its box, unsent. While a dialog is open, opening the Assistant would
// close the dialog and what is in it: the text goes in the box, the panel stays
// closed, and a notice says where the text is.
void RegisterDictationWithPanelClosed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictationWithPanelClosed_OpensItUnlessADialogIsOpen");
    static bool s_openDialog;
    s_openDialog = false;
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) {
        if (s_openDialog) {
            s_openDialog = false;
            ImGui::OpenPopup("SmatchetTest::DictationDialog");
        }
        if (ImGui::BeginPopupModal("SmatchetTest::DictationDialog")) {
            ImGui::TextUnformatted("a dialog");
            ImGui::EndPopup();
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
        IM_CHECK(TypeIntoMessageBox(ctx, "typed"));
        DropCaret(ctx);
        g_ui.assistantPanelOpen = false;
        s_openDialog = true;
        ctx->Yield(3);
        const int popups = ImGui::GetCurrentContext()->OpenPopupStack.Size;
        IM_CHECK_EQ(popups, 1);
        SmatchetLocalizedImGui::InsertDictatedText("in a dialog");
        ctx->Yield(6);
        IM_CHECK_EQ_NO_RET(ImGui::GetCurrentContext()->OpenPopupStack.Size, popups);
        IM_CHECK_NO_RET(!g_ui.assistantPanelOpen);
        IM_CHECK_STR_EQ_NO_RET(g_ui.assistantInputBuf.c_str(), "typed in a dialog");
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().HasLive(
            SmatchetLocalization::T("ai.dictation_kept.title", "Dictated text kept"),
            SmatchetLocalization::T("ai.dictation_kept.body",
                                    "No field took the dictated text. It is in the Assistant's message box.")));
        ctx->PopupCloseAll();
        SmatchetToastManager::Instance().DismissAllLive();
        ctx->Yield(2);

        MockSpeech speech("keep this.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(SpeechLanded(ctx));
        IM_CHECK(YieldUntil(ctx, [] { return WindowIsLive("Smatchet Assistant"); }));
        ctx->Yield(4);
        IM_CHECK(g_ui.assistantPanelOpen);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "typed in a dialog keep this.");
        IM_CHECK(!AiComposerStateForTest().AutoSendWaiting);
        IM_CHECK_EQ(c.Turns(), 0);
    };
}

struct VanishingField {
    bool draw = false;
    char text[64] = {};
};
VanishingField g_vanishing;

// A field whose window goes away while it has the caret takes no text dictated later: the user could not see it.
void RegisterDictationAfterAFieldVanished(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictationAfterAFieldVanished_OpensTheAssistant");
    t->GuiFunc = [](ImGuiTestContext*) {
        if (!g_vanishing.draw) {
            return;
        }
        ImGui::SetNextWindowSize(ImVec2(320, 90), ImGuiCond_Appearing);
        if (ImGui::Begin("SmatchetTest::VanishingField", nullptr,
                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
            SmatchetLocalizedImGui::InputText("##Field", g_vanishing.text, sizeof(g_vanishing.text));
        }
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
        g_ui.assistantPanelOpen = false;
        g_vanishing = VanishingField{};
        g_vanishing.draw = true;
        ctx->Yield(2);
        ctx->ItemInput("//SmatchetTest::VanishingField/##Field");
        ctx->KeyChars("typed");
        ctx->Yield();
        {
            // On screen it is the target. Its text is not checked: this probe is drawn before the app asks ImGui to
            // reload the field, while the app's own fields are drawn after that.
            const MockSpeech speech(" here");
            PressDictationKey();
            ReleaseDictationKey();
            const bool landed = SpeechLanded(ctx);
            ctx->Yield(2);
            IM_CHECK(landed);
            IM_CHECK(!g_ui.assistantPanelOpen);
        }
        // The field keeps the focus while the user holds something that is no text field, as a title bar or a button.
        ImGui::ClearActiveID();
        ctx->Yield(2);
        ImGui::SetActiveID(ImHashStr("SmatchetTest::Held"), ImGui::GetCurrentContext()->NavWindow);
        SmatchetLocalizedImGui::InsertDictatedText(" held");
        ImGui::ClearActiveID();
        ctx->Yield(4);
        IM_CHECK(std::string(g_vanishing.text).find(" held") != std::string::npos);
        IM_CHECK(!g_ui.assistantPanelOpen);
        ctx->ItemInput("//SmatchetTest::VanishingField/##Field");
        ctx->Yield();
        g_vanishing.draw = false; // with the caret in it
        ctx->Yield(2);
        const std::string left = g_vanishing.text;
        const MockSpeech speech("keep this.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(SpeechLanded(ctx));
        IM_CHECK(YieldUntil(ctx, [] { return WindowIsLive("Smatchet Assistant"); }));
        ctx->Yield(4);
        IM_CHECK_STR_EQ(g_vanishing.text, left.c_str());
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "keep this.");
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

// While the user holds something that is no text field, dictated text still goes into the message box, but is not sent:
// the box can be out of sight.
void RegisterHeldItemStopsAutoSend(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictatedSentenceWhileAnItemIsHeld_IsNotSent");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        for (const bool held : {true, false}) {
            ctx->ItemInput(kAiInputRef);
            ctx->Yield(2);
            ImGui::ClearActiveID();
            ctx->Yield(2);
            if (held) {
                ImGui::SetActiveID(ImHashStr("SmatchetTest::Held"), ImGui::GetCurrentContext()->NavWindow);
            }
            SmatchetLocalizedImGui::InsertDictatedText("Hello.");
            ImGui::ClearActiveID();
            const bool sends = g_dictationRouter.SendIfDictationEndedTheMessage("Hello.", true);
            IM_CHECK_EQ(sends, !held); // with nothing held it is sent, so the box was the target
            ctx->Yield(2);
            IM_CHECK(g_ui.assistantInputBuf.find("Hello.") != std::string::npos);
        }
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

// While another program has the keyboard the user cannot see the wait or stop it: it stands still.
void RegisterAutoSendWaitsForTheWindow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictatedSentence_WaitsWhileAnotherProgramIsInFront");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
        ctx->ItemInput(kAiInputRef);
        // The window of a spawned run is hidden, so the real answer is what this case needs. A window someone
        // clicked on has the keyboard: then the answer is set.
        const bool realFocus = SmatchetActiveUiTestAppController()->IsWindowFocused();
        smatchet::ai::AiComposerSetFocusForTest(realFocus ? smatchet::ai::AiComposerFocusForTest::Unfocused
                                                          : smatchet::ai::AiComposerFocusForTest::Real);
        MockSpeech speech("Send me later.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(YieldUntil(ctx, [] { return AiComposerStateForTest().AutoSendWaiting; }, 2000));
        IM_CHECK(!YieldForSeconds(ctx, 2.5, [&] { return c.Turns() != 0; }));
        IM_CHECK(AiComposerStateForTest().AutoSendWaiting);
        smatchet::ai::AiComposerSetFocusForTest(smatchet::ai::AiComposerFocusForTest::Focused);
        const double back = ImGui::GetTime();
        IM_CHECK(YieldForSeconds(ctx, 6.0, [&] { return c.Turns() == 1; }));
        IM_CHECK_GE(ImGui::GetTime() - back, 1.4); // the full wait, now that it can be seen
    };
}

// One long frame (the program hung) shows no wait, so it does not count as one.
void RegisterAutoSendAfterAHang(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictatedSentence_AHangDoesNotUseUpTheWait");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
        ctx->ItemInput(kAiInputRef);
        MockSpeech speech("After the hang.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(YieldUntil(ctx, [] { return AiComposerStateForTest().AutoSendWaiting; }, 2000));
        const double before = ImGui::GetTime();
        std::this_thread::sleep_for(std::chrono::milliseconds(2000));
        ctx->Yield(3);
        ctx->LogInfo("UI time that the hang took: %.2f s", ImGui::GetTime() - before);
        IM_CHECK(AiComposerStateForTest().AutoSendWaiting);
        IM_CHECK_EQ(c.Turns(), 0);
        IM_CHECK(YieldForSeconds(ctx, 6.0, [&] { return c.Turns() == 1; }));
    };
}

bool ReplyComingAndBoxReady(ImGuiTestContext* ctx, ComposerCase& c);

// The wait can end while a reply is coming in: the sentence then waits for that reply, and still for the user.
void RegisterAutoQueuedWaitsForTheWindow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "DictatedSentence_QueuedWaitsWhileAnotherProgramIsInFront");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(ReplyComingAndBoxReady(ctx, c));
        MockSpeech speech("And then this.");
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(YieldForSeconds(ctx, 6.0, [] { return AiComposerStateForTest().Queued == "And then this."; }));
        smatchet::ai::AiComposerSetFocusForTest(smatchet::ai::AiComposerFocusForTest::Unfocused);
        IM_CHECK(FinishReply(ctx));
        IM_CHECK(!YieldForSeconds(ctx, 1.0, [&] { return c.Turns() != 1; }));
        IM_CHECK_STR_EQ(AiComposerStateForTest().Queued.c_str(), "And then this.");
        smatchet::ai::AiComposerSetFocusForTest(smatchet::ai::AiComposerFocusForTest::Focused);
        IM_CHECK(YieldUntil(ctx, [&] { return c.Turns() == 2; }, 600));
        IM_CHECK_STR_EQ(StubLastPrompt().c_str(), "And then this.");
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

bool g_askOverTheBox = false; // latched by the test: DrawCoveringDialog opens its dialog on the next frame

// A dialog over the message box, standing in for any that can come up while a dictated message waits.
void DrawCoveringDialog(ImGuiTestContext* /*ctx*/) {
    const char* const kId = "Covering dialog##AiComposerTest";
    if (g_askOverTheBox) {
        g_askOverTheBox = false;
        ImGui::OpenPopup(kId);
    }
    if (ImGui::BeginPopupModal(kId, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (ImGui::Button("Close it")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// Speaks "Hold on." into the empty message box and waits until the message is about to be sent by itself.
bool StartAutoSendWait(ImGuiTestContext* ctx) {
    SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/false);
    ctx->ItemInput(kAiInputRef);
    MockSpeech speech("Hold on.");
    PressDictationKey();
    ReleaseDictationKey();
    return YieldUntil(ctx, [] { return AiComposerStateForTest().AutoSendWaiting; }, 2000);
}

// While a dialog covers the box, neither Esc nor the wait's Cancel can be reached: the wait stands still.
void RegisterDialogHoldsAutoSend(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "OpenDialog_HoldsTheAutoSendWait");
    t->GuiFunc = DrawCoveringDialog;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        IM_CHECK(StartAutoSendWait(ctx));
        g_askOverTheBox = true;
        IM_CHECK(YieldUntil(ctx, [] { return WindowIsLive("Covering dialog##AiComposerTest"); }));
        const bool sent = YieldForSeconds(ctx, 2.5, [&] { return c.Turns() != 0; });
        const bool waiting = AiComposerStateForTest().AutoSendWaiting;
        ctx->SetRef("Covering dialog##AiComposerTest");
        ctx->ItemClick("Close it");
        ctx->SetRef("Smatchet Assistant");
        IM_CHECK(!sent);
        IM_CHECK(waiting);
        IM_CHECK(YieldForSeconds(ctx, 6.0, [&] { return c.Turns() == 1; })); // and goes on afterwards
    };
}

// A message about to be sent would make the clear final with it. Clearing takes it back into the box, and coming back
// from another program does not start the wait again.
void RegisterClearStopsAutoSend(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiComposer", "Clear_StopsTheAutoSendWaitAndKeepsTheText");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        SeedHistory(/*turnCount=*/2, /*pinFirst=*/false);
        IM_CHECK(StartAutoSendWait(ctx));
        smatchet::ai::AiComposerSetFocusForTest(smatchet::ai::AiComposerFocusForTest::Unfocused);
        const bool cleared = ClickClearChat(ctx, "Smatchet Assistant");
        ctx->Yield(4);
        smatchet::ai::AiComposerSetFocusForTest(smatchet::ai::AiComposerFocusForTest::Focused);
        const bool sent = YieldForSeconds(ctx, 4.0, [&] { return c.Turns() != 0; });
        const bool undone = SmatchetToastManager::Instance().UndoNewest();
        IM_CHECK(cleared);
        IM_CHECK(!sent);
        IM_CHECK(!AiComposerStateForTest().AutoSendWaiting);
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "Hold on.");
        IM_CHECK(undone);
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.assistantHistory.size() == 2; }, 30));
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
        const auto kLimit = smatchet::whisper::feedback::DictationFailure::ClipLimit;
        const int notices = dictation_ui_test::NoticeCount(kLimit);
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
        IM_CHECK(YieldUntil(ctx, [&] { return dictation_ui_test::NoticeCount(kLimit) == notices + 1; }, 600));
    };

    // Nobody pressed a key to end that clip, so nobody may be there to stop the send.
    ImGuiTest* unsent = IM_REGISTER_TEST(engine, "AiComposer", "DictationTap_ClipEndedByTheLimitIsNotSent");
    unsent->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AssistantAvailable(ctx)) {
            return;
        }
        ComposerCase c(ctx);
        IM_CHECK(c.Ready());
        ctx->ItemInput(kAiInputRef);
        MockSpeech speech("Nobody ended this.");
        SaveDictationSettings(/*autoSend=*/true, /*tapToToggle=*/true, /*maxClipSec=*/1);
        PressDictationKey();
        ReleaseDictationKey();
        IM_CHECK(g_dictationRouter.IsRecordingLatched());
        IM_CHECK(YieldForSeconds(ctx, 15.0, [] { return g_ui.assistantInputBuf == "Nobody ended this."; }));
        IM_CHECK(
            !YieldForSeconds(ctx, 2.5, [&] { return AiComposerStateForTest().AutoSendWaiting || c.Turns() != 0; }));
        IM_CHECK_STR_EQ(g_ui.assistantInputBuf.c_str(), "Nobody ended this.");
    };
}

#endif // SMATCHET_WITH_WHISPER
} // namespace

extern "C" void SmatchetRegisterAiComposerTests(ImGuiTestEngine* engine) {
    RegisterQueueOneMessage(engine);
    RegisterQueueGivenBack(engine);
    RegisterQueueHeldWhenBoxIsFull(engine);
    RegisterPromptRecall(engine);
    RegisterArrowsInMultilineText(engine);
    RegisterShortTextKeepsTheBoxSmall(engine);
    RegisterBoxGrowsWithItsText(engine);
    RegisterSizeShownWhenNearlyFull(engine);
    RegisterSlashCommands(engine);
    RegisterClearKeepsUnreadHistory(engine);
    RegisterClearSparesAFileOpenedLater(engine);
    RegisterClearAfterAFailedRead(engine);
    RegisterClearMeetsANewReply(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterDictationWithPanelClosed(engine);
    RegisterDictationAfterAFieldVanished(engine);
    RegisterAutoSendWaits(engine);
    RegisterHeldItemStopsAutoSend(engine);
    RegisterAutoSendEsc(engine);
    RegisterAutoSendWaitsForTheWindow(engine);
    RegisterAutoSendAfterAHang(engine);
    RegisterAutoQueuedWaitsForTheWindow(engine);
    RegisterStopEndsAutoSend(engine);
    RegisterDialogHoldsAutoSend(engine);
    RegisterClearStopsAutoSend(engine);
    RegisterTapToToggle(engine);
    RegisterTapClipLimit(engine);
#endif
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_AI
