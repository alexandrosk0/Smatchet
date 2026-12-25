// A stored tracker token belongs to the site it was saved for: a config whose site was changed without entering the
// token again must load without it, and saving that config must not lose or move the stored token.

#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"
#include "JiraBackendInstancesPure.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <cstdlib>
#include <string>

using smatchet::config_detail::RecordSecretSiteBeforeChange;
using smatchet::config_detail::SaveSecretsAndPurgeLegacy;
using smatchet::config_detail::SecretSiteOf;
using smatchet::config_detail::SettleWithheldSecrets;
using smatchet::config_detail::WithholdSecretsOfOtherSites;

namespace {

// The config a start would load from `j` (only the site and the token), after the site check.
TrackerConfig LoadedFrom(const nlohmann::json& j, const std::string& domain) {
    TrackerConfig cfg;
    cfg.Domain = domain;
    cfg.ApiToken = "stored";
    WithholdSecretsOfOtherSites(j, cfg);
    return cfg;
}

// SMATCHET_TRACKER_BASE_URL for the length of a test.
struct EnvSiteScope {
    explicit EnvSiteScope(const char* value) { Set(value); }
    ~EnvSiteScope() { Set(""); } // the load treats an empty value as unset
    EnvSiteScope(const EnvSiteScope&) = delete;
    EnvSiteScope& operator=(const EnvSiteScope&) = delete;
    static void Set(const char* value) {
#if defined(_WIN32)
        _putenv_s("SMATCHET_TRACKER_BASE_URL", value);
#else
        setenv("SMATCHET_TRACKER_BASE_URL", value, 1);
#endif
        ConfigManager::InvalidateCache();
    }
};

} // namespace

TEST_CASE("SecretSiteOf: one site however it is spelled") {
    const std::string site = SecretSiteOf("acme.atlassian.net");
    CHECK(site == "https://acme.atlassian.net");
    CHECK(SecretSiteOf("https://acme.atlassian.net") == site);
    CHECK(SecretSiteOf("https://ACME.atlassian.net/") == site);
    CHECK(SecretSiteOf("  acme.atlassian.net/browse/X-1 ") == site);
    CHECK(SecretSiteOf("").empty());
}

TEST_CASE("SecretSiteOf: a URL that can reach another host is never the same site") {
    const std::string site = SecretSiteOf("https://good.example.com");
    for (const char* url : {"https://evil.example.com", "http://good.example.com", "https://good.example.com:8443",
                            "https://good.example.com:x@evil.example.com", "https://good.example.com@evil.example.com/",
                            "https://good.example.com?@evil.example.com", "https://good.example.com#@evil.example.com",
                            "https://good.example.com\\@evil.example.com", "https://good.example.com.evil.example.com",
                            "https:///evil.example.com"}) {
        CAPTURE(url);
        CHECK(SecretSiteOf(url) != site);
    }
    // Spellings whose host a client could read past the first slash keep the whole URL.
    CHECK(SecretSiteOf("https:///good.example.com") != SecretSiteOf("https:///evil.example.com"));
    CHECK(SecretSiteOf("HTTPS://good.example.com") != SecretSiteOf("HTTPS://evil.example.com"));
    CHECK(SecretSiteOf("https://https://good.example.com") != SecretSiteOf("https://https://evil.example.com"));
}

TEST_CASE("SecretSiteOf: a URL without a scheme is the site the tracker's client would call") {
    // The Plane client leaves the scheme to libcurl, which picks http: not the https site the key was saved for.
    nlohmann::json j = {{"plane_api_key_site", "https://p.example.com"}};
    TrackerConfig cfg;
    cfg.PlaneUrl = "p.example.com";
    cfg.PlaneApiKey = "stored";
    WithholdSecretsOfOtherSites(j, cfg);
    CHECK(cfg.PlaneApiKey.empty());
    CHECK(cfg.PlaneApiKeyWithheld);
    CHECK(SecretSiteOf("p.example.com", "http://") == SecretSiteOf("http://p.example.com"));
    CHECK(SecretSiteOf("https://p.example.com", "http://") == "https://p.example.com");
}

TEST_CASE("WithholdSecretsOfOtherSites: only a token recorded for another site is withheld") {
    CHECK(LoadedFrom({{"token_site", "https://a.example.com"}}, "A.example.com/").ApiToken == "stored");
    CHECK(LoadedFrom(nlohmann::json::object(), "b.example.com").ApiToken == "stored"); // saved by an older version

    for (const nlohmann::json& site : {nlohmann::json("https://a.example.com"), nlohmann::json(""), nlohmann::json(),
                                       nlohmann::json(7), nlohmann::json::array()}) {
        CAPTURE(site.dump());
        const TrackerConfig cfg = LoadedFrom({{"token_site", site}}, "b.example.com");
        CHECK(cfg.ApiToken.empty());
        CHECK(cfg.ApiTokenWithheld);
        CHECK_FALSE(cfg.PlaneApiKeyWithheld);
    }
}

TEST_CASE("RecordSecretSiteBeforeChange: records the old site once, and only for a stored token") {
    nlohmann::json j = {{"token", "t"}, {"domain", "a.example.com"}, {"plane_url", "https://p.example.com"}};
    RecordSecretSiteBeforeChange(j, "plane_url"); // no Plane key stored
    RecordSecretSiteBeforeChange(j, "email");     // not a site
    CHECK_FALSE(j.contains("plane_api_key_site"));
    CHECK_FALSE(j.contains("token_site"));

    RecordSecretSiteBeforeChange(j, "domain");
    CHECK(j["token_site"] == "https://a.example.com");
    j["domain"] = "b.example.com";
    RecordSecretSiteBeforeChange(j, "domain"); // a second change must not move the record
    CHECK(j["token_site"] == "https://a.example.com");

    nlohmann::json sealed = {{"token_enc", "c"}, {"domain", "a.example.com"}};
    RecordSecretSiteBeforeChange(sealed, "domain");
    CHECK(sealed["token_site"] == "https://a.example.com");
}

TEST_CASE("SaveSecretsAndPurgeLegacy: a withheld token stays for its own site until a new one is entered") {
    nlohmann::json j = {{"token_enc", "sealed"}, {"token_site", "https://a.example.com"}};
    TrackerConfig cfg = LoadedFrom(j, "b.example.com");
    REQUIRE(cfg.ApiTokenWithheld);
    SaveSecretsAndPurgeLegacy(j, cfg);
    CHECK(j["token_enc"] == "sealed");
    CHECK(j["token_site"] == "https://a.example.com");

    cfg.Domain = "a.example.com"; // the old site put back, the token field left empty
    SaveSecretsAndPurgeLegacy(j, cfg);
    CHECK(j["token_enc"] == "sealed");

    cfg.Domain = "b.example.com";
    cfg.ApiToken = "new"; // entered in Preferences, which clears the flag
    cfg.ApiTokenWithheld = false;
    SaveSecretsAndPurgeLegacy(j, cfg);
    CHECK(j["token_site"] == "https://b.example.com");
    CHECK(j.value("token_enc", std::string()) != "sealed");

    cfg.ApiToken.clear(); // and removed there again
    SaveSecretsAndPurgeLegacy(j, cfg);
    CHECK(j.value("token", std::string()).empty()); // the plaintext arm writes an empty string, the others no key
    CHECK_FALSE(j.contains("token_enc"));
    CHECK_FALSE(j.contains("token_site"));
}

TEST_CASE("a config file whose site was edited loads without the token; an unbound old file keeps it") {
    smatchet_tests::TestEnvGuard env;
    ConfigManager::Update([](TrackerConfig& cfg) {
        cfg.Domain = "a.example.com";
        cfg.ApiToken = "stored";
    });
    const auto edit = [](const std::string& domain, bool dropRecord) {
        REQUIRE(ConfigManager::UpdateConfigJson([&](nlohmann::json& j) {
            j["domain"] = domain;
            if (dropRecord) {
                j.erase("token_site");
            }
        }));
        ConfigManager::InvalidateCache();
    };
    edit("b.example.com", /*dropRecord=*/false);
    CHECK(ConfigManager::Load().ApiToken.empty());
    ConfigManager::Update([](TrackerConfig& cfg) { cfg.WindowX = 5; }); // any other saved change
    CHECK(ConfigManager::Load().ApiToken.empty());
    edit("a.example.com", false);
    CHECK(ConfigManager::Load().ApiToken == "stored");
    edit("b.example.com", /*dropRecord=*/true);
    CHECK(ConfigManager::Load().ApiToken == "stored");
}

TEST_CASE("extra Jira sites: one that inherits the first site's token goes without it, one with its own keeps it") {
    for (const bool ownToken : {false, true}) {
        CAPTURE(ownToken);
        smatchet_tests::TestEnvGuard env;
        ConfigManager::Update([](TrackerConfig& cfg) {
            cfg.Domain = "a.example.com";
            cfg.ApiToken = "stored";
        });
        ConfigManager::Update([ownToken](TrackerConfig& cfg) {
            JiraBackendInstance extra;
            extra.Domain = "extra.example.com";
            extra.ApiToken = ownToken ? "own" : "";
            REQUIRE(smatchet::jira_backends::AddExtra(cfg, extra));
            REQUIRE(smatchet::jira_backends::SelectActive(cfg, "extra.example.com"));
        });
        const TrackerConfig before = ConfigManager::LoadSaved();
        REQUIRE_FALSE(before.JiraBackends.empty());
        REQUIRE(before.JiraBackends[0].ApiToken == "stored");
        REQUIRE(before.ApiToken == (ownToken ? "own" : "stored"));
        const auto setFirstSite = [](const char* domain) {
            REQUIRE(ConfigManager::SetConfigKey("domain", domain, ConfigManager::KeyEffect::Restart));
            ConfigManager::InvalidateCache();
        };
        setFirstSite("b.example.com");
        const TrackerConfig moved = ConfigManager::LoadSaved();
        CHECK(moved.Domain == "extra.example.com");
        CHECK(moved.ApiToken == (ownToken ? "own" : ""));
        REQUIRE_FALSE(moved.JiraBackends.empty());
        CHECK(moved.JiraBackends[0].Domain == "b.example.com");
        CHECK(moved.JiraBackends[0].ApiToken.empty());

        ConfigManager::Update([](TrackerConfig& cfg) { cfg.WindowX = 5; }); // a whole-image save in between
        setFirstSite("a.example.com");
        const TrackerConfig restored = ConfigManager::LoadSaved();
        CHECK(restored.ApiToken == (ownToken ? "own" : "stored"));
        REQUIRE_FALSE(restored.JiraBackends.empty());
        CHECK(restored.JiraBackends[0].ApiToken == "stored");
    }
}

TEST_CASE("a site given by the environment keeps its stored token while config.set changes the file's site") {
    struct Case {
        const char* Tracker;
        bool JiraKept;
        bool PlaneKept;
    };
    // The variable names the active tracker's site only.
    for (const Case& c : {Case{"Jira", true, false}, Case{"plane", false, true}, Case{"GitHub", false, false}}) {
        CAPTURE(c.Tracker);
        smatchet_tests::TestEnvGuard env;
        ConfigManager::Update([&c](TrackerConfig& cfg) {
            cfg.TrackerType = c.Tracker;
            cfg.Domain = "a.example.com";
            cfg.ApiToken = "stored";
            cfg.PlaneUrl = "https://p.example.com";
            cfg.PlaneApiKey = "plane";
        });
        {
            const EnvSiteScope envSite("https://env.example.com");
            REQUIRE(ConfigManager::SetConfigKey("domain", "b.example.com", ConfigManager::KeyEffect::Restart));
            REQUIRE(
                ConfigManager::SetConfigKey("plane_url", "https://q.example.com", ConfigManager::KeyEffect::Restart));
            ConfigManager::InvalidateCache();
            const TrackerConfig next = ConfigManager::LoadSaved();
            CHECK(next.ApiToken == (c.JiraKept ? "stored" : ""));
            CHECK(next.ApiTokenWithheld == !c.JiraKept);
            CHECK(next.PlaneApiKey == (c.PlaneKept ? "plane" : ""));
            CHECK(next.PlaneApiKeyWithheld == !c.PlaneKept);
            const TrackerConfig running = ConfigManager::Load(); // still on the sites it started with
            CHECK(running.ApiToken == "stored");
            CHECK(running.PlaneApiKey == "plane");
        }
        // Without the variable the file's site counts again.
        CHECK(ConfigManager::LoadSaved().ApiToken.empty());
        CHECK(ConfigManager::LoadSaved().PlaneApiKey.empty());
    }
}

TEST_CASE("SettleWithheldSecrets: a token the environment supplied is not withheld, a missing one still is") {
    TrackerConfig cfg;
    cfg.ApiTokenWithheld = true;
    cfg.ApiToken = "from-environment";
    cfg.PlaneApiKeyWithheld = true;
    SettleWithheldSecrets(nlohmann::json::object(), cfg, /*log=*/false);
    CHECK_FALSE(cfg.ApiTokenWithheld);
    CHECK(cfg.ApiToken == "from-environment");
    CHECK(cfg.PlaneApiKeyWithheld);
}

TEST_CASE("SettleWithheldSecrets: the environment's site frees only the token of the tracker it was given to") {
    const EnvSiteScope envSite("https://env.example.com");
    const nlohmann::json j = {{"plane_api_key", "plane"}};
    TrackerConfig cfg;
    cfg.TrackerType = "Plane"; // chosen on the command line after the variable went to another tracker
    cfg.PlaneUrl = "https://q.example.com";
    cfg.PlaneApiKeyWithheld = true;
    SettleWithheldSecrets(j, cfg, /*log=*/false);
    CHECK(cfg.PlaneApiKeyWithheld);
    CHECK(cfg.PlaneApiKey.empty());
}
