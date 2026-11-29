// whisper_setup_banner.test.cpp — bucket-E coverage for the Whisper first-run setup banner after it
// moved into the plugin (drawn through the MainWindowBanner capability, not by name from core).
// docs/plans/whisper-prefs-plugin-surface.md S3.
//
// The banner is the "##WhisperSetupBanner" window pinned under the toolbar. It shows while
// cfg.WhisperSetupCompleted is false, Zen mode suppresses it (core owns that test), and answering
// "No thanks" sets WhisperSetupCompleted and hides it. The tests flip g_ui.cfg directly, the way the
// funcsize_preferences_tabs test drives Preferences, and always leave setup completed so later tests
// do not draw a banner over their widgets.
//
// Not covered: "Enable" -> "Download + enable" (a real model download).

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_WHISPER)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h" // FindWindowByName
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

extern UiDrawSession g_ui;

namespace {

const char* const kBannerWindow = "##WhisperSetupBanner";

bool BannerIsLive() {
    const ImGuiWindow* win = ImGui::FindWindowByName(kBannerWindow);
    return win != nullptr && win->Active;
}

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, Pred pred, int maxFrames = 120) {
    for (int i = 0; i < maxFrames; ++i) {
        ctx->Yield();
        if (pred()) {
            return true;
        }
    }
    return false;
}

// A fresh-install config: dictation unanswered, no Zen mode, nothing else open over the banner.
void ArmUnansweredBanner() {
    g_ui.cfg.WhisperSetupCompleted = false;
    g_ui.cfg.WhisperEnabled = false;
    g_ui.cfg.ZenMode = false;
    g_ui.showPreferences = false;
    g_ui.appUpdateModalOpen = false; // the update modal inhibits clicks on everything under it
}

// Leave setup answered and Zen off: the same state the other bucket-E tests assume.
void RestoreAnswered(bool wasEnabled) {
    g_ui.cfg.WhisperSetupCompleted = true;
    g_ui.cfg.WhisperEnabled = wasEnabled;
    g_ui.cfg.ZenMode = false;
}

void RegisterBannerLifecycle(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperSetupBanner", "ShowsHidesInZenAndAnswersNoThanks");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr || app->RuntimePluginHost() == nullptr) {
            ctx->LogInfo("SKIP: no booted app / plugin host");
            return;
        }
        const bool wasEnabled = g_ui.cfg.WhisperEnabled;

        // Unanswered: the plugin draws the banner.
        ArmUnansweredBanner();
        const bool shown = YieldUntil(ctx, [] { return BannerIsLive(); });
        IM_CHECK_NO_RET(shown);
        if (!shown) { // no Whisper plugin registered in this boot: nothing further to assert
            RestoreAnswered(wasEnabled);
            return;
        }

        // Zen mode suppresses every banner (the test lives in core, not in the plugin).
        g_ui.cfg.ZenMode = true;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !BannerIsLive(); }));
        g_ui.cfg.ZenMode = false;
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return BannerIsLive(); }));

        // "No thanks" answers the prompt: completed, disabled, banner gone and it stays gone.
        ctx->SetRef(kBannerWindow);
        ctx->ItemClick(SmatchetLocalization::T("whisper.banner.disable", "No thanks")); // the banner's own label
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !BannerIsLive(); }));
        IM_CHECK_NO_RET(g_ui.cfg.WhisperSetupCompleted);
        IM_CHECK_NO_RET(!g_ui.cfg.WhisperEnabled);
        for (int i = 0; i < 5; ++i) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(!BannerIsLive());

        // IM_CHECK_NO_RET above never returns early, so the state always ends answered.
        RestoreAnswered(wasEnabled);
        ctx->Yield();
    };
}

void RegisterBannerHiddenWhenAnswered(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperSetupBanner", "NeverDrawsOnceSetupCompleted");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr || app->RuntimePluginHost() == nullptr) {
            ctx->LogInfo("SKIP: no booted app / plugin host");
            return;
        }
        const bool wasEnabled = g_ui.cfg.WhisperEnabled;
        RestoreAnswered(wasEnabled);
        for (int i = 0; i < 10; ++i) {
            ctx->Yield();
            IM_CHECK(!BannerIsLive());
        }
    };
}

} // namespace

extern "C" void SmatchetRegisterWhisperSetupBannerTests(ImGuiTestEngine* engine) {
    RegisterBannerLifecycle(engine);
    RegisterBannerHiddenWhenAnswered(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_WHISPER
