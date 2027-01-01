// How one stored secret is read and written on each platform. The storage is a parameter, so all three run everywhere.

#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "ConfigManager_Internal.h"
#include "JiraBackendInstancesPure.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <vector>

using smatchet::config_detail::LoadedSecret;
using smatchet::config_detail::ReadStoredSecret;
using smatchet::config_detail::SecretCodec;
using smatchet::config_detail::SecretStorage;
using smatchet::config_detail::WriteStoredSecret;
using State = smatchet::config_detail::LoadedSecret::State;

namespace {

const SecretStorage kEvery[] = {SecretStorage::Dpapi, SecretStorage::Keystore, SecretStorage::Plain};
const SecretStorage kEncrypting[] = {SecretStorage::Dpapi, SecretStorage::Keystore};

// Encrypts by a prefix, and reads only what it wrote itself. `canProtect` false: the platform service is down.
SecretCodec TestCodec(bool canProtect = true) {
    SecretCodec codec;
    codec.Protect = [canProtect](const std::string& value) {
        return canProtect && !value.empty() ? "mine:" + value : std::string();
    };
    codec.Unprotect = [](const char*, const std::string& ciphertext) {
        return ciphertext.compare(0, 5, "mine:") == 0 ? ciphertext.substr(5) : std::string();
    };
    return codec;
}

LoadedSecret Read(const nlohmann::json& j, SecretStorage storage) {
    return ReadStoredSecret(j, "key", "key_enc", storage, TestCodec());
}

nlohmann::json Written(nlohmann::json j, const std::string& value, SecretStorage storage, bool canProtect = true) {
    WriteStoredSecret(j, "key", "key_enc", value, storage, TestCodec(canProtect));
    return j;
}

} // namespace

TEST_CASE("stored secret: what is written is read back, and an empty one removes it") {
    for (const SecretStorage storage : kEvery) {
        CAPTURE(static_cast<int>(storage));
        const nlohmann::json j = Written({{"key_enc", "foreign"}, {"other", 1}}, "s", storage);
        const LoadedSecret loaded = Read(j, storage);
        CHECK(loaded.Status == State::Ok);
        CHECK(loaded.Value == "s");
        CHECK_FALSE(loaded.PlainTextFound);
        CHECK(j.size() == 2);
        CHECK(Written(j, "", storage) == nlohmann::json({{"other", 1}}));
    }
}

TEST_CASE("stored secret: nothing stored, or a value of another type, is absent") {
    for (const SecretStorage storage : kEvery) {
        CAPTURE(static_cast<int>(storage));
        CHECK(Read(nlohmann::json::object(), storage).Status == State::Absent);
        CHECK(Read({{"key", ""}, {"key_enc", ""}}, storage).Status == State::Absent);
        CHECK(Read({{"key", 7}, {"key_enc", nlohmann::json::array()}}, storage).Status == State::Absent);
    }
}

TEST_CASE("stored secret: a ciphertext this machine cannot read is reported with its content (#2953)") {
    for (const SecretStorage storage : kEvery) {
        CAPTURE(static_cast<int>(storage));
        const LoadedSecret loaded = Read({{"key_enc", "foreign"}}, storage);
        CHECK(loaded.Status == State::Undecryptable);
        CHECK(loaded.Value.empty());
        CHECK(loaded.Ciphertext == "foreign");
    }
}

TEST_CASE("stored secret: plain text left by an older version is used and flagged where the platform encrypts") {
    for (const SecretStorage storage : kEncrypting) {
        CAPTURE(static_cast<int>(storage));
        const LoadedSecret loaded = Read({{"key", "old"}}, storage);
        CHECK(loaded.Status == State::Ok);
        CHECK(loaded.Value == "old");
        CHECK(loaded.PlainTextFound);
    }
    CHECK_FALSE(Read({{"key", "s"}}, SecretStorage::Plain).PlainTextFound);
}

TEST_CASE("stored secret: Android never takes plain text beside a ciphertext it cannot read") {
    const nlohmann::json both = {{"key", "injected"}, {"key_enc", "foreign"}};
    const LoadedSecret android = Read(both, SecretStorage::Keystore);
    CHECK(android.Status == State::Undecryptable);
    CHECK(android.Value.empty());
    CHECK(android.PlainTextFound);                               // so that a save takes it off the disk
    CHECK(Read(both, SecretStorage::Dpapi).Value == "injected"); // the fallback of a failed encryption (#1770)
}

TEST_CASE("stored secret: when encrypting fails") {
    // Windows keeps the only copy as plain text (#1770).
    CHECK(Written({{"key_enc", "mine:old"}}, "s", SecretStorage::Dpapi, false) == nlohmann::json({{"key", "s"}}));
    // Android writes no plain text. It keeps the ciphertext only when that is the same secret.
    CHECK(Written({{"key_enc", "mine:old"}, {"key", "s"}}, "s", SecretStorage::Keystore, false).empty());
    CHECK(Written({{"key_enc", "mine:s"}, {"key", "s"}}, "s", SecretStorage::Keystore, false) ==
          nlohmann::json({{"key_enc", "mine:s"}}));
}

TEST_CASE("replacing the extra Jira sites keeps an unreadable token for the same site only (#2953)") {
    TrackerConfig cfg;
    cfg.Domain = "a.example.com";
    smatchet::jira_backends::EnsureHydrated(cfg);
    for (const char* host : {"b.example.com", "c.example.com", "d.example.com"}) {
        JiraBackendInstance site;
        site.Domain = host;
        site.UnreadableToken = std::string("sealed-") + host;
        REQUIRE(smatchet::jira_backends::AddExtra(cfg, site));
    }
    JiraBackendInstance plainHttp;
    plainHttp.Domain = "e.example.com";
    plainHttp.UnreadableToken = "sealed-e";
    REQUIRE(smatchet::jira_backends::AddExtra(cfg, plainHttp));
    std::vector<JiraBackendInstance> rows(4); // what Preferences sends: no UnreadableToken
    rows[0].Domain = "https://b.example.com/";
    rows[1].Domain = "c.example.com";
    rows[1].ApiToken = "entered";
    rows[2].Domain = "elsewhere.example.com";
    rows[3].Domain = "http://e.example.com"; // the same host, but not the same site
    REQUIRE(smatchet::jira_backends::ReplaceExtras(cfg, rows));
    REQUIRE(cfg.JiraBackends.size() == 5);
    CHECK(cfg.JiraBackends[1].UnreadableToken == "sealed-b.example.com");
    CHECK(cfg.JiraBackends[2].UnreadableToken.empty());
    CHECK(cfg.JiraBackends[3].UnreadableToken.empty());
    CHECK(cfg.JiraBackends[4].UnreadableToken.empty());
}

TEST_CASE("a stored token keeps the site it was saved for while the environment names another (#3073)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig image;
    image.Domain = "https://env.example.com/";
    image.ApiToken = "stored";
    auto taken = std::make_shared<smatchet::config_detail::ConfigOverrides>();
    taken->Settings["domain"] = "https://env.example.com";
    image.Overrides = taken;

    // A file of an older version: no site recorded.
    nlohmann::json j = {{"domain", "a.example.com"}, {"token", "stored"}};
    smatchet::config_detail::SettleSitesOfKeptSecrets(j, image);
    smatchet::config_detail::SaveScalarFieldsKeepingOverridden(j, image);
    smatchet::config_detail::SaveSecretsAndPurgeLegacy(j, image);
    CHECK(j.value("domain", "") == "a.example.com");
    // Windows has encrypted it in this save, so it is read as this platform stores it.
    const SecretCodec platform{smatchet::config_detail::ProtectSecretForConfig,
                               smatchet::config_detail::UnprotectSecretFieldFromConfig};
    CHECK(ReadStoredSecret(j, "token", "token_enc", smatchet::config_detail::PlatformSecretStorage(), platform).Value ==
          "stored");
    CHECK(j.value("token_site", "") == "https://a.example.com");

    // A token entered for the environment's site is recorded for that one, so it is not sent to the stored site.
    image.ApiToken = "entered";
    smatchet::config_detail::SaveSecretsAndPurgeLegacy(j, image);
    CHECK(j.value("domain", "") == "a.example.com");
    CHECK(j.value("token_site", "") == "https://env.example.com");
}

TEST_CASE("stored secret: a save does not encrypt an unchanged secret again (#2953)") {
    // As DPAPI does, this gives another ciphertext each time. A config that failed to decrypt the first one keeps the
    // key only while the file still has that one.
    int calls = 0;
    SecretCodec codec;
    codec.Protect = [&calls](const std::string& value) { return std::to_string(++calls) + ":" + value; };
    codec.Unprotect = [](const char*, const std::string& ciphertext) {
        const std::string::size_type colon = ciphertext.find(':');
        return colon == std::string::npos ? std::string() : ciphertext.substr(colon + 1);
    };
    for (const SecretStorage storage : kEncrypting) {
        CAPTURE(static_cast<int>(storage));
        nlohmann::json j = {{"key", "plain sibling"}};
        WriteStoredSecret(j, "key", "key_enc", "s", storage, codec);
        const nlohmann::json first = j;
        CHECK_FALSE(j.contains("key"));
        WriteStoredSecret(j, "key", "key_enc", "s", storage, codec);
        CHECK(j == first);
        WriteStoredSecret(j, "key", "key_enc", "other", storage, codec);
        CHECK(ReadStoredSecret(j, "key", "key_enc", storage, codec).Value == "other");
    }
}

namespace {

// `j` after a save of `image` over it: the three steps of the save that concern secrets and addresses.
nlohmann::json SavedOver(nlohmann::json j, const TrackerConfig& image) {
    smatchet::config_detail::SettleSitesOfKeptSecrets(j, image);
    smatchet::config_detail::SaveScalarFieldsKeepingOverridden(j, image);
    smatchet::config_detail::SaveSecretsAndPurgeLegacy(j, image);
    smatchet::config_detail::SaveJiraBackendExtras(j, image);
    return j;
}

} // namespace

TEST_CASE("a GitHub key that could not be decrypted does not follow a changed address (#2953)") {
    const nlohmann::json file = {{"github_pat_enc", "foreign"}};
    TrackerConfig image;
    image.UnreadableSecrets.push_back({"github_pat_enc", "foreign"});
    image.GitHubBaseUrl = "https://api.github.com"; // what Preferences makes of the empty one
    CHECK(SavedOver(file, image).value("github_pat_enc", "") == "foreign");
    image.GitHubBaseUrl = "https://github.example.com/api/v3";
    CHECK_FALSE(SavedOver(file, image).contains("github_pat_enc"));
}

TEST_CASE("a setting changed and then set back to the environment's value is saved both times (#3073)") {
    auto taken = std::make_shared<smatchet::config_detail::ConfigOverrides>();
    taken->Settings["mcp_allow_remote"] = false;
    TrackerConfig live;
    live.Overrides = taken;
    live.McpAllowRemote = false;
    nlohmann::json j = {{"mcp_allow_remote", true}};
    j = SavedOver(j, live);
    CHECK(j.value("mcp_allow_remote", false)); // untouched: the file keeps its own
    live.McpAllowRemote = true;
    j = SavedOver(j, live);
    CHECK(j.value("mcp_allow_remote", false));
    live.McpAllowRemote = false;
    j = SavedOver(j, live);
    CHECK_FALSE(j.value("mcp_allow_remote", true));
}

TEST_CASE("an extra Jira site survives a run whose environment names it as the first (#3073)") {
    auto taken = std::make_shared<smatchet::config_detail::ConfigOverrides>();
    taken->Settings["domain"] = "x.example.com";
    TrackerConfig image; // as Preferences leaves it: the extra is a duplicate of the first site
    image.Domain = "x.example.com";
    image.ActiveJiraDomain = "x.example.com";
    image.Overrides = taken;
    smatchet::jira_backends::EnsureHydrated(image);
    const nlohmann::json file = {
        {"domain", "f.example.com"},
        {"active_jira_domain", "x.example.com"},
        {"jira_backends", nlohmann::json::array({{{"domain", "x.example.com"}, {"token", "stored-x"}}})}};
    const nlohmann::json saved = SavedOver(file, image);
    CHECK(saved.value("domain", "") == "f.example.com");
    CHECK(saved.value("active_jira_domain", "") == "x.example.com");
    REQUIRE(saved.contains("jira_backends"));
    REQUIRE(saved["jira_backends"].size() == 1);
    const nlohmann::json& kept = saved["jira_backends"][0];
    CHECK(kept.value("domain", "") == "x.example.com");
    namespace detail = smatchet::config_detail;
    const SecretCodec codec{detail::ProtectSecretForConfig, detail::UnprotectSecretFieldFromConfig};
    const LoadedSecret token = ReadStoredSecret(kept, "token", "token_enc", detail::PlatformSecretStorage(), codec);
    CHECK(token.Value == "stored-x");
    CHECK_FALSE(token.PlainTextFound); // old plain text is encrypted where the platform does that
}

TEST_CASE("an extra Jira site whose own token cannot be decrypted goes without one") {
    TrackerConfig cfg;
    cfg.Domain = "a.example.com";
    cfg.ApiToken = "first";
    smatchet::jira_backends::EnsureHydrated(cfg);
    JiraBackendInstance site;
    site.Domain = "b.example.com";
    REQUIRE(smatchet::jira_backends::AddExtra(cfg, site));
    site.Domain = "c.example.com";
    site.UnreadableToken = "foreign";
    REQUIRE(smatchet::jira_backends::AddExtra(cfg, site));
    REQUIRE(smatchet::jira_backends::SelectActive(cfg, "b.example.com"));
    CHECK(cfg.ApiToken == "first");
    REQUIRE(smatchet::jira_backends::SelectActive(cfg, "c.example.com"));
    CHECK(cfg.ApiToken.empty());
}

TEST_CASE("a GitHub or Linear key entered for the environment's address is stored with that address (#3073)") {
    struct Row {
        const char* UrlKey;
        const char* Key;
        std::string TrackerConfig::*Url;
        std::string TrackerConfig::*Secret;
    };
    const Row rows[] = {
        {"github_base_url", "github_pat", &TrackerConfig::GitHubBaseUrl, &TrackerConfig::GitHubPat},
        {"linear_base_url", "linear_api_key", &TrackerConfig::LinearBaseUrl, &TrackerConfig::LinearApiKey}};
    for (const Row& row : rows) {
        CAPTURE(std::string(row.UrlKey));
        auto taken = std::make_shared<smatchet::config_detail::ConfigOverrides>();
        taken->Settings[row.UrlKey] = "https://env.example.com";
        TrackerConfig live;
        live.Overrides = taken;
        live.*row.Url = "https://env.example.com";
        live.*row.Secret = "stored";
        nlohmann::json j;
        smatchet::config_detail::SaveScalarFields(j, TrackerConfig());
        j[row.UrlKey] = "https://file.example.com";
        smatchet::config_detail::SaveSecretsAndPurgeLegacy(j, live); // the stored key, as this platform writes it
        j = SavedOver(j, live);
        CHECK(j.value(row.UrlKey, "") == "https://file.example.com"); // the stored key keeps the stored address
        live.*row.Secret = "stored ";                                 // trimmed or not, it is the same key
        CHECK(SavedOver(j, live).value(row.UrlKey, "") == "https://file.example.com");
        live.*row.Secret = "entered";
        j = SavedOver(j, live);
        CHECK(j.value(row.UrlKey, "") == "https://env.example.com");
        smatchet::config_detail::SecretMigrationFlags ignored;
        TrackerConfig next;
        smatchet::config_detail::LoadSecretFields(j, next, ignored);
        CHECK(next.*row.Secret == "entered");
    }
}

TEST_CASE("a key changed and then set back to the environment's one is saved both times (#3073)") {
    auto taken = std::make_shared<smatchet::config_detail::ConfigOverrides>();
    taken->Secrets["github_pat_enc"] = "from-env";
    TrackerConfig live;
    live.Overrides = taken;
    nlohmann::json j = nlohmann::json::object();
    const auto savedKey = [&](const char* value) {
        live.GitHubPat = value;
        j = SavedOver(j, live);
        smatchet::config_detail::SecretMigrationFlags ignored;
        TrackerConfig next;
        smatchet::config_detail::LoadSecretFields(j, next, ignored);
        return next.GitHubPat;
    };
    CHECK(savedKey("from-env").empty());
    CHECK(savedKey("entered") == "entered");
    CHECK(savedKey("from-env") == "from-env");
}

TEST_CASE("stored secret: a kept one stays, but plain text is encrypted where the platform does that") {
    const auto kept = [](nlohmann::json j, SecretStorage storage, bool canProtect = true) {
        smatchet::config_detail::EncryptKeptSecret(j, "key", "key_enc", storage, TestCodec(canProtect));
        return j;
    };
    for (const SecretStorage storage : kEncrypting) {
        CAPTURE(static_cast<int>(storage));
        CHECK(kept({{"key", "s"}}, storage) == nlohmann::json({{"key_enc", "mine:s"}}));
        CHECK(kept({{"key_enc", "foreign"}}, storage) == nlohmann::json({{"key_enc", "foreign"}}));
        CHECK(kept({{"key_enc", "mine:s"}, {"key", "old"}}, storage) == nlohmann::json({{"key_enc", "mine:s"}}));
    }
    CHECK(kept({{"key", "s"}}, SecretStorage::Dpapi, false) == nlohmann::json({{"key", "s"}}));
    CHECK(kept({{"key", "s"}}, SecretStorage::Keystore, false).empty());
    CHECK(kept({{"key", "x"}, {"key_enc", "foreign"}}, SecretStorage::Keystore) ==
          nlohmann::json({{"key_enc", "foreign"}}));
    CHECK(kept({{"key", "s"}, {"key_enc", "foreign"}}, SecretStorage::Plain) ==
          nlohmann::json({{"key", "s"}, {"key_enc", "foreign"}}));
}
