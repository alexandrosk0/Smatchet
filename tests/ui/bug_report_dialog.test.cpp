// bug_report_dialog.test.cpp: bucket-E tests of the Report a Bug dialog (SmatchetBugReportUi.cpp) against a relay
// server of the test's own on loopback, which keeps every payload the app sends. They hold the privacy promise of the
// dialog: what the user removed from the preview, and a screenshot whose text could not be redacted, never leave.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Config/ConfigManager.h"
#include "Diagnostics/BugReportService.h"
#include "SmatchetImGuiFonts.h"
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
        IM_CHECK_NO_RET(smatchet::standalone::boot_detail::BugReportFrameIsRedacted(true));
        IM_CHECK_NO_RET(!smatchet::standalone::boot_detail::BugReportFrameIsRedacted(false)); // minimised: an old frame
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

} // namespace

extern "C" void SmatchetRegisterBugReportDialogTests(ImGuiTestEngine* engine) {
    RegisterEmptiedPreview(engine);
    RegisterRedactedShotIsSent(engine);
    RegisterUnredactedShotIsDropped(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
