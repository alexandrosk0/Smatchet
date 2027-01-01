// Two Smatchets use one settings folder (DAT-07): a save must not put back what the other one changed since this
// process read the file. The second instance is played by writing the settings file directly.

#include "../../Source/Core/src/Config/ConfigManager_Internal.h" // ReadStoredSecret
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "NonAsciiFolder.h"
#include "ScopedEnvVar.h"
#include "TestEnvGuard.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>

namespace {

nlohmann::json StoredSettings() {
    std::ifstream file(ConfigManager::GetConfigPath(), std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    return nlohmann::json::parse(text, nullptr, false);
}

void WriteText(const std::string& text) {
    std::ofstream(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc) << text;
}

// This process does not learn of it, as it would not of another instance's write.
void OtherInstanceChanges(const std::function<void(nlohmann::json&)>& change) {
    nlohmann::json j = StoredSettings();
    REQUIRE(j.is_object());
    change(j);
    WriteText(j.dump(4));
}

// A secret the other instance enters. Plain text is read on every platform.
void PutSecret(nlohmann::json& holder, const std::string& plainKey, const std::string& value) {
    holder.erase(plainKey + "_enc");
    holder[plainKey] = value;
}

std::string StoredSecret(const nlohmann::json& holder, const std::string& plainKey) {
    namespace detail = smatchet::config_detail;
    const detail::SecretCodec codec{detail::ProtectSecretForConfig, detail::UnprotectSecretFieldFromConfig};
    const std::string encKey = plainKey + "_enc";
    return detail::ReadStoredSecret(holder, plainKey.c_str(), encKey.c_str(), detail::PlatformSecretStorage(), codec)
        .Value;
}

// What the user of this instance sees, with everything it stored at its start.
TrackerConfig StartWith(const std::function<void(TrackerConfig&)>& settings) {
    ConfigManager::Update(settings);
    ConfigManager::InvalidateCache();
    return ConfigManager::Load();
}

void StoreTwoSites(TrackerConfig& cfg) {
    cfg.Domain = "a.example.com";
    cfg.ActiveJiraDomain = "a.example.com";
    cfg.Email = "user@example.com";
    cfg.ApiToken = "token-a";
    cfg.JiraBackends.resize(2);
    cfg.JiraBackends[0].Domain = cfg.Domain;
    cfg.JiraBackends[0].Email = cfg.Email;
    cfg.JiraBackends[0].ApiToken = cfg.ApiToken;
    cfg.JiraBackends[1].Domain = "b.example.com";
    cfg.JiraBackends[1].ApiToken = "token-b";
}

// The row of an extra Jira site; null when there is none.
nlohmann::json StoredSite(const nlohmann::json& settings, const std::string& domain) {
    const auto rows = settings.find("jira_backends");
    if (rows != settings.end()) {
        for (const nlohmann::json& row : *rows) {
            if (row.value("domain", "") == domain) {
                return row;
            }
        }
    }
    return nullptr;
}

// Valid base64 that no Windows account can decrypt. Linux and macOS decrypt nothing.
const char* const kForeignCiphertext = "bm90IGEga2V5";

} // namespace

TEST_CASE("a save keeps what another instance changed since (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) { cfg.MaxUserChanges = 50; });
    OtherInstanceChanges([](nlohmann::json& j) { j["max_user_changes"] = 77; });
    live.UserActivityDayWindow = 9;
    SUBCASE("a whole save") { ConfigManager::Save(live); }
    SUBCASE("two of them") {
        ConfigManager::Save(live);
        live.ShowLogWindow = !live.ShowLogWindow;
        ConfigManager::Save(live);
    }
    SUBCASE("one that the worker writes, after a newer one replaced it in the queue") {
        smatchet::config_save::Start();
        TrackerConfig older = live;
        older.UserActivityDayWindow = 8;
        smatchet::config_save::EnqueueTrackerConfig(older);
        smatchet::config_save::EnqueueTrackerConfig(live);
        smatchet::config_save::Stop();
    }
    CHECK(StoredSettings().value("user_activity_day_window", 0) == 9);
    CHECK(StoredSettings().value("max_user_changes", 0) == 77);
}

TEST_CASE("a token another instance entered survives a save, with its site and account (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        j["domain"] = "new.example.com";
        j["active_jira_domain"] = "new.example.com";
        j["email"] = "other@example.com";
        PutSecret(j, "token", "token-new");
        j["token_site"] = "https://new.example.com";
    });
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("domain", "") == "new.example.com");
    CHECK(stored.value("email", "") == "other@example.com");
    CHECK(stored.value("token_site", "") == "https://new.example.com");
    CHECK(StoredSecret(stored, "token") == "token-new");
    CHECK(stored.value("show_log_window", !live.ShowLogWindow) == live.ShowLogWindow);
}

TEST_CASE("a key another instance entered for one this process could not decrypt survives a save (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    (void)StartWith([](TrackerConfig&) {});
    OtherInstanceChanges([](nlohmann::json& j) { j["github_pat_enc"] = kForeignCiphertext; });
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.GitHubPat.empty());
    OtherInstanceChanges([](nlohmann::json& j) { PutSecret(j, "github_pat", "new-key"); });
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "github_pat") == "new-key");
}

TEST_CASE("an extra Jira site another instance added survives a change of another one (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    REQUIRE(live.JiraBackends.size() == 2);
    OtherInstanceChanges([](nlohmann::json& j) {
        nlohmann::json row = {{"domain", "c.example.com"}};
        PutSecret(row, "token", "token-c");
        j["jira_backends"].push_back(row);
    });
    std::string tokenOfB = "token-b";
    SUBCASE("this instance changed no site") {}
    SUBCASE("it gave its own extra site a new token") {
        live.JiraBackends[1].ApiToken = "token-b2";
        tokenOfB = "token-b2";
    }
    SUBCASE("it removed its own extra site") {
        live.JiraBackends.resize(1);
        tokenOfB.clear();
    }
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    const nlohmann::json added = StoredSite(stored, "c.example.com");
    REQUIRE(added.is_object());
    CHECK(StoredSecret(added, "token") == "token-c");
    const nlohmann::json own = StoredSite(stored, "b.example.com");
    CHECK(own.is_null() == tokenOfB.empty());
    CHECK((own.is_null() || StoredSecret(own, "token") == tokenOfB));
}

TEST_CASE("an extra Jira site another instance removed does not come back (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { j.erase("jira_backends"); });
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK(StoredSite(StoredSettings(), "b.example.com").is_null());
}

TEST_CASE("keybindings another instance changed survive a save as a whole (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig&) {});
    nlohmann::json theirs;
    OtherInstanceChanges([&theirs](nlohmann::json& j) {
        nlohmann::json& bindings = j["keybindings"]["bindings"];
        REQUIRE(bindings.is_array());
        REQUIRE_FALSE(bindings.empty());
        bindings.erase(bindings.begin());
        j["bugreport_hotkey"] = "Ctrl+Alt+F9";
        theirs = j["keybindings"];
    });
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK((StoredSettings()["keybindings"] == theirs));
    CHECK(StoredSettings().value("bugreport_hotkey", "") == "Ctrl+Alt+F9");
}

TEST_CASE("a setting from the environment does not hide another instance's change of it (DAT-07)") {
    smatchet_tests::ScopedEnvVars vars;
    const smatchet_tests::TestEnvGuard env;
    (void)StartWith([](TrackerConfig& cfg) { cfg.McpPort = 41000; });
    vars.Set("SMATCHET_MCP_PORT", "42001");
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.McpPort == 42001);
    OtherInstanceChanges([](nlohmann::json& j) { j["mcp_port"] = 43000; });
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("mcp_port", 0) == 43000);
}

TEST_CASE("when both instances changed a setting, the later save wins") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) { cfg.MaxUserChanges = 50; });
    OtherInstanceChanges([](nlohmann::json& j) { j["max_user_changes"] = 77; });
    live.MaxUserChanges = 60;
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("max_user_changes", 0) == 60);
    SUBCASE("back to the value of the start") {
        OtherInstanceChanges([](nlohmann::json& j) { j["max_user_changes"] = 78; });
        live.MaxUserChanges = 50;
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("max_user_changes", 0) == 50);
    }
    SUBCASE("a command of this process changed it first") {
        ConfigManager::KeyWrite write;
        REQUIRE(ConfigManager::SetConfigKey("max_user_changes", 65, ConfigManager::KeyEffect::Live, &write));
        REQUIRE(ConfigManager::ApplyKeyWrite(write, &live) == ConfigManager::KeyApply::Applied);
        OtherInstanceChanges([](nlohmann::json& j) { j["max_user_changes"] = 78; });
        live.ShowLogWindow = !live.ShowLogWindow;
        ConfigManager::Save(live); // this instance did not touch it since its command
        CHECK(StoredSettings().value("max_user_changes", 0) == 78);
    }
}

TEST_CASE("a single instance saves every change, also one back to an earlier value") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.MaxUserChanges = 50;
    });
    live.MaxUserChanges = 60;
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("max_user_changes", 0) == 60);
    SUBCASE("through its live settings") {
        live.MaxUserChanges = 50;
        ConfigManager::Save(live);
    }
    SUBCASE("after a change that went around them") {
        ConfigManager::Update([](TrackerConfig& cfg) { cfg.MaxUserChanges = 70; });
        live.MaxUserChanges = 50;
        ConfigManager::Save(live);
    }
    SUBCASE("without having learned of a change that went around them") {
        live.MaxUserChanges = 50;
        ConfigManager::Save(live);
        REQUIRE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["max_user_changes"] = 70; }));
        ConfigManager::Save(live);
    }
    CHECK(StoredSettings().value("max_user_changes", 0) == 50);
}

TEST_CASE("a settings file that is lost or damaged meanwhile gets every setting again") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.MaxUserChanges = 50;
    });
    SUBCASE("deleted") { REQUIRE(std::remove(ConfigManager::GetConfigPath().c_str()) == 0); }
    SUBCASE("emptied") { WriteText(""); }
    SUBCASE("damaged") { WriteText("{ \"max_user_changes\": 7"); }
    SUBCASE("replaced by an empty object") { WriteText("{}"); }
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("max_user_changes", 0) == 50);
    CHECK(StoredSecret(stored, "token") == "token-a");
    CHECK(StoredSite(stored, "b.example.com").is_object());
}

TEST_CASE("settings saved into another folder replace what is there, as before") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) { cfg.MaxUserChanges = 50; });
    const NonAsciiFolder folder;
    ConfigManager::SetUserDataDirectory(folder.Path().u8string());
    ConfigManager::InvalidateCache();
    {
        ghc::filesystem::ofstream file(folder.Path() / "smatchet_config.json", std::ios::binary);
        file << "{\"max_user_changes\": 77}";
    }
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().MaxUserChanges == 50);
}
