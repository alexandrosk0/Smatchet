// A save writes what the user stored, never what one run was started with: a value from the environment or the command
// line stays out of the settings file (#3073), and a stored key this machine cannot decrypt stays in it (#2953).

#include "../support/ScopedEnvVar.h"
#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <string>
#include <vector>

namespace {

struct Override {
    const char* Name;
    const char* Value;
};

const Override kOverrides[] = {
    {"SMATCHET_BACKEND_TYPE", "GitHub"},
    {"SMATCHET_TRACKER_TYPE", "plane"},
    {"SMATCHET_MCP_PORT", "42001"},
    {"SMATCHET_MCP_ALLOW_REMOTE", "1"},
    {"SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK", "0"},
    {"SMATCHET_UPDATE_CHECK", "0"},
    {"SMATCHET_TRACKER_TOKEN", "temporary-token"},
    {"SMATCHET_TRACKER_BASE_URL", "https://env.example.com"},
    {"SMATCHET_LOG_LEVEL", "trace"},
    {"SMATCHET_DB_PATH", "/tmp/elsewhere.db"},
};

// An environment variable for the length of a scope.
class EnvScope {
  public:
    EnvScope(const char* name, const char* value) {
        vars_.Set(name, value);
        ConfigManager::InvalidateCache();
    }
    ~EnvScope() { ConfigManager::InvalidateCache(); } // the next load comes after vars_ is put back
    EnvScope(const EnvScope&) = delete;
    EnvScope& operator=(const EnvScope&) = delete;

  private:
    smatchet_tests::ScopedEnvVars vars_;
};

// An empty settings folder, and none of the overrides set.
class CleanRun {
  public:
    CleanRun() {
        for (const Override& o : kOverrides) {
            vars_.Clear(o.Name);
        }
        ConfigManager::InvalidateCache();
    }

  private:
    smatchet_tests::ScopedEnvVars vars_;
    smatchet_tests::TestEnvGuard folder_;
};

nlohmann::json ReadSettingsFile() {
    std::ifstream f(ConfigManager::GetConfigPath(), std::ios::binary);
    // SMATCHET_DEVIATION(rule=bare-json-parse-untrusted; reason=the file this test just wrote; owner=config; revisit=never)
    return nlohmann::json::parse(f);
}

void WriteSettingsFile(const nlohmann::json& j) {
    {
        std::ofstream f(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc);
        f << j.dump(4);
    }
    ConfigManager::InvalidateCache();
}

// Every field an override can reach, as text.
std::vector<std::string> OverridableValues(const TrackerConfig& cfg) {
    return {"type " + cfg.TrackerType,
            "domain " + cfg.Domain,
            "active site " + cfg.ActiveJiraDomain,
            "token " + cfg.ApiToken,
            "withheld " + std::to_string(cfg.ApiTokenWithheld),
            "plane url " + cfg.PlaneUrl,
            "plane key " + cfg.PlaneApiKey,
            "plane withheld " + std::to_string(cfg.PlaneApiKeyWithheld),
            "github url " + cfg.GitHubBaseUrl,
            "github pat " + cfg.GitHubPat,
            "linear url " + cfg.LinearBaseUrl,
            "linear key " + cfg.LinearApiKey,
            "log " + cfg.LogMinLevel,
            "port " + std::to_string(cfg.McpPort),
            "remote " + std::to_string(cfg.McpAllowRemote),
            "loopback token " + std::to_string(cfg.McpRequireTokenOnLoopback),
            "update check " + std::to_string(cfg.UpdateCheckEnabled)};
}

void StoreUserSettings(const std::string& trackerType) {
    ConfigManager::Update([&trackerType](TrackerConfig& cfg) {
        cfg.TrackerType = trackerType;
        cfg.Domain = "a.example.com";
        cfg.ActiveJiraDomain = "a.example.com";
        cfg.Email = "user@example.com";
        cfg.ApiToken = "stored-jira";
        cfg.PlaneUrl = "https://p.example.com";
        cfg.PlaneApiKey = "stored-plane";
        cfg.GitHubBaseUrl = "https://g.example.com";
        cfg.GitHubPat = "stored-github";
        cfg.LinearBaseUrl = "https://l.example.com/graphql";
        cfg.LinearApiKey = "stored-linear";
        cfg.LogMinLevel = "warn";
        cfg.McpPort = 41000;
        cfg.McpAllowRemote = false;
        cfg.McpRequireTokenOnLoopback = true;
        cfg.UpdateCheckEnabled = true;
    });
    ConfigManager::InvalidateCache();
}

// The two saves a run makes: a whole image of the live settings, and the window position at exit.
void SaveAsARunDoes() {
    TrackerConfig live = ConfigManager::Load();
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.WindowX = 123; });
}

const char* const kSecrets[][2] = {
    {"token", "token_enc"},
    {"plane_api_key", "plane_api_key_enc"},
    {"github_pat", "github_pat_enc"},
    {"linear_api_key", "linear_api_key_enc"},
    {"bugreport_github_pat", "bugreport_github_pat_enc"},
    {"mcp_auth_token", "mcp_auth_token_enc"},
    {"ai_api_key", "ai_api_key_enc"},
    {"ai_anthropic_api_key", "ai_anthropic_api_key_enc"},
    {"ai_deepseek_api_key", "ai_deepseek_api_key_enc"},
#if defined(SMATCHET_WITH_WHISPER)
    {"whisper_api_key", "whisper_api_key_enc"},
#endif
};

// Valid base64 that no Windows account can decrypt. Linux and macOS decrypt nothing.
const char* const kForeignCiphertext = "bm90IGEga2V5";

} // namespace

TEST_CASE("every environment variable that overrides a setting is tried below") {
    std::vector<std::string> tried;
    for (const Override& o : kOverrides) {
        tried.emplace_back(o.Name);
    }
    std::vector<std::string> read = smatchet::config_detail::EnvOverrideNames();
    std::sort(tried.begin(), tried.end());
    std::sort(read.begin(), read.end());
    CHECK(tried == read);
}

TEST_CASE("settings given through the environment for one run are not saved (#3073)") {
    for (const char* tracker : {"Jira", "Plane", "GitHub", "Linear"}) {
        for (const Override& o : kOverrides) {
            CAPTURE(std::string(tracker));
            CAPTURE(std::string(o.Name));
            CleanRun run;
            StoreUserSettings(tracker);
            const std::vector<std::string> before = OverridableValues(ConfigManager::Load());
            {
                const EnvScope scope(o.Name, o.Value);
                const bool changesALoad =
                    std::string(o.Name) != "SMATCHET_DB_PATH" &&
                    !(std::string(o.Name) == "SMATCHET_BACKEND_TYPE" && std::string(tracker) == "GitHub");
                CHECK((OverridableValues(ConfigManager::Load()) != before) == changesALoad);
                SaveAsARunDoes();
                CHECK((OverridableValues(ConfigManager::Load()) != before) == changesALoad);
            }
            const TrackerConfig after = ConfigManager::Load();
            CHECK(OverridableValues(after) == before);
            CHECK(after.ShowLogWindow); // the save itself landed
            CHECK(after.WindowX == 123);
            CHECK_FALSE(ReadSettingsFile().contains("db_path"));
        }
    }
}

TEST_CASE("a temporary tracker, site and token together leave the stored ones alone (#3073)") {
    CleanRun run;
    StoreUserSettings("Jira");
    const std::vector<std::string> before = OverridableValues(ConfigManager::Load());
    {
        const EnvScope type("SMATCHET_BACKEND_TYPE", "GitHub");
        const EnvScope token("SMATCHET_TRACKER_TOKEN", "temporary-token");
        const EnvScope site("SMATCHET_TRACKER_BASE_URL", "https://env.example.com");
        REQUIRE(ConfigManager::Load().GitHubPat == "temporary-token");
        SaveAsARunDoes();
        SaveAsARunDoes();
    }
    CHECK(OverridableValues(ConfigManager::Load()) == before);
}

TEST_CASE("settings given on the command line for one run are not saved (#3073)") {
    CleanRun run;
    StoreUserSettings("Jira");
    const std::vector<std::string> before = OverridableValues(ConfigManager::Load());
    ConfigManager::CliOverrides cli;
    cli.HasBackendType = true;
    cli.BackendType = "Linear";
    cli.HasMcpPort = true;
    cli.McpPort = 42002;
    cli.HasMcpAllowRemote = true;
    cli.McpAllowRemote = true;
    TrackerConfig live = ConfigManager::Load(cli);
    REQUIRE(live.McpPort == 42002);
    live.ShowLogWindow = true;
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    CHECK(OverridableValues(ConfigManager::Load()) == before);
    CHECK(ConfigManager::Load().ShowLogWindow);
}

TEST_CASE("a setting the user changes during a run with overrides is saved") {
    CleanRun run;
    StoreUserSettings("Jira");
    {
        const EnvScope token("SMATCHET_TRACKER_TOKEN", "temporary-token");
        const EnvScope port("SMATCHET_MCP_PORT", "42001");
        TrackerConfig live = ConfigManager::Load();
        live.ApiToken = "entered-by-the-user";
        live.McpPort = 43000;
        ConfigManager::Save(live);
    }
    const TrackerConfig after = ConfigManager::Load();
    CHECK(after.ApiToken == "entered-by-the-user");
    CHECK(after.McpPort == 43000);
}

TEST_CASE("a tracker type written another way by the interface is still the one from the environment (#3073)") {
    CleanRun run;
    StoreUserSettings("Jira");
    {
        const EnvScope type("SMATCHET_BACKEND_TYPE", "github");
        TrackerConfig live = ConfigManager::Load();
        live.TrackerType = ConfigManager::NormalizeViewsBackendKey(live.TrackerType); // as Preferences and panes do
        ConfigManager::Save(live);
    }
    CHECK(ConfigManager::Load().TrackerType == "Jira");
}

TEST_CASE("a stored key this machine cannot decrypt survives every save (#2953)") {
    for (const auto& secret : kSecrets) {
        CAPTURE(std::string(secret[1]));
        CleanRun run;
        WriteSettingsFile({{"read_only_mode", false},
                           {"bugreport_persist_pat", true},
                           {"domain", "a.example.com"},
                           {"token_site", "https://a.example.com"},
                           {secret[1], kForeignCiphertext}});
        SaveAsARunDoes();
        SaveAsARunDoes();
        const nlohmann::json saved = ReadSettingsFile();
        CHECK(saved.value("window_x", 0) == 123); // the save landed
        CHECK(saved.value(secret[1], std::string()) == kForeignCiphertext);
        CHECK(saved.value(secret[0], std::string()).empty());
        if (std::string(secret[0]) == "token") {
            CHECK(saved.value("token_site", std::string()) == "https://a.example.com");
        }
    }
}

TEST_CASE("a new key replaces one that cannot be decrypted, and clearing the new one clears it (#2953)") {
    CleanRun run;
    WriteSettingsFile({{"read_only_mode", false}, {"github_pat_enc", kForeignCiphertext}});
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.GitHubPat.empty());
    live.GitHubPat = "new-key";
    ConfigManager::Save(live);
    CHECK(ReadSettingsFile().value("github_pat_enc", std::string()) != kForeignCiphertext);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().GitHubPat == "new-key");

    live.GitHubPat.clear(); // the same live image, which once failed to read the old key
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().GitHubPat.empty());
    CHECK_FALSE(ReadSettingsFile().contains("github_pat_enc"));
}

TEST_CASE("an extra Jira site keeps a token this machine cannot decrypt (#2953)") {
    CleanRun run;
    WriteSettingsFile(
        {{"read_only_mode", false},
         {"domain", "a.example.com"},
         {"jira_backends", nlohmann::json::array({{{"domain", "b.example.com"}, {"token_enc", kForeignCiphertext}}})}});
    SaveAsARunDoes();
    SaveAsARunDoes();
    const nlohmann::json saved = ReadSettingsFile();
    CHECK(saved.value("window_x", 0) == 123); // the save landed
    REQUIRE(saved.contains("jira_backends"));
    REQUIRE(saved["jira_backends"].size() == 1);
    CHECK(saved["jira_backends"][0].value("token_enc", std::string()) == kForeignCiphertext);
}

TEST_CASE("a key of the wrong type does not cost the other stored keys (#2953)") {
    CleanRun run;
    WriteSettingsFile({{"read_only_mode", false}, {"token", 7}, {"github_pat", "stored-github"}});
    SaveAsARunDoes();
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().WindowX == 123); // the save landed
    CHECK(ConfigManager::Load().GitHubPat == "stored-github");
}

TEST_CASE("config.set wins over the environment's value after the user changed the setting (#3073)") {
    CleanRun run;
    StoreUserSettings("Jira");
    const EnvScope level("SMATCHET_LOG_LEVEL", "trace");
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.LogMinLevel == "trace");
    live.LogMinLevel = "debug";
    ConfigManager::Save(live);
    REQUIRE(ReadSettingsFile().value("log_min_level", std::string()) == "debug");

    ConfigManager::KeyWrite write;
    REQUIRE(ConfigManager::SetConfigKey("log_min_level", "error", ConfigManager::KeyEffect::Live, &write));
    REQUIRE(ConfigManager::ApplyKeyWrite(write, &live) == ConfigManager::KeyApply::Applied);
    CHECK(live.LogMinLevel == "trace"); // the variable still decides for this run
    ConfigManager::Save(live);
    CHECK(ReadSettingsFile().value("log_min_level", std::string()) == "error");
}

#if !defined(_WIN32) // there the key leaves the file, so the default one applies again, as it always did
TEST_CASE("a cleared key does not come back from the default settings") {
    smatchet_tests::TestEnvGuard assets; // first, so that its folder is not the one the settings go to
    const std::string assetsFolder = ConfigManager::GetUserDataDirectory();
    CleanRun run;
    struct RuntimeFolder {
        explicit RuntimeFolder(const std::string& folder) { ConfigManager::SetRuntimeAssetDirectory(folder); }
        ~RuntimeFolder() { ConfigManager::SetRuntimeAssetDirectory(""); }
    } const runtime(assetsFolder);
    std::ofstream(assetsFolder + "/default_settings.json") << R"({"github_pat": "from-defaults"})";
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.GitHubPat == "from-defaults");
    live.GitHubPat.clear();
    ConfigManager::Save(live);
    CHECK(ConfigManager::Load().GitHubPat.empty());
}
#endif
