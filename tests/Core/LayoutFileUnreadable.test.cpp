// smatchet_views.json and smatchet_panes.json when they exist but cannot be read (#2898).
//
// Listed in SmatchetTests (all platforms' full suite) and SmatchetCommandsTests (the one that runs on Linux).

#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>

#include <cstdint>
#include <fstream>
#include <string>

namespace {

constexpr std::uintmax_t kOverCap = 64u * 1024u * 1024u + 1u; // over the read cap: unreadable on every platform

void MakeUnreadable(const std::string& path, const std::string& content) {
    {
        std::ofstream f(path, std::ios::binary | std::ios::trunc);
        f << content;
        REQUIRE(f.good());
    }
    ghc::filesystem::resize_file(path, kOverCap);
}

} // namespace

TEST_CASE("characterization of #2898: loading an unreadable views or panes file replaces it with defaults") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    MakeUnreadable(ConfigManager::GetViewsPath(), R"({"version":2,"backends":{}})");
    MakeUnreadable(ConfigManager::GetPanesPath(), R"({"version":1,"panes":[]})");

    (void)ConfigManager::LoadViewsOrBootstrap(cfg);
    CHECK(ghc::filesystem::file_size(ConfigManager::GetViewsPath()) < kOverCap);
    (void)ConfigManager::LoadPanesOrBootstrap(cfg);
    CHECK(ghc::filesystem::file_size(ConfigManager::GetPanesPath()) < kOverCap);
}
