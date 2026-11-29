// whisper_setup_banner.test.cpp — bucket-E coverage for the Whisper first-run setup banner after it
// moved into the plugin (drawn through the MainWindowBanner capability, not by name from core).
// docs/plans/whisper-prefs-plugin-surface.md S3.
//
// The banner is the "##WhisperSetupBanner" window pinned under the toolbar. It shows while
// cfg.WhisperSetupCompleted is false, Zen mode suppresses it (core owns that test), and answering
// "No thanks" sets WhisperSetupCompleted and hides it. The tests flip g_ui.cfg directly, the way the
// funcsize_preferences_tabs test drives Preferences, and restore the setup fields they change (and
// mark the profile dirty) so a run leaves the profile as it found it.
//
// Run it through scripts/dev/test-ui-whisper-setup-banner.sh: the driver points the run at a throwaway
// profile, so a run that dies after "No thanks" cannot leave a developer's own prompt answered.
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

#include <string>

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

// Everything the tests below change on the shared session, with the persisted setup fields included.
// "No thanks" persists `WhisperSetupCompleted` and `WhisperSetupChoice`, and the banner's save runs
// through the debounced profile save, so the original values go back and the profile is saved again:
// a test run outside an isolated profile must not leave a developer's first-run prompt answered.
struct SessionSnapshot {
    bool setupCompleted;
    bool enabled;
    bool zenMode;
    bool showPreferences;
    bool updateModalOpen;
    std::string setupChoice;
};

SessionSnapshot TakeSnapshot() {
    return SessionSnapshot{g_ui.cfg.WhisperSetupCompleted, g_ui.cfg.WhisperEnabled, g_ui.cfg.ZenMode,
                           g_ui.showPreferences,           g_ui.appUpdateModalOpen, g_ui.cfg.WhisperSetupChoice};
}

void RestoreSnapshot(const SessionSnapshot& snap) {
    g_ui.cfg.WhisperSetupCompleted = snap.setupCompleted;
    g_ui.cfg.WhisperEnabled = snap.enabled;
    g_ui.cfg.ZenMode = snap.zenMode;
    g_ui.cfg.WhisperSetupChoice = snap.setupChoice;
    g_ui.showPreferences = snap.showPreferences;
    g_ui.appUpdateModalOpen = snap.updateModalOpen;
    MarkPrefsDirty(g_ui); // persist the restored values over whatever the banner's save wrote
}

// A fresh-install config: dictation unanswered, no Zen mode, nothing else open over the banner.
void ArmUnansweredBanner() {
    g_ui.cfg.WhisperSetupCompleted = false;
    g_ui.cfg.WhisperEnabled = false;
    g_ui.cfg.ZenMode = false;
    g_ui.showPreferences = false;
    g_ui.appUpdateModalOpen = false; // the update modal inhibits clicks on everything under it
}

void RegisterBannerLifecycle(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperSetupBanner", "ShowsHidesInZenAndAnswersNoThanks");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr || app->RuntimePluginHost() == nullptr) {
            ctx->LogInfo("SKIP: no booted app / plugin host");
            return;
        }
        const SessionSnapshot original = TakeSnapshot();

        // Unanswered: the plugin draws the banner.
        ArmUnansweredBanner();
        const bool shown = YieldUntil(ctx, [] { return BannerIsLive(); });
        IM_CHECK_NO_RET(shown);
        if (!shown) { // no Whisper plugin registered in this boot: nothing further to assert
            RestoreSnapshot(original);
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

        // IM_CHECK_NO_RET above never returns early, so the original state always comes back.
        RestoreSnapshot(original);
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
        const SessionSnapshot original = TakeSnapshot();
        g_ui.cfg.WhisperSetupCompleted = true;
        g_ui.cfg.ZenMode = false;
        for (int i = 0; i < 10; ++i) {
            ctx->Yield();
            IM_CHECK_NO_RET(!BannerIsLive());
        }
        RestoreSnapshot(original);
    };
}

} // namespace

extern "C" void SmatchetRegisterWhisperSetupBannerTests(ImGuiTestEngine* engine) {
    RegisterBannerLifecycle(engine);
    RegisterBannerHiddenWhenAnswered(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_WHISPER
