// What a config file that exists but gives no settings does today (#2646),
// pinned before the fix: a read that fails is taken for "no file", without a
// word, and the next write of any kind replaces the user's file.
//
// The unreadable case uses a file over the 64 MiB read cap: it takes the same
// path as a failed open or read, and works on every platform and as root (which
// ignores file modes).

#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>

namespace {

namespace fs = ghc::filesystem;

const char* const kUserConfig =
    R"({"tracker_type":"Jira","domain":"mine.example","read_only_mode":false,"saved_by_user":"keep me"})";
constexpr std::uintmax_t kOverCap = 64u * 1024u * 1024u + 1u;

void WriteConfigFile(const std::string& content) {
    {
        std::ofstream f(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc);
        f << content;
        REQUIRE(f.good());
    }
    ConfigManager::InvalidateCache();
}

nlohmann::json ConfigOnDisk() {
    std::ifstream f(ConfigManager::GetConfigPath(), std::ios::binary);
    const std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return nlohmann::json::parse(raw, nullptr, false);
}

} // namespace

TEST_CASE("an unreadable config loads as defaults without a warning, and a raw "
          "write replaces it (#2646, today)") {
    smatchet_tests::TestEnvGuard env;
    WriteConfigFile(kUserConfig);
    fs::resize_file(ConfigManager::GetConfigPath(), kOverCap);
    (void)ConfigManager::TakeStartupConfigWarning();

    const TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.Domain.empty());
    CHECK(cfg.ShowPreferencesWindow); // taken for a first run
    CHECK(ConfigManager::TakeStartupConfigWarning().empty());

    CHECK(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["one_key"] = 1; }));
    const nlohmann::json disk = ConfigOnDisk();
    CHECK(disk.value("one_key", 0) == 1);
    CHECK_FALSE(disk.contains("domain"));
    CHECK_FALSE(disk.contains("saved_by_user"));
}

TEST_CASE("a config that does not parse warns, and one whose root is no object "
          "does not (#2646, today)") {
    smatchet_tests::TestEnvGuard env;
    (void)ConfigManager::TakeStartupConfigWarning();
    WriteConfigFile(R"({"domain":"mine.example", "api_tok)");
    CHECK(ConfigManager::Load().Domain.empty());
    CHECK(ConfigManager::TakeStartupConfigWarning() == "smatchet_config.json");

    WriteConfigFile(R"(["mine.example"])");
    CHECK(ConfigManager::Load().Domain.empty());
    CHECK(ConfigManager::TakeStartupConfigWarning().empty());
}
