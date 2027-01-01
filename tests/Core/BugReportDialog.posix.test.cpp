// The report dialog, drawn for real in a headless ImGui context and sending to a loopback relay:
//   #3173, #3174, #3235  what is sent is what is shown, whatever was edited and however often the dialog is opened
//   #3232                no failure leaves it on "Submitting"
//   #3233                one send at a time; closing does not hide a failure or lose text
//   #3234                crash data goes with its own report only

#include <doctest/doctest.h>

#include "../support/HeadlessImGui.h"
#include "../support/HttpRequestCapture.h"
#include "../support/JiraCatalogHttpFixture.h"
#include "../support/NullAppMeta.h"
#include "../support/TestEnvGuard.h"

#include "Commands/IAppThreading.h"
#include "ConfigManager.h"
#include "Diagnostics/ReportSender.h"
#include "Logger.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetBugReportUi.h"

#include "imgui_internal.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using smatchet::diagnostics::ReportPart;
using smatchet::diagnostics::ReportPartId;
using smatchet::diagnostics::ReportPartsState;

namespace {

/// Tasks wait until the test runs them, so a send can be looked at while it is under way.
class HeldThreading : public IAppThreading {
  public:
    std::vector<std::function<void()>> Tasks;
    bool NoThreads = false;

    bool IsOnUiThread() const override { return true; }
    bool HasFrameLoop() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { fn(); }
    void LaunchBackgroundTask(std::function<void()> task) override {
        if (NoThreads) {
            throw std::runtime_error("no thread");
        }
        Tasks.push_back(std::move(task));
    }
    void RunAll() {
        std::vector<std::function<void()>> run;
        run.swap(Tasks);
        for (const std::function<void()>& task : run) {
            task();
        }
    }
};

struct Dialog {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::HttpRequestCapture bodies;
    JiraCatalogHttpFixture relay;
    smatchet_tests::HeadlessImGui gui;
    smatchet_tests::NullAppMeta meta;
    HeldThreading threads;
    std::unique_ptr<UiDrawSession> session = std::make_unique<UiDrawSession>();

    Dialog() {
        relay.ScriptHandler(
            "/",
            [this](const httplib::Request& r) {
                bodies.Push(r.body);
                return nlohmann::json{{"ok", true}, {"issueKey", "a/b#7"}};
            },
            "POST");
        TrackerConfig cfg = ConfigManager::Load();
        cfg.BugReportRelayUrl = "http://127.0.0.1:" + std::to_string(relay.Port()) + "/";
        ConfigManager::Save(cfg);
        REQUIRE(ConfigManager::Load().BugReportRelayUrl == cfg.BugReportRelayUrl); // never the project's real relay
        session->cfg = cfg;
        LOG_INFO("private-log-line");
    }

    UiDrawSession& S() { return *session; }
    void Draw(int frames = 2) {
        for (int i = 0; i < frames; ++i) {
            gui.Frame([this]() { SmatchetBugReportUi_Draw(threads, meta, *session); });
        }
    }
    void Open() {
        SmatchetBugReportUi_Open(*session, false);
        Draw(4);
    }
    void Close() {
        session->showBugReport = false;
        Draw();
    }
    ImGuiWindow* Window() {
        ImGuiWindow* const w = ImGui::FindWindowByName("Report a Bug");
        REQUIRE(w != nullptr);
        return w;
    }
    void Key(ImGuiKey key, bool ctrl = false) {
        ImGuiIO& io = ImGui::GetIO();
        io.AddKeyEvent(ImGuiMod_Ctrl, ctrl);
        io.AddKeyEvent(key, true);
        Draw();
        io.AddKeyEvent(key, false);
        io.AddKeyEvent(ImGuiMod_Ctrl, false);
        Draw();
    }
    void Type(const char* text) {
        ImGui::GetIO().AddInputCharactersUTF8(text);
        Draw();
    }
    void ShowPreview() {
        Window()->StateStorage.SetInt(Window()->GetID("Preview / edit what will be sent"), 1);
        Draw();
    }
    ReportPart& Part(ReportPartId id) {
        std::vector<ReportPart>& parts = session->bugReportDoc.Parts;
        const auto it = std::find_if(parts.begin(), parts.end(), [id](const ReportPart& p) { return p.Id == id; });
        REQUIRE(it != parts.end());
        return *it;
    }
    /// Puts the caret into a part's box, selects everything and deletes it.
    void EmptyPart(ReportPartId id) {
        const int n = static_cast<int>(id);
        const ImGuiID field = ImHashStr("##part", 0, ImHashData(&n, sizeof(n), Window()->ID));
        gui.Frame([&]() {
            ImGui::ActivateItemByID(field);
            SmatchetBugReportUi_Draw(threads, meta, *session);
        });
        Draw();
        // A multiline field is its own child window: the text input inside it has the keyboard.
        REQUIRE(gui.ctx->ActiveId == field);
        Key(ImGuiKey_A, true);
        Key(ImGuiKey_Delete);
    }
    void Submit() { Key(ImGuiKey_Enter, true); }
    std::string SentBody() {
        const std::vector<std::string> all = bodies.Snapshot();
        REQUIRE_FALSE(all.empty());
        return nlohmann::json::parse(all.back())["body"];
    }
    std::size_t Sent() { return bodies.Snapshot().size(); }
};

bool Has(const std::string& text, const char* what) { return text.find(what) != std::string::npos; }

} // namespace

TEST_CASE("Report dialog: what was typed is sent, with the parts of that moment") {
    Dialog t;
    t.Open();
    t.Type("it broke");
    t.Submit();
    CHECK(t.S().bugReportInFlight);
    t.threads.RunAll();
    CHECK_FALSE(t.S().bugReportInFlight);
    CHECK_FALSE(t.S().showBugReport);
    CHECK(Has(t.SentBody(), "### Description\n\nit broke\n"));
    CHECK(Has(t.SentBody(), "private-log-line"));
    CHECK(t.S().bugReportDoc.OwnText.empty());
}

TEST_CASE("Report dialog: an emptied part stays out, also after it is opened again (#3173, #3174)") {
    Dialog t;
    t.Open();
    t.Type("it broke");
    t.ShowPreview();
    t.threads.RunAll();
    t.Draw();
    REQUIRE(Has(t.Part(ReportPartId::Log).Text, "private-log-line"));
    t.EmptyPart(ReportPartId::Log);
    REQUIRE(t.Part(ReportPartId::Log).Text.empty());
    SUBCASE("sent at once") {}
    SUBCASE("asked for again while open") { t.Open(); }
    SUBCASE("closed and opened again") {
        t.Close();
        t.Open();
    }
    t.Submit();
    t.threads.RunAll();
    CHECK(Has(t.SentBody(), "it broke"));
    CHECK_FALSE(Has(t.SentBody(), "private-log-line"));
}

TEST_CASE("Report dialog: text typed while the parts are made is sent (#3235)") {
    Dialog t;
    t.Open();
    t.Type("it");
    t.ShowPreview();
    REQUIRE(t.S().bugReportDoc.PartsState == ReportPartsState::Making);
    t.Type(" broke");
    t.Submit();
    CHECK_FALSE(t.S().bugReportInFlight); // not before it is known what would be sent
    t.threads.RunAll();
    t.Draw();
    t.S().bugReportOpenLatch = true; // the caret, which Ctrl+Enter took out
    t.Draw();
    t.Submit();
    t.threads.RunAll();
    CHECK(Has(t.SentBody(), "it broke"));
}

TEST_CASE("Report dialog: an unshown, unedited report gets a fresh log when it is opened again") {
    Dialog t;
    t.Open();
    t.ShowPreview();
    t.threads.RunAll();
    t.Close();
    LOG_INFO("later-log-line");
    t.Open();
    t.Draw();
    t.threads.RunAll();
    CHECK(Has(t.Part(ReportPartId::Log).Text, "later-log-line"));
}

TEST_CASE("Report dialog: one send at a time, however it is opened and closed (#3233)") {
    Dialog t;
    t.Open();
    t.Type("first");
    t.Submit();
    REQUIRE(t.threads.Tasks.size() == 1);
    t.Open(); // while open
    t.Submit();
    t.Close();
    t.Open(); // and after the title bar's X
    CHECK(t.S().bugReportInFlight);
    t.Type(" and more"); // the text belongs to the running send
    t.Submit();
    CHECK(t.threads.Tasks.size() == 1);
    CHECK(t.S().bugReportDoc.OwnText == "first");
    t.threads.RunAll();
    CHECK(t.Sent() == 1);
    CHECK_FALSE(t.S().bugReportInFlight);
}

TEST_CASE("Report dialog: a failure ends the send and keeps the text, also with the dialog closed (#3232, #3233)") {
    Dialog t;
    SmatchetToastManager::Instance().ClearHistory();
    t.relay.ScriptStatus("/", 400, "POST");
    t.Open();
    t.Type("it broke");
    bool closed = false;
    SUBCASE("open") { t.Submit(); }
    SUBCASE("closed meanwhile") {
        t.Submit();
        t.Close();
        closed = true;
    }
    SUBCASE("no thread") {
        t.threads.NoThreads = true;
        t.Submit();
    }
    t.threads.RunAll();
    CHECK_FALSE(t.S().bugReportInFlight);
    CHECK(t.S().bugReportDoc.OwnText == "it broke");
    CHECK(t.S().showBugReport != closed);
    const std::vector<ToastHistoryEntry>& toasts = SmatchetToastManager::Instance().History();
    CHECK(toasts.size() == (closed ? 1u : 0u)); // with the dialog open, its banner says it
    t.Open();
    REQUIRE(t.S().bugReportResult != nullptr); // the banner is there
    CHECK_FALSE(t.S().bugReportResult->Ok);
}

TEST_CASE("Report dialog: the parts that cannot be made do not block the person's text (#3232)") {
    Dialog t;
    t.Open();
    t.Type("it broke");
    t.threads.NoThreads = true;
    t.ShowPreview();
    CHECK(t.S().bugReportPartsFailed);
    t.threads.NoThreads = false;
    t.S().bugReportOpenLatch = true;
    t.Draw();
    t.Submit();
    t.threads.RunAll();
    CHECK(t.SentBody() == "### Description\n\nit broke\n\n");
}

TEST_CASE("Report dialog: crash data goes with the crash report only (#3234)") {
    Dialog t;
    t.S().bugReportDoc.Crash.Reason = "access violation";
    t.S().bugReportDoc.Crash.LogTail = "crashed-log-line";
    t.S().bugReportCrashDumpPath = t.env.Dir() + "/none.dmp";
    t.Open();
    CHECK(Has(t.S().bugReportDoc.OwnText, "closed unexpectedly"));
    t.threads.RunAll(); // the preview is open: the crash summary is shown
    REQUIRE(Has(t.Part(ReportPartId::CrashSummary).Text, "crashed-log-line"));
    t.Draw();
    t.Submit();
    t.threads.RunAll();
    CHECK(Has(t.SentBody(), "crashed-log-line"));

    t.Open();
    CHECK(t.S().bugReportDoc.OwnText.empty());
    CHECK(t.S().bugReportCrashDumpPath.empty());
    t.Type("something else");
    t.threads.RunAll(); // the preview is still open
    t.Draw();
    t.Submit();
    t.threads.RunAll();
    REQUIRE(t.Sent() == 2);
    CHECK_FALSE(Has(t.SentBody(), "crashed-log-line"));
    CHECK_FALSE(Has(t.SentBody(), "Crash summary"));
}

TEST_CASE("Report dialog: the screenshot is taken without the dialog, then the report goes out") {
    Dialog t;
    t.Open();
    t.Type("it broke");
    t.S().bugReportInclScreenshot = true;
    t.Submit(); // and some frames more: the capture was asked for
    REQUIRE(t.S().bugReportInFlight);
    CHECK(t.S().requestScreenshotBugReport);
    CHECK(t.threads.Tasks.empty());
    SUBCASE("captured") {
        t.S().bugReportShotRedacted = true;
        t.S().bugReportShotReady = true;
        t.Draw();
        t.threads.RunAll();
        CHECK(Has(t.SentBody(), "it broke"));
        CHECK(Has(t.SentBody(), "screenshot could not be read")); // this test made no file
    }
    SUBCASE("captured without redaction") {
        t.S().bugReportShotReady = true;
        t.Draw();
        t.threads.RunAll();
        CHECK_FALSE(t.S().bugReportInFlight);
        CHECK(t.Sent() == 0);
        CHECK(t.S().bugReportDoc.OwnText == "it broke");
        REQUIRE(t.S().bugReportResult != nullptr);
        CHECK_FALSE(t.S().bugReportResult->Error.empty());
    }
    SUBCASE("never captured") {
        t.S().bugReportShotDeadline = -1.0;
        t.Draw();
        CHECK_FALSE(t.S().bugReportInFlight);
        CHECK(t.Sent() == 0);
        CHECK(t.S().bugReportDoc.OwnText == "it broke");
        REQUIRE(t.S().bugReportResult != nullptr);
        CHECK_FALSE(t.S().requestScreenshot);
    }
}

TEST_CASE("Report dialog: asked for from outside, it does not close a modal and what was typed in it") {
    Dialog t;
    t.Open();
    bool openModal = true;
    bool modalShown = false;
    const auto frame = [&]() {
        t.gui.Frame([&]() {
            SmatchetBugReportUi_Draw(t.threads, t.meta, *t.session);
            if (openModal) {
                ImGui::OpenPopup("Other");
                openModal = false;
            }
            modalShown = ImGui::BeginPopupModal("Other");
            if (modalShown) {
                ImGui::EndPopup();
            }
        });
    };
    frame();
    frame();
    REQUIRE(modalShown);
    SmatchetBugReportUi_Open(*t.session, false);
    frame();
    frame();
    CHECK(modalShown);
    CHECK_FALSE(t.S().bugReportOpenLatch);
}

TEST_CASE("Report dialog: a report that is too long is not sent and not cut") {
    Dialog t;
    t.S().bugReportDoc.OwnText.assign(smatchet::diagnostics::kMaxReportBytes, 'x');
    t.Open();
    t.Submit();
    CHECK(t.threads.Tasks.empty());
    CHECK(t.S().bugReportDoc.OwnText.size() == smatchet::diagnostics::kMaxReportBytes);
}

TEST_CASE("Report dialog: asking for it again never ticks the screenshot the person took out") {
    UiDrawSession d;
    SmatchetBugReportUi_Open(d, true);
    CHECK(d.bugReportInclScreenshot);
    d.bugReportInclScreenshot = false;
    SmatchetBugReportUi_Open(d, true);
    CHECK_FALSE(d.bugReportInclScreenshot);
    d.showBugReport = false;
    SmatchetBugReportUi_Open(d, true); // a new report
    CHECK(d.bugReportInclScreenshot);
    SmatchetBugReportUi_Open(d, false);
    CHECK_FALSE(d.bugReportInclScreenshot);
}
