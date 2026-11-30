// The cold-start timeline against the real headless AppController and the real scenario registry: a launch cache
// open that opens its file sets CacheOpenBegin / CacheOpenPublished, a session-only fallback publishes no open, a
// Retry reopen sets neither, and the registered `cold-start` scenario reports the three startup spans (and no
// UiPerfMonitor rows) as result rows, or lists the marks it is missing.
// Linked into SmatchetCommandsTests (the full core archive), so the factory below is the production one.

#include <doctest/doctest.h>

#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/SmatchetScenarioRegistry.h"
#include "ConfigManager.h"
#include "Persistence/LocalCacheStatusPure.h"
#include "StartupTimeline.h"
#include "UiPerfMonitor.h"

#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

extern std::unique_ptr<smatchet::cmd::IScenario> MakeColdStartScenario();

namespace {

using smatchet::StartupMark;
using smatchet::StartupTimeline;
using smatchet::persistence::LocalCacheState;

constexpr const char* kKey = "Jira@test#1";

struct TempDbFiles {
    std::string Path;
    explicit TempDbFiles(const std::string& path) : Path(path) {}
    ~TempDbFiles() {
        for (const char* suffix : {"", "-wal", "-shm", "-journal"}) {
            std::remove((Path + suffix).c_str());
        }
    }
};

const nlohmann::json* FindRow(const nlohmann::json& rows, const std::string& name) {
    for (const nlohmann::json& row : rows) {
        if (row.value("name", std::string()) == name) {
            return &row;
        }
    }
    return nullptr;
}

bool Contains(const nlohmann::json& list, const std::string& value) {
    for (const nlohmann::json& item : list) {
        if (item.is_string() && item.get<std::string>() == value) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("cold-start timeline: a launch open that opens the file marks begin and publish") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    StartupTimeline::ResetForTest();
    StartupTimeline::Mark(StartupMark::ProcessStart);
    const std::string dir = ConfigManager::GetUserDataDirectory() + "cold_start_timeline_ready_dir/";
    ghc::filesystem::create_directories(dir);
    TempDbFiles db(dir + "cache.sqlite");
    AppController app;
    app.StartStartupCacheOpenForTest(db.Path, kKey);
    CHECK(StartupTimeline::IsMarked(StartupMark::CacheOpenBegin)); // set on the UI thread before the worker starts
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == LocalCacheState::Ready);
    REQUIRE(StartupTimeline::IsMarked(StartupMark::CacheOpenPublished));
    const double openMs = StartupTimeline::ElapsedMs(StartupMark::CacheOpenBegin, StartupMark::CacheOpenPublished);
    const double publishMs = StartupTimeline::ElapsedMs(StartupMark::ProcessStart, StartupMark::CacheOpenPublished);
    CHECK(openMs >= 0.0);
    CHECK(publishMs >= openMs);
    StartupTimeline::ResetForTest();
}

TEST_CASE("cold-start timeline: a session-only launch publishes no open, and a reopen sets neither mark") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    StartupTimeline::ResetForTest();
    StartupTimeline::Mark(StartupMark::ProcessStart);
    const std::string dir = ConfigManager::GetUserDataDirectory() + "cold_start_timeline_dir/";
    TempDbFiles db(dir + "cache.sqlite");
    AppController app;
    // The directory is missing, so the launch open degrades to session-only: a ':memory:' fallback is not a cache
    // open, so no cache_open_ms span may come out of it.
    app.StartStartupCacheOpenForTest(db.Path, kKey);
    CHECK(StartupTimeline::IsMarked(StartupMark::CacheOpenBegin));
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    REQUIRE(app.GetLocalCacheStatus().State == LocalCacheState::SessionOnly);
    CHECK_FALSE(StartupTimeline::IsMarked(StartupMark::CacheOpenPublished));

    // With no launch mark left for first-wins to hide behind, only the reopen guards keep the Retry open out of the
    // timeline: both marks must stay unset after a reopen that succeeds.
    StartupTimeline::ResetForTest();
    StartupTimeline::Mark(StartupMark::ProcessStart);
    ghc::filesystem::create_directories(dir);
    REQUIRE(app.StartReopenLocalCache().has_value());
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(20)));
    CHECK(app.GetLocalCacheStatus().State == LocalCacheState::Ready);
    CHECK_FALSE(StartupTimeline::IsMarked(StartupMark::CacheOpenBegin));
    CHECK_FALSE(StartupTimeline::IsMarked(StartupMark::CacheOpenPublished));
    StartupTimeline::ResetForTest();
}

TEST_CASE("cold-start scenario: registered, and reports the three startup spans as rows") {
    smatchet::cmd::ScenarioRunner runner;
    smatchet::cmd::RegisterAllScenarios(runner);
    const std::vector<std::string> names = runner.ListNames();
    CHECK(std::find(names.begin(), names.end(), "cold-start") != names.end());

    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    std::unique_ptr<smatchet::cmd::IScenario> scenario = MakeColdStartScenario();
    REQUIRE(scenario);
    CHECK(scenario->Name() == "cold-start");

    StartupTimeline::ResetForTest();
    std::string err;
    nlohmann::json args = nlohmann::json::object();
    args["maxFrames"] = 5;
    scenario->OnStart(app, args, err);
    CHECK(err.empty());
    CHECK_FALSE(scenario->IsDone(0)); // at least one frame
    CHECK_FALSE(scenario->IsDone(1)); // the cache is not published yet: keep waiting
    CHECK(scenario->IsDone(5));       // until maxFrames

    StartupTimeline::Mark(StartupMark::ProcessStart);
    StartupTimeline::Mark(StartupMark::CacheOpenBegin);
    StartupTimeline::Mark(StartupMark::FirstFramePresented);
    StartupTimeline::Mark(StartupMark::CacheOpenPublished);
    CHECK(scenario->IsDone(1)); // both waited-for marks are in

    // A boot-frame scope already in UiPerfMonitor (the first draw, the font atlas build) must not reach the rows:
    // its p99 / max would trip the per-frame Pillar-1 ceilings on startup frames.
    UiPerfMonitor::Instance().Reset();
    UiPerfMonitor::Instance().Record("ColdStartTest::BootFrame", std::chrono::milliseconds(500));
    UiPerfMonitor::Instance().BeginFrame();
    REQUIRE_FALSE(UiPerfMonitor::Instance().GetLastFrameRows().empty());

    const nlohmann::json out = scenario->OnFinish(app);
    UiPerfMonitor::Instance().Reset();
    REQUIRE(out.contains("rows"));
    const nlohmann::json& rows = out["rows"];
    CHECK(rows.size() == 3);
    CHECK(FindRow(rows, "ColdStartTest::BootFrame") == nullptr);
    for (const char* name : {"launch_to_first_frame_ms", "launch_to_cache_publish_ms", "cache_open_ms"}) {
        INFO("row: " << name);
        const nlohmann::json* row = FindRow(rows, name);
        REQUIRE(row != nullptr);
        CHECK((*row)["lastTotalMs"].get<double>() >= 0.0);
        CHECK((*row)["calls"].get<int>() == 1);
        CHECK_FALSE(row->contains("p99Ms")); // a once-per-process span stays out of the per-frame ceilings
        CHECK(out["timings"][name].is_number());
    }
    CHECK(out["missingMarks"].empty());
    StartupTimeline::ResetForTest();
}

TEST_CASE("cold-start scenario: a missing mark gets no row and is listed") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    AppController app;
    std::unique_ptr<smatchet::cmd::IScenario> scenario = MakeColdStartScenario();
    REQUIRE(scenario);
    StartupTimeline::ResetForTest();
    StartupTimeline::Mark(StartupMark::ProcessStart);
    StartupTimeline::Mark(StartupMark::FirstFramePresented);
    std::string err;
    scenario->OnStart(app, nlohmann::json::object(), err);

    const nlohmann::json out = scenario->OnFinish(app);
    const nlohmann::json& rows = out["rows"];
    CHECK(FindRow(rows, "launch_to_first_frame_ms") != nullptr);
    CHECK(FindRow(rows, "launch_to_cache_publish_ms") == nullptr);
    CHECK(FindRow(rows, "cache_open_ms") == nullptr);
    CHECK(out["timings"]["cache_open_ms"].is_null());
    CHECK(Contains(out["missingMarks"], "CacheOpenBegin"));
    CHECK(Contains(out["missingMarks"], "CacheOpenPublished"));
    CHECK_FALSE(Contains(out["missingMarks"], "ProcessStart"));
    StartupTimeline::ResetForTest();
}
