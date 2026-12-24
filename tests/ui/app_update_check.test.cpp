// app_update_check.test.cpp — bucket-E coverage for the update check and its dialog.
// CheckNow_OneCheckAtATime: Preferences > General > "Check for Updates Now" starts one check at a
// time. The session has one future slot, and a second start would assign over a running std::async future, which blocks
// the UI thread until the first check ends.
//
// The page is the real DrawGeneralPreferencesTab, drawn into a floating window with a session of its own and an app
// meta whose check waits until the test lets it go, so no request leaves the machine.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Interfaces/IAppMeta.h"
#include "SmatchetUiSession.h"
#include "../../Source/Core/src/Ui/SmatchetAppUpdateCheck.h"
#include "../../Source/Core/src/Ui/SmatchetPreferencesUi_detail.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiItemFlags_Disabled
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <nlohmann/json.hpp> // UiDrawSession's vector<json> members need the complete type

#include <atomic>
#include <future>
#include <memory>
#include <string>

extern UiDrawSession g_ui;

namespace {

const char* const kWindow = "SmatchetTest::GeneralPreferences";
const char* const kCheckButton = "**/Check for Updates Now";

class HeldUpdateMeta final : public IAppMeta {
  public:
    HeldUpdateMeta() : released_(release_.get_future().share()) {}
    std::string GetAppVersion() const override { return "0.0.0"; }
    std::string GetGitHubReleaseRepo() const override { return std::string(); }
    void RequestAppQuit() const override {}
    AppUpdateInfo CheckForAppUpdate(bool) const override {
        ++checks_;
        released_.wait();
        return AppUpdateInfo();
    }
    void OpenUrl(const std::string&) const override {}

    void Release() { release_.set_value(); }
    int Checks() const { return checks_.load(); }

  private:
    mutable std::atomic<int> checks_{0};
    std::promise<void> release_;
    std::shared_future<void> released_;
};

struct PageState {
    HeldUpdateMeta meta;
    UiDrawSession session; // after `meta`: destroyed first, and its future waits for the check
};

std::unique_ptr<PageState> g_page;

void DrawPage(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (g_page == nullptr || app == nullptr) {
        return;
    }
    g_ui.appUpdateModalOpen = false; // the update modal inhibits clicks on everything under it
    ImGui::SetNextWindowPos(ImVec2(40.0f, 60.0f), ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(900.0f, 560.0f), ImGuiCond_Appearing);
    if (ImGui::Begin(kWindow, nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        DrawGeneralPreferencesTab(g_page->meta, *app, g_page->session);
    }
    ImGui::End();
}

const char* const kUpdateTitle = "Update Available###AppUpdateAvailable";
const char* const kTypingDialog = "SmatchetTest::TypingDialog";
bool g_wantTypingDialog = false;
char g_typed[32] = {};

bool PopupUp(const char* title) {
    const ImGuiWindow* w = ImGui::FindWindowByName(title);
    return w != nullptr && w->WasActive;
}

bool YieldUntilUp(ImGuiTestContext* ctx, const char* title, bool up) {
    for (int i = 0; i < 60 && PopupUp(title) != up; ++i) {
        ctx->Yield();
    }
    return PopupUp(title) == up;
}

// Another dialog, with a field the user types in.
void DrawTypingDialog(ImGuiTestContext*) {
    if (g_wantTypingDialog) {
        g_wantTypingDialog = false;
        ImGui::OpenPopup(kTypingDialog);
    }
    if (ImGui::BeginPopupModal(kTypingDialog, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::InputText("Name", g_typed, sizeof(g_typed));
        if (ImGui::Button("Done")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// The session's update state, put back however the test ends.
class UpdateSessionGuard {
  public:
    UpdateSessionGuard()
        : skip_(g_ui.cfg.UpdateSkipVersion), mode_(g_ui.cfg.UiMode), ephemeral_(g_ui.ephemeralSession) {
        g_ui.ephemeralSession = false;
        g_ui.cfg.UpdateSkipVersion.clear();
        if (g_ui.appUpdateFuture.valid()) {
            g_ui.appUpdateFuture.wait(); // the startup check, if one runs
        }
        Clear();
    }
    ~UpdateSessionGuard() {
        Clear();
        g_ui.cfg.UpdateSkipVersion = skip_;
        g_ui.cfg.UiMode = mode_;
        g_ui.ephemeralSession = ephemeral_;
    }
    UpdateSessionGuard(const UpdateSessionGuard&) = delete;
    UpdateSessionGuard& operator=(const UpdateSessionGuard&) = delete;

    // A manual check that has just answered with a new version.
    static void LandCheck() {
        AppUpdateInfo info;
        info.Ok = true;
        info.UpdateAvailable = true;
        info.CurrentVersion = "1.0.0";
        info.LatestVersion = "9.9.9-buckete";
        std::promise<AppUpdateInfo> answer;
        g_ui.appUpdateFuture = answer.get_future();
        answer.set_value(info);
        g_ui.appUpdateCheckManual = true;
        g_ui.appUpdateCheckInFlight = true;
    }

  private:
    static void Clear() {
        g_ui.appUpdateModalOpen = false;
        g_ui.appUpdateCheckInFlight = false;
        g_ui.installerDownloadInFlight = false;
        g_ui.installerDownloadCancel.reset();
        g_ui.appUpdateActionStatus.clear();
    }

    std::string skip_;
    UiMode mode_;
    bool ephemeral_;
};

void CheckPromptWaitsForDialog(ImGuiTestContext* ctx) {
    const UpdateSessionGuard guard;
    g_typed[0] = '\0';
    ctx->Yield(2);
    g_wantTypingDialog = true;
    IM_CHECK(YieldUntilUp(ctx, kTypingDialog, true));
    ctx->SetRef(kTypingDialog);
    ctx->ItemInput("Name");
    ctx->KeyChars("half");
    UpdateSessionGuard::LandCheck();
    ctx->Yield(5);
    IM_CHECK_NO_RET(!g_ui.appUpdateCheckInFlight); // the check is over
    IM_CHECK(PopupUp(kTypingDialog));
    IM_CHECK_NO_RET(!PopupUp(kUpdateTitle));
    ctx->KeyChars(" typed"); // the caret is still in the field
    ctx->Yield(2);
    IM_CHECK_STR_EQ_NO_RET(g_typed, "half typed");

    ctx->ItemClick("Done");
    IM_CHECK(YieldUntilUp(ctx, kUpdateTitle, true));
    ctx->KeyPress(ImGuiKey_Escape);
    IM_CHECK_NO_RET(YieldUntilUp(ctx, kUpdateTitle, false));
}

void CheckCloseCancelsDownload(ImGuiTestContext* ctx) {
    const UpdateSessionGuard guard;
    UpdateSessionGuard::LandCheck();
    IM_CHECK(YieldUntilUp(ctx, kUpdateTitle, true));
    const std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>>(false);
    g_ui.installerDownloadInFlight = true;
    g_ui.installerDownloadCancel = cancel;
    ctx->Yield(3);
    IM_CHECK_NO_RET(!cancel->load());
    ctx->WindowClose(kUpdateTitle);
    IM_CHECK_NO_RET(YieldUntilUp(ctx, kUpdateTitle, false));
    IM_CHECK_NO_RET(cancel->load());
}

void CheckMobileDrains(ImGuiTestContext* ctx) {
    const UpdateSessionGuard guard;
    g_ui.cfg.UiMode = UiMode::Mobile;
    for (int i = 0; i < 300 && g_ui.effectiveUiMode != EffectiveUiMode::Mobile; ++i) {
        ctx->Yield();
    }
    IM_CHECK(g_ui.effectiveUiMode == EffectiveUiMode::Mobile);
    UpdateSessionGuard::LandCheck();
    IM_CHECK_NO_RET(YieldUntilUp(ctx, kUpdateTitle, true));
    IM_CHECK_NO_RET(!g_ui.appUpdateCheckInFlight);
}

using CheckFn = void (*)(ImGuiTestContext*);

template <CheckFn Check> void RunWithApp(ImGuiTestContext* ctx) {
    if (SmatchetActiveUiTestAppController() == nullptr) {
        ctx->LogInfo("SKIP: app not booted");
        return;
    }
    Check(ctx);
    ctx->Yield(3);
}

} // namespace

extern "C" void SmatchetRegisterAppUpdateCheckTests(ImGuiTestEngine* engine) {
    ImGuiTest* waits = IM_REGISTER_TEST(engine, "AppUpdate", "Prompt_WaitsForTheOpenDialog");
    waits->GuiFunc = DrawTypingDialog;
    waits->TestFunc = RunWithApp<CheckPromptWaitsForDialog>;
    IM_REGISTER_TEST(engine, "AppUpdate", "ClosingThePrompt_CancelsTheDownload")->TestFunc =
        RunWithApp<CheckCloseCancelsDownload>;
    IM_REGISTER_TEST(engine, "AppUpdate", "MobileLayout_EndsTheCheck")->TestFunc = RunWithApp<CheckMobileDrains>;

    ImGuiTest* t = IM_REGISTER_TEST(engine, "AppUpdate", "CheckNow_OneCheckAtATime");
    t->GuiFunc = DrawPage;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: app not booted");
            return;
        }
        g_page = std::make_unique<PageState>();
        PageState& page = *g_page;
        page.session.prefsCollapsedLoaded = true;
        ctx->Yield(3);
        ctx->SetRef(kWindow);
        ctx->ItemClick(kCheckButton);
        ctx->Yield(2);
        IM_CHECK_NO_RET(page.session.appUpdateCheckInFlight);
        IM_CHECK_NO_RET((ctx->ItemInfo(kCheckButton).ItemFlags & ImGuiItemFlags_Disabled) != 0);

        // No start replaces the running check, whichever surface asks, also when a screenshot scenario cleared the
        // latch meanwhile. Before the guard this call would never return: the check is held.
        smatchet::ui_detail::StartAppUpdateCheck(page.session, page.meta, true);
        page.session.appUpdateCheckInFlight = false;
        smatchet::ui_detail::StartAppUpdateCheck(page.session, page.meta, true);
        IM_CHECK_NO_RET(!page.session.appUpdateCheckInFlight);
        page.meta.Release();
        page.session.appUpdateFuture.wait();
        IM_CHECK_EQ_NO_RET(page.meta.Checks(), 1);
        g_page.reset();
    };
}

#endif // SMATCHET_BUILD_UI_TESTS
