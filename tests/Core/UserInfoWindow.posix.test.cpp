// The User Info window over the real (headless) AppController and a scripted tracker. Covers:
//   #3278  a load cut short by closing the window is not shown as an answer; the next open loads it again
//   #3280  the groups come from the tracker of the pane the window was opened from

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/HeadlessImGui.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "ConfigManager.h"
#include "GridLiveContext.h"
#include "Ui/SmatchetUiSession.h"
#include "Ui/SmatchetUserInfoUi.h"

#include "imgui.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

/// Its first activity scan runs until it is cancelled and then returns what it had: nothing, and no error, as the
/// Jira scan does.
class ActivityBackend : public smatchet_tests::FakeTrackerClient {
  public:
    ActivityBackend() { EnableActivity(true); }

    Result<std::vector<TrackerActivityEntry>, TrackerError>
    FetchUserActivity(const TrackerConfig& /*cfg*/, const std::string& /*accountId*/, const std::string& /*dayFrom*/,
                      const std::string& /*dayTo*/, const std::string& /*projectScope*/,
                      TrackerActivityProgress& /*progress*/) override {
        const int call = ++ActivityCalls;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (HoldFirstScan && call == 1 && !Cancelled.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ++ActivityReturns;
        return Result<std::vector<TrackerActivityEntry>, TrackerError>::Ok({});
    }
    void ClearUserActivity() override { Cancelled.store(true); }

    Result<std::vector<std::string>, TrackerError> FetchUserGroupNames(const TrackerConfig& /*cfg*/,
                                                                       const std::string& /*accountId*/) override {
        ++GroupCalls;
        return Result<std::vector<std::string>, TrackerError>::Ok({"devs"});
    }

    bool HoldFirstScan = false;
    std::atomic<bool> Cancelled{false};
    std::atomic<int> ActivityCalls{0};
    std::atomic<int> ActivityReturns{0};
    std::atomic<int> GroupCalls{0};
};

struct UserInfoFixture {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    smatchet_tests::HeadlessImGui gui;
    AppController app;
    UiDrawSession session;
    SmatchetUserInfoUi window; // last: its workers use `app`

    UserInfoFixture() {
        // A p4 that is not there answers at once, and nothing leaves the machine.
        AnnotateAnalysisConfig p4;
        p4.P4Executable = "smatchet-test-no-such-p4";
        REQUIRE(ConfigManager::SaveAnnotateAnalysis(p4));
        ConfigManager::InvalidateCache();
    }

    std::shared_ptr<ActivityBackend> AddPane(const std::string& id) {
        const auto backend = std::make_shared<ActivityBackend>();
        GridLiveContext* const pane = app.EnsurePaneContextLive(id, "Jira");
        REQUIRE(pane != nullptr);
        std::atomic_store(&pane->Backend, std::shared_ptr<ITrackerBackend>(backend));
        return backend;
    }
    void Draw() {
        gui.Frame([this]() { window.DrawWindow(app, session, &session.showUserInfo); });
    }
    bool DrawUntil(const std::function<bool()>& done) {
        for (int i = 0; i < 1000; ++i) {
            Draw();
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
};

} // namespace

TEST_CASE("User Info: activity cut short by a close is loaded again on the next open (#3278)") {
    UserInfoFixture f;
    const auto backend = f.AddPane("jira");
    backend->HoldFirstScan = true;
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->ActivityCalls.load() == 1; }));

    SUBCASE("reopened after the cancelled scan has ended") {
        f.session.showUserInfo = false;
        REQUIRE(f.DrawUntil([&]() { return backend->ActivityReturns.load() == 1; }));
        for (int i = 0; i < 20; ++i) { // the hidden window takes the cancelled scan's answer in
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            f.Draw();
        }
    }
    SUBCASE("reopened at once") {
        f.session.showUserInfo = false;
        f.Draw();
    }
    CHECK(backend->ActivityCalls.load() == 1); // nothing is asked for while the window is closed
    f.session.showUserInfo = true;
    CHECK(f.DrawUntil([&]() { return backend->ActivityCalls.load() == 2; }));
    REQUIRE(f.DrawUntil([&]() { return backend->ActivityReturns.load() == 2; }));
}

TEST_CASE("User Info: what was loaded before a close is not asked for again (#3278)") {
    UserInfoFixture f;
    const auto backend = f.AddPane("jira");
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->ActivityReturns.load() == 1 && backend->GroupCalls.load() == 1; }));
    for (int i = 0; i < 100; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        f.Draw();
    }
    f.session.showUserInfo = false;
    f.Draw();
    f.session.showUserInfo = true;
    for (int i = 0; i < 50; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        f.Draw();
    }
    CHECK(backend->ActivityCalls.load() == 1);
    CHECK(backend->GroupCalls.load() == 1);
}

TEST_CASE("User Info: the groups are asked of the pane's own tracker, not of the focused one (#3280)") {
    UserInfoFixture f;
    const auto source = f.AddPane("jira");
    const auto focused = f.AddPane("other");
    f.app.SetFocusedPane("other");
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return source->GroupCalls.load() + focused->GroupCalls.load() > 0; }));
    CHECK(source->GroupCalls.load() == 1);
    CHECK(focused->GroupCalls.load() == 0);
}
