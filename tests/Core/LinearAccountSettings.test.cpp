// The list of identified Linear accounts in the settings (plan linear-account-identity): what an older file
// gives, that a whole save never changes the list, and that a failed write loses nothing.

#include "../support/TestEnvGuard.h"

#include "CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "LinearAccount.h"

#include <doctest/doctest.h>
#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

namespace account = smatchet::linear_account;
using account::LinearAccount;

const char* const kHost = "api.linear.app";

void WriteFile(const nlohmann::json& j) {
    {
        std::ofstream f(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc);
        f << j.dump();
        REQUIRE(f.good());
    }
    ConfigManager::InvalidateCache();
}

nlohmann::json FileOnDisk() {
    std::ifstream f(ConfigManager::GetConfigPath(), std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return nlohmann::json::parse(bytes, nullptr, false);
}

// The settings of a version that did not know the list.
nlohmann::json OlderFile(const std::string& apiKey) {
    nlohmann::json j = nlohmann::json::object();
    j["tracker_type"] = "Linear";
    j["linear_team_key"] = "ENG";
    j["linear_api_key"] = apiKey;
    return j;
}

LinearAccount Identified(const std::string& apiKey, const std::string& workspace, const std::string& user) {
    LinearAccount entry;
    entry.KeyHash = account::KeyHashOf(apiKey);
    entry.Host = kHost;
    entry.WorkspaceHash = account::IdHashOf("workspace", workspace);
    entry.UserHash = account::IdHashOf("user", user);
    entry.WorkspaceName = "Acme";
    entry.WorkspaceUrlName = "acme";
    return entry;
}

// The variable that overrides the saved token, for one scope.
class TokenFromEnvironment {
  public:
    explicit TokenFromEnvironment(const char* value) { Set(value); }
    ~TokenFromEnvironment() { Set(""); }
    TokenFromEnvironment(const TokenFromEnvironment&) = delete;
    TokenFromEnvironment& operator=(const TokenFromEnvironment&) = delete;

  private:
    static void Set(const char* value) {
#if defined(_WIN32)
        ::_putenv_s("SMATCHET_TRACKER_TOKEN", value); // an empty value removes it
#else
        if (*value == '\0') {
            ::unsetenv("SMATCHET_TRACKER_TOKEN");
        } else {
            ::setenv("SMATCHET_TRACKER_TOKEN", value, 1);
        }
#endif
        ConfigManager::InvalidateCache();
    }
};

const LinearAccount* Listed(const TrackerConfig& cfg, const std::string& apiKey) {
    return account::Find(cfg.LinearAccounts, account::KeyHashOf(apiKey), kHost);
}

} // namespace

TEST_CASE("Linear accounts: hashes keep keys, workspaces and users apart, and hide them") {
    CHECK(account::KeyHashOf("lin_key").size() == account::kHashHexChars);
    CHECK(account::KeyHashOf(" lin_key\n") == account::KeyHashOf("lin_key"));
    CHECK(account::KeyHashOf("  ").empty());
    CHECK(account::IdHashOf("user", "id-1") != account::IdHashOf("workspace", "id-1"));
    CHECK(account::IdHashOf("user", "").empty());
    // Queued writes of older versions carry this hash as their mark, so it must stay the same one.
    TrackerConfig cfg;
    cfg.LinearApiKey = "lin_key";
    CHECK(smatchet::cache_keys::QueuedAccountMark(cfg, "Linear@api.linear.app/eng") == account::KeyHashOf("lin_key"));
}

TEST_CASE("Linear accounts: the list keeps one entry per key and drops the oldest") {
    std::vector<LinearAccount> list;
    for (int i = 0; i < static_cast<int>(account::kMaxAccounts); ++i) {
        account::Remember(list, Identified("key-" + std::to_string(i), "w", "u"));
    }
    account::Remember(list, Identified("key-0", "other", "u"));
    REQUIRE(list.size() == account::kMaxAccounts);
    CHECK(list.back().WorkspaceHash == account::IdHashOf("workspace", "other"));
    account::Remember(list, Identified("one more", "w", "u"));
    REQUIRE(list.size() == account::kMaxAccounts);
    CHECK(account::Find(list, account::KeyHashOf("key-1"), kHost) == nullptr);
    CHECK(account::Find(list, account::KeyHashOf("key-0"), kHost) != nullptr);
    CHECK(account::Find(list, account::KeyHashOf("key-0"), "proxy.example") == nullptr);
}

TEST_CASE("Linear accounts: a file of an older version names the key it was used with, once") {
    smatchet_tests::TestEnvGuard env;
    WriteFile(OlderFile("old-key"));
    TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.LinearAccounts.size() == 1u);
    REQUIRE(Listed(cfg, "old-key") != nullptr);
    CHECK_FALSE(Listed(cfg, "old-key")->IsIdentified());
    CHECK(Listed(cfg, "old-key")->ReadOlderRows);

    // The next key is not that one, also when it is saved before the first list is written.
    cfg.LinearApiKey = "new-key";
    ConfigManager::Save(cfg);
    const TrackerConfig after = ConfigManager::Load();
    CHECK(after.LinearApiKey == "new-key");
    CHECK(Listed(after, "old-key") != nullptr);
    CHECK(Listed(after, "new-key") == nullptr);
}

TEST_CASE("Linear accounts: a fresh profile starts with an empty list, so its first key is a new one") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg;
    cfg.LinearApiKey = "first-key";
    ConfigManager::Save(cfg);
    CHECK(FileOnDisk().at("linear_accounts") == nlohmann::json::array());
    CHECK(ConfigManager::Load().LinearAccounts.empty());
}

TEST_CASE("Linear accounts: a token from the environment is not the older version's key") {
    smatchet_tests::TestEnvGuard env;
    WriteFile(OlderFile("file-key"));
    const TokenFromEnvironment token("env-key");
    const TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.LinearApiKey == "env-key");
    CHECK(Listed(cfg, "file-key") != nullptr);
    CHECK(Listed(cfg, "env-key") == nullptr);
}

TEST_CASE("Linear accounts: only the key of an older file is marked as the reader of its rows, and it stays marked") {
    smatchet_tests::TestEnvGuard env;
    WriteFile(OlderFile("old-key"));
    REQUIRE(ConfigManager::RememberLinearAccount(Identified("old-key", "w-1", "u-1")));
    REQUIRE(ConfigManager::RememberLinearAccount(Identified("new-key", "w-1", "u-2")));
    ConfigManager::InvalidateCache();
    const TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(Listed(cfg, "old-key") != nullptr);
    REQUIRE(Listed(cfg, "new-key") != nullptr);
    CHECK(Listed(cfg, "old-key")->IsIdentified());
    CHECK(Listed(cfg, "old-key")->ReadOlderRows);
    CHECK_FALSE(Listed(cfg, "new-key")->ReadOlderRows);
}

// Files of an older version whose stored key no load can read.
std::vector<nlohmann::json> FilesWithAnUnreadableKey() {
    nlohmann::json undecryptable = OlderFile("");
    undecryptable.erase("linear_api_key");
    undecryptable["linear_api_key_enc"] = "bm90IGEga2V5";
    nlohmann::json wrongType = OlderFile("");
    wrongType["token"] = 5;
    wrongType["linear_api_key"] = 7;
    return {undecryptable, wrongType};
}

TEST_CASE("Linear accounts: when the stored key cannot be read, a key entered later does not pass for it") {
    for (const nlohmann::json& file : FilesWithAnUnreadableKey()) {
        CAPTURE(file.dump());
        smatchet_tests::TestEnvGuard env;
        WriteFile(file);
        TrackerConfig cfg = ConfigManager::Load();
        CHECK(cfg.LinearApiKey.empty());
        ConfigManager::Save(cfg);
        CHECK(FileOnDisk().at("linear_accounts") == nlohmann::json::array());
        cfg.LinearApiKey = "entered-key";
        ConfigManager::Save(cfg);
        ConfigManager::Save(cfg);
        CHECK(FileOnDisk().at("linear_accounts") == nlohmann::json::array());
        CHECK(ConfigManager::Load().LinearAccounts.empty());
    }
}

TEST_CASE("Linear accounts: when the stored key cannot be read, a key from the environment does not pass for it") {
    for (const nlohmann::json& file : FilesWithAnUnreadableKey()) {
        CAPTURE(file.dump());
        smatchet_tests::TestEnvGuard env;
        WriteFile(file);
        const TokenFromEnvironment token("env-key");
        const TrackerConfig cfg = ConfigManager::Load();
        ConfigManager::Save(cfg);
        ConfigManager::Save(cfg);
        CHECK(FileOnDisk().at("linear_accounts") == nlohmann::json::array());
        CHECK(ConfigManager::Load().LinearAccounts.empty());
    }
}

TEST_CASE("Linear accounts: a key can be identified while the stored one cannot be read") {
    for (const nlohmann::json& file : FilesWithAnUnreadableKey()) {
        CAPTURE(file.dump());
        smatchet_tests::TestEnvGuard env;
        WriteFile(file);
        REQUIRE(ConfigManager::RememberLinearAccount(Identified("env-key", "w-1", "u-1")));
        const TrackerConfig cfg = ConfigManager::Load();
        REQUIRE(cfg.LinearAccounts.size() == 1u);
        CHECK(cfg.LinearAccounts[0].IsIdentified());
        CHECK_FALSE(cfg.LinearAccounts[0].ReadOlderRows); // whose rows that version left is not known
    }
}

TEST_CASE("Linear accounts: a name that is too long is left out, and the account stays usable") {
    smatchet_tests::TestEnvGuard env;
    LinearAccount entry = Identified("the-key", "w-1", "u-1");
    entry.WorkspaceName = std::string(256, 'n');
    entry.WorkspaceUrlName = std::string(257, 'u');
    SUBCASE("given by Linear") { REQUIRE(ConfigManager::RememberLinearAccount(entry)); }
    SUBCASE("in the file") {
        nlohmann::json item = nlohmann::json::object();
        item["key_hash"] = entry.KeyHash;
        item["host"] = entry.Host;
        item["workspace_hash"] = entry.WorkspaceHash;
        item["user_hash"] = entry.UserHash;
        item["workspace_name"] = entry.WorkspaceName;
        item["workspace_url_name"] = entry.WorkspaceUrlName;
        nlohmann::json j = OlderFile("the-key");
        j["linear_accounts"] = nlohmann::json::array({item});
        WriteFile(j);
    }
    const TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(Listed(cfg, "the-key") != nullptr);
    CHECK(Listed(cfg, "the-key")->IsIdentified());
    CHECK(Listed(cfg, "the-key")->WorkspaceName.size() == 256u);
    CHECK(Listed(cfg, "the-key")->WorkspaceUrlName.empty());
}

TEST_CASE("Linear accounts: a whole save of an older image keeps an account identified meanwhile") {
    smatchet_tests::TestEnvGuard env;
    WriteFile(OlderFile("old-key"));
    TrackerConfig image = ConfigManager::Load();
    REQUIRE(ConfigManager::RememberLinearAccount(Identified("old-key", "w-1", "u-1")));

    image.LinearTeamKey = "OPS";
    ConfigManager::Save(image);
    const TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.LinearTeamKey == "OPS");
    REQUIRE(cfg.LinearAccounts.size() == 1u);
    CHECK(cfg.LinearAccounts[0].WorkspaceHash == account::IdHashOf("workspace", "w-1"));
    CHECK(cfg.LinearAccounts[0].UserHash == account::IdHashOf("user", "u-1"));
    CHECK(cfg.LinearAccounts[0].WorkspaceName == "Acme");
    CHECK(cfg.LinearAccounts[0].WorkspaceUrlName == "acme");
}

TEST_CASE("Linear accounts: identifying a new key keeps the older version's entry") {
    smatchet_tests::TestEnvGuard env;
    WriteFile(OlderFile("old-key"));
    const std::uint64_t before = ConfigManager::ChangeCount();
    REQUIRE(ConfigManager::RememberLinearAccount(Identified("new-key", "w-1", "u-1")));
    CHECK(ConfigManager::ChangeCount() != before); // queued writes that wait look again
    const TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.LinearAccounts.size() == 2u);
    CHECK_FALSE(cfg.LinearAccounts[0].IsIdentified());
    CHECK(cfg.LinearAccounts[1].KeyHash == account::KeyHashOf("new-key"));
}

TEST_CASE("Linear accounts: entries that are damaged or half filled in count as none") {
    smatchet_tests::TestEnvGuard env;
    nlohmann::json j = OlderFile("old-key");
    SUBCASE("not a list") { j["linear_accounts"] = 5; }
    SUBCASE("entries of a wrong type or shape") {
        nlohmann::json halfIdentified = nlohmann::json::object();
        halfIdentified["key_hash"] = account::KeyHashOf("old-key");
        halfIdentified["host"] = kHost;
        halfIdentified["workspace_hash"] = account::IdHashOf("workspace", "w-1");
        nlohmann::json notAHash = halfIdentified;
        notAHash["user_hash"] = "someone";
        nlohmann::json numbers = nlohmann::json::object();
        numbers["key_hash"] = 1;
        j["linear_accounts"] = nlohmann::json::array({halfIdentified, notAHash, numbers, "text", nullptr});
    }
    WriteFile(j);
    const TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.LinearApiKey == "old-key");
    CHECK(cfg.LinearAccounts.empty());
    CHECK_FALSE(ConfigManager::RememberLinearAccount(LinearAccount()));
}

TEST_CASE("Linear accounts: an account that could not be written is known until the next write, which adds it") {
    smatchet_tests::TestEnvGuard env;
    WriteFile(OlderFile("old-key"));
    const auto size = ghc::filesystem::file_size(ConfigManager::GetConfigPath());
    ghc::filesystem::resize_file(ConfigManager::GetConfigPath(), 64u * 1024u * 1024u + 1u); // over the read cap
    CHECK_FALSE(ConfigManager::RememberLinearAccount(Identified("old-key", "w-1", "u-1")));
    REQUIRE(Listed(ConfigManager::Load(), "old-key") != nullptr);
    CHECK(Listed(ConfigManager::Load(), "old-key")->IsIdentified());
    ghc::filesystem::resize_file(ConfigManager::GetConfigPath(), size);
    REQUIRE(ConfigManager::RememberLinearAccount(Identified("new-key", "w-2", "u-1")));
    CHECK(FileOnDisk().at("linear_accounts").size() == 2u);
    REQUIRE(Listed(ConfigManager::Load(), "old-key") != nullptr);
    CHECK(Listed(ConfigManager::Load(), "old-key")->IsIdentified());
}

TEST_CASE("Linear accounts: the live settings take over an identified account once") {
    smatchet_tests::TestEnvGuard env;
    WriteFile(OlderFile("old-key"));
    TrackerConfig live = ConfigManager::Load();
    REQUIRE(ConfigManager::RememberLinearAccount(Identified("old-key", "w-1", "u-1")));
    CHECK_FALSE(live.LinearAccounts.at(0).IsIdentified());
    CHECK(ConfigManager::AdoptLinearAccounts(live));
    REQUIRE(live.LinearAccounts.size() == 1u);
    CHECK(live.LinearAccounts[0].IsIdentified());
    CHECK_FALSE(ConfigManager::AdoptLinearAccounts(live));
}

TEST_CASE("Linear accounts: another settings file does not get the accounts identified for the first one") {
    {
        smatchet_tests::TestEnvGuard env;
        REQUIRE(ConfigManager::RememberLinearAccount(Identified("old-key", "w-1", "u-1")));
        REQUIRE(ConfigManager::Load().LinearAccounts.size() == 1u);
    }
    smatchet_tests::TestEnvGuard other;
    CHECK(ConfigManager::Load().LinearAccounts.empty());
    REQUIRE(ConfigManager::RememberLinearAccount(Identified("new-key", "w-2", "u-2")));
    CHECK(ConfigManager::Load().LinearAccounts.size() == 1u);
}
