// The report dialog, drawn for real in a headless ImGui context and sending to a loopback relay.

#include <doctest/doctest.h>

#include "../support/HeadlessImGui.h"
#include "../support/HttpRequestCapture.h"
#include "../support/JiraCatalogHttpFixture.h"
#include "../support/NullAppMeta.h"
#include "../support/TestEnvGuard.h"

#include "Commands/IAppThreading.h"
#include "ConfigManager.h"
#include "Diagnostics/BugReportService.h"
#include "Logger.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetBugReportUi.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

/// Tasks wait until the test runs them, so a send can be looked at while it is under way.
class HeldThreading : public IAppThreading {
  public:
    std::vector<std::function<void()>> Tasks;

    bool IsOnUiThread() const override { return true; }
    bool HasFrameLoop() const override { return true; }
    void PostToMainThread(std::function<void()> fn) override { fn(); }
    void LaunchBackgroundTask(std::function<void()> task) override { Tasks.push_back(std::move(task)); }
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
        session->showBugReport = true;
        session->bugReportOpenLatch = true;
        session->bugReportInclScreenshot = false;
        Draw(4);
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

TEST_CASE("Report dialog: what was typed is sent, with the log of that moment") {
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
}

TEST_CASE("Report dialog: Ctrl+Enter while a report is being sent does not send it again") {
    Dialog t;
    t.Open();
    t.Type("it broke");
    t.Submit();
    t.Submit();
    CHECK(t.threads.Tasks.size() == 1);
    t.threads.RunAll();
    CHECK(t.Sent() == 1);
}

TEST_CASE("Report dialog: a refused report keeps the dialog open, with the reason") {
    Dialog t;
    t.relay.ScriptStatus("/", 400, "POST");
    t.Open();
    t.Type("it broke");
    t.Submit();
    t.threads.RunAll();
    CHECK_FALSE(t.S().bugReportInFlight);
    CHECK(t.S().showBugReport);
    REQUIRE(t.S().bugReportResult != nullptr);
    CHECK_FALSE(t.S().bugReportResult->Ok);
}
