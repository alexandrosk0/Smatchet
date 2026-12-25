// config.set against the production wiring (#2770): the real AppController as the poster and the UI's own session as
// the live config. Linked into SmatchetCommandsTests. The controller is never initialized, so this thread counts as a
// worker, the way an MCP call does, and the posted task runs when the test drains the dispatcher.

#include <doctest/doctest.h>

#include "../support/TestEnvGuard.h"

#include "AppController.h"
#include "Commands/BuiltinCommands.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IMainThreadPoster.h"
#include "ConfigManager.h"
#include "Logger.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetLiveConfigKey.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <memory>
#include <string>
#include <thread>

using smatchet::cmd::CommandContext;
using smatchet::cmd::CommandRegistry;
using smatchet::cmd::CommandSource;

namespace {

// The session is a global shared with the other cases of this binary: put back every field these cases change.
struct LoadedSessionGuard {
    const TrackerConfig Config = g_ui.cfg;
    const bool Loaded = g_ui.cfgInitialized;
    const bool ShowPerformance = g_ui.showPerformance;
    const int MaxUserChanges = g_ui.maxUserChanges;

    LoadedSessionGuard() {
        g_ui.cfg = ConfigManager::Load();
        g_ui.cfgInitialized = true;
        g_ui.showPerformance = g_ui.cfg.ShowPerformanceWindow;
        g_ui.maxUserChanges = g_ui.cfg.MaxUserChanges;
    }
    ~LoadedSessionGuard() {
        g_ui.cfg = Config;
        g_ui.cfgInitialized = Loaded;
        g_ui.showPerformance = ShowPerformance;
        g_ui.maxUserChanges = MaxUserChanges;
    }
    LoadedSessionGuard(const LoadedSessionGuard&) = delete;
    LoadedSessionGuard& operator=(const LoadedSessionGuard&) = delete;
};

bool SetKey(CommandRegistry& reg, const char* key, const char* value, bool confirmed = false) {
    CommandContext ctx;
    ctx.Source = CommandSource::Mcp;
    // The command line's own instance (`cmd config.set ... --spawn`): an MCP client of the user's window
    // may not set a connection key such as trackerType.
    ctx.FromLocalCommandLine = true;
    ctx.ConfirmedDestructive = confirmed;
    return reg.Dispatch("config.set", {{"key", key}, {"value", value}}, ctx).Ok;
}

} // namespace

TEST_CASE("AppController never drops a posted completion when droppable posts overflow its queue") {
    AppController app;
    IMainThreadPoster& poster = app;
    bool completed = false;
    poster.PostCompletionToMainThread([&completed]() { completed = true; });
    for (std::size_t i = 0; i < MainThreadDispatcher::kMaxQueueSize + 1; ++i) {
        poster.PostToMainThread([]() {});
    }
    app.DrainMainThreadOnce();
    CHECK(completed);
}

TEST_CASE("config.set reaches the running UI's session, including the copies it keeps outside the config") {
    smatchet_tests::TestEnvGuard env;
    LoadedSessionGuard session;
    AppController app;
    CommandRegistry reg;
    smatchet::cmd::RegisterBuiltinCommands(reg, app);

    const bool show = !g_ui.showPerformance;
    const std::string tracker = g_ui.cfg.TrackerType;
    REQUIRE(SetKey(reg, "showPerformance", show ? "true" : "false"));
    REQUIRE(SetKey(reg, "maxUserChanges", "77"));
    REQUIRE(SetKey(reg, "trackerType", "Plane", /*confirmed=*/true));
    app.DrainMainThreadOnce();

    CHECK(g_ui.cfg.ShowPerformanceWindow == show);
    CHECK(g_ui.showPerformance == show); // the frame copies this flag back into the config
    CHECK(g_ui.cfg.MaxUserChanges == 77);
    CHECK(g_ui.maxUserChanges == 77);
    CHECK(g_ui.cfg.TrackerType == tracker); // waits for a restart

    ConfigManager::Save(g_ui.cfg); // any unrelated settings change
    ConfigManager::InvalidateCache();
    const TrackerConfig saved = ConfigManager::Load();
    CHECK(saved.ShowPerformanceWindow == show);
    CHECK(saved.MaxUserChanges == 77);
    CHECK(saved.TrackerType == tracker); // this process keeps running on the old tracker
    CHECK(ConfigManager::LoadSaved().TrackerType == "Plane");
}

TEST_CASE("every copy the UI session keeps of a config.set key follows the config") {
    const std::unique_ptr<UiDrawSession> session = std::make_unique<UiDrawSession>();
    UiDrawSession& d = *session;
    const auto sync = [&d](const char* jsonKey) { smatchet::ui::SyncSessionWithConfigKey(d, jsonKey); };

    d.cfg.ShowPerformanceWindow = !d.showPerformance;
    sync("show_performance_window");
    CHECK(d.showPerformance == d.cfg.ShowPerformanceWindow);
    d.cfg.ShowLogWindow = !d.showLogWindow;
    sync("show_log_window");
    CHECK(d.showLogWindow == d.cfg.ShowLogWindow);

    d.cfg.GitCommitRepos = "C:/repos/one";
    sync("git_commit_repos");
    CHECK(std::string(d.gitCommitReposBuf) == "C:/repos/one");
    d.cfg.ProductionGroupKeyword = std::string(sizeof(d.productionGroupKeywordBuf) + 10, 'x'); // cut, still terminated
    sync("production_group_keyword");
    CHECK(std::string(d.productionGroupKeywordBuf) == std::string(sizeof(d.productionGroupKeywordBuf) - 1, 'x'));
    d.cfg.UserActivityDayWindow = d.userActivityDayWindow + 1;
    sync("user_activity_day_window");
    CHECK(d.userActivityDayWindow == d.cfg.UserActivityDayWindow);
    d.cfg.MaxUserChanges = d.maxUserChanges + 1;
    sync("max_user_changes");
    CHECK(d.maxUserChanges == d.cfg.MaxUserChanges);
    d.cfg.VcsFeedLayout = "separate";
    sync("vcs_feed_layout");
    CHECK(d.vcsFeedLayoutIndex == 1);
    d.cfg.VcsFeedLayout = "unified";
    sync("vcs_feed_layout");
    CHECK(d.vcsFeedLayoutIndex == 0);

    const LogLevel level = Logger::Instance().GetMinLevel();
    d.cfg.LogMinLevel = level == LogLevel::Error ? "warn" : "error";
    sync("log_min_level");
    CHECK(Logger::Instance().GetMinLevel() == (level == LogLevel::Error ? LogLevel::Warn : LogLevel::Error));
    Logger::Instance().SetMinLevel(level);
    const bool bodies = Logger::Instance().GetLogTrackerHttpBodies();
    d.cfg.LogTrackerHttpBodies = !bodies;
    sync("log_tracker_http_bodies");
    CHECK(Logger::Instance().GetLogTrackerHttpBodies() == !bodies);
    Logger::Instance().SetLogTrackerHttpBodies(bodies);
}

TEST_CASE("a zoom before the UI loaded its config changes only the font size in the file (#3091)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig saved = ConfigManager::Load();
    saved.Domain = "team.example.net";
    saved.MaxUserChanges = 77;
    saved.FontSizePt = 14;
    ConfigManager::Save(saved);
    LoadedSessionGuard session;
    g_ui.cfg = TrackerConfig(); // what the session holds before its first frame
    g_ui.cfgInitialized = false;
    AppController app;
    CommandRegistry reg;
    smatchet::cmd::RegisterBuiltinCommands(reg, app);

    CommandContext ctx;
    ctx.Source = CommandSource::Mcp;
    std::atomic<bool> ok{false};
    std::atomic<bool> done{false};
    std::thread caller([&]() {
        ok = reg.Dispatch("ui.zoom.in", nlohmann::json::object(), ctx).Ok;
        done = true;
    });
    while (!done.load()) { // the frame loop: the command waits for it
        app.DrainMainThreadOnce();
        std::this_thread::yield();
    }
    caller.join();
    CHECK(ok.load());

    ConfigManager::InvalidateCache();
    const TrackerConfig after = ConfigManager::LoadSaved();
    CHECK(after.FontSizePt == 15);
    CHECK(after.Domain == "team.example.net");
    CHECK(after.MaxUserChanges == 77);
}
