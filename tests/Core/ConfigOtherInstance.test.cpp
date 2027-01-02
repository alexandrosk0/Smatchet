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
#include <utility>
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
            if (row.is_object() && row.value("domain", "") == domain) {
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
    for (int save = 0; save < 2; ++save) { // the second one no longer changes a site
        live.ShowLogWindow = !live.ShowLogWindow;
        ConfigManager::Save(live);
    }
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

TEST_CASE("a command's value survives the next saves after another instance changed the same setting (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        cfg.McpPort = 41000;
        cfg.MaxUserChanges = 50;
    });
    OtherInstanceChanges([](nlohmann::json& j) {
        j["mcp_port"] = 43000;
        j["max_user_changes"] = 77;
    });
    SUBCASE("this one saved in between") { ConfigManager::Save(live); }
    SUBCASE("it did not") {}
    REQUIRE(ConfigManager::SetConfigKey("mcp_port", 44000, ConfigManager::KeyEffect::Restart));
    ConfigManager::KeyWrite write;
    REQUIRE(ConfigManager::SetConfigKey("max_user_changes", 65, ConfigManager::KeyEffect::Live, &write));
    ConfigManager::Save(live); // before the UI thread applied the live one
    CHECK(ConfigManager::ApplyKeyWrite(write, &live) == ConfigManager::KeyApply::Applied);
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().McpPort == 41000); // what runs until the restart
    CHECK(StoredSettings().value("mcp_port", 0) == 44000);
    CHECK(StoredSettings().value("max_user_changes", 0) == 65);
}

TEST_CASE("a choice in Preferences wins over another instance's change, also when it is what runs (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) { cfg.McpPort = 41000; });
    REQUIRE(ConfigManager::SetConfigKey("mcp_port", 44000, ConfigManager::KeyEffect::Restart));
    OtherInstanceChanges([](nlohmann::json& j) { j["mcp_port"] = 43000; });
    ConfigManager::ChooseConfigKeys(live, {"mcp_port"});
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("mcp_port", 0) == 41000);
}

TEST_CASE("a Jira site another instance made the first one is not lost to a new token of the old first (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        j["domain"] = "b.example.com";
        j["active_jira_domain"] = "b.example.com";
        j["token_site"] = "https://b.example.com";
        PutSecret(j, "token", "token-b");
        j.erase("jira_backends");
    });
    live.ApiToken = "token-a2";
    live.JiraBackends[0].ApiToken = "token-a2";
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("domain", "") == "b.example.com");
    CHECK(stored.value("token_site", "") == "https://b.example.com");
    CHECK(StoredSecret(stored, "token") == "token-b");
    const nlohmann::json a = StoredSite(stored, "a.example.com");
    REQUIRE(a.is_object());
    CHECK(StoredSecret(a, "token") == "token-a2");
}

TEST_CASE("a Jira site never gets the first token that another instance entered for another site (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        j["jira_backends"].push_back({{"domain", "c.example.com"}}); // uses the token of a.example.com
    });
    live.Domain = live.ActiveJiraDomain = "z.example.com";
    live.ApiToken = "token-z";
    live.JiraBackends[0].Domain = live.Domain;
    live.JiraBackends[0].ApiToken = live.ApiToken;
    for (int save = 0; save < 2; ++save) {
        live.ShowLogWindow = !live.ShowLogWindow;
        ConfigManager::Save(live);
        CHECK(StoredSite(StoredSettings(), "c.example.com").is_null());
        CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
    }
}

// The other instance makes `domain` its first site, with a token for it.
void PutFirstSite(nlohmann::json& j, const std::string& domain, const std::string& token) {
    j["domain"] = domain;
    j["active_jira_domain"] = domain;
    j["token_site"] = "https://" + domain;
    PutSecret(j, "token", token);
}

JiraBackendInstance SiteWithoutToken(const std::string& domain) {
    JiraBackendInstance site;
    site.Domain = domain;
    return site;
}

TEST_CASE("another instance's first Jira site survives a new token of an extra one (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        PutFirstSite(j, "n.example.com", "token-n");
        j["jira_backends"].push_back({{"domain", "c.example.com"}}); // uses the token of n.example.com
    });
    ConfigManager::Save(live);
    live.JiraBackends[1].ApiToken = "token-b2";
    for (int save = 0; save < 2; ++save) {
        ConfigManager::Save(live);
        const nlohmann::json stored = StoredSettings();
        CHECK(stored.value("domain", "") == "n.example.com");
        CHECK(StoredSecret(stored, "token") == "token-n");
        CHECK(StoredSecret(StoredSite(stored, "b.example.com"), "token") == "token-b2");
        CHECK(StoredSite(stored, "c.example.com").is_object());
    }
}

TEST_CASE("a renewed token of the first Jira site and a site that uses it go together (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    SUBCASE("the other instance renewed it, this one added the site") {
        OtherInstanceChanges([](nlohmann::json& j) { PutSecret(j, "token", "token-a2"); });
        live.JiraBackends.push_back(SiteWithoutToken("c.example.com"));
    }
    SUBCASE("the other way round") {
        OtherInstanceChanges([](nlohmann::json& j) { j["jira_backends"].push_back({{"domain", "c.example.com"}}); });
        live.ApiToken = live.JiraBackends[0].ApiToken = "token-a2";
    }
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "token") == "token-a2");
    CHECK(StoredSite(StoredSettings(), "c.example.com").is_object());
}

TEST_CASE("a Jira site whose own token was removed does not get the token of another first site (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    SUBCASE("this instance removed it") {
        OtherInstanceChanges([](nlohmann::json& j) { PutFirstSite(j, "n.example.com", "token-n"); });
        live.JiraBackends[1].ApiToken.clear();
    }
    SUBCASE("the other one did") {
        OtherInstanceChanges([](nlohmann::json& j) { j["jira_backends"] = {{{"domain", "b.example.com"}}}; });
        live.Domain = live.ActiveJiraDomain = live.JiraBackends[0].Domain = "n.example.com";
        live.ApiToken = live.JiraBackends[0].ApiToken = "token-n";
    }
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "token") == "token-n");
    CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
}

TEST_CASE("a Jira site that uses the first token keeps doing so when this instance replaces the first one (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.JiraBackends[1].ApiToken.clear();
    });
    OtherInstanceChanges([](nlohmann::json& j) {
        nlohmann::json row = {{"domain", "c.example.com"}};
        PutSecret(row, "token", "token-c");
        j["jira_backends"].push_back(row);
    });
    live.Domain = live.ActiveJiraDomain = live.JiraBackends[0].Domain = "n.example.com";
    live.ApiToken = live.JiraBackends[0].ApiToken = "token-n";
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "n.example.com");
    CHECK(StoredSite(StoredSettings(), "b.example.com").is_object());
    CHECK(StoredSite(StoredSettings(), "c.example.com").is_object());
    CHECK(StoredSite(StoredSettings(), "a.example.com").is_null()); // replaced, not added
}

TEST_CASE("a renewed token of an extra Jira site survives this instance making it the first one (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { PutSecret(j["jira_backends"][0], "token", "token-b2"); });
    std::swap(live.JiraBackends[0], live.JiraBackends[1]);
    live.Domain = live.ActiveJiraDomain = live.JiraBackends[0].Domain;
    live.Email = live.JiraBackends[0].Email;
    live.ApiToken = live.JiraBackends[0].ApiToken;
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("domain", "") == "b.example.com");
    CHECK(stored.value("token_site", "") == "https://b.example.com");
    CHECK(StoredSecret(stored, "token") == "token-b2");
    CHECK(StoredSecret(StoredSite(stored, "a.example.com"), "token") == "token-a");
}

TEST_CASE("a Jira site that uses the first token does not follow it to another port of the same host (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        PutFirstSite(j, "a.example.com:9443", "token-9443");
        j["jira_backends"].push_back({{"domain", "c.example.com"}});
    });
    live.Domain = live.ActiveJiraDomain = live.JiraBackends[0].Domain = "a.example.com:8443";
    live.ApiToken = live.JiraBackends[0].ApiToken = "token-8443";
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "a.example.com:8443");
    CHECK(StoredSecret(StoredSettings(), "token") == "token-8443");
    CHECK(StoredSite(StoredSettings(), "c.example.com").is_null());
}

TEST_CASE("an address chosen in Preferences wins over a command's with another port of the same host (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    REQUIRE(ConfigManager::SetConfigKey("domain", "a.example.com:8443", ConfigManager::KeyEffect::Restart));
    OtherInstanceChanges([](nlohmann::json& j) { PutSecret(j["jira_backends"][0], "token", "token-b2"); });
    ConfigManager::ChooseConfigKeys(live, {"domain"});
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("domain", "") == "a.example.com");
    CHECK(StoredSecret(stored, "token") == "token-a");
    CHECK(StoredSecret(StoredSite(stored, "b.example.com"), "token") == "token-b2");
}

TEST_CASE("a first Jira token this instance cleared stays stored as cleared (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { PutSecret(j["jira_backends"][0], "token", "token-b2"); });
    live.ApiToken.clear();
    live.JiraBackends[0].ApiToken.clear();
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK((stored.contains("token") || stored.contains("token_enc"))); // else a token of the default file applies
    CHECK(StoredSecret(stored, "token").empty());
    CHECK(StoredSecret(StoredSite(stored, "b.example.com"), "token") == "token-b2");
}

TEST_CASE("Jira sites of two instances, one with its address from the environment (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Update(StoreTwoSites);
    smatchet_tests::ScopedEnvVars vars;
    vars.Set("SMATCHET_TRACKER_BASE_URL", "z.example.com");
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.Domain == "z.example.com");
    SUBCASE("a token entered for that address is stored for it") {
        OtherInstanceChanges([](nlohmann::json& j) {
            nlohmann::json row = {{"domain", "c.example.com"}};
            PutSecret(row, "token", "token-c");
            j["jira_backends"].push_back(row);
        });
        live.ApiToken = live.JiraBackends[0].ApiToken = "token-z";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == "a.example.com");
        CHECK(StoredSettings().value("token_site", "") == "https://z.example.com");
        CHECK(StoredSecret(StoredSettings(), "token") == "token-z");
        CHECK(StoredSite(StoredSettings(), "c.example.com").is_object());
    }
    SUBCASE("a site whose token was removed does not get that of the other instance's new first site") {
        OtherInstanceChanges([](nlohmann::json& j) { PutFirstSite(j, "d.example.com", "token-d"); });
        live.JiraBackends[1].ApiToken.clear();
        ConfigManager::Save(live);
        CHECK(StoredSecret(StoredSettings(), "token") == "token-d");
        CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
    }
    SUBCASE("a new token of a site that the other instance made the first one is stored with it") {
        OtherInstanceChanges([](nlohmann::json& j) {
            PutFirstSite(j, "b.example.com", "token-b2");
            j.erase("jira_backends");
        });
        live.JiraBackends[1].ApiToken = "token-b3";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == "b.example.com");
        CHECK(StoredSettings().value("token_site", "") == "https://b.example.com");
        CHECK(StoredSecret(StoredSettings(), "token") == "token-b3");
    }
    SUBCASE("a site that the other instance made the first one is not lost when it is removed here") {
        OtherInstanceChanges([](nlohmann::json& j) {
            PutFirstSite(j, "b.example.com", "token-b2");
            j.erase("jira_backends");
        });
        live.JiraBackends.resize(1);
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == "b.example.com");
        CHECK(StoredSecret(StoredSettings(), "token") == "token-b2");
    }
    SUBCASE("it is removed when the first site is still the same") {
        OtherInstanceChanges([](nlohmann::json& j) { j["jira_backends"].push_back({{"domain", "c.example.com"}}); });
        live.JiraBackends[1].ApiToken.clear();
        ConfigManager::Save(live);
        CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token").empty());
    }
}

TEST_CASE("an extra Jira site that a command made the first one keeps its token (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    SUBCASE("the command ran here") {
        OtherInstanceChanges([](nlohmann::json& j) { j["email"] = "other@example.com"; });
        REQUIRE(ConfigManager::SetConfigKey("domain", "b.example.com", ConfigManager::KeyEffect::Restart));
    }
    SUBCASE("the command ran in the other instance") {
        OtherInstanceChanges([](nlohmann::json& j) { j["domain"] = "b.example.com"; });
    }
    SUBCASE("unless it is cleared here") {
        OtherInstanceChanges([](nlohmann::json& j) { j["domain"] = "b.example.com"; });
        live.JiraBackends[1].ApiToken.clear();
        ConfigManager::Save(live);
        CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token").empty());
        return;
    }
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "b.example.com");
    CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
    ConfigManager::Save(live); // nor does a later save lose it
    CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
}

TEST_CASE("the old row of a Jira site that became the first one goes when it has nothing to keep (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    std::string token;
    SUBCASE("the first site has a newer token of its own") {
        token = "token-b9";
        OtherInstanceChanges([](nlohmann::json& j) { PutFirstSite(j, "b.example.com", "token-b9"); });
    }
    SUBCASE("the row has no token") {
        token = "token-a"; // still the one of the site before, and bound to that
        OtherInstanceChanges([](nlohmann::json& j) {
            j["domain"] = "b.example.com";
            j["jira_backends"] = nlohmann::json::array({{{"domain", "b.example.com"}}});
        });
    }
    REQUIRE(StoredSite(StoredSettings(), "b.example.com").is_object());
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "b.example.com");
    CHECK(StoredSecret(StoredSettings(), "token") == token);
    CHECK_FALSE(StoredSite(StoredSettings(), "b.example.com").is_object());
}

// The settings after `config.set domain` named the extra site b.example.com, in a run that has ended.
nlohmann::json LeftByDomainCommand() {
    const smatchet_tests::TestEnvGuard env;
    StartWith(StoreTwoSites);
    REQUIRE(ConfigManager::SetConfigKey("domain", "b.example.com", ConfigManager::KeyEffect::FileOnly));
    return StoredSettings();
}

// Call it with a TestEnvGuard of its own: a folder this process has not read from yet, as after a restart.
TrackerConfig RestartWith(const nlohmann::json& settings) {
    WriteText(settings.dump());
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.Domain == "b.example.com");
    REQUIRE(live.ApiToken.empty()); // the stored first token is for the site before
    return live;
}

TEST_CASE("an extra Jira site that a command made the first one keeps its token after a restart") {
    const nlohmann::json left = LeftByDomainCommand();
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = RestartWith(left);
    for (int save = 0; save < 2; ++save) {
        live.ShowLogWindow = !live.ShowLogWindow;
        ConfigManager::Save(live);
        CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
    }
    live.ApiToken = live.JiraBackends[0].ApiToken = "token-b2"; // until another one is entered for it
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "token") == "token-b2");
    CHECK_FALSE(StoredSite(StoredSettings(), "b.example.com").is_object());
}

TEST_CASE("the row of an extra Jira site that a command made the first one goes when it has no token") {
    nlohmann::json left = LeftByDomainCommand();
    left["jira_backends"] = nlohmann::json::array({{{"domain", "b.example.com"}}});
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = RestartWith(left);
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK_FALSE(StoredSite(StoredSettings(), "b.example.com").is_object());
}

TEST_CASE("a migration of the stored secrets keeps the token of a site that a command made the first one") {
    namespace detail = smatchet::config_detail;
    const nlohmann::json left = LeftByDomainCommand();
    const smatchet_tests::TestEnvGuard env;
    RestartWith(left);
    TrackerConfig migrated = detail::LoadTrackerConfigForUpdate();
    migrated.Baseline.reset(); // as the one a load on Windows or Android migrates
    migrated.ShowLogWindow = !migrated.ShowLogWindow;
    detail::SaveSecretMigration(migrated, ConfigManager::LoadMergedConfigJson());
    REQUIRE(StoredSettings().value("show_log_window", !migrated.ShowLogWindow) == migrated.ShowLogWindow);
    CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
}

TEST_CASE("an account entered for a site that a command made the first one costs no stored token") {
    const nlohmann::json left = LeftByDomainCommand();
    const std::string firstToken = StoredSecret(left, "token");
    REQUIRE_FALSE(firstToken.empty());
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = RestartWith(left);
    OtherInstanceChanges([](nlohmann::json& j) {
        nlohmann::json other{{"domain", "c.example.com"}};
        PutSecret(other, "token", "token-c");
        j["jira_backends"].push_back(std::move(other));
    });
    live.Email = live.JiraBackends[0].Email = "new@b.example.com";
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("email", "") == "new@b.example.com");
    CHECK(StoredSecret(stored, "token") == firstToken);
    CHECK(stored.value("token_site", "") == left.value("token_site", "none"));
    CHECK(StoredSecret(StoredSite(stored, "b.example.com"), "token") == "token-b");
    CHECK(StoredSecret(StoredSite(stored, "c.example.com"), "token") == "token-c");
}

TEST_CASE("a token from the environment does not cost that of a site that a command made the first one") {
    const nlohmann::json left = LeftByDomainCommand();
    const smatchet_tests::TestEnvGuard env;
    smatchet_tests::ScopedEnvVars vars;
    vars.Set("SMATCHET_TRACKER_TOKEN", "token-env");
    WriteText(left.dump());
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.ApiToken == "token-env");
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
}

TEST_CASE("a token cleared for the first Jira site does not leave an older one of that site") {
    nlohmann::json left = LeftByDomainCommand();
    PutSecret(left, "token", "token-b2");
    left["token_site"] = smatchet::config_detail::SecretSiteOf("b.example.com");
    const smatchet_tests::TestEnvGuard env;
    WriteText(left.dump());
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.ApiToken == "token-b2");
    live.ApiToken.clear();
    live.JiraBackends[0].ApiToken.clear();
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "token").empty());
    CHECK_FALSE(StoredSite(StoredSettings(), "b.example.com").is_object());
}

TEST_CASE("a token entered after the tracker's address changed can be cleared again in the same run") {
    const nlohmann::json left = LeftByDomainCommand();
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = RestartWith(left);
    live.ApiToken = live.JiraBackends[0].ApiToken = "token-b2";
    ConfigManager::Save(live);
    REQUIRE(StoredSecret(StoredSettings(), "token") == "token-b2");
    live.ApiToken.clear();
    live.JiraBackends[0].ApiToken.clear();
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "token").empty());
}

TEST_CASE("a Plane key entered after its address changed can be cleared again in the same run") {
    const smatchet_tests::TestEnvGuard env;
    WriteText(R"({"plane_url": "https://new.example.com", "plane_api_key": "key-old",
                  "plane_api_key_site": "https://old.example.com"})");
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.PlaneApiKeyWithheld);
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "plane_api_key") == "key-old"); // not shown, so not cleared
    live.PlaneApiKey = "key-new";
    ConfigManager::Save(live);
    REQUIRE(StoredSecret(StoredSettings(), "plane_api_key") == "key-new");
    live.PlaneApiKey.clear();
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "plane_api_key").empty());
}

TEST_CASE("a stored token without a recorded address is not used for the same host with another scheme") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) { cfg.Domain = "http://b.example.com"; });
    REQUIRE(live.ApiToken.empty());
    OtherInstanceChanges([](nlohmann::json& j) { // as a version that records none
        j["domain"] = "https://b.example.com";
        PutSecret(j, "token", "token-https");
        j.erase("token_site");
    });
    live.Email = live.JiraBackends[0].Email = "user@b.example.com";
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    live = ConfigManager::Load();
    CHECK(live.Email == "user@b.example.com");
    CHECK((live.Domain == "https://b.example.com" ? live.ApiToken == "token-https" : live.ApiToken.empty()));
}

TEST_CASE("an extra Jira site made the first one here keeps its token although a command elsewhere named it too") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { // `config.set domain`
        smatchet::config_detail::RecordSecretSiteBeforeChange(j, "domain");
        j["domain"] = "b.example.com";
    });
    live.Domain = live.JiraBackends[0].Domain = live.ActiveJiraDomain = "b.example.com";
    live.ApiToken = live.JiraBackends[0].ApiToken = "token-b";
    live.Email = live.JiraBackends[0].Email = ""; // as in its row, so nothing of the site itself changed
    live.JiraBackends.resize(1);
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    live = ConfigManager::Load();
    CHECK(live.Domain == "b.example.com");
    CHECK(live.ApiToken == "token-b");
}

TEST_CASE("an account entered for an extra Jira site is kept although a command elsewhere made it the first one") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.JiraBackends[1].ApiToken.clear(); // it uses the first site's
    });
    OtherInstanceChanges([](nlohmann::json& j) { // `config.set domain`, then a token
        j["domain"] = "b.example.com";
        j["token_site"] = smatchet::config_detail::SecretSiteOf("b.example.com");
        PutSecret(j, "token", "token-b2");
    });
    live.JiraBackends[1].Email = "user@b.example.com";
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("domain", "") == "b.example.com");
    CHECK(stored.value("email", "") == "user@b.example.com");
    CHECK(StoredSecret(stored, "token") == "token-b2");
}

// Another instance makes the extra site b.example.com the first one and enters this account and token for it.
void OtherInstanceMovesToB(const std::string& address, const std::string& email, const std::string& token) {
    OtherInstanceChanges([&](nlohmann::json& j) {
        j["domain"] = address;
        j["email"] = email;
        j["token_site"] = smatchet::config_detail::SecretSiteOf(address);
        PutSecret(j, "token", token);
        j.erase("jira_backends");
    });
}

TEST_CASE("the address, account and token another instance stored for a Jira site stay together") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.JiraBackends[1].Email = "old@b.example.com";
    });
    SUBCASE("when the older token is cleared here") {
        OtherInstanceMovesToB("b.example.com", "new@b.example.com", "token-b2");
        live.JiraBackends[1].ApiToken.clear();
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("email", "") == "new@b.example.com");
        CHECK(StoredSecret(StoredSettings(), "token") == "token-b2");
    }
    SUBCASE("unless the cleared token is the same one") {
        OtherInstanceMovesToB("b.example.com", "new@b.example.com", "token-b");
        live.JiraBackends[1].ApiToken.clear();
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == "b.example.com");
        CHECK(StoredSecret(StoredSettings(), "token").empty());
    }
}

TEST_CASE(
    "an address entered here for a Jira site that became the first one elsewhere takes only the token seen here") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    std::string token;
    SUBCASE("the same one") { token = "token-b"; }
    SUBCASE("another one, which stays with its address") { token = "token-b2"; }
    OtherInstanceMovesToB("b.example.com", "", token);
    live.JiraBackends[1].Domain = "b.example.com:8443";
    live.JiraBackends[1].Email = "user@b.example.com";
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    live = ConfigManager::Load();
    CHECK(live.Domain == (token == "token-b" ? "b.example.com:8443" : "b.example.com"));
    CHECK(live.Email == "user@b.example.com");
    CHECK(live.ApiToken == token);
}

TEST_CASE("another port that another instance stored for a Jira site stays when only its account is entered here") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceMovesToB("b.example.com:8443", "", "token-b"); // the same token
    live.JiraBackends[1].Email = "user@b.example.com";
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    live = ConfigManager::Load();
    CHECK(live.Domain == "b.example.com:8443");
    CHECK(live.Email == "user@b.example.com");
    CHECK(live.ApiToken == "token-b");
}

TEST_CASE("an address entered here after a command elsewhere leaves the first site's token with its own address") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { // `config.set domain`
        smatchet::config_detail::RecordSecretSiteBeforeChange(j, "domain");
        j["domain"] = "b.example.com";
    });
    live.JiraBackends[1].Domain = "b.example.com:8443";
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("domain", "") == "b.example.com:8443");
    CHECK(StoredSecret(stored, "token") == "token-a");
    CHECK(stored.value("token_site", "") == smatchet::config_detail::SecretSiteOf("a.example.com"));
}

TEST_CASE(
    "an address entered here for a Jira site without a token is kept although it became the first one elsewhere") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.JiraBackends[1].ApiToken.clear(); // it uses the first site's
    });
    OtherInstanceChanges([](nlohmann::json& j) { // `config.set domain`
        smatchet::config_detail::RecordSecretSiteBeforeChange(j, "domain");
        j["domain"] = "b.example.com";
    });
    live.JiraBackends[1].Domain = "b.example.com:8443";
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "b.example.com:8443");
    CHECK(StoredSecret(StoredSettings(), "token") == "token-a");
}

TEST_CASE("an address entered here does not take along a token that this machine cannot decrypt") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.JiraBackends[1].ApiToken.clear();
    });
    OtherInstanceMovesToB("b.example.com", "", "");
    OtherInstanceChanges([](nlohmann::json& j) {
        j.erase("token");
        j["token_enc"] = "not-a-ciphertext";
    });
    live.JiraBackends[1].Domain = "b.example.com:8443";
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "b.example.com");
    CHECK(StoredSettings().value("token_enc", "") == "not-a-ciphertext");
    CHECK(StoredSettings().value("token_site", "") == smatchet::config_detail::SecretSiteOf("b.example.com"));
}

TEST_CASE("the account of a Jira site added here is kept although a command elsewhere made it the first one") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        smatchet::config_detail::RecordSecretSiteBeforeChange(j, "domain");
        j["domain"] = "c.example.com";
    });
    live.JiraBackends.emplace_back();
    live.JiraBackends.back().Domain = "c.example.com";
    live.JiraBackends.back().Email = "user@c.example.com";
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "c.example.com");
    CHECK(StoredSettings().value("email", "") == "user@c.example.com");
}

TEST_CASE("an account entered here does not take a Jira site back to the address without its new token") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.JiraBackends[1].ApiToken.clear();
    });
    OtherInstanceMovesToB("b.example.com:8443", "", "token-b2");
    live.JiraBackends[1].Email = "user@b.example.com";
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    live = ConfigManager::Load();
    CHECK(live.Domain == "b.example.com:8443");
    CHECK(live.Email == "user@b.example.com");
    CHECK(live.ApiToken == "token-b2");
}

TEST_CASE("an account entered for a site that a command elsewhere made the first one costs no stored token") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { // `config.set domain`
        smatchet::config_detail::RecordSecretSiteBeforeChange(j, "domain");
        j["domain"] = "b.example.com";
    });
    live.JiraBackends[1].Email = "user@b.example.com";
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("email", "") == "user@b.example.com");
    CHECK(StoredSecret(stored, "token") == "token-a");
    CHECK(stored.value("token_site", "") == smatchet::config_detail::SecretSiteOf("a.example.com"));
    CHECK(StoredSecret(StoredSite(stored, "b.example.com"), "token") == "token-b");
}

TEST_CASE("a token cleared for a site that a command elsewhere made the first one costs no other") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { // `config.set domain`
        smatchet::config_detail::RecordSecretSiteBeforeChange(j, "domain");
        j["domain"] = "b.example.com";
    });
    live.JiraBackends[1].ApiToken.clear();
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "token") == "token-a");
    CHECK_FALSE(StoredSite(StoredSettings(), "b.example.com").is_object());
}

TEST_CASE("a token this machine cannot decrypt is not taken for a cleared one when another instance saved too") {
    const smatchet_tests::TestEnvGuard env;
    StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        j.erase("token");
        j["token_enc"] = "not-a-ciphertext";
    });
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.ApiToken.empty());
    OtherInstanceChanges([](nlohmann::json& j) { j["jira_backends"][0]["email"] = "other@b.example.com"; });
    live.Email = live.JiraBackends[0].Email = "new@a.example.com";
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("email", "") == "new@a.example.com");
    CHECK(StoredSettings().value("token_enc", "") == "not-a-ciphertext");
    CHECK(StoredSite(StoredSettings(), "b.example.com").value("email", "") == "other@b.example.com");
}

TEST_CASE("an account entered here and a token entered elsewhere for the first Jira site are both kept") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { PutSecret(j, "token", "token-a2"); });
    live.Email = live.JiraBackends[0].Email = "new@a.example.com";
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("email", "") == "new@a.example.com");
    CHECK(StoredSecret(StoredSettings(), "token") == "token-a2");
}

TEST_CASE("two Jira sites that change places here keep an account each") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        nlohmann::json other{{"domain", "c.example.com"}};
        PutSecret(other, "token", "token-c");
        j["jira_backends"].push_back(std::move(other));
    });
    std::swap(live.JiraBackends[0], live.JiraBackends[1]);
    live.Domain = live.ActiveJiraDomain = "b.example.com";
    live.ApiToken = "token-b";
    live.Email = live.JiraBackends[0].Email = "user@b.example.com";
    live.JiraBackends[1].Email = "new@a.example.com";
    ConfigManager::Save(live);
    const nlohmann::json stored = StoredSettings();
    CHECK(stored.value("domain", "") == "b.example.com");
    CHECK(stored.value("email", "") == "user@b.example.com");
    CHECK(StoredSite(stored, "a.example.com").value("email", "") == "new@a.example.com");
    CHECK(StoredSite(stored, "c.example.com").is_object());
}

TEST_CASE("a token cleared beside the environment's address does not cost another instance's new one") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.JiraBackends[1].ApiToken.clear();
    });
    smatchet_tests::ScopedEnvVars vars;
    vars.Set("SMATCHET_TRACKER_BASE_URL", "z.example.com");
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(live.Domain == "z.example.com");
    live.ApiToken = live.JiraBackends[0].ApiToken = "token-env-site";
    ConfigManager::Save(live);
    OtherInstanceMovesToB("b.example.com", "new@b.example.com", "token-b2");
    live.JiraBackends[1].Email = "user@b.example.com";
    live.ApiToken.clear();
    live.JiraBackends[0].ApiToken.clear();
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "b.example.com");
    CHECK(StoredSecret(StoredSettings(), "token") == "token-b2");
}

TEST_CASE("the address of a Jira site made the first one here stands against another port for it elsewhere") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { j["jira_backends"][0]["domain"] = "b.example.com:8443"; });
    live.Domain = live.JiraBackends[0].Domain = live.ActiveJiraDomain = "b.example.com";
    live.ApiToken = live.JiraBackends[0].ApiToken = "token-b";
    live.Email = live.JiraBackends[0].Email = "";
    live.JiraBackends.resize(1);
    ConfigManager::Save(live);
    ConfigManager::InvalidateCache();
    live = ConfigManager::Load();
    CHECK(live.Domain == "b.example.com");
    CHECK(live.ApiToken == "token-b");
}

TEST_CASE("an extra Jira site that a command elsewhere made the first one goes when the user removes it") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) { j["domain"] = "b.example.com"; });
    live.JiraBackends.resize(1);
    ConfigManager::Save(live);
    CHECK_FALSE(StoredSite(StoredSettings(), "b.example.com").is_object());
}

TEST_CASE("an extra Jira site entered as the first one in place of one without a token has none") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig& cfg) {
        StoreTwoSites(cfg);
        cfg.ApiToken.clear();
        cfg.JiraBackends[0].ApiToken.clear();
    });
    live.Domain = live.JiraBackends[0].Domain = live.ActiveJiraDomain = "b.example.com";
    live.JiraBackends.resize(1);
    ConfigManager::Save(live);
    CHECK_FALSE(StoredSite(StoredSettings(), "b.example.com").is_object());
}

TEST_CASE("an extra Jira site that the user enters as the first one without a token has none") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    live.Domain = live.JiraBackends[0].Domain = live.ActiveJiraDomain = "b.example.com";
    live.ApiToken.clear();
    live.JiraBackends[0].ApiToken.clear();
    live.JiraBackends.resize(1);
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "b.example.com");
    CHECK(StoredSecret(StoredSettings(), "token").empty());
    CHECK_FALSE(StoredSite(StoredSettings(), "b.example.com").is_object());
}

TEST_CASE("a Plane key entered in Preferences does not undo another instance's Jira token (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        PutSecret(j, "token", "token-a2");
        j["email"] = "new@example.com";
    });
    live.PlaneApiKey = "plane-key";
    ConfigManager::ChooseConfigKeys(live, {"domain", "email", "tracker_type", "plane_url"}); // as its Save does
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "token") == "token-a2");
    CHECK(StoredSettings().value("email", "") == "new@example.com");
    CHECK(StoredSecret(StoredSettings(), "plane_api_key") == "plane-key");
}

TEST_CASE("an address from the environment that is also a stored Jira site changes nothing stored for it (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    ConfigManager::Update(StoreTwoSites);
    smatchet_tests::ScopedEnvVars vars;
    const auto start = [&vars](const char* address) {
        vars.Set("SMATCHET_TRACKER_BASE_URL", address);
        ConfigManager::InvalidateCache();
        TrackerConfig live = ConfigManager::Load();
        OtherInstanceChanges([](nlohmann::json& j) {
            nlohmann::json row = {{"domain", "c.example.com"}};
            PutSecret(row, "token", "token-c");
            j["jira_backends"].push_back(row);
        });
        return live;
    };
    SUBCASE("an extra site keeps its own token when the account changes") {
        TrackerConfig live = start("b.example.com");
        live.Email = live.JiraBackends[0].Email = "new@example.com";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("email", "") == "new@example.com");
        CHECK(StoredSecret(StoredSettings(), "token") == "token-a");
        CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
    }
    SUBCASE("a first site that the other instance stored keeps its account") {
        TrackerConfig live = start("z.example.com");
        OtherInstanceChanges([](nlohmann::json& j) {
            PutFirstSite(j, "d.example.com", "token-d");
            j["email"] = "d@example.com";
        });
        live.Email = live.JiraBackends[0].Email = "new@example.com";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == "d.example.com");
        CHECK(StoredSettings().value("email", "") == "d@example.com");
        CHECK(StoredSecret(StoredSettings(), "token") == "token-d");
    }
    SUBCASE("a cleared token stays cleared when the other instance changed another site") {
        std::string address = "z.example.com";
        SUBCASE("another address") {}
        SUBCASE("the stored one") { address = "a.example.com"; }
        TrackerConfig live = start(address.c_str()); // the other instance adds a site after this load
        REQUIRE(live.ApiToken == "token-a");
        live.ApiToken.clear();
        live.JiraBackends[0].ApiToken.clear();
        ConfigManager::Save(live);
        CHECK(StoredSecret(StoredSettings(), "token").empty());
        CHECK(StoredSecret(StoredSite(StoredSettings(), "b.example.com"), "token") == "token-b");
    }
    SUBCASE("a token stored for the environment's address is cleared") {
        TrackerConfig live = start("z.example.com");
        live.ApiToken = live.JiraBackends[0].ApiToken = "token-z";
        ConfigManager::Save(live);
        REQUIRE(StoredSettings().value("token_site", "") == "https://z.example.com");
        live = start("z.example.com");
        live.ApiToken.clear();
        live.JiraBackends[0].ApiToken.clear();
        ConfigManager::Save(live);
        CHECK(StoredSecret(StoredSettings(), "token").empty());
    }
    SUBCASE("a change of the other instance from before does not bring a cleared token back") {
        std::string site = "a.example.com";
        bool isLoadedSince = false; // else this one stores its own token over it
        SUBCASE("the same first site, own token") {}
        SUBCASE("the same first site, loaded") { isLoadedSince = true; }
        SUBCASE("another first site, own token") { site = "d.example.com"; }
        SUBCASE("another first site, loaded") {
            site = "d.example.com";
            isLoadedSince = true;
        }
        TrackerConfig live = start(site.c_str());
        OtherInstanceChanges([&site](nlohmann::json& j) { PutFirstSite(j, site, "token-other"); });
        if (isLoadedSince) {
            live.ShowLogWindow = !live.ShowLogWindow;
        } else {
            live.ApiToken = live.JiraBackends[0].ApiToken = "token-mine";
        }
        ConfigManager::Save(live); // sees the change
        if (isLoadedSince) {
            ConfigManager::InvalidateCache();
            live = ConfigManager::Load();
        }
        const std::string seen = isLoadedSince ? "token-other" : "token-mine";
        REQUIRE(live.ApiToken == seen);
        REQUIRE(StoredSecret(StoredSettings(), "token") == seen);
        live.ApiToken.clear();
        live.JiraBackends[0].ApiToken.clear();
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == site);
        CHECK(StoredSecret(StoredSettings(), "token").empty());
    }
    SUBCASE("an account entered after a command here named another first site is stored") {
        TrackerConfig live = start("z.example.com");
        OtherInstanceChanges([](nlohmann::json& j) { PutFirstSite(j, "d.example.com", "token-d"); });
        live.ShowLogWindow = !live.ShowLogWindow;
        ConfigManager::Save(live); // sees the change
        ConfigManager::InvalidateCache();
        live = ConfigManager::Load();
        REQUIRE(ConfigManager::SetConfigKey("domain", "e.example.com", ConfigManager::KeyEffect::Restart));
        std::string stored = "e.example.com";
        SUBCASE("as it was named") {}
        SUBCASE("in the other instance's spelling") {
            stored = "https://E.example.com/";
            OtherInstanceChanges([&stored](nlohmann::json& j) { j["domain"] = stored; });
        }
        live.Email = live.JiraBackends[0].Email = "new@example.com";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == stored);
        CHECK(StoredSettings().value("email", "") == "new@example.com");
    }
    SUBCASE("an account entered here does not reach a first site stored after the command's") {
        TrackerConfig live = start("z.example.com");
        OtherInstanceChanges([](nlohmann::json& j) { PutFirstSite(j, "d.example.com", "token-d"); });
        live.ShowLogWindow = !live.ShowLogWindow;
        ConfigManager::Save(live); // sees the change
        ConfigManager::InvalidateCache();
        live = ConfigManager::Load();
        REQUIRE(ConfigManager::SetConfigKey("domain", "e.example.com", ConfigManager::KeyEffect::Restart));
        OtherInstanceChanges([](nlohmann::json& j) {
            PutFirstSite(j, "f.example.com", "token-f");
            j["email"] = "f@example.com";
        });
        live.Email = live.JiraBackends[0].Email = "new@example.com";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == "f.example.com");
        CHECK(StoredSettings().value("email", "") == "f@example.com");
        CHECK(StoredSecret(StoredSettings(), "token") == "token-f");
    }
    SUBCASE("an account entered after another first site was entered here is stored") {
        TrackerConfig live = start("z.example.com");
        live.Domain = live.JiraBackends[0].Domain = "e.example.com";
        ConfigManager::Save(live);
        REQUIRE(StoredSettings().value("domain", "") == "e.example.com");
        OtherInstanceChanges([](nlohmann::json& j) { j["jira_backends"].push_back({{"domain", "f.example.com"}}); });
        live.Email = live.JiraBackends[0].Email = "new@example.com";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == "e.example.com");
        CHECK(StoredSettings().value("email", "") == "new@example.com");
        CHECK(StoredSite(StoredSettings(), "c.example.com").is_object());
    }
    SUBCASE("an account entered after the other instance's first site was loaded is stored") {
        std::string address = "d.example.com";
        SUBCASE("the address is that site's") {}
        SUBCASE("it is another one") { address = "z.example.com"; }
        TrackerConfig live = start(address.c_str());
        OtherInstanceChanges([](nlohmann::json& j) { PutFirstSite(j, "d.example.com", "token-d"); });
        live.ShowLogWindow = !live.ShowLogWindow;
        ConfigManager::Save(live); // sees the change
        ConfigManager::InvalidateCache();
        live = ConfigManager::Load();
        live.Email = live.JiraBackends[0].Email = "new@example.com";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == "d.example.com");
        CHECK(StoredSettings().value("email", "") == "new@example.com");
        CHECK(StoredSecret(StoredSettings(), "token") == "token-d");
    }
    SUBCASE("a token cleared for the environment's address is not the other instance's") {
        TrackerConfig live = start("z.example.com");
        live.ApiToken = live.JiraBackends[0].ApiToken = "token-z";
        ConfigManager::Save(live);
        live = start("z.example.com");
        REQUIRE(live.ApiToken == "token-z");
        std::string site = "d.example.com";
        SUBCASE("another first site") {}
        SUBCASE("a new token for the same first site") { site = "a.example.com"; }
        OtherInstanceChanges([&site](nlohmann::json& j) { PutFirstSite(j, site, "token-d"); });
        live.ApiToken.clear();
        live.JiraBackends[0].ApiToken.clear();
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == site);
        CHECK(StoredSecret(StoredSettings(), "token") == "token-d");
    }
    SUBCASE("the first site keeps its address when a token is entered for another port") {
        TrackerConfig live = start("a.example.com:8443");
        live.ApiToken = live.JiraBackends[0].ApiToken = "token-8443";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("domain", "") == "a.example.com");
        CHECK(StoredSettings().value("token_site", "") == "https://a.example.com:8443");
        CHECK(StoredSecret(StoredSettings(), "token") == "token-8443");
    }
}

TEST_CASE("an AI key is not stored beside an address of another instance (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith([](TrackerConfig&) {});
    OtherInstanceChanges([](nlohmann::json& j) {
        j["ai_base_url"] = "https://proxy.example.com/v1";
        j["ai_allow_custom_endpoint_openai"] = true;
    });
    SUBCASE("this one entered a key") {
        live.AiApiKey = "own-key";
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("ai_base_url", "") != "https://proxy.example.com/v1");
        CHECK_FALSE(StoredSettings().value("ai_allow_custom_endpoint_openai", false));
        CHECK(StoredSecret(StoredSettings(), "ai_api_key") == "own-key");
    }
    SUBCASE("it changed something else") {
        ConfigManager::Save(live);
        CHECK(StoredSettings().value("ai_base_url", "") == "https://proxy.example.com/v1");
        CHECK(StoredSettings().value("ai_allow_custom_endpoint_openai", false));
    }
}

TEST_CASE("a file that another instance started anew does not take the rest of the settings away") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    WriteText(R"({"max_user_changes": 77})"); // the file was deleted, and then a command of the other one ran
    live.UserActivityDayWindow = 9;
    ConfigManager::Save(live);
    CHECK(StoredSettings().value("domain", "") == "a.example.com");
    CHECK(StoredSecret(StoredSettings(), "token") == "token-a");
    CHECK(StoredSite(StoredSettings(), "b.example.com").is_object());
}

TEST_CASE("settings another instance stores after this one found no file survive its first save (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    std::remove(ConfigManager::GetConfigPath().c_str());
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    WriteText(R"({"github_pat": "their-key", "max_user_changes": 77})");
    live.ShowLogWindow = !live.ShowLogWindow;
    ConfigManager::Save(live);
    CHECK(StoredSecret(StoredSettings(), "github_pat") == "their-key");
    CHECK(StoredSettings().value("max_user_changes", 0) == 77);
}

TEST_CASE("tokens another instance stored as plain text are kept, in the form of this platform (DAT-07)") {
    const smatchet_tests::TestEnvGuard env;
    TrackerConfig live = StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        PutSecret(j, "token", "token-new");
        PutSecret(j["jira_backends"][0], "token", "token-b2");
    });
    for (int save = 0; save < 2; ++save) {
        live.ShowLogWindow = !live.ShowLogWindow;
        ConfigManager::Save(live);
        const nlohmann::json stored = StoredSettings();
        const nlohmann::json b = StoredSite(stored, "b.example.com");
        CHECK(StoredSecret(stored, "token") == "token-new");
        CHECK(StoredSecret(b, "token") == "token-b2");
        const bool isPlain =
            smatchet::config_detail::PlatformSecretStorage() == smatchet::config_detail::SecretStorage::Plain;
        CHECK(stored.contains("token") == isPlain);
        CHECK(b.contains("token") == isPlain);
    }
}

TEST_CASE("a damaged row of the Jira site list does not cost the sites after it") {
    const smatchet_tests::TestEnvGuard env;
    StartWith(StoreTwoSites);
    OtherInstanceChanges([](nlohmann::json& j) {
        nlohmann::json rows = {{{"domain", "c.example.com"}, {"email", 5}}, 7};
        rows.push_back(j["jira_backends"][0]);
        j["jira_backends"] = rows;
    });
    ConfigManager::InvalidateCache();
    TrackerConfig live = ConfigManager::Load();
    CHECK(live.JiraBackends.size() == 3);
    ConfigManager::Save(live);
    CHECK(StoredSite(StoredSettings(), "b.example.com").is_object());
}

TEST_CASE("what is remembered of the settings holds no secret, and still tells two secrets apart") {
    namespace detail = smatchet::config_detail;
    TrackerConfig cfg;
    StoreTwoSites(cfg);
    cfg.GitHubPat = "secret-1";
    cfg.AiApiKey = "secret-2";
    cfg.McpAuthToken = "secret-3";
    cfg.BugReportRelayKey = "secret-4";
    cfg.JiraBackends[0].ApiToken = cfg.ApiToken = "secret-5";
    cfg.JiraBackends[1].ApiToken = "secret-6";
    const nlohmann::json remembered = detail::ComparableSettings(cfg);
    CHECK(remembered.dump().find("secret-") == std::string::npos);
    for (std::string TrackerConfig::*const secret :
         {&TrackerConfig::GitHubPat, &TrackerConfig::AiApiKey, &TrackerConfig::McpAuthToken,
          &TrackerConfig::BugReportRelayKey, &TrackerConfig::ApiToken}) {
        TrackerConfig other = cfg;
        other.*secret = "secret-7";
        CHECK((detail::ComparableSettings(other) != remembered));
    }
    TrackerConfig other = cfg;
    other.JiraBackends[1].ApiToken = "secret-7";
    CHECK((detail::ComparableSettings(other) != remembered));

    nlohmann::json file = {{"token", "secret-1"},
                           {"whisper_api_key", "secret-6"}, // also in a build without it
                           {"github_pat_enc", "secret-2"},
                           {"bugreport_relay_key", "secret-3"},
                           {"jira_backends", {{{"domain", "b"}, {"token", "secret-4"}, {"token_enc", "secret-5"}}}}};
    CHECK(detail::WithoutSecrets(file).dump().find("secret-") == std::string::npos);
}

TEST_CASE("settings that only make sense together are kept or written together") {
    using smatchet::config_detail::SettingGroupOf;
    CHECK(SettingGroupOf("github_pat_enc") == SettingGroupOf("github_base_url"));
    CHECK(SettingGroupOf("linear_api_key_enc") == SettingGroupOf("linear_base_url"));
    CHECK(SettingGroupOf("plane_api_key_enc") == SettingGroupOf("plane_url"));
    CHECK(SettingGroupOf("bugreport_github_pat_enc") == SettingGroupOf("bugreport_github_base_url"));
    for (const char* const key :
         {"ai_api_key", "ai_api_key_enc", "ai_anthropic_api_key_enc", "ai_deepseek_api_key_enc", "ai_provider_kind"}) {
        CHECK(SettingGroupOf(key) == SettingGroupOf("ai_base_url"));
    }
    CHECK(SettingGroupOf("max_user_changes") == "max_user_changes");
    // A new migration flag needs a group: kept alone it would claim a change that the kept settings do not have.
    const nlohmann::json saved = smatchet::config_detail::ComparableSettings(TrackerConfig());
    for (auto it = saved.begin(); it != saved.end(); ++it) {
        if (it.key().find("migrated_") != std::string::npos) {
            INFO(it.key());
            CHECK((SettingGroupOf(it.key()) == SettingGroupOf("keybindings") ||
                   SettingGroupOf(it.key()) == SettingGroupOf("new_issue_inherit_field_ids")));
        }
    }
}

TEST_CASE("a reload of the settings file that a save overtook is not given out") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig live = ConfigManager::Load();
    ConfigManager::Save(live);
    ConfigManager::FileReload reload;
    REQUIRE(ConfigManager::ReadForReload(reload));
    ConfigManager::Save(live);
    CHECK_FALSE(ConfigManager::PublishReload(reload, {"max_user_changes"}));
    REQUIRE(ConfigManager::ReadForReload(reload));
    CHECK(ConfigManager::PublishReload(reload, {"max_user_changes"}));
}
