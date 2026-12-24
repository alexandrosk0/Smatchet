// bug_report_dialog.test.cpp: bucket-E tests of the Report a Bug dialog (SmatchetBugReportUi.cpp) against a relay
// server of the test's own on loopback, which keeps every payload the app sends. They hold the privacy promise of the
// dialog: what the user removed from the preview, and a screenshot whose text could not be redacted, never leave.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Config/ConfigManager.h"
#include "Diagnostics/BugReportService.h"
#include "Logger.h"
#include "SmatchetImGuiFonts.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "Ui/RedactionFont.h"

#include "../../Source/Standalone/StandaloneBoot_detail.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// SmatchetImGuiFonts.cpp: rebuilds the atlas of `io` with the named font.
void SmatchetApplyImGuiFont(ImGuiIO& io, const std::string& fontName, float fontSizePixels);

namespace {

const char* const kWindow = "Report a Bug";

// The relay (tools/bug-report-relay) as far as the client sees it.
class FakeRelay {
  public:
    FakeRelay() {
        server_.Post("/report", [this](const httplib::Request& req, httplib::Response& res) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                payloads_.push_back(req.body);
            }
            for (int i = 0; i < 1000 && Held(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            std::lock_guard<std::mutex> lock(mutex_);
            if (fail_) {
                res.status = 500;
                res.set_content("{\"ok\":false,\"error\":\"relay says no\"}", "application/json");
                return;
            }
            res.set_content("{\"ok\":true,\"issueKey\":\"o/r#1\",\"url\":\"http://127.0.0.1/1\"}", "application/json");
        });
        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this]() { server_.listen_after_bind(); });
        server_.wait_until_ready();
    }
    ~FakeRelay() {
        Hold(false);
        server_.stop();
        if (thread_.joinable()) {
            thread_.join();
        }
    }
    FakeRelay(const FakeRelay&) = delete;
    FakeRelay& operator=(const FakeRelay&) = delete;

    std::string Url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/report"; }
    /// While held, a request that arrived waits for its answer.
    void Hold(bool hold) {
        std::lock_guard<std::mutex> lock(mutex_);
        hold_ = hold;
    }
    void Fail(bool fail) {
        std::lock_guard<std::mutex> lock(mutex_);
        fail_ = fail;
    }
    std::size_t Count() {
        std::lock_guard<std::mutex> lock(mutex_);
        return payloads_.size();
    }
    nlohmann::json Payload(std::size_t index) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (index >= payloads_.size()) {
            return nlohmann::json::object();
        }
        // SMATCHET_DEVIATION(rule=bare-json-parse-untrusted; reason=payload this test process itself sent over loopback; owner=ui-tests; revisit=never)
        return nlohmann::json::parse(payloads_[index], nullptr, false);
    }

  private:
    bool Held() {
        std::lock_guard<std::mutex> lock(mutex_);
        return hold_;
    }

    httplib::Server server_;
    std::thread thread_;
    std::mutex mutex_;
    std::vector<std::string> payloads_;
    bool hold_ = false;
    bool fail_ = false;
    int port_ = 0;
};

void ResetDialog() {
    UiDrawSession& d = g_ui;
    d.showBugReport = false;
    d.bugReportOpenLatch = false;
    d.bugReportInFlight = false;
    d.bugReportShotPending = false;
    d.bugReportShotArmed = false;
    d.bugReportShotReady = false;
    d.bugReportShotDropped = false;
    d.bugReportSubmitOptions.reset();
    d.bugReportInclScreenshot = false;
    d.bugReportCrashMode = false;
    d.bugReportCrashContext.clear();
    d.bugReportCrashDumpPath.clear();
    d.bugReportInclCrashDump = true;
    d.bugReportDescBuf.clear();
    d.bugReportPreviewBuf.clear();
    d.bugReportPreviewDirty = true;
    d.bugReportPreviewSeeded = false;
    d.bugReportPreviewUserEdited = false;
    d.bugReportPreviewGenerating = false;
    ++d.bugReportPreviewBuildId;
    d.bugReportDrawnLastFrame = false;
    d.bugReportResult.reset();
}

// Points the app at the relay for one test (the file the submit worker reads, and the copy the dialog reads), and
// leaves dialog and config as they were.
class DialogScope {
  public:
    explicit DialogScope(const std::string& relayUrl) : savedUi_(g_ui.cfg.BugReportRelayUrl) {
        ResetDialog();
        TrackerConfig cfg = ConfigManager::Load();
        savedDisk_ = cfg.BugReportRelayUrl;
        SetRelay(cfg, relayUrl);
        g_ui.cfg.BugReportRelayUrl = relayUrl;
    }
    ~DialogScope() {
        ResetDialog();
        SetRelay(ConfigManager::Load(), savedDisk_);
        g_ui.cfg.BugReportRelayUrl = savedUi_;
    }
    DialogScope(const DialogScope&) = delete;
    DialogScope& operator=(const DialogScope&) = delete;

  private:
    static void SetRelay(TrackerConfig cfg, const std::string& url) {
        cfg.BugReportRelayUrl = url;
        ConfigManager::Save(cfg);
        ConfigManager::InvalidateCache();
    }
    std::string savedUi_;
    std::string savedDisk_;
};

bool YieldUntil(ImGuiTestContext* ctx, const std::function<bool()>& done, int seconds = 15) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!done()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        ctx->Yield();
    }
    return true;
}

// What every opener does (menu, hotkey, command).
void OpenDialog(ImGuiTestContext* ctx) {
    g_ui.showBugReport = true;
    g_ui.bugReportOpenLatch = true;
    ctx->Yield(4);
    ctx->SetRef(kWindow);
}

void TypeDescription(ImGuiTestContext* ctx, const char* text) {
    ctx->ItemClick("##bugdesc");
    ctx->KeyChars(text);
    ctx->Yield(2);
}

void OpenPreview(ImGuiTestContext* ctx) {
    ctx->ItemOpen("Preview \\/ edit what will be sent");
    IM_CHECK_NO_RET(YieldUntil(ctx, [] { return g_ui.bugReportPreviewSeeded && !g_ui.bugReportPreviewGenerating; }));
    ctx->Yield(2);
}

void ReplacePreview(ImGuiTestContext* ctx, const char* text) {
    ctx->ItemClick("##bugpreview");
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
    ctx->KeyPress(ImGuiKey_Delete);
    if (text[0] != '\0') {
        ctx->KeyChars(text);
    }
    ctx->Yield(2);
}

void ClickSubmit(ImGuiTestContext* ctx) {
    ctx->SetRef(kWindow);
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
}

std::string Body(FakeRelay& relay, std::size_t index) { return relay.Payload(index).value("body", std::string("?")); }

void RegisterEmptiedPreview(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "EmptiedPreview_SendsNothingTheUserRemoved");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        OpenDialog(ctx);
        TypeDescription(ctx, "It broke");
        OpenPreview(ctx);
        IM_CHECK_NO_RET(std::string(g_ui.bugReportPreviewBuf.data()).find("It broke") != std::string::npos);
        ReplacePreview(ctx, "");
        IM_CHECK_STR_EQ(g_ui.bugReportPreviewBuf.data(), "");
        ClickSubmit(ctx);
        IM_CHECK(YieldUntil(ctx, [&] { return relay.Count() == 1u && !g_ui.bugReportInFlight; }));
        IM_CHECK_STR_EQ(Body(relay, 0).c_str(), "");
        IM_CHECK_NO_RET(relay.Payload(0).dump().find("It broke") == std::string::npos); // nor in the title
    };
}

void RegisterRedactedShotIsSent(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Screenshot_IsAttachedWhenItsFrameWasRedacted");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        OpenDialog(ctx);
        g_ui.bugReportInclScreenshot = true;
        TypeDescription(ctx, "It broke");
        ctx->KeyDown(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK(YieldUntil(ctx, [] { return SmatchetRedactionFontsActive() || !g_ui.bugReportInFlight; }));
        // The captured frame is being drawn: its text is blocks, and what changes now is not what the user submitted.
        IM_CHECK_NO_RET(smatchet::ui::IsRedactionFont(ImGui::GetFont()));
        g_ui.bugReportDescBuf.assign(64u, 'x');
        g_ui.bugReportDescBuf.back() = '\0';
        ctx->KeyUp(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK(YieldUntil(ctx, [&] { return relay.Count() == 1u && !g_ui.bugReportInFlight; }));
        IM_CHECK_NO_RET(!smatchet::ui::IsRedactionFont(ImGui::GetFont()));
        IM_CHECK_NO_RET(Body(relay, 0).find("It broke") != std::string::npos);
        const nlohmann::json payload = relay.Payload(0);
        IM_CHECK_NO_RET(payload.value("censored", false));
        IM_CHECK_NO_RET(!payload.value("screenshotBase64", std::string()).empty());
    };
}

// A minimised window presents no frame, so a capture would return the one before it, whose text is readable.
void RegisterShotOfAnEmptyFrameIsDropped(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Screenshot_IsDroppedWhenTheFrameHasNoSize");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        OpenDialog(ctx);
        g_ui.bugReportInclScreenshot = true;
        TypeDescription(ctx, "It broke");
        OpenPreview(ctx);
        ReplacePreview(ctx, "mine _(screenshot attached on submit)_ end");
        ctx->KeyDown(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK(YieldUntil(ctx, [] { return SmatchetRedactionFontsActive() || !g_ui.bugReportInFlight; }));
        IM_CHECK_NO_RET(SmatchetRedactionFontsActive());
        ImGui::GetMainViewport()->Size = ImVec2(0.0f, 0.0f); // this frame only: NewFrame sets it again
        ctx->KeyUp(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.bugReportInFlight; }));
        IM_CHECK_EQ(relay.Count(), 0u);
        IM_CHECK_NO_RET(g_ui.showBugReport);
        IM_CHECK_NO_RET(g_ui.bugReportResult != nullptr && !g_ui.bugReportResult->Ok);
        IM_CHECK_STR_EQ(g_ui.bugReportPreviewBuf.data(), "mine  end"); // it goes without the note, too
    };
}

void RegisterUnredactedShotIsDropped(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Screenshot_IsDroppedAndReportedWhenNotRedacted");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        OpenDialog(ctx);
        g_ui.bugReportInclScreenshot = true;
        TypeDescription(ctx, "It broke");
        ctx->KeyDown(ImGuiMod_Ctrl | ImGuiKey_Enter); // a KeyPress would yield past the captured frame
        // The captured frame starts with the redaction fonts; take them away, as a failed font build would.
        IM_CHECK(YieldUntil(ctx, [] { return SmatchetRedactionFontsActive() || !g_ui.bugReportInFlight; }));
        IM_CHECK_NO_RET(SmatchetRedactionFontsActive());
        SmatchetPopRedactionFonts();
        ctx->KeyUp(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.bugReportInFlight; }));
        IM_CHECK_EQ(relay.Count(), 0u);
        IM_CHECK_NO_RET(g_ui.showBugReport);
        IM_CHECK_NO_RET(g_ui.bugReportResult != nullptr && !g_ui.bugReportResult->Ok);
        IM_CHECK_NO_RET(!g_ui.bugReportInclScreenshot);

        ctx->Yield(3);
        TypeDescription(ctx, "!");
        ClickSubmit(ctx); // the user decided: it goes without the picture
        IM_CHECK(YieldUntil(ctx, [&] { return relay.Count() == 1u && !g_ui.bugReportInFlight; }));
        IM_CHECK_NO_RET(!relay.Payload(0).contains("screenshotBase64"));
    };
}

void RegisterReopenKeepsEditedPreview(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Reopen_KeepsWhatTheUserRemovedFromThePreview");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        OpenDialog(ctx);
        TypeDescription(ctx, "It broke");
        OpenPreview(ctx);
        ReplacePreview(ctx, "only this");
        OpenDialog(ctx); // an opener while it is open: it only comes to the front
        IM_CHECK_STR_EQ(g_ui.bugReportPreviewBuf.data(), "only this");
        ctx->ItemClose("Preview \\/ edit what will be sent");
        ctx->ItemClick("Cancel");
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_ui.showBugReport);
        OpenDialog(ctx);
        ClickSubmit(ctx);
        IM_CHECK(YieldUntil(ctx, [&] { return relay.Count() == 1u && !g_ui.bugReportInFlight; }));
        IM_CHECK_STR_EQ(Body(relay, 0).c_str(), "only this");
    };
}

void RegisterRebuildPreview(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Preview_RebuildAndLastWordsAreSent");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        OpenDialog(ctx);
        TypeDescription(ctx, "first");
        OpenPreview(ctx);
        ReplacePreview(ctx, "x");
        ctx->ItemClick("Rebuild preview");
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.bugReportPreviewSeeded; }));
        IM_CHECK_NO_RET(std::string(g_ui.bugReportPreviewBuf.data()).find("first") != std::string::npos);
        // Closed, the preview is not built again: what it holds lacks the words typed now.
        ctx->ItemClose("Preview \\/ edit what will be sent");
        ctx->ItemClick("##bugdesc");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        ctx->KeyChars(" second");
        ClickSubmit(ctx);
        IM_CHECK(YieldUntil(ctx, [&] { return relay.Count() == 1u && !g_ui.bugReportInFlight; }));
        IM_CHECK_NO_RET(Body(relay, 0).find("first second") != std::string::npos);
    };
}

// An edit, or only the caret in the preview, while it is built again: the text on screen is never an old one that
// counts as up to date (#3235).
void RegisterPreviewInUseDuringRebuild(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Preview_InUseWhileItIsBuiltAgain");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        const auto describe = [](const char* text) {
            std::snprintf(g_ui.bugReportDescBuf.data(), g_ui.bugReportDescBuf.size(), "%s", text);
            g_ui.bugReportPreviewDirty = true;
        };
        OpenDialog(ctx);
        TypeDescription(ctx, "first");
        OpenPreview(ctx);

        ctx->ItemClick("##bugpreview"); // the caret, no edit
        describe("second");
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.bugReportPreviewDirty && !g_ui.bugReportPreviewGenerating; }));
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.bugReportPreviewUserEdited);
        IM_CHECK_NO_RET(std::string(g_ui.bugReportPreviewBuf.data()).find("second") != std::string::npos);

        describe("third");
        IM_CHECK(YieldUntil(ctx, [] { return g_ui.bugReportPreviewGenerating; }));
        g_ui.bugReportPreviewUserEdited = true; // an edit in the frame that started the build
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.bugReportPreviewGenerating; }));
        IM_CHECK_NO_RET(std::string(g_ui.bugReportPreviewBuf.data()).find("third") == std::string::npos);
        IM_CHECK_NO_RET(g_ui.bugReportPreviewDirty); // the dialog says that it is out of date
    };
}

void RegisterReopenWhileSending(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Reopen_WhileSendingFilesNoSecondReport");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        relay.Hold(true);
        OpenDialog(ctx);
        TypeDescription(ctx, "It broke");
        ClickSubmit(ctx);
        IM_CHECK(YieldUntil(ctx, [&] { return relay.Count() == 1u; }));
        g_ui.showBugReport = false; // the window's X
        ctx->Yield(3);
        OpenDialog(ctx);
        IM_CHECK_NO_RET(g_ui.bugReportInFlight);
        TypeDescription(ctx, " more"); // read-only until the answer is here
        IM_CHECK_STR_EQ(g_ui.bugReportDescBuf.data(), "It broke");
        ClickSubmit(ctx);
        ctx->Yield(5);
        relay.Hold(false);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.bugReportInFlight; }));
        IM_CHECK_EQ(relay.Count(), 1u);
        IM_CHECK_NO_RET(!g_ui.showBugReport);
    };
}

void RegisterFailureWhileClosed(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Failure_WhileClosedIsToastedAndStaysShown");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        relay.Hold(true);
        relay.Fail(true);
        SmatchetToastManager::Instance().ClearHistory();
        OpenDialog(ctx);
        TypeDescription(ctx, "It broke");
        ClickSubmit(ctx);
        IM_CHECK(YieldUntil(ctx, [&] { return relay.Count() == 1u; }));
        g_ui.showBugReport = false;
        relay.Hold(false);
        IM_CHECK(YieldUntil(ctx, [] { return !g_ui.bugReportInFlight; }));
        bool toasted = false;
        for (const ToastHistoryEntry& entry : SmatchetToastManager::Instance().History()) {
            toasted =
                toasted || (entry.Type == ToastType::Error && entry.Message.find("relay says no") != std::string::npos);
        }
        IM_CHECK_NO_RET(toasted);
        OpenDialog(ctx);
        IM_CHECK_NO_RET(g_ui.bugReportResult != nullptr && !g_ui.bugReportResult->Ok);
        IM_CHECK_STR_EQ(g_ui.bugReportDescBuf.data(), "It broke");
        SmatchetToastManager::Instance().DismissAllLive();
    };
}

void RegisterCrashDataEnds(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Crash_DataIsNotInTheNextReport");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        g_ui.bugReportCrashMode = true;
        g_ui.bugReportCrashContext = "Crash: test";
        g_ui.bugReportCrashDumpPath = "/no/such/crash.dmp";
        OpenDialog(ctx);
        ClickSubmit(ctx);
        IM_CHECK(YieldUntil(ctx, [&] { return relay.Count() == 1u && !g_ui.bugReportInFlight; }));
        IM_CHECK_NO_RET(Body(relay, 0).find("Crash: test") != std::string::npos);
        OpenDialog(ctx);
        IM_CHECK_STR_EQ(g_ui.bugReportDescBuf.data(), "");
        IM_CHECK_NO_RET(g_ui.bugReportCrashDumpPath.empty());
    };
}

void RegisterEscKeepsDraft(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Esc_KeepsTheTypedDescription");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const DialogScope scope("http://127.0.0.1:9/report"); // nothing is sent
        OpenDialog(ctx);
        TypeDescription(ctx, "a long story");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_NO_RET(!g_ui.showBugReport);
        IM_CHECK_STR_EQ(g_ui.bugReportDescBuf.data(), "a long story");
        OpenDialog(ctx);
        IM_CHECK_STR_EQ(g_ui.bugReportDescBuf.data(), "a long story");
    };
}

void RegisterInvalidUtf8(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "BugReportDialog", "Submit_SendsALogLineThatIsNotUtf8");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        FakeRelay relay;
        const DialogScope scope(relay.Url());
        LOG_INFO("bug report test: J\xFCrgen");
        OpenDialog(ctx);
        TypeDescription(ctx, "It broke");
        ClickSubmit(ctx);
        IM_CHECK(YieldUntil(ctx, [&] { return relay.Count() == 1u && !g_ui.bugReportInFlight; }));
        IM_CHECK_NO_RET(!g_ui.showBugReport);
    };
}

// The loop of a test run applies no font reload, so the rebuild runs on an ImGui context of its own.
void RegisterFontChangeDropsIcons(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "ImGuiFonts", "BuiltInFont_ReportsThatThereAreNoIcons");
    t->TestFunc = [](ImGuiTestContext* /*ctx*/) {
        const bool loadedBefore = SmatchetAreFaIconsLoaded();
        const SmatchetPreviewFonts fontsBefore = SmatchetGetPreviewFonts();
        ImGuiContext* const appContext = ImGui::GetCurrentContext();
        ImGuiContext* const ownContext = ImGui::CreateContext();
        ImGui::SetCurrentContext(ownContext);
        SmatchetSetFaIconsLoadedForTests(true); // as after a system font
        SmatchetApplyImGuiFont(ImGui::GetIO(), "Built-in Default", 16.0f);
        const bool loadedAfter = SmatchetAreFaIconsLoaded();
        ImGui::SetCurrentContext(appContext);
        // The app's own fonts are untouched, but the set it reads now names the other context's.
        const_cast<SmatchetPreviewFonts&>(SmatchetGetPreviewFonts()) = fontsBefore;
        ImGui::DestroyContext(ownContext);
        SmatchetSetFaIconsLoadedForTests(loadedBefore);
        IM_CHECK_NO_RET(!loadedAfter);
    };
}

} // namespace

extern "C" void SmatchetRegisterBugReportDialogTests(ImGuiTestEngine* engine) {
    RegisterEmptiedPreview(engine);
    RegisterRedactedShotIsSent(engine);
    RegisterShotOfAnEmptyFrameIsDropped(engine);
    RegisterUnredactedShotIsDropped(engine);
    RegisterReopenKeepsEditedPreview(engine);
    RegisterRebuildPreview(engine);
    RegisterPreviewInUseDuringRebuild(engine);
    RegisterReopenWhileSending(engine);
    RegisterFailureWhileClosed(engine);
    RegisterCrashDataEnds(engine);
    RegisterEscKeepsDraft(engine);
    RegisterInvalidUtf8(engine);
    RegisterFontChangeDropsIcons(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
