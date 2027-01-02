// The session state the screenshot scenarios pin: it outlives OnFinish (the captured frame is drawn after it), never
// reaches a config save, and is gone after the queued restore or a cancel.

#include <doctest/doctest.h>

#include "../../Source/Core/src/Commands/Builtin/BuiltinCommands_Internal.h"
#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/CommandRegistry.h"
#include "Commands/IMainThreadPoster.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/ProbeScenario.h"
#include "Commands/Scenarios/ScenarioCaptureQuiesce.h"
#include "Config/TrackerConfigSaveRepair.h"
#include "Interfaces/IAppScenarios.h"
#include "SmatchetThemeIds.h"
#include "SmatchetUiSession.h"
#include "../support/HeadlessImGui.h"
#include "../support/TestEnvGuard.h"

#include <nlohmann/json.hpp>

#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

std::unique_ptr<smatchet::cmd::IScenario> MakeCodeSyntaxColoringScenario();
std::unique_ptr<smatchet::cmd::IScenario> MakeCommandPaletteFuzzyScenario();
std::unique_ptr<smatchet::cmd::IScenario> MakeDockGapSentinelScenario();
std::unique_ptr<smatchet::cmd::IScenario> MakeLuaRecorderFuzzScenario();
std::unique_ptr<smatchet::cmd::IScenario> MakePriorityGridScrollScenario();
std::unique_ptr<smatchet::cmd::IScenario> MakeThemeSwitchRoundtripScenario();

namespace {

// What a config save issued now would write.
TrackerConfig SavedImage() {
    TrackerConfig image = g_ui.cfg;
    smatchet::config_repair::ApplyTrackerConfigRepairs(image);
    return image;
}

// Puts back the config fields the scenarios pin and drops their capture and palette requests, whatever the case did.
// The window-size and clear-colour requests stay set: no test in this binary reads them.
struct SessionFields {
    bool Reachable = g_ui.cfg.BackendHasBeenReachable;
    bool UpdateCheckEnabled = g_ui.cfg.UpdateCheckEnabled;
    ThemeId Theme = g_ui.cfg.Theme;
    ~SessionFields() {
        smatchet::cmd::RunPendingPostCaptureRestore();
        smatchet::cmd::RestoreCaptureQuiesce();
        g_ui.cfg.BackendHasBeenReachable = Reachable;
        g_ui.cfg.UpdateCheckEnabled = UpdateCheckEnabled;
        g_ui.cfg.Theme = Theme;
        g_ui.requestScreenshot = false;
        g_ui.requestScreenshotPath.clear();
        g_ui.requestCommandPaletteOpen = false;
        g_ui.requestCommandPaletteFilter.clear();
    }
};

// This build has no Lua, so the real controller refuses a Lua cell provider; a scenario that needs one starts here.
class LuaProviderHost : public AppController {
  public:
    bool ScenarioRegisterLuaCachedProvider(const std::string&, const std::string&, const std::vector<std::string>&,
                                           std::string&) override {
        return true;
    }
};

/// A command thread's poster: a posted task is one step of the UI thread, and `afterTask` is what comes next there.
struct UiStepPoster : IMainThreadPoster {
    std::function<void()> afterTask;
    bool IsOnUiThread() const override { return false; }
    void PostToMainThread(std::function<void()> task) override {
        task();
        afterTask();
    }
};

struct RunnerFacet : IAppScenarios {
    smatchet::cmd::ScenarioRunner runner;
    smatchet::cmd::ScenarioRunner& Scenarios() override { return runner; }
    const smatchet::cmd::ScenarioRunner& Scenarios() const override { return runner; }
};

void Start(smatchet::cmd::IScenario& scenario, AppController& app) {
    nlohmann::json args = nlohmann::json::object();
    args["screenshotPath"] = "pinned-config.png";
    std::string err;
    scenario.OnStart(app, args, err);
    REQUIRE(err.empty());
}

} // namespace

TEST_CASE("command-palette-fuzzy: the forced reachable latch is never saved and is released after the capture") {
    smatchet_tests::TestEnvGuard env;
    const SessionFields fields;
    AppController app;
    g_ui.cfg.BackendHasBeenReachable = false;

    std::unique_ptr<smatchet::cmd::IScenario> scenario = MakeCommandPaletteFuzzyScenario();
    Start(*scenario, app);
    CHECK(g_ui.cfg.BackendHasBeenReachable);
    CHECK_FALSE(SavedImage().BackendHasBeenReachable);

    SUBCASE("finish: the pin outlives OnFinish and the scenario itself") {
        scenario->OnFinish(app);
        scenario.reset();
        CHECK(g_ui.cfg.BackendHasBeenReachable);
        CHECK_FALSE(SavedImage().BackendHasBeenReachable);
        smatchet::cmd::RunPendingPostCaptureRestore();
    }
    SUBCASE("cancel") { scenario->OnCancel(app); }

    CHECK_FALSE(g_ui.cfg.BackendHasBeenReachable);
    g_ui.cfg.BackendHasBeenReachable = true; // the tracker answered: the hook must be gone, or this is lost
    CHECK(SavedImage().BackendHasBeenReachable);
}

TEST_CASE("theme-switch-roundtrip: the scenario's themes are never saved and the user's comes back after the capture") {
    smatchet_tests::TestEnvGuard env;
    const SessionFields fields;
    AppController app;
    g_ui.cfg.Theme = ThemeId::NortonCommander;

    std::unique_ptr<smatchet::cmd::IScenario> scenario = MakeThemeSwitchRoundtripScenario();
    Start(*scenario, app);
    CHECK(g_ui.cfg.Theme == ThemeId::SmatchetDark);
    CHECK(SavedImage().Theme == ThemeId::NortonCommander);

    SUBCASE("finish: the captured frame still shows the scenario's theme") {
        scenario->OnFinish(app);
        scenario.reset();
        CHECK(g_ui.cfg.Theme == ThemeId::SmatchetDark);
        CHECK(SavedImage().Theme == ThemeId::NortonCommander);
        smatchet::cmd::RunPendingPostCaptureRestore();
    }
    SUBCASE("cancel") { scenario->OnCancel(app); }

    CHECK(g_ui.cfg.Theme == ThemeId::NortonCommander);
    g_ui.cfg.Theme = ThemeId::SmatchetDark; // the user picks another theme: the hook must be gone
    CHECK(SavedImage().Theme == ThemeId::SmatchetDark);
}

TEST_CASE("theme-switch-roundtrip: warm-ups whose sum is beyond int do not end the run at its first frame") {
    smatchet_tests::TestEnvGuard env;
    const SessionFields fields;
    AppController app;
    const int most = (std::numeric_limits<int>::max)();
    std::unique_ptr<smatchet::cmd::IScenario> scenario = MakeThemeSwitchRoundtripScenario();
    nlohmann::json args = nlohmann::json::object();
    args["screenshotPath"] = "pinned-config.png";
    args["warmupA"] = most;
    args["warmupB"] = most;
    args["warmupReturn"] = 1;
    std::string error;
    scenario->OnStart(app, args, error);
    REQUIRE(error.empty());
    CHECK_FALSE(scenario->IsDone(0));
    scenario->OnCancel(app);
}

TEST_CASE("grid scroll scenarios: a scroll position beyond int stays at the end and does not wrap") {
    using Factory = std::unique_ptr<smatchet::cmd::IScenario> (*)();
    const Factory factories[] = {&MakePriorityGridScrollScenario, &MakeLuaRecorderFuzzScenario};
    smatchet_tests::TestEnvGuard env;
    const SessionFields fields;
    LuaProviderHost app;
    const int most = (std::numeric_limits<int>::max)();
    for (const Factory factory : factories) {
        std::unique_ptr<smatchet::cmd::IScenario> scenario = factory();
        CAPTURE(scenario->Name());
        nlohmann::json args = nlohmann::json::object();
        args["pixPerFrame"] = most;
        std::string error;
        scenario->OnStart(app, args, error);
        REQUIRE(error.empty());
        scenario->OnFrame(app, 0);
        scenario->OnFrame(app, 1);
        CHECK(scenario->CurrentScrollY() == most); // a negative position means "no scroll"
        scenario->OnCancel(app);
    }
}

TEST_CASE("screenshot scenarios: the update-check suppression is lifted after the run") {
    using Factory = std::unique_ptr<smatchet::cmd::IScenario> (*)();
    const Factory factories[] = {&MakeCodeSyntaxColoringScenario, &MakeCommandPaletteFuzzyScenario,
                                 &MakeDockGapSentinelScenario};
    smatchet_tests::TestEnvGuard env;
    const SessionFields fields;
    AppController app;

    for (const Factory make : factories) {
        for (const bool cancel : {false, true}) {
            g_ui.cfg.UpdateCheckEnabled = true;
            std::unique_ptr<smatchet::cmd::IScenario> scenario = make();
            const std::string name = scenario->Name(); // a copy: CAPTURE reads it on a failure, after the reset below
            CAPTURE(name);
            CAPTURE(cancel);
            Start(*scenario, app);
            smatchet::cmd::QuiesceCaptureFrame(); // each OnFrame makes this call; there is no ImGui frame here
            CHECK_FALSE(g_ui.cfg.UpdateCheckEnabled);
            CHECK(SavedImage().UpdateCheckEnabled);

            if (cancel) {
                scenario->OnCancel(app);
            } else {
                scenario->OnFinish(app);
                scenario.reset();
                CHECK_FALSE(g_ui.cfg.UpdateCheckEnabled); // still held for the captured frame
                CHECK(SavedImage().UpdateCheckEnabled);
                smatchet::cmd::RunPendingPostCaptureRestore();
            }

            CHECK(g_ui.cfg.UpdateCheckEnabled);
            g_ui.cfg.UpdateCheckEnabled = false; // the user turns the check off: no hook may be left to undo that
            CHECK_FALSE(SavedImage().UpdateCheckEnabled);
        }
    }
}

TEST_CASE("screenshot scenarios: the text caret is steady until the captured frame is drawn") {
    using Factory = std::unique_ptr<smatchet::cmd::IScenario> (*)();
    const Factory factories[] = {&MakeCodeSyntaxColoringScenario, &MakeCommandPaletteFuzzyScenario,
                                 &MakeDockGapSentinelScenario};
    smatchet_tests::TestEnvGuard env;
    const SessionFields fields;
    smatchet_tests::HeadlessImGui imgui;
    AppController app;
    const bool& blinks = ImGui::GetIO().ConfigInputTextCursorBlink;

    for (const Factory make : factories) {
        for (const bool cancel : {false, true}) {
            std::unique_ptr<smatchet::cmd::IScenario> scenario = make();
            const std::string name = scenario->Name(); // a copy: CAPTURE reads it on a failure, after the reset below
            CAPTURE(name);
            CAPTURE(cancel);
            REQUIRE(blinks);
            Start(*scenario, app);
            smatchet::cmd::QuiesceCaptureFrame();
            smatchet::cmd::QuiesceCaptureFrame();
            CHECK_FALSE(blinks);

            if (cancel) {
                scenario->OnCancel(app);
            } else {
                scenario->OnFinish(app);
                scenario.reset();
                CHECK_FALSE(blinks); // still held for the captured frame
                smatchet::cmd::RunPendingPostCaptureRestore();
            }
            CHECK(blinks);
        }
    }
}

TEST_CASE("RestoreCaptureQuiesce: the caret setting comes back to the context it was taken from") {
    const SessionFields fields;
    auto first = std::make_unique<smatchet_tests::HeadlessImGui>();
    ImGui::GetIO().ConfigInputTextCursorBlink = false; // not the default, so a restore cannot pass by writing that
    SUBCASE("a caret that was steady before stays steady") {
        smatchet::cmd::QuiesceCaptureFrame();
        smatchet::cmd::QuiesceCaptureFrame();
        smatchet::cmd::RestoreCaptureQuiesce();
        CHECK_FALSE(ImGui::GetIO().ConfigInputTextCursorBlink);
    }
    SUBCASE("the context is gone: nothing is touched") {
        smatchet::cmd::QuiesceCaptureFrame();
        first.reset();
        REQUIRE(ImGui::GetCurrentContext() == nullptr);
        smatchet::cmd::QuiesceCaptureFrame();
        smatchet::cmd::RestoreCaptureQuiesce();
    }
    SUBCASE("another context took its place: that one keeps its own setting") {
        smatchet::cmd::QuiesceCaptureFrame();
        smatchet_tests::HeadlessImGui second; // made before the first is destroyed, so the addresses differ
        ImGui::SetCurrentContext(second.ctx);
        first.reset();
        REQUIRE(ImGui::GetCurrentContext() == second.ctx);
        REQUIRE(ImGui::GetIO().ConfigInputTextCursorBlink);
        smatchet::cmd::QuiesceCaptureFrame();
        CHECK(ImGui::GetIO().ConfigInputTextCursorBlink);
        smatchet::cmd::RestoreCaptureQuiesce();
        CHECK(ImGui::GetIO().ConfigInputTextCursorBlink);
    }
}

TEST_CASE("ScenarioRunner::Start: releases the pins of a scenario that finished earlier in the same frame") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    smatchet::cmd::CommandContext ctx;
    ctx.ScenarioHost = &app;

    bool pinned = true;
    int releases = 0;
    smatchet::cmd::QueuePostCaptureRestore([&pinned, &releases]() {
        pinned = false;
        ++releases;
    });

    bool pinnedAtStart = true;
    smatchet::cmd::ScenarioRunner runner;
    runner.RegisterFactory("reads-the-pin", [&pinned, &pinnedAtStart]() -> std::unique_ptr<smatchet::cmd::IScenario> {
        return smatchet::cmd::MakeProbeScenario(
            "reads-the-pin", nullptr, [&pinned, &pinnedAtStart](IAppScenarioHost&) { pinnedAtStart = pinned; }, 1);
    });
    REQUIRE(runner.Start("reads-the-pin", nlohmann::json::object(), ctx).Ok);
    CHECK_FALSE(pinnedAtStart); // released before the new scenario's OnStart reads the session
    CHECK(releases == 1);

    smatchet::cmd::RunPendingPostCaptureRestore(); // the next frame's drain finds nothing left
    CHECK(releases == 1);
    runner.Cancel();
}

// The command palette a scenario opens ranks recent commands first and reads them once, on the next frame.
TEST_CASE("scenario.run: is a recent command by the time the UI thread goes on after starting the scenario") {
    smatchet_tests::TestEnvGuard env;
    AppController app;
    RunnerFacet scenarios;
    scenarios.runner.RegisterFactory("starts", []() -> std::unique_ptr<smatchet::cmd::IScenario> {
        return smatchet::cmd::MakeProbeScenario("starts", nullptr, [](IAppScenarioHost&) {}, 1);
    });
    smatchet::cmd::CommandRegistry reg;
    UiStepPoster poster;
    std::vector<std::string> recentsOnNextFrame;
    poster.afterTask = [&reg, &recentsOnNextFrame]() { recentsOnNextFrame = reg.Recents(8); };
    smatchet::cmd::RegisterScenarioCommands(reg, scenarios, poster);

    smatchet::cmd::CommandContext ctx;
    ctx.ScenarioHost = &app;
    ctx.ConfirmedDestructive = true;
    nlohmann::json args = nlohmann::json::object();
    std::vector<std::string> expected;
    SUBCASE("started") {
        args["name"] = "starts";
        expected.push_back("scenario.run");
        CHECK(reg.Dispatch("scenario.run", args, ctx).Ok);
    }
    SUBCASE("started, by a caller that keeps it out of the recent commands") {
        args["name"] = "starts";
        ctx.RecordRecent = false;
        CHECK(reg.Dispatch("scenario.run", args, ctx).Ok);
    }
    SUBCASE("refused: a run that did not start is not recent") {
        args["name"] = "no-such-scenario";
        CHECK_FALSE(reg.Dispatch("scenario.run", args, ctx).Ok);
    }
    CHECK(recentsOnNextFrame == expected);
    CHECK(reg.Recents(8) == expected); // once, not twice
    scenarios.runner.Cancel();
}
