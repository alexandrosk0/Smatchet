// ai_assistant_model_change_strip.test.cpp — bucket-E coverage for a change of AI provider or model between two
// Assistant turns: the conversation stays, the strip says that its earlier messages are not sent to the new model
// (AiAssistantController::ContinueConversation). What is sent is covered in
// tests/Core/AiAssistantStreamHandoff.test.cpp.
//
// Oracle choice — STATE, not pixels. The canonical signal is the
// g_ui.assistantLastError string set by Submit, plus the
// kept history vector. We assert that state directly: it is deterministic and
// robust. We deliberately do NOT scrape the rendered strip text out of the ImGui
// DrawList — ImGui 1.92.8's ImDrawCmd carries no source text, so a pixel/draw
// oracle would be brittle and is the wrong tool here (same constraint the L3
// callstack-tooltip work hit).
//
// Determinism — we drive the controller's own worker thread, then advance the
// MainThreadDispatcher with Drain() (FIFO-until-budget) so the posted
// final-delta tasks land before we read g_ui. State transitions are observed via
// AiAssistantController::CurrentState(); the dispatcher post is consumed by an
// explicit Drain() rather than a fixed yield-count poll (no 240-yield flake).

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_AI)

#include "AiAssistantController.h"
#include "AiClientFactory.h"
#include "AiTypes.h"
#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "ConfigManager.h"
#include "IAiClient.h"
#include "MainThreadDispatcher.h"
#include "Ui/SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <memory>
#include <string>

namespace {

// Stub IAiClient — ack-streams a single non-empty token then a final delta, all
// synchronously on the worker thread (the IAiClient contract: SendStreaming
// blocks until done/cancelled). No cpr, no network. Injected for BOTH turns via
// AiClientFactory::SetTestOverride, so the provider enum the controller resolves
// (Anthropic, then DeepSeek) selects nothing real — every MakeAiClient returns
// this stub.
class ModelChangeStubAiClient : public IAiClient {
  public:
    std::string GetProviderName() const override { return "stub"; }
    std::string ProbeReachability(const AiClientConfig& /*cfg*/) override { return std::string(); }
    void SendStreaming(const AiClientConfig& /*cfg*/, const AiChatRequest& /*req*/, const DeltaCallback& onDelta,
                       const ErrorCallback& /*onError*/, const CancelToken& /*cancel*/) override {
        if (onDelta) {
            AiStreamDelta token;
            token.TokenChunk = "ack";
            token.IsFinal = false;
            onDelta(token);

            AiStreamDelta done;
            done.IsFinal = true;
            done.FinishReason = "stop";
            onDelta(done);
        }
    }
};

std::unique_ptr<IAiClient> MakeModelChangeStub(AiProvider /*provider*/) {
    return std::unique_ptr<IAiClient>(new ModelChangeStubAiClient());
}

// Chooses the provider as Preferences does: a turn uses the settings the panel shows.
// providerKind: 1 = Anthropic, 4 = DeepSeek (AiTypes.h AiProvider enum).
void ChooseProvider(int providerKind) {
    g_ui.cfg.AiProviderKind = providerKind;
    g_ui.cfg.AiBaseUrl.clear(); // an earlier test may have left an address that this provider refuses
    g_ui.cfg.AiDeepSeekBaseUrl.clear();
    g_ui.cfg.AiModelAnthropic = "claude-sonnet-4-6";
    g_ui.cfg.AiModelDeepSeek = "deepseek-chat";
    g_ui.cfg.AiAnthropicApiKey = "stub-key";
    g_ui.cfg.AiDeepSeekApiKey = "stub-key";
}

// Drive one turn through the controller's worker thread and settle the
// dispatcher. Returns once the worker has left InFlight and the dispatcher has
// drained the worker-posted tasks (the final-delta commit).
void DriveTurnAndSettle(ImGuiTestContext* ctx, AppController& app, AiAssistantController& ctrl,
                        const std::string& prompt) {
    // Mirror dispatchSend's UI-side turn-gen bump: the controller forwards this
    // value back through every dispatcher callback and the callbacks drop unless
    // g_ui.assistantTurnGen matches. Without the bump the final-delta commit
    // no-ops and history never repopulates.
    g_ui.assistantTurnGen += 1;
    const std::uint64_t turnGen = g_ui.assistantTurnGen;
    g_ui.assistantInFlight = true;

    const bool accepted =
        ctrl.Submit(turnGen, prompt, std::vector<AiContextBlock>(), std::string(), std::string(), true);
    IM_CHECK(accepted);

    // Deterministic settle: yield the engine frame loop (which advances the app,
    // including the per-frame dispatcher drain) until the worker reports a
    // terminal state AND the in-flight flag has been cleared by the drained
    // final-delta task. Bounded so a regression fails fast instead of hanging.
    // This is a post-condition wait, not a fixed yield count.
    const int kMaxSettleFrames = 600;
    bool settled = false;
    for (int i = 0; i < kMaxSettleFrames; ++i) {
        // Explicitly drain on the UI thread too — belt-and-braces in case the
        // engine frame's own drain timing races the worker post.
        app.mainThreadDispatcher.Drain();
        const AiAssistantController::State st = ctrl.CurrentState();
        const bool workerDone = (st != AiAssistantController::State::InFlight);
        if (workerDone && !g_ui.assistantInFlight) {
            settled = true;
            break;
        }
        ctx->Yield();
    }
    // Final drain to flush any task posted on the last observed frame.
    app.mainThreadDispatcher.Drain();
    IM_CHECK(settled);
}

void RegisterModelChangeKeepsHistory(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "AiAssistant", "AssistantModelChange_KeepsHistoryAndSetsStrip");

    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr");
            return;
        }
        if (!app->HasAiAssistantController()) {
            ctx->LogInfo("SKIP: AppController has no AiAssistantController in this build");
            return;
        }
        AiAssistantController& ctrl = app->GetAiAssistantController();

        // --- Arrange ------------------------------------------------------
        AiClientFactory::SetTestOverride(&MakeModelChangeStub);
        const TrackerConfig savedCfg = g_ui.cfg;

        // assistantHistoryHydrated stays false so the final-delta commit does
        // NOT enqueue SQLite persist ops (keeps the test off the cache layer).
        g_ui.assistantHistoryHydrated = false;

        // The controller remembers the last turn's model for the whole session, and a test that ran before this
        // one may have left any. A turn under DeepSeek makes the first one below a change.
        ChooseProvider(4 /* DeepSeek */);
        DriveTurnAndSettle(ctx, *app, ctrl, "warm-up turn under deepseek");

        // Reset the assistant session to a known baseline, then seed one stub
        // assistant message so there is prior history for the model change to
        // keep.
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantStreamBuf.clear();
        g_ui.assistantLastError.clear();
        g_ui.assistantInFlight = false;
        AiMessage seeded;
        seeded.Role = "assistant";
        seeded.Content = "seeded-prior-turn";
        g_ui.assistantHistory.push_back(seeded);
        g_ui.assistantHistoryRowIds.push_back(-1);
        IM_CHECK_EQ(static_cast<int>(g_ui.assistantHistory.size()), 1);

        // --- Turn 1: Anthropic --------------------------------------------
        ChooseProvider(1 /* Anthropic */);
        DriveTurnAndSettle(ctx, *app, ctrl, "first turn under anthropic");

        // The seeded message was never sent to this provider, and the strip says so.
        IM_CHECK_STR_EQ(g_ui.assistantLastError.c_str(), smatchet::ai::pure::kEarlierTurnsNotSentNotice);
        IM_CHECK_EQ(static_cast<int>(g_ui.assistantHistory.size()), 2);
        IM_CHECK_STR_EQ(g_ui.assistantHistory[0].Content.c_str(), "seeded-prior-turn");

        // --- Turn 2: DeepSeek (model changed) -----------------------------
        g_ui.assistantLastError.clear();
        ChooseProvider(4 /* DeepSeek */);
        DriveTurnAndSettle(ctx, *app, ctrl, "second turn under deepseek");

        IM_CHECK_STR_EQ(g_ui.assistantLastError.c_str(), smatchet::ai::pure::kEarlierTurnsNotSentNotice);
        IM_CHECK_EQ(static_cast<int>(g_ui.assistantHistory.size()), 3);
        IM_CHECK_STR_EQ(g_ui.assistantHistory[0].Content.c_str(), "seeded-prior-turn");
        IM_CHECK_STR_EQ(g_ui.assistantHistory[2].Content.c_str(), "ack");

        // --- Cleanup ------------------------------------------------------
        AiClientFactory::SetTestOverride(nullptr);
        g_ui.cfg = savedCfg;
        g_ui.assistantHistory.clear();
        g_ui.assistantHistoryRowIds.clear();
        g_ui.assistantStreamBuf.clear();
        g_ui.assistantLastError.clear();
        g_ui.assistantInFlight = false;
    };
}

} // namespace

extern "C" void SmatchetRegisterAiAssistantModelChangeStripTests(ImGuiTestEngine* engine) {
    RegisterModelChangeKeepsHistory(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_AI
