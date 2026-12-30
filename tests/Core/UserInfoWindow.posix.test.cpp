// The User Info window over the real (headless) AppController and a scripted tracker. Covers:
//   #3278  a load cut short by closing the window is not shown as an answer; the next open loads it again
//   #3280  the groups come from the tracker of the pane the window was opened from
//   #2990  a user of one tracker site is never looked up on another one the pane, or the focused pane, shows by now

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/HeadlessImGui.h"
#include "../support/LinearTestAccounts.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "GridContextDepsAdapter.h"
#include "GridLiveContext.h"
#include "Ui/SmatchetUiSession.h"
#include "Ui/SmatchetUserInfoUi.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

/// Its first activity scan runs until it is cancelled and then returns what it had: nothing, and no error. The
/// clients return a `Cancelled` error; the window must not take either for an answer.
class ActivityBackend : public smatchet_tests::FakeTrackerClient {
  public:
    ActivityBackend() { EnableActivity(true); }

    Result<std::vector<TrackerActivityEntry>, TrackerError>
    FetchUserActivity(const TrackerConfig& cfg, const std::string& /*accountId*/, const std::string& /*dayFrom*/,
                      const std::string& /*dayTo*/, const std::string& /*projectScope*/,
                      TrackerActivityProgress& /*progress*/, const std::function<bool()>& cancelled) override {
        NoteKind(cfg);
        const int call = ++ActivityCalls;
        HoldUntilCallerEnds(cancelled);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (HoldFirstScan && call == 1 && !Cancelled.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::vector<TrackerActivityEntry> entries = Feed;
        if (HasActivity) {
            entries.emplace_back(); // no timestamp, so the day filter keeps it, and no URL
            entries.back().IssueKey = "OPS-1";
        }
        ++ActivityReturns;
        return Result<std::vector<TrackerActivityEntry>, TrackerError>::Ok(std::move(entries));
    }
    std::string BuildBrowseUrl(const TrackerConfig& /*cfg*/, const std::string& issueKey) const override {
        return BrowseBase + issueKey;
    }
    void ClearUserActivity() override { Cancelled.store(true); }

    Result<std::vector<std::string>, TrackerError>
    FetchUserGroupNames(const TrackerConfig& cfg, const std::string& /*accountId*/,
                        const std::function<bool()>& cancelled) override {
        NoteKind(cfg);
        ++GroupCalls;
        HoldUntilCallerEnds(cancelled);
        return Result<std::vector<std::string>, TrackerError>::Ok({"devs"});
    }

    /// The second read, the one a Reload starts, runs until the test lets it go.
    Result<std::vector<TrackerUser>, TrackerError> FetchGroupMembers(const TrackerConfig& cfg,
                                                                     const std::string& /*groupName*/,
                                                                     const std::function<bool()>& cancelled) override {
        NoteKind(cfg);
        const int call = ++MemberCalls;
        if (HoldMembers) {
            HoldUntilCallerEnds(cancelled);
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (call == 2 && !ReleaseMembers.load() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        TrackerUser member;
        member.AccountId = "acc-" + std::to_string(call);
        ++MemberReturns;
        if (call == FailedMemberCall) {
            return Result<std::vector<TrackerUser>, TrackerError>::Err(TrackerErrorTransport("unreachable"));
        }
        return Result<std::vector<TrackerUser>, TrackerError>::Ok({member});
    }

    bool HoldFirstScan = false;
    bool HoldLookups = false; ///< every lookup runs until its caller gives up; ClearUserActivity does not end it
    std::atomic<bool> HoldMembers{false};
    std::atomic<int> EndedByCaller{0};
    std::vector<TrackerActivityEntry> Feed;
    std::string BrowseBase = "https://tracker.example/browse/";
    bool HasActivity = false;
    int FailedMemberCall = 0;
    std::atomic<bool> Cancelled{false};
    std::atomic<int> ActivityCalls{0};
    std::atomic<int> ActivityReturns{0};
    std::atomic<int> GroupCalls{0};
    std::atomic<int> MemberCalls{0};
    std::atomic<int> MemberReturns{0};
    std::atomic<bool> ReleaseMembers{false};
    std::string ExpectedKind = "Jira";
    std::atomic<int> OtherKindCalls{0}; ///< lookups run with the settings of another tracker kind

  private:
    void HoldUntilCallerEnds(const std::function<bool()>& cancelled) {
        if (!HoldLookups && !HoldMembers.load()) {
            return;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            if (cancelled && cancelled()) {
                ++EndedByCaller;
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    void NoteKind(const TrackerConfig& cfg) {
        if (cfg.TrackerType != ExpectedKind) {
            ++OtherKindCalls;
        }
    }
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
    /// Makes `domain` the Jira site of the settings and shows it in pane `id` through `backend`.
    void ShowSite(const std::string& id, const std::string& domain, const std::shared_ptr<ActivityBackend>& backend) {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "Jira";
        cfg.Domain = domain;
        cfg.Email = "a@example.com";
        cfg.ApiToken = "token";
        ConfigManager::Save(cfg);
        session.cfg = cfg;
        GridLiveContext* const pane = app.EnsurePaneContextLive(id, "Jira");
        REQUIRE(pane != nullptr);
        (void)pane->InstallBackend(backend, smatchet::cache_keys::TrackerCacheBackendKey(cfg));
    }
    void Draw() {
        gui.Frame([this]() { window.DrawWindow(app, session, &session.showUserInfo); });
    }
    void DrawFor(int frames) {
        for (int i = 0; i < frames; ++i) {
            Draw();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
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

/// The id of the tree node of the only group, in the drawn window.
ImGuiID GroupNode(const ImGuiWindow& window) {
    const int row = 0;
    return ImHashStr("devs", 0, ImHashData(&row, sizeof(row), window.ID));
}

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

TEST_CASE("User Info: a member reload cut short by a close is asked for again on the next open") {
    UserInfoFixture f;
    const auto backend = f.AddPane("jira");
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->GroupCalls.load() == 1; }));

    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    const ImGuiID group = GroupNode(*window);
    window->StateStorage.SetInt(group, 1); // the group is expanded
    REQUIRE(f.DrawUntil([&]() { return backend->MemberReturns.load() == 1; }));
    REQUIRE(f.DrawUntil([&]() { // Reload is there once the answer is shown
        ImGui::ActivateItemByID(ImHashStr("Reload", 0, group));
        return backend->MemberCalls.load() == 2;
    }));

    f.session.showUserInfo = false;
    f.Draw();
    backend->ReleaseMembers.store(true);
    REQUIRE(f.DrawUntil([&]() { return backend->MemberReturns.load() == 2; }));
    CHECK(backend->MemberCalls.load() == 2); // nothing is asked for while the window is closed
    f.session.showUserInfo = true;
    CHECK(f.DrawUntil([&]() { return backend->MemberCalls.load() == 3; }));
    REQUIRE(f.DrawUntil([&]() { return backend->MemberReturns.load() == 3; }));
    for (int i = 0; i < 20; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        f.Draw();
    }
    CHECK(backend->MemberCalls.load() == 3); // once
}

TEST_CASE("User Info: Retry after a failed member reload asks the tracker, not the names it already has") {
    UserInfoFixture f;
    const auto backend = f.AddPane("jira");
    backend->FailedMemberCall = 2;
    backend->ReleaseMembers.store(true);
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->GroupCalls.load() == 1; }));
    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    const ImGuiID group = GroupNode(*window);
    window->StateStorage.SetInt(group, 1); // the group is expanded
    REQUIRE(f.DrawUntil([&]() {
        ImGui::ActivateItemByID(ImHashStr("Reload", 0, group));
        return backend->MemberReturns.load() == 2;
    }));
    CHECK(f.DrawUntil([&]() {
        ImGui::ActivateItemByID(ImHashStr("Retry", 0, group));
        return backend->MemberCalls.load() == 3;
    }));
}

TEST_CASE("User Info: a user is not looked up on another site the pane has moved to (#2990)") {
    UserInfoFixture f;
    const auto first = std::make_shared<ActivityBackend>();
    const auto second = std::make_shared<ActivityBackend>();
    std::string pane = "jira";
    SUBCASE("the pane itself moves") {}
    SUBCASE("the pane is closed and the focused one answers for it") {
        pane = "closed";
        REQUIRE(f.app.EnsurePaneContextLive("jira", "Jira") != nullptr);
        f.app.SetFocusedPane("jira");
    }
    f.ShowSite("jira", "first.atlassian.net", first);
    SmatchetUserInfoUi::Open(f.session, pane, "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return first->GroupCalls.load() == 1 && first->ActivityReturns.load() == 1; }));
    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    const ImGuiID group = GroupNode(*window);
    window->StateStorage.SetInt(group, 1); // the group is expanded
    REQUIRE(f.DrawUntil([&]() { return first->MemberReturns.load() == 1; }));

    const auto pressReload = [&]() { ImGui::ActivateItemByID(ImHashStr("Reload", 0, group)); };
    f.ShowSite("jira", "second.atlassian.net", second);
    for (int i = 0; i < 50; ++i) {
        f.Draw();
        pressReload();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    f.session.showUserInfo = false; // nor by a reopen
    f.Draw();
    f.session.showUserInfo = true;
    f.DrawFor(20);
    CHECK(second->GroupCalls.load() + second->MemberCalls.load() + second->ActivityCalls.load() == 0);
    CHECK(first->MemberCalls.load() == 1);

    // Back on the user's site the names can be reloaded again.
    first->ReleaseMembers.store(true);
    f.ShowSite("jira", "first.atlassian.net", first);
    CHECK(f.DrawUntil([&]() {
        pressReload();
        return first->MemberCalls.load() == 2;
    }));
    CHECK(first->GroupCalls.load() == 1);
}

TEST_CASE("User Info: a Linear user who becomes known is no move to another site, another user is one") {
    UserInfoFixture f;
    const auto backend = std::make_shared<ActivityBackend>();
    backend->ExpectedKind = "Linear";
    backend->ReleaseMembers.store(true);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_user";
    ConfigManager::Save(cfg);
    GridLiveContext* const pane = f.app.EnsurePaneContextLive("linear", "Linear");
    REQUIRE(pane != nullptr);
    const std::string before = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    (void)pane->InstallBackend(backend, before);
    SmatchetUserInfoUi::Open(f.session, "linear", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->GroupCalls.load() == 1; }));
    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    const ImGuiID group = GroupNode(*window);
    window->StateStorage.SetInt(group, 1); // the group is expanded
    REQUIRE(f.DrawUntil([&]() { return backend->MemberReturns.load() == 1; }));

    smatchet_tests::RememberTwoLinearUsers();
    bool asksAgain = true;
    SUBCASE("the same user") {}
    SUBCASE("another user") {
        cfg.LinearApiKey = "lin_api_second_user";
        ConfigManager::Save(cfg);
        asksAgain = false;
    }
    f.session.cfg = ConfigManager::Load();
    const std::string now = smatchet::cache_keys::TrackerCacheBackendKey(f.session.cfg);
    REQUIRE(now != before);
    (void)pane->InstallBackend(backend, now);
    for (int i = 0; i < 100 && backend->MemberCalls.load() < 2; ++i) {
        f.Draw();
        ImGui::ActivateItemByID(ImHashStr("Reload", 0, group));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK((backend->MemberCalls.load() == 2) == asksAgain);
    CHECK(backend->OtherKindCalls.load() == 0);
}

TEST_CASE("User Info: a load cut short by a close waits until the pane is back on the user's site (#2990)") {
    UserInfoFixture f;
    const auto first = std::make_shared<ActivityBackend>();
    const auto second = std::make_shared<ActivityBackend>();
    first->HoldFirstScan = true;
    f.ShowSite("jira", "first.atlassian.net", first);
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return first->ActivityCalls.load() == 1 && first->GroupCalls.load() == 1; }));
    f.session.showUserInfo = false;
    f.Draw();

    f.ShowSite("jira", "second.atlassian.net", second);
    f.session.showUserInfo = true;
    f.DrawFor(30);
    CHECK(first->ActivityCalls.load() == 1);
    CHECK(second->ActivityCalls.load() == 0);

    f.ShowSite("jira", "first.atlassian.net", first);
    CHECK(f.DrawUntil([&]() { return first->ActivityReturns.load() == 2; }));
    f.DrawFor(20);
    CHECK(first->ActivityCalls.load() == 2); // once
    CHECK(second->ActivityCalls.load() == 0);
}

TEST_CASE("User Info: an issue of the user's site is not used on another site the pane shows (#2990)") {
    UserInfoFixture f;
    const auto first = std::make_shared<ActivityBackend>();
    first->HasActivity = true;
    f.ShowSite("jira", "first.atlassian.net", first);
    int used = 0;
    f.session.onUserInfoAddToQuery = [&](const std::string&, const std::string&) { ++used; };
    f.app.SetOpenUrlHandler([&](const std::string&) { ++used; });
    const char* item = nullptr;
    SUBCASE("in the query") { item = "Add to view query"; }
    SUBCASE("in an address built for it") { item = "Open in browser"; }
    REQUIRE(item != nullptr);
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return first->ActivityReturns.load() == 1; }));
    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    const int row = 0;
    const ImGuiID menu = ImHashStr("act_row_menu", 0, ImHashData(&row, sizeof(row), window->ID));
    char menuName[32];
    std::snprintf(menuName, sizeof(menuName), "##Popup_%08x", menu);
    int drawnOpen = 0;
    // Keeps the row's menu open and presses `item`, until it has been used or the frames are over.
    const auto press = [&](int frames) {
        drawnOpen = 0;
        for (int i = 0; i < frames && used == 0; ++i) {
            f.gui.Frame([&]() {
                if (!ImGui::IsPopupOpen(menu, ImGuiPopupFlags_None)) {
                    ImGui::OpenPopupEx(menu);
                }
                f.window.DrawWindow(f.app, f.session, &f.session.showUserInfo);
            });
            const ImGuiWindow* const popup = ImGui::FindWindowByName(menuName);
            if (popup != nullptr && popup->Active) {
                ++drawnOpen;
                ImGui::ActivateItemByID(ImHashStr("", 0, ImHashStr(item, 0, popup->ID)));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };

    f.ShowSite("jira", "second.atlassian.net", std::make_shared<ActivityBackend>());
    press(60);
    CHECK(drawnOpen > 10);
    CHECK(used == 0);
    f.ShowSite("jira", "first.atlassian.net", first);
    press(60);
    CHECK(used == 1);
}

TEST_CASE(
    "User Info: a lookup is refused while the pane and the settings, or the caller, name different sites (#2990)") {
    UserInfoFixture f;
    const auto client = std::make_shared<ActivityBackend>();
    f.ShowSite("jira", "first.atlassian.net", client);
    const std::string firstKey = f.app.PaneCacheBackendKey("jira");
    TrackerActivityProgress progress;
    std::string wanted;
    SUBCASE("the pane has moved and the settings are saved later") {
        GridLiveContext* const pane = f.app.EnsurePaneContextLive("jira", "Jira");
        REQUIRE(pane != nullptr);
        TrackerConfig next = ConfigManager::Load();
        next.Domain = "second.atlassian.net";
        (void)pane->InstallBackend(client, smatchet::cache_keys::TrackerCacheBackendKey(next));
    }
    SUBCASE("the caller asks for a user of the site the pane showed before") {
        f.ShowSite("jira", "second.atlassian.net", client);
        wanted = firstKey;
    }
    CHECK_FALSE(f.app.FetchPaneUserGroupNames("jira", "acc-jo", wanted).has_value());
    CHECK_FALSE(f.app.FetchPaneGroupMembers("jira", "devs", false, wanted).has_value());
    CHECK_FALSE(f.app.FetchPaneUserActivity("jira", "acc-jo", "", "", "", progress, wanted).has_value());
    CHECK(client->GroupCalls.load() + client->MemberCalls.load() + client->ActivityCalls.load() == 0);

    f.ShowSite("jira", "first.atlassian.net", client);
    CHECK(f.app.FetchPaneUserGroupNames("jira", "acc-jo", firstKey).has_value());
}

TEST_CASE("User Info: a pane of another tracker than the settings name is looked up on its own one") {
    UserInfoFixture f;
    f.ShowSite("jira", "first.atlassian.net", std::make_shared<ActivityBackend>());
    TrackerConfig cfg = ConfigManager::Load();
    cfg.GitHubOwner = "acme";
    cfg.GitHubRepo = "app";
    ConfigManager::Save(cfg);
    REQUIRE(ConfigManager::Load().TrackerType == "Jira");
    cfg.TrackerType = "GitHub";
    const auto gitHub = std::make_shared<ActivityBackend>();
    gitHub->ExpectedKind = "GitHub";
    GridLiveContext* const pane = f.app.EnsurePaneContextLive("github", "GitHub");
    REQUIRE(pane != nullptr);
    (void)pane->InstallBackend(gitHub, smatchet::cache_keys::TrackerCacheBackendKey(cfg));

    const std::string key = f.app.PaneCacheBackendKey("github");
    TrackerActivityProgress progress;
    CHECK(f.app.FetchPaneUserGroupNames("github", "jo", key).has_value());
    CHECK(f.app.FetchPaneGroupMembers("github", "devs", false, key).has_value());
    CHECK(f.app.FetchPaneUserActivity("github", "jo", "", "", "", progress, key).has_value());
    CHECK(gitHub->GroupCalls.load() + gitHub->MemberCalls.load() + gitHub->ActivityCalls.load() == 3);
    CHECK(gitHub->OtherKindCalls.load() == 0);
}

TEST_CASE("User Info: closing the window ends each lookup through its own caller (#3418)") {
    UserInfoFixture f;
    const auto backend = f.AddPane("jira");
    SUBCASE("activity and groups") {
        backend->HoldLookups = true;
        SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
        REQUIRE(f.DrawUntil([&]() { return backend->ActivityCalls.load() == 1 && backend->GroupCalls.load() == 1; }));
        f.session.showUserInfo = false;
        CHECK(f.DrawUntil([&]() { return backend->EndedByCaller.load() == 2; }));
    }
    SUBCASE("the members of a group") {
        SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
        REQUIRE(f.DrawUntil([&]() { return backend->GroupCalls.load() == 1 && backend->ActivityReturns.load() == 1; }));
        backend->HoldMembers.store(true);
        ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
        REQUIRE(window != nullptr);
        window->StateStorage.SetInt(GroupNode(*window), 1); // the group is expanded
        REQUIRE(f.DrawUntil([&]() { return backend->MemberCalls.load() == 1; }));
        f.session.showUserInfo = false;
        CHECK(f.DrawUntil([&]() { return backend->EndedByCaller.load() == 1; }));
    }
}

namespace {

/// Whether the menu of activity row `row` is drawn when it is open. It is only while the row itself is.
bool RowMenuDrawn(UserInfoFixture& f, const ImGuiWindow& window, int row) {
    const ImGuiID menu = ImHashStr("act_row_menu", 0, ImHashData(&row, sizeof(row), window.ID));
    char name[32];
    std::snprintf(name, sizeof(name), "##Popup_%08x", menu);
    for (int i = 0; i < 3; ++i) {
        f.gui.Frame([&]() {
            if (!ImGui::IsPopupOpen(menu, ImGuiPopupFlags_None)) {
                ImGui::OpenPopupEx(menu);
            }
            f.window.DrawWindow(f.app, f.session, &f.session.showUserInfo);
        });
    }
    const ImGuiWindow* const popup = ImGui::FindWindowByName(name);
    const bool drawn = popup != nullptr && popup->Active;
    f.gui.Frame([&]() {
        ImGui::ClosePopupsOverWindow(nullptr, false);
        f.window.DrawWindow(f.app, f.session, &f.session.showUserInfo);
    });
    return drawn;
}

} // namespace

TEST_CASE("User Info: of a long activity list only the rows in view are drawn (#3418)") {
    UserInfoFixture f;
    const auto backend = f.AddPane("jira");
    const int rows = 3000;
    for (int i = 0; i < rows; ++i) {
        TrackerActivityEntry entry; // no timestamp, so the day filter keeps it
        entry.IssueKey = "OPS-" + std::to_string(i + 1);
        entry.ActionLabel = "description";
        entry.Details = i % 7 == 0 ? "one\ntwo\r\nthree" : "one";
        backend->Feed.push_back(std::move(entry));
    }
    ImVec2 size(900.0f, 700.0f);
    SUBCASE("in one line each") {}
    SUBCASE("in two lines each, in a narrow window") { size.x = 400.0f; }
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->ActivityReturns.load() == 1; }));
    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    ImGui::SetWindowSize(window, size);
    f.DrawFor(50); // the answer is on screen by now

    CHECK(RowMenuDrawn(f, *window, 0));
    CHECK_FALSE(RowMenuDrawn(f, *window, 1500));
    CHECK_FALSE(RowMenuDrawn(f, *window, rows - 1));
    const float height = window->ContentSize.y;
    CHECK(height > static_cast<float>(rows) * ImGui::GetFontSize());

    // The rows have one height, so the end of the list is where the clipper expects it.
    ImGui::SetScrollY(window, window->ScrollMax.y);
    f.DrawFor(3);
    CHECK(RowMenuDrawn(f, *window, rows - 1));
    CHECK_FALSE(RowMenuDrawn(f, *window, 100)); // the first rows can be drawn: one is measured, one has the keyboard
    CHECK(window->ContentSize.y == doctest::Approx(height));
}

TEST_CASE("User Info: a tooltip shows the text that an activity row cuts, and only then (#3418)") {
    UserInfoFixture f;
    const auto backend = f.AddPane("jira");
    const std::string wide(400, 'w');
    for (const std::string& details : {std::string("one\ntwo"), std::string("short"), wide}) {
        TrackerActivityEntry entry;
        entry.IssueKey = "OPS-1";
        entry.ActionLabel = "edit";
        entry.Details = details;
        backend->Feed.push_back(std::move(entry));
    }
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->ActivityReturns.load() == 1; }));
    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    ImGui::SetWindowPos(window, ImVec2(0.0f, 0.0f));
    ImGui::SetWindowSize(window, ImVec2(900.0f, 850.0f));
    f.DrawFor(50);

    const auto tooltipOver = [&](int row, const std::string& text) {
        const ImGuiID rowId =
            ImHashStr(("  OPS-1  edit  " + text).c_str(), 0, ImHashData(&row, sizeof(row), window->ID));
        for (float y = 0.0f; y < 850.0f; y += 6.0f) {
            ImGui::GetIO().AddMousePosEvent(200.0f, y);
            f.gui.Frame([&]() { f.window.DrawWindow(f.app, f.session, &f.session.showUserInfo); });
            if (ImGui::GetCurrentContext()->HoveredId == rowId) {
                f.DrawFor(40); // past the delay of the tooltip
                REQUIRE(ImGui::GetCurrentContext()->HoveredId == rowId);
                const ImGuiWindow* const tooltip = ImGui::FindWindowByName("##Tooltip_00");
                return tooltip != nullptr && tooltip->Active;
            }
        }
        FAIL("the row is not on screen");
        return false;
    };
    CHECK(tooltipOver(0, "one two"));
    CHECK_FALSE(tooltipOver(1, "short"));
    CHECK(tooltipOver(2, wide));
}

TEST_CASE("User Info: an issue opens on the user's own site while a pane of another tracker has the focus") {
    UserInfoFixture f;
    const auto own = std::make_shared<ActivityBackend>();
    own->BrowseBase = "https://own.example/browse/";
    f.ShowSite("jira", "own.atlassian.net", own);
    GridLiveContext* const other = f.app.EnsurePaneContextLive("github", "GitHub");
    REQUIRE(other != nullptr);
    const auto focused = std::make_shared<ActivityBackend>();
    focused->BrowseBase = "https://other.example/";
    (void)other->InstallBackend(focused, "GitHub");
    f.app.SetFocusedPane("github");
    TrackerConfig cfg = f.session.cfg;
    cfg.TrackerType = "GitHub"; // the settings follow the focused pane

    CHECK(f.app.BuildPaneIssueBrowseUrl("jira", cfg, "OPS-1") == "https://own.example/browse/OPS-1");
    CHECK(f.app.BuildPaneIssueBrowseUrl("closed", cfg, "OPS-1") == "https://other.example/OPS-1");
    cfg.Domain = "moved.atlassian.net"; // settings that name another site have no address for this one
    CHECK(f.app.BuildPaneIssueBrowseUrl("jira", cfg, "OPS-1").empty());
}

TEST_CASE("User Info: Reload while the tracker is offline sends nothing, and works again once it is back") {
    UserInfoFixture f;
    // The controller keeps the connectivity state once its services are wired, which opening the cache does.
    REQUIRE(f.app.OpenLocalCacheFileForTest(ConfigManager::GetUserDataDirectory() + "user_info_test.sqlite"));
    const auto backend = f.AddPane("jira");
    backend->ReleaseMembers.store(true);
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->GroupCalls.load() == 1; }));
    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    const ImGuiID group = GroupNode(*window);
    window->StateStorage.SetInt(group, 1); // the group is expanded
    REQUIRE(f.DrawUntil([&]() { return backend->MemberReturns.load() == 1; }));
    f.DrawFor(20);

    GridContextDepsAdapter connectivity(f.app);
    connectivity.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::TransportDown);
    REQUIRE(f.app.IsTrackerOffline());
    for (int i = 0; i < 30; ++i) {
        ImGui::ActivateItemByID(ImHashStr("Reload", 0, group));
        f.DrawFor(1);
    }
    CHECK(backend->MemberCalls.load() == 1);

    connectivity.SetLastTrackerConnectivityState(ITicketSyncDeps::ConnectivityState::AuthenticatedReachable);
    CHECK(f.DrawUntil([&]() { // the offline error is shown with Retry in place of Reload
        ImGui::ActivateItemByID(ImHashStr("Retry", 0, group));
        return backend->MemberCalls.load() == 2;
    }));
}

namespace {

/// The pixels of height over which the mouse meets activity row `row` under the name `label`; 0 when there is none.
int RowSpan(UserInfoFixture& f, const ImGuiWindow& window, int row, const std::string& label) {
    const ImGuiID id = ImHashStr(label.c_str(), 0, ImHashData(&row, sizeof(row), window.ID));
    int span = 0;
    for (int y = 0; y < 850; ++y) {
        ImGui::GetIO().AddMousePosEvent(200.0f, static_cast<float>(y));
        f.Draw();
        span += ImGui::GetCurrentContext()->HoveredId == id ? 1 : 0;
    }
    return span;
}

} // namespace

TEST_CASE("User Info: the activity list leaves out what is older than the day filter") {
    UserInfoFixture f;
    const auto backend = f.AddPane("jira");
    for (const char* const timestamp : {"2001-01-01T10:00:00", "", "2999-01-01T10:00:00"}) {
        TrackerActivityEntry entry;
        entry.Timestamp = timestamp;
        entry.IssueKey = "OPS-1";
        backend->Feed.push_back(std::move(entry));
    }
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->ActivityReturns.load() == 1; }));
    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    ImGui::SetWindowSize(window, ImVec2(900.0f, 850.0f));
    f.DrawFor(50);
    CHECK_FALSE(RowMenuDrawn(f, *window, 0));
    CHECK(RowMenuDrawn(f, *window, 1)); // no time of its own, so it stays
    CHECK(RowMenuDrawn(f, *window, 2));
}

TEST_CASE("User Info: how an activity row shows a text with line breaks") {
    UserInfoFixture f;
    const auto backend = f.AddPane("jira");
    TrackerActivityEntry entry;
    entry.IssueKey = "OPS-1";
    entry.ActionLabel = "edit";
    entry.Details = "one\ntwo";
    backend->Feed.push_back(std::move(entry));
    SmatchetUserInfoUi::Open(f.session, "jira", "Jo", std::string(), "acc-jo");
    REQUIRE(f.DrawUntil([&]() { return backend->ActivityReturns.load() == 1; }));
    ImGuiWindow* const window = ImGui::FindWindowByName("User Info");
    REQUIRE(window != nullptr);
    ImGui::SetWindowPos(window, ImVec2(0.0f, 0.0f));
    ImGui::SetWindowSize(window, ImVec2(900.0f, 850.0f));
    f.DrawFor(50);
    const int twoLines = static_cast<int>(ImGui::GetFontSize() * 2.0f);
    const int span = RowSpan(f, *window, 0, "  OPS-1  edit  one two"); // in one line; the tooltip has the whole text
    CHECK(span > 0);
    CHECK(span < twoLines);
}
