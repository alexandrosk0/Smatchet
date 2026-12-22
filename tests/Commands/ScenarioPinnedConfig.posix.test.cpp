// The screenshot scenarios that pin a persisted TrackerConfig field: the pinned value outlives OnFinish (the captured
// frame is drawn after it), never reaches a config save, and is gone after the restore or a cancel.

#include <doctest/doctest.h>

#include "AppController.h"
#include "Commands/Scenarios/IScenario.h"
#include "Commands/Scenarios/ScenarioCaptureQuiesce.h"
#include "Config/TrackerConfigSaveRepair.h"
#include "SmatchetThemeIds.h"
#include "SmatchetUiSession.h"
#include "../support/TestEnvGuard.h"

#include <nlohmann/json.hpp>

#include <memory>
#include <string>

extern UiDrawSession g_ui;
std::unique_ptr<smatchet::cmd::IScenario> MakeCommandPaletteFuzzyScenario();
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
    ThemeId Theme = g_ui.cfg.Theme;
    ~SessionFields() {
        smatchet::cmd::RunPendingPostCaptureRestore();
        g_ui.cfg.BackendHasBeenReachable = Reachable;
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
