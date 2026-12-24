// The UI session's pane layout and smatchet_panes.json (#2898), through the real EnsurePanesLoaded and PersistPanes: a
// first run is saved, and panes that are defaults because a file could not be read never replace the user's file.
// Linked into SmatchetCommandsTests, which has the UI session code. The save worker is not running, so a queued save is
// written at once.

#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "Ui/SmatchetGridPaneWindows.h"
#include "Ui/SmatchetUiSession.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

namespace {

constexpr std::uintmax_t kOverCap = 64u * 1024u * 1024u + 1u; // over the read cap: unreadable on every platform

const char* const kPanes =
    R"({"version":1,"focused_pane_id":"p2","panes":[{"id":"p1","title":"A","backend_key":"Jira","view_id":"mine"},)"
    R"({"id":"p2","title":"B","backend_key":"Jira","view_id":"mine"}]})";

void WritePanes() {
    std::ofstream f(ConfigManager::GetPanesPath(), std::ios::binary | std::ios::trunc);
    f << kPanes;
    REQUIRE(f.good());
}

std::string PanesOnDisk() {
    std::ifstream f(ConfigManager::GetPanesPath(), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

std::unique_ptr<UiDrawSession> LoadedSession() {
    auto d = std::make_unique<UiDrawSession>();
    d->cfg.TrackerType = "Jira";
    d->cfgInitialized = true;
    SmatchetGridPaneWindows::EnsurePanesLoaded(*d);
    return d;
}

bool TakeUnreadablePanesWarning() {
    ConfigManager::StartupConfigWarning warning;
    bool found = false;
    while (ConfigManager::TakeLayoutFileWarning(warning)) {
        found = found || (warning.Unreadable && warning.FileName == "smatchet_panes.json");
    }
    return found;
}

} // namespace

TEST_CASE("pane layout session: a first run saves its one pane (#2898)") {
    smatchet_tests::TestEnvGuard env;
    const std::unique_ptr<UiDrawSession> d = LoadedSession();
    REQUIRE(d->gridPanes.size() == 1u);
    const PersistentPanesFile saved = ConfigManager::LoadPanesFromDisk();
    REQUIRE(saved.Panes.size() == 1u);
    CHECK(saved.Panes[0].Id == d->gridPanes[0].id);
}

TEST_CASE("pane layout session: defaults for an unreadable panes file never replace it (#2898)") {
    smatchet_tests::TestEnvGuard env;
    (void)TakeUnreadablePanesWarning();
    WritePanes();
    ghc::filesystem::resize_file(ConfigManager::GetPanesPath(), kOverCap);
    const std::unique_ptr<UiDrawSession> d = LoadedSession();
    CHECK(d->gridPanes.size() == 1u);
    CHECK(TakeUnreadablePanesWarning());

    ghc::filesystem::resize_file(ConfigManager::GetPanesPath(), std::string(kPanes).size()); // readable again
    SmatchetGridPaneWindows::PersistPanes(*d, false);
    CHECK(PanesOnDisk() == kPanes);
}

TEST_CASE("pane layout session: a layout change is saved, but not while the views are stand-ins (#2898)") {
    smatchet_tests::TestEnvGuard env;
    WritePanes();
    const std::unique_ptr<UiDrawSession> d = LoadedSession();
    REQUIRE(d->gridPanes.size() == 2u);
    d->gridPanes[0].viewId = "default_view"; // as the sync with default views would rebind it
    d->gridPanesDirty = true;
    SmatchetGridPaneWindows::DrainPanesSaveIfDue(*d, true);
    CHECK(PanesOnDisk() == kPanes);

    d->gridPanesDirty = true;
    SmatchetGridPaneWindows::DrainPanesSaveIfDue(*d, false);
    REQUIRE(ConfigManager::LoadPanesFromDisk().Panes.size() == 2u);
    CHECK(ConfigManager::LoadPanesFromDisk().Panes[0].ViewId == "default_view");
}

TEST_CASE("pane layout session: no first-run save while the views file cannot be read (#2898)") {
    smatchet_tests::TestEnvGuard env;
    { std::ofstream(ConfigManager::GetViewsPath(), std::ios::binary) << "{}"; }
    ghc::filesystem::resize_file(ConfigManager::GetViewsPath(), kOverCap);
    const std::unique_ptr<UiDrawSession> d = LoadedSession();
    CHECK(d->gridPanes.size() == 1u);
    CHECK_FALSE(ghc::filesystem::exists(ConfigManager::GetPanesPath()));
}
