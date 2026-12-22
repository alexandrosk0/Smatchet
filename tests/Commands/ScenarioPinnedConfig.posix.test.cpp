// The session state the screenshot scenarios pin: when it is put back after OnFinish or a cancel, and what a config
// save issued in between would write.

#include <doctest/doctest.h>

#include "AppController.h"
#include "Commands/Command.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/ProbeScenario.h"
#include "Commands/Scenarios/ScenarioCaptureQuiesce.h"
#include "Config/TrackerConfigSaveRepair.h"
#include "SmatchetThemeIds.h"
#include "SmatchetUiSession.h"
#include "../support/TestEnvGuard.h"

#include <nlohmann/json.hpp>

#include <memory>
#include <string>

extern UiDrawSession g_ui;
std::unique_ptr<smatchet::cmd::IScenario> MakeCodeSyntaxColoringScenario();
std::unique_ptr<smatchet::cmd::IScenario> MakeCommandPaletteFuzzyScenario();
std::unique_ptr<smatchet::cmd::IScenario> MakeDockGapSentinelScenario();
std::unique_ptr<smatchet::cmd::IScenario> MakeThemeSwitchRoundtripScenario();

namespace {

// What a config save issued now would write.
TrackerConfig SavedImage() {
    TrackerConfig image = g_ui.cfg;
    smatchet::config_repair::ApplyTrackerConfigRepairs(image);
    return image;
}

// Puts the session fields the scenarios touch back, whatever the case did.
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

void Start(smatchet::cmd::IScenario& scenario, AppController& app) {
    nlohmann::json args = nlohmann::json::object();
    args["screenshotPath"] = "pinned-config.png";
    std::string err;
    scenario.OnStart(app, args, err);
    REQUIRE(err.empty());
}

} // namespace

TEST_CASE("command-palette-fuzzy: the forced reachable latch, in the session and in a config save") {
    smatchet_tests::TestEnvGuard env;
    const SessionFields fields;
    AppController app;
    g_ui.cfg.BackendHasBeenReachable = false;

    std::unique_ptr<smatchet::cmd::IScenario> scenario = MakeCommandPaletteFuzzyScenario();
    Start(*scenario, app);
    CHECK(g_ui.cfg.BackendHasBeenReachable);
    CHECK(SavedImage().BackendHasBeenReachable); // a save during the run writes the forced value

    SUBCASE("finish: released inside OnFinish, before the captured frame is drawn") { scenario->OnFinish(app); }
    SUBCASE("cancel") { scenario->OnCancel(app); }

    CHECK_FALSE(g_ui.cfg.BackendHasBeenReachable);
    g_ui.cfg.BackendHasBeenReachable = true;
    CHECK(SavedImage().BackendHasBeenReachable);
}

TEST_CASE("theme-switch-roundtrip: the scenario's theme, in the session and in a config save") {
    smatchet_tests::TestEnvGuard env;
    const SessionFields fields;
    AppController app;
    g_ui.cfg.Theme = ThemeId::NortonCommander;

    std::unique_ptr<smatchet::cmd::IScenario> scenario = MakeThemeSwitchRoundtripScenario();
    Start(*scenario, app);
    CHECK(g_ui.cfg.Theme == ThemeId::SmatchetDark);
    CHECK(SavedImage().Theme == ThemeId::SmatchetDark); // a save during the run writes the scenario's theme

    SUBCASE("finish: the user's theme never comes back") {
        scenario->OnFinish(app);
        scenario.reset();
        smatchet::cmd::RunPendingPostCaptureRestore();
        CHECK(g_ui.cfg.Theme == ThemeId::SmatchetDark);
    }
    SUBCASE("cancel") {
        scenario->OnCancel(app);
        CHECK(g_ui.cfg.Theme == ThemeId::NortonCommander);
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
            CAPTURE(scenario->Name());
            CAPTURE(cancel);
            Start(*scenario, app);
            smatchet::cmd::QuiesceCaptureFrame(); // each OnFrame makes this call; there is no ImGui frame here
            CHECK_FALSE(g_ui.cfg.UpdateCheckEnabled);
            CHECK(SavedImage().UpdateCheckEnabled);

            if (cancel) {
                scenario->OnCancel(app);
            } else {
                scenario->OnFinish(app); // lifts it at once, before the captured frame is drawn
            }

            CHECK(g_ui.cfg.UpdateCheckEnabled);
            g_ui.cfg.UpdateCheckEnabled = false; // the user turns the check off: no hook may be left to undo that
            CHECK_FALSE(SavedImage().UpdateCheckEnabled);
        }
    }
}

TEST_CASE("ScenarioRunner::Start: a restore still queued by a scenario that finished earlier in the same frame") {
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

    bool pinnedAtStart = false;
    smatchet::cmd::ScenarioRunner runner;
    runner.RegisterFactory("reads-the-pin", [&pinned, &pinnedAtStart]() -> std::unique_ptr<smatchet::cmd::IScenario> {
        return smatchet::cmd::MakeProbeScenario(
            "reads-the-pin", nullptr, [&pinned, &pinnedAtStart](IAppScenarioHost&) { pinnedAtStart = pinned; }, 1);
    });
    REQUIRE(runner.Start("reads-the-pin", nlohmann::json::object(), ctx).Ok);
    CHECK(pinnedAtStart); // the new scenario starts on the previous one's pins
    CHECK(releases == 0);

    smatchet::cmd::RunPendingPostCaptureRestore(); // the next frame's drain
    CHECK(releases == 1);
    runner.Cancel();
}
