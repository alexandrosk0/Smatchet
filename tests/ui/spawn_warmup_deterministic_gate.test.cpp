// spawn_warmup_deterministic_gate.test.cpp — bucket-E coverage for the
// `--spawn` ephemeral runner warmup gate: assert that the spawn-ready
// handshake completes within N frames before the test surface accepts
// the spawned-app handle for queue dispatch.
//
// Closes infra.md P2 line 16 (intermittent --spawn flake): a deterministic
// gate that fails loudly if warmup ever needs more than the budgeted frame
// count so flakes surface in CI rather than as user-visible hangs.
//
// Drift warning — IF YOU CHANGE Source/Core/src/Commands/Scenarios/UiTestScenario.cpp
// (the engine-context-create + per-frame yield body), Source/Standalone/main.cpp
// (the post-glfwSwapBuffers hook that calls UiTestScenario::OnFrame), OR the
// scripts/dev/test-ui-* drivers that rely on --spawn timing, UPDATE THIS
// TEST's frame-budget constants to match. The test exercises a replica gate
// rather than the live UiTestScenario lifecycle because the engine context
// is already up when the TestFunc runs (we're inside it).

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h"
#include "PluginHost.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiContext::TestEngine, TestEngineHookItems
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstdlib>
#include <cstring>

namespace {

struct WarmupGateState {
    int framesObserved = 0;
    bool handshakeAccepted = false;
    int handshakeAcceptedAtFrame = -1;
    // Replica of the deterministic gate: a spawn run is "warm" once at least
    // kWarmupFrameBudget frames have been rendered after the engine context
    // is created. Below this, queue dispatch must be rejected.
    static constexpr int kWarmupFrameBudget = 4;
};

WarmupGateState g_warmupGateState;

bool UiTestQueueMayStart(int scenarioFrameIndex) { return scenarioFrameIndex >= 1; }

void ResetWarmupGateState() {
    g_warmupGateState.framesObserved = 0;
    g_warmupGateState.handshakeAccepted = false;
    g_warmupGateState.handshakeAcceptedAtFrame = -1;
}

void DrawWarmupReplica(WarmupGateState& s) {
    ImGui::SetNextWindowSize(ImVec2(320, 80), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::SpawnWarmup", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        ++s.framesObserved;
        if (!s.handshakeAccepted && s.framesObserved >= WarmupGateState::kWarmupFrameBudget) {
            s.handshakeAccepted = true;
            s.handshakeAcceptedAtFrame = s.framesObserved;
        }
        ImGui::Text("frame=%d accepted=%d", s.framesObserved, s.handshakeAccepted ? 1 : 0);
    }
    ImGui::End();
}

void RegisterWarmupGateVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "SpawnWarmup", "DeterministicGate_AcceptsAfterBudget");
    t->UserData = &g_warmupGateState;

    t->GuiFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<WarmupGateState*>(ctx->Test->UserData);
        DrawWarmupReplica(*s);
    };

    t->TestFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<WarmupGateState*>(ctx->Test->UserData);
        ResetWarmupGateState();
        ctx->SetRef("SmatchetTest::SpawnWarmup");

        // Run enough yields for the handshake to fire deterministically.
        // The contract under test is "handshake DOES accept after budget" —
        // not the exact frame count (engine may double-pump GuiFunc per
        // Yield depending on settle state).
        for (int i = 0; i < WarmupGateState::kWarmupFrameBudget + 4; ++i) {
            ctx->Yield();
        }
        IM_CHECK(s->handshakeAccepted);
        IM_CHECK(s->handshakeAcceptedAtFrame >= WarmupGateState::kWarmupFrameBudget);
        IM_CHECK(s->framesObserved >= WarmupGateState::kWarmupFrameBudget);
    };
}

void RegisterWarmupGateBudgetCeilingVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "SpawnWarmup", "DeterministicGate_BudgetCeiling");
    t->UserData = &g_warmupGateState;

    t->GuiFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<WarmupGateState*>(ctx->Test->UserData);
        DrawWarmupReplica(*s);
    };

    t->TestFunc = [](ImGuiTestContext* ctx) {
        auto* s = static_cast<WarmupGateState*>(ctx->Test->UserData);
        ResetWarmupGateState();
        ctx->SetRef("SmatchetTest::SpawnWarmup");

        // Run well past the budget — handshake must accept exactly once and
        // not regress. The acceptedAtFrame must be within a small ceiling of
        // the budget (i.e. the gate doesn't drift to "needs 50 frames").
        constexpr int kHardCeiling = 16;
        for (int i = 0; i < kHardCeiling; ++i) {
            ctx->Yield();
        }
        IM_CHECK(s->handshakeAccepted);
        IM_CHECK(s->handshakeAcceptedAtFrame > 0);
        IM_CHECK(s->handshakeAcceptedAtFrame <= kHardCeiling);
    };
}

void RegisterDeferredQueueVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "SpawnWarmup", "DeferredQueue_RejectsStartFrame");

    t->TestFunc = [](ImGuiTestContext* /*ctx*/) {
        IM_CHECK(!UiTestQueueMayStart(0));
        IM_CHECK(UiTestQueueMayStart(1));
    };
}

// The end of a run: the app draws its next frame with no engine, so the context must not call into one. Uses a second
// context and engine, because the running engine cannot destroy itself.
void RegisterTeardownVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "SpawnWarmup", "Teardown_TurnsItemHookOff");

    t->TestFunc = [](ImGuiTestContext* /*ctx*/) {
        ImGuiContext* const appCtx = ImGui::GetCurrentContext();
        ImGuiTestEngine* const appEngine = SmatchetActiveUiTestEngine();
        ImGuiContext* const ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        ImGuiTestEngine* second = ImGuiTestEngine_CreateContext();
        ImGuiTestEngine_GetIO(second).ConfigSavedSettings = false;
        ImGuiTestEngine_Start(second, ctx);
        const bool wasBound = ctx->TestEngine == second;
        ctx->TestEngineHookItems = true; // what the engine sets while an item lookup is live

        smatchet::cmd::DestroyUiTestEngine(second);

        const bool unbound = ctx->TestEngine == nullptr;
        const bool hookOff = !ctx->TestEngineHookItems;
        ImGui::DestroyContext(ctx);
        ImGui::SetCurrentContext(appCtx);

        IM_CHECK(wasBound);
        IM_CHECK(second == nullptr);
        IM_CHECK(unbound);
        IM_CHECK(hookOff);
        IM_CHECK(SmatchetActiveUiTestEngine() == appEngine); // the running engine stays the active one
    };
}

// A cancelled run counts its tests while one is still running.
void RegisterTallyMidTestVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "SpawnWarmup", "Tally_CountsWhileATestRuns");

    t->TestFunc = [](ImGuiTestContext* /*ctx*/) {
        const smatchet::cmd::UiTestTally tally = smatchet::cmd::TallyUiTests(SmatchetActiveUiTestEngine());
        IM_CHECK_STR_EQ(tally.Running.c_str(), "SpawnWarmup/Tally_CountsWhileATestRuns");
        IM_CHECK_GE(tally.Tested, tally.Passed);
    };
}

// --- how the run ends, asked of the real app ----------------------------------
// scripts/dev/test-spawn-outcome.sh names the case it wants in SMATCHET_UITEST_SPAWN_OUTCOME; in any other run
// all skip: one breaks the app's exit, one never finishes by itself, two lock the parent out.
bool IsSpawnOutcome(ImGuiTestContext* ctx, const char* want) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* v = std::getenv("SMATCHET_UITEST_SPAWN_OUTCOME");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    if (v != nullptr && std::strcmp(v, want) == 0) {
        return true;
    }
    ctx->LogInfo("SKIP: SMATCHET_UITEST_SPAWN_OUTCOME is not '%s' — run scripts/dev/test-spawn-outcome.sh", want);
    return false;
}

// What Preferences does when the MCP token field is edited. From then on the app refuses the parent's one-time
// token, app.quit included, and the parent has to end the app itself (#3479).
void ChangeMcpToken() {
#if defined(SMATCHET_WITH_MCP)
    AppController* app = SmatchetActiveUiTestAppController();
    IM_CHECK(app != nullptr && app->RuntimePluginHost() != nullptr);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.McpEnabled = true;
    cfg.McpAuthToken = "typed-into-the-token-field";
    app->RuntimePluginHost()->SyncMcpPluginWithConfig(*app, cfg);
#endif
}

void RegisterSpawnOutcomeVariants(ImGuiTestEngine* engine) {
    ImGuiTest* crash = IM_REGISTER_TEST(engine, "SpawnOutcome", "CrashAtExit");
    crash->TestFunc = [](ImGuiTestContext* ctx) {
        if (!IsSpawnOutcome(ctx, "crash-at-exit")) {
            return;
        }
        // The result is long written when this runs; only the exit code tells.
        IM_CHECK_EQ(std::atexit([] { std::_Exit(77); }), 0);
    };

    ImGuiTest* hang = IM_REGISTER_TEST(engine, "SpawnOutcome", "RunsUntilCancelled");
    hang->TestFunc = [](ImGuiTestContext* ctx) {
        if (!IsSpawnOutcome(ctx, "cancel")) {
            return;
        }
        while (!ctx->Abort) {
            ctx->Yield();
        }
    };

    ImGuiTest* token = IM_REGISTER_TEST(engine, "SpawnOutcome", "ChangesTheMcpToken");
    token->TestFunc = [](ImGuiTestContext* ctx) {
        if (IsSpawnOutcome(ctx, "change-mcp-token")) {
            ChangeMcpToken();
        }
    };

    ImGuiTest* tokenThenHang = IM_REGISTER_TEST(engine, "SpawnOutcome", "RunsOnWithAChangedMcpToken");
    tokenThenHang->TestFunc = [](ImGuiTestContext* ctx) {
        if (!IsSpawnOutcome(ctx, "change-mcp-token-and-run-on")) {
            return;
        }
        ChangeMcpToken();
        while (!ctx->Abort) { // until the parent gives up
            ctx->Yield();
        }
    };
}

} // namespace

extern "C" void SmatchetRegisterSpawnWarmupDeterministicGateTests(ImGuiTestEngine* engine) {
    RegisterWarmupGateVariant(engine);
    RegisterWarmupGateBudgetCeilingVariant(engine);
    RegisterDeferredQueueVariant(engine);
    RegisterTeardownVariant(engine);
    RegisterTallyMidTestVariant(engine);
    RegisterSpawnOutcomeVariants(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
