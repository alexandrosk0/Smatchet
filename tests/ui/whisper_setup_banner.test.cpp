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
// "Download + enable" is clicked on a banner the test draws itself, with its own config and an
// IAppThreading that keeps the download task instead of starting it, so nothing reaches the network.

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_WHISPER)

#include "AppController.h"
#include "Commands/IAppThreading.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/ConfigManager.h"
#include "IconsFontAwesome6.h"
#include "PluginHost.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "ModelDownloader.h"
#include "Ui/SmatchetIconButtonLabel.h"
#include "Ui/SmatchetImGuiFonts.h"
#include "WhisperConsentGate.h"
#include "WhisperSetupBanner.h"

#include "imgui.h"
#include "imgui_internal.h" // FindWindowByName
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp> // UiDrawSession has vector<json> members

#include <cstdint>
#include <functional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace {

const char* const kBannerWindow = "##WhisperSetupBanner";
const char* const kPrefsReplica = "SmatchetTest::WhisperBannerPrefs";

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

// Keeps the tasks it is asked to start. The click under test runs on the UI thread, like the draw.
class HeldTasks : public IAppThreading {
  public:
    bool IsOnUiThread() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { fn(); }
    void LaunchBackgroundTask(std::function<void()> task) override { Tasks.push_back(std::move(task)); }
    std::vector<std::function<void()>> Tasks;
};

// A directory where the model's `.partial` file belongs. The worker stops with "failed to open partial file" before
// any request, which is how a held download ends without the network. Removed again with its parent when that is empty.
class BlockedPartialFile {
  public:
    explicit BlockedPartialFile(const std::string& modelId) {
        const std::string shared = ConfigManager::GetPlatformSharedUserDataDirectory();
        if (shared.empty()) {
            return;
        }
        path_ = ghc::filesystem::path(shared) / "whisper" / (modelId + ".bin.partial");
        std::error_code ec;
        ghc::filesystem::create_directories(path_, ec);
        // A directory there is this test's own, also when a killed run left it. A developer's half-finished download
        // is a file: it stays, and the case does not run.
        blocked_ = ghc::filesystem::is_directory(path_, ec);
    }
    ~BlockedPartialFile() {
        if (blocked_) {
            std::error_code ec;
            ghc::filesystem::remove(path_, ec);
            ghc::filesystem::remove(path_.parent_path(), ec); // fails, as it should, when it holds anything else
        }
    }
    BlockedPartialFile(const BlockedPartialFile&) = delete;
    BlockedPartialFile& operator=(const BlockedPartialFile&) = delete;
    bool Blocked() const { return blocked_; }

  private:
    ghc::filesystem::path path_;
    bool blocked_ = false;
};

// The banner drawn by the test instead of the app: null when no case draws it.
struct OwnBanner {
    HeldTasks Threading;
    TrackerConfig Cfg;
    bool WantsSave = false;
    std::string Text; ///< all it wrote in the last frame
    UiDrawSession PrefsSession;
    bool ShowPrefs = false; ///< draw the plugin's Preferences page too, on PrefsSession
};
OwnBanner* s_ownBanner = nullptr;

void DrawOwnBanner(ImGuiTestContext* /*ctx*/) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (s_ownBanner != nullptr && app != nullptr && app->RuntimePluginHost() != nullptr) {
        ImGui::LogToBuffer();
        s_ownBanner->WantsSave =
            app->RuntimePluginHost()->DrawMainWindowBanners(s_ownBanner->Threading, s_ownBanner->Cfg) ||
            s_ownBanner->WantsSave;
        s_ownBanner->Text = ImGui::GetCurrentContext()->LogBuffer.c_str();
        ImGui::LogFinish();
        if (s_ownBanner->ShowPrefs) {
            ImGui::SetNextWindowPos(ImVec2(40.0f, 120.0f));
            ImGui::SetNextWindowSize(ImVec2(760.0f, 500.0f));
            if (ImGui::Begin(kPrefsReplica, nullptr, ImGuiWindowFlags_NoSavedSettings)) {
                app->RuntimePluginHost()->DrawPreferencesPages(s_ownBanner->Threading, s_ownBanner->PrefsSession,
                                                               "ai_voice");
            }
            ImGui::End();
        }
    }
}

// Clicks "Re-run setup banner" on the real page, drawn in a window of its own.
void ClickRerunSetup(ImGuiTestContext* ctx, OwnBanner& own) {
    own.PrefsSession.cfg.WhisperSetupCompleted = true;
    own.ShowPrefs = true;
    ctx->Yield(3);
    ctx->SetRef(kPrefsReplica);
    const std::string button =
        "**/" + SmatchetIconButtonImGuiLabel(SmatchetAreFaIconsLoaded(), ICON_FA_ARROWS_ROTATE, "Re-run setup banner");
    ctx->ItemClick(button.c_str());
    IM_CHECK_NO_RET(!own.PrefsSession.cfg.WhisperSetupCompleted);
    own.ShowPrefs = false;
    ctx->SetRef(kBannerWindow);
}

// Clicks through "Enable" and "Download + enable" and checks what the click left behind.
void ClickDownloadAndCheck(ImGuiTestContext* ctx, OwnBanner& own) {
    ctx->SetRef(kBannerWindow);
    ctx->ItemClick(SmatchetLocalization::T("whisper.banner.enable", "Enable"));
    const char* const download = SmatchetLocalization::T("whisper.modelPicker.download", "Download + enable");
    IM_CHECK(YieldUntil(ctx, [&] { return ctx->ItemExists(download); }));
    IM_CHECK(!own.Cfg.WhisperEnabled); // opening the picker decides nothing yet
    IM_CHECK_EQ(own.Cfg.WhisperConsentTimestampSec, static_cast<std::int64_t>(0));

    // An earlier download succeeded and the banner was opened again: the click must not take that for its own result.
    smatchet::whisper::ModelDownloader::Progress earlier;
    earlier.state = smatchet::whisper::ModelDownloader::State::Complete;
    earlier.modelId = "ggml-tiny.en";
    smatchet::whisper::banner::BannerOwnedDownloader().SetProgressForTests(earlier);
    ctx->Yield(2);
    IM_CHECK(!own.Cfg.WhisperSetupCompleted);

    const std::int64_t before = smatchet::whisper::consent::NowEpochSec();
    ctx->ItemClick(download);
    const std::int64_t after = smatchet::whisper::consent::NowEpochSec();
    IM_CHECK_STR_EQ(own.Cfg.WhisperModel.c_str(), "ggml-base.en"); // the preselected "Recommended" model
    IM_CHECK(own.Cfg.WhisperEnabled);
    IM_CHECK(own.Cfg.WhisperConsentTimestampSec >= before && own.Cfg.WhisperConsentTimestampSec <= after);
    IM_CHECK(own.WantsSave);
    IM_CHECK(!own.Cfg.WhisperSetupCompleted); // answered only once the model is there
    IM_CHECK_EQ(own.Threading.Tasks.size(), static_cast<std::size_t>(1));

    // In progress: the picker is replaced by the progress view, whose one button cancels.
    IM_CHECK(YieldUntil(ctx, [&] { return !ctx->ItemExists(download); }));
    IM_CHECK(ctx->ItemExists(SmatchetLocalization::T("whisper.modelPicker.cancel", "Cancel")));
    IM_CHECK(BannerIsLive());
}

const char* const kDownloadError = "failed to open partial file for write";

bool SaysWhyItFailed(const OwnBanner& own) { return own.Text.find(kDownloadError) != std::string::npos; }

// A download started from Preferences runs, seen by the banner, and ends as `end`.
void RunOtherDownload(ImGuiTestContext* ctx, smatchet::whisper::ModelDownloader::State end, const char* error) {
    using smatchet::whisper::ModelDownloader;
    ModelDownloader& downloader = smatchet::whisper::banner::BannerOwnedDownloader();
    ModelDownloader::Progress progress;
    progress.modelId = "ggml-tiny.en";
    progress.state = ModelDownloader::State::Downloading;
    downloader.SetProgressForTests(progress);
    ctx->Yield(2);
    progress.state = end;
    progress.error = error;
    downloader.SetProgressForTests(progress);
    ctx->Yield(2);
}

// The banner has no scroll bar, so it must be as tall as its content, also with a font and spacing that need more room.
void CheckNothingIsCutOff(ImGuiTestContext* ctx) {
    const ImGuiWindow* const banner = ImGui::FindWindowByName(kBannerWindow);
    IM_CHECK(banner != nullptr);
    IM_CHECK_LE(banner->ScrollMax.y, 0.0f);
    ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 spacing = style.ItemSpacing;
    style.ItemSpacing.y += 12.0f;
    ctx->Yield(3);
    const float cutOff = banner->ScrollMax.y;
    style.ItemSpacing = spacing;
    ctx->Yield(3);
    IM_CHECK_LE(cutOff, 0.0f);
}

// The failure stays under the buttons, inside the banner, until the next click (#3353).
void CheckFailureIsShown(ImGuiTestContext* ctx, OwnBanner& own, const char* download) {
    IM_CHECK(YieldUntil(ctx, [&own] { return SaysWhyItFailed(own); }));
    ctx->Yield(3);
    IM_CHECK(SaysWhyItFailed(own));
    CheckNothingIsCutOff(ctx);

    // Another download makes it old news, and one that fails shows its own reason.
    RunOtherDownload(ctx, smatchet::whisper::ModelDownloader::State::Cancelled, "download cancelled");
    IM_CHECK(!SaysWhyItFailed(own));
    RunOtherDownload(ctx, smatchet::whisper::ModelDownloader::State::Failed, kDownloadError);
    IM_CHECK(SaysWhyItFailed(own));

    const std::size_t started = own.Threading.Tasks.size();
    ctx->ItemClick(download);
    IM_CHECK_EQ(own.Threading.Tasks.size(), started + 1);
    IM_CHECK(!SaysWhyItFailed(own));
    const std::function<void()> task = std::move(own.Threading.Tasks.back());
    own.Threading.Tasks.pop_back();
    task(); // ends between two frames: the banner never sees this one run
    IM_CHECK(YieldUntil(ctx, [&own] { return SaysWhyItFailed(own); }));
}

void RegisterBannerDownload(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "WhisperSetupBanner", "DownloadStampsConsentAndShowsProgress");
    t->GuiFunc = DrawOwnBanner;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr || app->RuntimePluginHost() == nullptr) {
            ctx->LogInfo("SKIP: no booted app / plugin host");
            return;
        }
        const BlockedPartialFile blocked("ggml-base.en");
        IM_CHECK(blocked.Blocked()); // without it the held task could reach the network
        const SessionSnapshot original = TakeSnapshot();
        ArmUnansweredBanner();
        g_ui.cfg.WhisperSetupCompleted = true; // the app draws no banner of its own
        OwnBanner own;
        own.Cfg.WhisperSetupCompleted = false;
        own.Cfg.WhisperEnabled = false;
        own.Cfg.WhisperConsentTimestampSec = 0;
        s_ownBanner = &own;
        const bool shown = YieldUntil(ctx, [] { return BannerIsLive(); });
        IM_CHECK_NO_RET(shown);
        if (shown) {
            ClickDownloadAndCheck(ctx, own);
        }

        // The downloader outlives the case: let its worker end, or it stays "running" for every later one.
        for (const std::function<void()>& task : own.Threading.Tasks) {
            task();
        }
        own.Threading.Tasks.clear();
        const char* const download = SmatchetLocalization::T("whisper.modelPicker.download", "Download + enable");
        ctx->SetRef(kBannerWindow);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return ctx->ItemExists(download); })); // it can be tried again
        if (shown) {
            CheckFailureIsShown(ctx, own, download);
            for (const std::function<void()>& task : own.Threading.Tasks) {
                task(); // still held only when a check in there failed
            }
        }
        IM_CHECK_NO_RET(!own.Cfg.WhisperSetupCompleted);

        // The picker, the error line and "Decide later" outlive the case. Start the banner over without a click: the
        // engine does none after a failed check, and an open picker would lie over the windows of later cases.
        smatchet::whisper::banner::Reset();
        ctx->Yield(2);
        IM_CHECK_NO_RET(YieldUntil(ctx, [&] { return !ctx->ItemExists(download); }));
        ctx->ItemClick(SmatchetLocalization::T("whisper.banner.later", "Decide later"));
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return !BannerIsLive(); }));
        ClickRerunSetup(ctx, own);
        IM_CHECK_NO_RET(YieldUntil(ctx, [] { return BannerIsLive(); }));
        smatchet::whisper::banner::Reset(); // also when a click above was skipped

        own.Cfg.WhisperSetupCompleted = true;
        ctx->Yield(2);
        s_ownBanner = nullptr;
        RestoreSnapshot(original);
        ctx->Yield();
    };
}

} // namespace

extern "C" void SmatchetRegisterWhisperSetupBannerTests(ImGuiTestEngine* engine) {
    RegisterBannerLifecycle(engine);
    RegisterBannerHiddenWhenAnswered(engine);
    RegisterBannerDownload(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS && SMATCHET_WITH_WHISPER
