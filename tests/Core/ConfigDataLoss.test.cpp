// Settings and views a save must not lose: secrets this process cannot decrypt, values behind an environment override,
// changes that wait for a retry, and layout files with bytes that are not UTF-8.

#include "../support/DataSyncFaultScope.h"
#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "JiraBackendInstancesPure.h"
#include "TrackerConfigSaveRepair.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

struct EnvVar {
    EnvVar(const char* name, const char* value) : name_(name) { Set(value); }
    ~EnvVar() { Clear(); }
    EnvVar(const EnvVar&) = delete;
    EnvVar& operator=(const EnvVar&) = delete;
    void Set(const char* value) {
#if defined(_WIN32)
        ::_putenv_s(name_, value);
#else
        ::setenv(name_, value, 1);
#endif
        ConfigManager::InvalidateCache();
    }
    void Clear() {
#if defined(_WIN32)
        ::_putenv_s(name_, "");
#else
        ::unsetenv(name_);
#endif
        ConfigManager::InvalidateCache();
    }

  private:
    const char* name_;
};

struct WorkerScope {
    WorkerScope() {
        smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(20));
        smatchet::config_save::Start();
    }
    ~WorkerScope() {
        smatchet::config_save::Stop();
        smatchet::config_save::SetRetryBaseDelayForTest(std::chrono::milliseconds(0));
    }
    WorkerScope(const WorkerScope&) = delete;
    WorkerScope& operator=(const WorkerScope&) = delete;
};

template <typename Predicate> bool Eventually(Predicate pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

nlohmann::json ConfigFile() {
    std::ifstream f(ConfigManager::GetConfigPath(), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return nlohmann::json::parse(text, nullptr, false);
}

void WriteConfigFile(const nlohmann::json& j) {
    {
        std::ofstream f(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc);
        f << j.dump();
    }
    ConfigManager::InvalidateCache();
}

PersistentViewsFile OneView(const std::string& backend, const std::string& name, const std::string& query) {
    PersistentViewsFile file;
    ViewDefinition v;
    v.Id = "v1";
    v.Name = name;
    v.Jql = query;
    file.Backends[backend].Views.push_back(v);
    file.Backends[backend].ActiveViewId = v.Id;
    return file;
}

} // namespace

TEST_CASE("a secret this process cannot decrypt survives a save (#2953)") {
    smatchet_tests::TestEnvGuard env;
    nlohmann::json j;
    j["tracker_type"] = "Jira";
    j["domain"] = "https://acme.example.com";
    j["token_enc"] = "bm90LW91cnM=";
    j["ai_api_key_enc"] = "YWktbm90LW91cnM=";
    j["bugreport_persist_pat"] = true;
    j["bugreport_github_pat_enc"] = "cGF0LW5vdC1vdXJz";
    WriteConfigFile(j);
    TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.ApiToken.empty());

    SUBCASE("an unrelated change keeps them all") {
        cfg.MaxUserChanges = 77;
        ConfigManager::Save(cfg);
        CHECK(ConfigFile().value("token_enc", "") == "bm90LW91cnM=");
        CHECK(ConfigFile().value("ai_api_key_enc", "") == "YWktbm90LW91cnM=");
        CHECK(ConfigFile().value("bugreport_github_pat_enc", "") == "cGF0LW5vdC1vdXJz");
    }
    SUBCASE("a new value replaces it") {
        cfg.ApiToken = "entered";
        ConfigManager::Save(cfg);
        CHECK(ConfigFile().value("token_enc", "") != "bm90LW91cnM=");
        ConfigManager::InvalidateCache();
        CHECK(ConfigManager::Load().ApiToken == "entered");
    }
    SUBCASE("a value stored later and then removed stays removed") {
        cfg.ApiToken = "entered";
        ConfigManager::Save(cfg);
        cfg.ApiToken.clear();
        ConfigManager::Save(cfg);
        CHECK(ConfigFile().value("token_enc", "").empty());
        CHECK(ConfigFile().value("token", "").empty());
    }
    SUBCASE("choosing not to store the bug-report token removes it") {
        cfg.BugReportPersistPat = false;
        ConfigManager::Save(cfg);
        CHECK(ConfigFile().value("bugreport_github_pat_enc", "").empty());
    }
    SUBCASE("a changed site keeps the record of the site it was saved for") {
        cfg.Domain = "https://other.example.com";
        ConfigManager::Save(cfg);
        CHECK(ConfigFile().value("domain", "") == "https://other.example.com");
        CHECK(ConfigFile().value("token_enc", "") == "bm90LW91cnM=");
        CHECK(ConfigFile().value("token_site", "") == "https://acme.example.com");
        // Once it can be read again (here: stored readable), the recorded site keeps it from the new one.
        nlohmann::json readable = ConfigFile();
        readable.erase("token_enc");
        readable["token"] = "readable-again";
        WriteConfigFile(readable);
        const TrackerConfig later = ConfigManager::Load();
        CHECK(later.ApiToken.empty());
        CHECK(later.ApiTokenWithheld);
    }
}

TEST_CASE(
    "the undecrypted token of an extra Jira site survives a save and is not replaced by the first site's (#2953)") {
    smatchet_tests::TestEnvGuard env;
    nlohmann::json extra;
    extra["domain"] = "https://two.example.com";
    extra["email"] = "";
    extra["token_enc"] = "ZXh0cmE=";
    nlohmann::json j;
    j["tracker_type"] = "Jira";
    j["domain"] = "https://one.example.com";
    j["token"] = "first-site-token";
    j["jira_backends"] = nlohmann::json::array();
    j["jira_backends"].push_back(extra);
    SUBCASE("while it is not selected") {}
    SUBCASE("while it is selected") { j["active_jira_domain"] = "https://two.example.com"; }
    WriteConfigFile(j);

    TrackerConfig cfg = ConfigManager::Load();
    if (j.contains("active_jira_domain") && cfg.Domain == "https://two.example.com") {
        CHECK(cfg.ApiToken.empty());
    }
    cfg.MaxUserChanges = 77;
    ConfigManager::Save(cfg);
    const nlohmann::json saved = ConfigFile();
    REQUIRE(saved["jira_backends"].size() == 1);
    CHECK(saved["jira_backends"][0].value("token_enc", "") == "ZXh0cmE=");
    CHECK(saved["jira_backends"][0].value("token", "").empty());
}

TEST_CASE("what the environment sets for one run is not saved (#3073)") {
    smatchet_tests::TestEnvGuard env;
    {
        TrackerConfig seed;
        seed.TrackerType = "Jira";
        seed.Domain = "https://mine.example.com";
        seed.ApiToken = "my-token";
        seed.McpPort = 7001;
        ConfigManager::Save(seed);
    }
    EnvVar url("SMATCHET_TRACKER_BASE_URL", "https://run.example.com");
    EnvVar token("SMATCHET_TRACKER_TOKEN", "run-token");
    EnvVar port("SMATCHET_MCP_PORT", "9999");
    TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.Domain == "https://run.example.com");
    REQUIRE(cfg.ApiToken == "run-token");
    REQUIRE(cfg.McpPort == 9999);
    std::string wantDomain = "https://mine.example.com";
    std::string wantToken = "my-token";
    int wantPort = 7001;

    SUBCASE("by a save of the live config") {
        cfg.MaxUserChanges = 77;
        ConfigManager::Save(cfg);
    }
    SUBCASE("by an update") {
        ConfigManager::Update([](TrackerConfig& c) { c.MaxUserChanges = 77; });
    }
    SUBCASE("a value the user changes in the run is saved, the others are not") {
        cfg.MaxUserChanges = 77;
        cfg.McpPort = 7002;
        wantPort = 7002;
        ConfigManager::Save(cfg);
    }
    SUBCASE("a token the user enters in the run is saved with the site it was entered for") {
        cfg.MaxUserChanges = 77;
        cfg.ApiToken = "entered";
        wantToken = "entered";
        wantDomain = "https://run.example.com";
        ConfigManager::Save(cfg);
    }
    url.Clear();
    token.Clear();
    port.Clear();
    const TrackerConfig next = ConfigManager::Load();
    CHECK(next.MaxUserChanges == 77);
    CHECK(next.Domain == wantDomain);
    CHECK(next.ApiToken == wantToken);
    CHECK(next.McpPort == wantPort);
}

TEST_CASE("a saved token never follows a site changed during a run with an override (#3073)") {
    smatchet_tests::TestEnvGuard env;
    {
        TrackerConfig seed;
        seed.TrackerType = "Jira";
        seed.Domain = "https://mine.example.com";
        seed.ApiToken = "my-token";
        ConfigManager::Save(seed);
    }
    EnvVar token("SMATCHET_TRACKER_TOKEN", "run-token");
    TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.ApiToken == "run-token");
    cfg.Domain = "https://elsewhere.example.com";
    ConfigManager::Save(cfg);
    token.Clear();
    const TrackerConfig next = ConfigManager::Load();
    CHECK(next.Domain == "https://elsewhere.example.com");
    CHECK(next.ApiToken.empty());
}

TEST_CASE("a key set by a command during a run with an override is kept by the next save (#3073)") {
    smatchet_tests::TestEnvGuard env;
    {
        TrackerConfig seed;
        seed.TrackerType = "Jira";
        seed.McpPort = 7001;
        ConfigManager::Save(seed);
    }
    EnvVar port("SMATCHET_MCP_PORT", "9999");
    TrackerConfig live = ConfigManager::Load();
    ConfigManager::KeyWrite write;
    REQUIRE(ConfigManager::SetConfigKey("mcp_port", 7003, ConfigManager::KeyEffect::Live, &write));
    REQUIRE(ConfigManager::ApplyKeyWrite(write, &live) == ConfigManager::KeyApply::Applied);
    ConfigManager::Save(live);
    port.Clear();
    CHECK(ConfigManager::Load().McpPort == 7003);
}

TEST_CASE("a failed save retries with the value a capture scenario had pinned (#3078)") {
    smatchet_tests::TestEnvGuard env;
    {
        TrackerConfig seed;
        seed.TrackerType = "Jira";
        seed.GitHubPat = "user-pat";
        ConfigManager::Save(seed);
        (void)ConfigManager::TakeConfigWriteFailureNotice();
    }
    WorkerScope worker;
    const int hook =
        smatchet::config_repair::RegisterTrackerConfigRepair([](TrackerConfig& c) { c.GitHubPat = "user-pat"; });
    TrackerConfig cfg = ConfigManager::Load();
    cfg.GitHubPat.clear();
    cfg.MaxUserChanges = 78;
    {
        smatchet_tests::DataSyncFaultScope fault;
        ConfigManager::Save(cfg);
        smatchet::config_repair::UnregisterTrackerConfigRepair(hook);
    }
    REQUIRE(Eventually([] {
        ConfigManager::InvalidateCache();
        return ConfigManager::Load().MaxUserChanges == 78;
    }));
    CHECK(ConfigManager::Load().GitHubPat == "user-pat");
}

TEST_CASE("the retry of a failed update does not undo a key the running program has not taken over (#2896)") {
    smatchet_tests::TestEnvGuard env;
    {
        TrackerConfig seed;
        seed.TrackerType = "Jira";
        seed.MaxUserChanges = 50;
        ConfigManager::Save(seed);
        (void)ConfigManager::TakeConfigWriteFailureNotice();
    }
    WorkerScope worker;
    const TrackerConfig live = ConfigManager::Load();
    // Written for the next start; the live config keeps the old value.
    REQUIRE(ConfigManager::SetConfigKey("max_user_changes", 70, ConfigManager::KeyEffect::Restart));
    {
        smatchet_tests::DataSyncFaultScope fault;
        ConfigManager::Update([](TrackerConfig& c) { c.McpPort = 7011; });
    }
    REQUIRE(Eventually([] {
        ConfigManager::InvalidateCache();
        return ConfigManager::Load().McpPort == 7011;
    }));
    ConfigManager::Save(live);
    CHECK(ConfigFile()["max_user_changes"] == 70); // Load keeps the running 50 until the restart
}

TEST_CASE("views and panes with bytes that are not UTF-8 are saved (#3074, #3075)") {
    smatchet_tests::TestEnvGuard env;
    bool ok = false;
    CHECK_NOTHROW(ok = ConfigManager::SavePersistentViewsToDisk(OneView("Jira", "caf\xE9", "Q")));
    CHECK(ok);
    CHECK(ConfigManager::LoadPersistentViewsFromDisk().Backends["Jira"].Views.at(0).Name == "caf\xEF\xBF\xBD");

    PersistentPanesFile panes;
    GridPaneDescriptor pane;
    pane.Id = "main";
    pane.Title = "caf\xE9";
    panes.Panes.push_back(pane);
    ok = false;
    CHECK_NOTHROW(ok = ConfigManager::SavePanesToDisk(panes));
    CHECK(ok);
    REQUIRE(ConfigManager::LoadPanesFromDisk().Panes.size() == 1);
    CHECK(ConfigManager::LoadPanesFromDisk().Panes[0].Title == "caf\xEF\xBF\xBD");
}

TEST_CASE("a view query with bytes that are not UTF-8 does not stop the settings save (#3074)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.JqlQuery = "summary ~ caf\xE9 \xC3\xA9"; // the live config takes it from the active view
    cfg.MaxUserChanges = 77;
    CHECK_NOTHROW(ConfigManager::Save(cfg));
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().MaxUserChanges == 77);
    CHECK(ConfigManager::Load().JqlQuery == "summary ~ caf\xEF\xBF\xBD \xC3\xA9");
}

TEST_CASE("a views save made while another change is being written keeps both (#3076)") {
    smatchet_tests::TestEnvGuard env;
    REQUIRE(ConfigManager::SavePersistentViewsToDisk(OneView("Jira", "before", "Q")));
    WorkerScope worker;
    REQUIRE(ConfigManager::UpdatePersistentViews([](PersistentViewsFile& file) {
        smatchet::config_save::EnqueuePersistentViews(OneView("Jira", "after", "Q"));
        std::this_thread::sleep_for(
            std::chrono::milliseconds(200)); // the worker's save would land here without the lock
        ToolbarButton b;
        b.Tooltip = "added";
        b.CommandId = "view.next";
        file.Backends["Jira"].ToolbarAppend.push_back(b);
        return true;
    }));
    CHECK(Eventually(
        [] { return ConfigManager::LoadPersistentViewsFromDisk().Backends["Jira"].Views.at(0).Name == "after"; }));
    CHECK(ConfigManager::LoadPersistentViewsFromDisk().Backends["Jira"].ToolbarAppend.size() == 1);
}

TEST_CASE("the first view of a second tracker does not get the first tracker's query (#3077)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg;
    cfg.TrackerType = "GitHub";
    cfg.JqlQuery = "project = AAA";
    bool dirty = false;
    SUBCASE("a second tracker") {
        PersistentViewsFile disk = OneView("Jira", "one", "project = AAA");
        ConfigManager::EnsureViewBucketBootstrapped(disk, "GitHub", cfg, dirty);
        CHECK(disk.Backends["GitHub"].Views.at(0).Jql != "project = AAA");
    }
    SUBCASE("the only tracker keeps the query of the settings") {
        PersistentViewsFile disk;
        ConfigManager::EnsureViewBucketBootstrapped(disk, "GitHub", cfg, dirty);
        CHECK(disk.Backends["GitHub"].Views.at(0).Jql == "project = AAA");
    }
    CHECK(dirty);
}

TEST_CASE("read-only mode of a first run is told apart from one the user chose (#2952)") {
    smatchet_tests::TestEnvGuard env;
    std::ofstream(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc) << "{}";
    ConfigManager::InvalidateCache();
    TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.ReadOnlyMode);
    CHECK(cfg.ReadOnlyModeFirstRun);
    ConfigManager::Save(cfg);
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().ReadOnlyModeFirstRun); // still true after a restart before the first connection

    REQUIRE(ConfigManager::SetConfigKey("read_only_mode", true, ConfigManager::KeyEffect::Live));
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().ReadOnlyMode);
    CHECK_FALSE(ConfigManager::Load().ReadOnlyModeFirstRun);
}

TEST_CASE("a file with a typing error is no first run, so nothing ends its read-only mode (#2952)") {
    smatchet_tests::TestEnvGuard env;
    std::ofstream(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc) << R"({"read_only_mode": true,)";
    ConfigManager::InvalidateCache();
    CHECK(ConfigManager::Load().ReadOnlyMode);
    CHECK_FALSE(ConfigManager::Load().ReadOnlyModeFirstRun);
}

TEST_CASE("a published read-only choice is seen by every load before its save lands") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    REQUIRE_FALSE(cfg.ReadOnlyMode);
    ConfigManager::PublishReadOnlyMode(true);
    CHECK(ConfigManager::Load().ReadOnlyMode);
    SUBCASE("a save with the value ends it") {
        cfg.ReadOnlyMode = true;
        ConfigManager::Save(cfg);
        CHECK(ConfigManager::Load().ReadOnlyMode);
        REQUIRE(ConfigManager::SetConfigKey("read_only_mode", false, ConfigManager::KeyEffect::Live));
        CHECK_FALSE(ConfigManager::Load().ReadOnlyMode);
    }
    SUBCASE("a command is newer") {
        REQUIRE(ConfigManager::SetConfigKey("read_only_mode", false, ConfigManager::KeyEffect::Live));
        CHECK_FALSE(ConfigManager::Load().ReadOnlyMode);
    }
}

TEST_CASE("an undecrypted secret does not stay for an address it was not entered for (#2953)") {
    smatchet_tests::TestEnvGuard env;
    nlohmann::json j;
    j["tracker_type"] = "GitHub";
    j["github_pat_enc"] = "Z2g=";
    j["linear_api_key_enc"] = "bGlu";
    j["ai_api_key_enc"] = "YWk=";
    j["ai_deepseek_api_key_enc"] = "ZHM=";
    j["bugreport_persist_pat"] = true;
    j["bugreport_github_pat_enc"] = "YnVn";
    WriteConfigFile(j);
    TrackerConfig cfg = ConfigManager::Load();
    const auto kept = [](const char* key) { return !ConfigFile().value(key, "").empty(); };

    SUBCASE("GitHub, and the bug-report token that uses its address") {
        cfg.GitHubBaseUrl = "https://ghe.example.com/api/v3";
        ConfigManager::Save(cfg);
        CHECK_FALSE(kept("github_pat_enc"));
        CHECK_FALSE(kept("bugreport_github_pat_enc"));
        CHECK(kept("linear_api_key_enc"));
        CHECK(kept("ai_api_key_enc"));
        CHECK(kept("ai_deepseek_api_key_enc"));
    }
    SUBCASE("the default address written out is no change") {
        cfg.GitHubBaseUrl = "https://api.github.com";
        ConfigManager::Save(cfg);
        CHECK(kept("github_pat_enc"));
        CHECK(kept("bugreport_github_pat_enc"));
    }
    SUBCASE("Linear") {
        cfg.LinearBaseUrl = "https://linear.example.com/graphql";
        ConfigManager::Save(cfg);
        CHECK_FALSE(kept("linear_api_key_enc"));
        CHECK(kept("github_pat_enc"));
    }
    SUBCASE("the AI providers") {
        cfg.AiBaseUrl = "https://proxy.example.com/v1";
        cfg.AiDeepSeekBaseUrl = "https://proxy.example.com/ds";
        ConfigManager::Save(cfg);
        CHECK_FALSE(kept("ai_api_key_enc"));
        CHECK_FALSE(kept("ai_deepseek_api_key_enc"));
        CHECK(kept("github_pat_enc"));
    }
}

TEST_CASE("an extra Jira site renamed while its token is unreadable never uses the first site's (#2953)") {
    smatchet_tests::TestEnvGuard env;
    nlohmann::json extra;
    extra["domain"] = "https://two.example.com";
    extra["token_enc"] = "ZXh0cmE=";
    nlohmann::json j;
    j["tracker_type"] = "Jira";
    j["domain"] = "https://one.example.com";
    j["token"] = "first-site-token";
    j["jira_backends"] = nlohmann::json::array();
    j["jira_backends"].push_back(extra);
    WriteConfigFile(j);
    TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.JiraBackends.size() == 2);
    JiraBackendInstance row = cfg.JiraBackends[1];
    std::string next = "https://three.example.com";
    SUBCASE("another host") {}
    SUBCASE("the same host over http") { next = "http://two.example.com"; }
    const std::vector<std::string> before{row.Domain};
    row.Domain = next;
    REQUIRE(smatchet::jira_backends::ReplaceExtras(cfg, {row}, &before));
    REQUIRE(smatchet::jira_backends::SelectActive(cfg, next));
    CHECK(cfg.ApiToken.empty());
    ConfigManager::Save(cfg);
    CHECK(ConfigFile()["jira_backends"][0].value("token_enc", "").empty()); // it was for the old address

    for (int start = 0; start < 2; ++start) { // and a save in between keeps the note
        ConfigManager::InvalidateCache();
        TrackerConfig later = ConfigManager::Load();
        REQUIRE(smatchet::jira_backends::SelectActive(later, next));
        CHECK(later.ApiToken.empty());
        ConfigManager::Save(later);
    }
    ConfigManager::InvalidateCache();
    TrackerConfig again = ConfigManager::Load();
    SUBCASE("a token entered for it ends that") {
        again.JiraBackends[1].ApiToken = "entered";
        ConfigManager::Save(again);
        ConfigManager::InvalidateCache();
        again = ConfigManager::Load();
        REQUIRE(smatchet::jira_backends::SelectActive(again, next));
        CHECK(again.ApiToken == "entered");
    }
    SUBCASE("so does removing the site and adding it again") {
        const std::vector<std::string> added{std::string()};
        row.ApiToken.clear();
        REQUIRE(smatchet::jira_backends::ReplaceExtras(again, {row}, &added));
        REQUIRE(smatchet::jira_backends::SelectActive(again, next));
        CHECK(again.ApiToken == "first-site-token");
    }
}

TEST_CASE("an override is recognised after Preferences rewrote its spelling (#3073)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig seed;
    std::string runUrl;
    std::string shownUrl; // what Preferences makes of it
    std::string TrackerConfig::*url = &TrackerConfig::Domain;
    std::string TrackerConfig::*secret = &TrackerConfig::ApiToken;
    std::string savedUrl;
    SUBCASE("Jira: a page address") {
        seed.TrackerType = "Jira";
        savedUrl = "https://mine.example.com";
        runUrl = "https://run.atlassian.net/browse/AB-1 ";
        shownUrl = "run.atlassian.net";
    }
    SUBCASE("Plane: the web app") {
        seed.TrackerType = "Plane";
        url = &TrackerConfig::PlaneUrl;
        secret = &TrackerConfig::PlaneApiKey;
        savedUrl = "https://plane.example.com";
        runUrl = "https://app.plane.so/team/projects ";
        shownUrl = "https://api.plane.so";
    }
    SUBCASE("GitHub: the web address") {
        seed.TrackerType = "GitHub";
        url = &TrackerConfig::GitHubBaseUrl;
        secret = &TrackerConfig::GitHubPat;
        savedUrl = "https://ghe.example.com/api/v3";
        runUrl = "https://github.com/owner/repo ";
        shownUrl = "https://api.github.com";
    }
    if (runUrl.empty()) {
        return; // doctest's pass without a subcase
    }
    seed.*url = savedUrl;
    seed.*secret = "saved-token";
    ConfigManager::Save(seed);
    EnvVar site("SMATCHET_TRACKER_BASE_URL", runUrl.c_str());
    EnvVar token("SMATCHET_TRACKER_TOKEN", "run-token ");
    TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.*secret == "run-token");
    cfg.*url = shownUrl;
    cfg.MaxUserChanges = 77;
    ConfigManager::Save(cfg);
    site.Clear();
    token.Clear();
    const TrackerConfig next = ConfigManager::Load();
    CHECK(next.MaxUserChanges == 77);
    CHECK(next.*url == savedUrl);
    CHECK(next.*secret == "saved-token");
}

TEST_CASE("an overridden first Jira site is not saved as the active one (#3073)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig seed;
    seed.TrackerType = "Jira";
    seed.Domain = "https://mine.example.com";
    seed.ActiveJiraDomain = "https://mine.example.com";
    ConfigManager::Save(seed);
    const std::string before = ConfigFile().value("active_jira_domain", "");
    REQUIRE_FALSE(before.empty());
    EnvVar site("SMATCHET_TRACKER_BASE_URL", "https://run.example.com");
    TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.Domain == "https://run.example.com");
    cfg.MaxUserChanges = 77;
    ConfigManager::Save(cfg);
    CHECK(ConfigFile().value("active_jira_domain", "") == before);
}

TEST_CASE("a published read-only choice ends when another write carries it to the file (#2891)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig live = ConfigManager::Load();
    ConfigManager::Save(live);
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    {
        WorkerScope worker;
        REQUIRE(smatchet::config_save::RunTask([released]() { released.wait(); }));
        live.ReadOnlyMode = true;
        ConfigManager::PublishReadOnlyMode(true);
        smatchet::config_save::EnqueueTrackerConfig(live);
        // The worker is held, so this write takes the snapshot along.
        CHECK(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j["raw_key"] = 1; }));
        CHECK(ConfigFile().value("read_only_mode", false));
        release.set_value();
    }
    nlohmann::json file = ConfigFile();
    file["read_only_mode"] = false; // whoever writes this later is no longer overruled
    WriteConfigFile(file);
    CHECK_FALSE(ConfigManager::Load().ReadOnlyMode);
}

TEST_CASE("a command after a change of tracker keeps what the environment set for the first one apart (#3073)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig seed;
    seed.TrackerType = "Jira";
    seed.Domain = "https://mine.example.com";
    seed.ApiToken = "saved-token";
    seed.GitHubPat = "saved-pat";
    ConfigManager::Save(seed);
    std::unique_ptr<EnvVar> site;
    std::unique_ptr<EnvVar> token;
    SUBCASE("a token") { token = std::make_unique<EnvVar>("SMATCHET_TRACKER_TOKEN", "run-token"); }
    SUBCASE("a site") { site = std::make_unique<EnvVar>("SMATCHET_TRACKER_BASE_URL", "https://run.example.com"); }
    SUBCASE("both") {
        token = std::make_unique<EnvVar>("SMATCHET_TRACKER_TOKEN", "run-token");
        site = std::make_unique<EnvVar>("SMATCHET_TRACKER_BASE_URL", "https://run.example.com");
    }
    TrackerConfig live = ConfigManager::Load();
    live.TrackerType = "GitHub"; // what focusing a GitHub pane does
    ConfigManager::Save(live);

    SUBCASE("then a command from another thread") {
        ConfigManager::KeyWrite write;
        REQUIRE(ConfigManager::SetConfigKey("max_user_changes", 70, ConfigManager::KeyEffect::Live, &write));
        REQUIRE(ConfigManager::ApplyKeyWrite(write, &live) == ConfigManager::KeyApply::Applied);
    }
    SUBCASE("then a reload") {
        ConfigManager::ReloadImage image;
        std::vector<std::string> changed;
        REQUIRE(ConfigManager::ReadForReload(image));
        REQUIRE(ConfigManager::AdoptSavedKeys(image, {"max_user_changes", "log_min_level"}, &live, changed) ==
                ConfigManager::KeyApply::Applied);
    }
    live.MaxUserChanges = 71;
    ConfigManager::Save(live);
    CHECK(ConfigFile().value("domain", "") == "https://mine.example.com");
    if (site) {
        site->Clear();
    }
    if (token) {
        token->Clear();
    }
    ConfigManager::InvalidateCache();
    const TrackerConfig next = ConfigManager::Load();
    CHECK(next.Domain == "https://mine.example.com");
    CHECK(next.ApiToken == "saved-token");
    CHECK(next.GitHubPat == "saved-pat");
    CHECK(next.MaxUserChanges == 71);
}

TEST_CASE("a reloaded log level stays saved when the environment names the old one (#3070)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig seed;
    seed.LogMinLevel = "info";
    ConfigManager::Save(seed);
    EnvVar level("SMATCHET_LOG_LEVEL", "info");
    TrackerConfig live = ConfigManager::Load();
    live.LogMinLevel = "warn"; // picked in Preferences
    ConfigManager::Save(live);
    nlohmann::json file = ConfigFile();
    file["log_min_level"] = "debug";
    REQUIRE(ConfigManager::AtomicWriteTextFile(ConfigManager::GetConfigPath(), file.dump()));
    ConfigManager::ReloadImage image;
    REQUIRE(ConfigManager::ReadForReload(image));
    std::vector<std::string> changed;
    REQUIRE(ConfigManager::AdoptSavedKeys(image, {"log_min_level"}, &live, changed) ==
            ConfigManager::KeyApply::Applied);
    ConfigManager::Save(live);
    CHECK(ConfigFile().value("log_min_level", "") == "debug");
}

TEST_CASE("the HTTP body log counts as a choice made in Preferences (#2891)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg;
    ConfigManager::Save(cfg);
    cfg.LogTrackerHttpBodies = true;
    const std::uint64_t mark = ConfigManager::ChoiceMark();
    ConfigManager::ChooseConfigKeys(cfg, {"log_tracker_http_bodies"});
    CHECK(ConfigManager::ChoiceMark() == mark + 1); // the key is known, so an older queued write yields
}

TEST_CASE("a command's log level is saved also when the environment names the old one (#3073)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig seed;
    seed.LogMinLevel = "info";
    ConfigManager::Save(seed);
    EnvVar level("SMATCHET_LOG_LEVEL", "info");
    TrackerConfig live = ConfigManager::Load();
    ConfigManager::KeyWrite write;
    REQUIRE(ConfigManager::SetConfigKey("log_min_level", "debug", ConfigManager::KeyEffect::Live, &write));
    REQUIRE(ConfigManager::ApplyKeyWrite(write, &live) == ConfigManager::KeyApply::Applied);
    ConfigManager::Save(live);
    CHECK(ConfigFile().value("log_min_level", "") == "debug");
}

TEST_CASE("a saved GitHub token stays when Preferences writes out the default address (#3073)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig seed;
    seed.TrackerType = "GitHub";
    seed.GitHubBaseUrl.clear();
    seed.GitHubPat = "saved-pat";
    ConfigManager::Save(seed);
    EnvVar token("SMATCHET_TRACKER_TOKEN", "run-pat");
    TrackerConfig cfg = ConfigManager::Load();
    REQUIRE(cfg.GitHubPat == "run-pat");
    cfg.GitHubBaseUrl = "https://api.github.com";
    ConfigManager::Save(cfg);
    token.Clear();
    CHECK(ConfigManager::Load().GitHubPat == "saved-pat");
}

TEST_CASE("the token of the site the environment names is used, also with a space after the address (#3073)") {
    smatchet_tests::TestEnvGuard env;
    nlohmann::json j;
    j["tracker_type"] = "Jira";
    j["domain"] = "https://other.example.com";
    j["token"] = "saved-token";
    j["token_site"] = "https://mine.example.com";
    WriteConfigFile(j);
    REQUIRE(ConfigManager::Load().ApiTokenWithheld);
    EnvVar site("SMATCHET_TRACKER_BASE_URL", "https://mine.example.com ");
    ConfigManager::InvalidateCache();
    const std::string withSpace = ConfigManager::Load().ApiToken;
    EnvVar plain("SMATCHET_TRACKER_BASE_URL", "https://mine.example.com");
    ConfigManager::InvalidateCache();
    CHECK(withSpace == ConfigManager::Load().ApiToken);
    CHECK_FALSE(withSpace.empty());
}

TEST_CASE("a mistyped mark on an extra Jira site does not cost the sites after it (#2953)") {
    smatchet_tests::TestEnvGuard env;
    nlohmann::json j;
    j["tracker_type"] = "Jira";
    j["domain"] = "https://one.example.com";
    j["jira_backends"] = nlohmann::json::parse(
        R"([{"domain":"https://two.example.com","token_withheld":"yes"},{"domain":"https://three.example.com"}])");
    WriteConfigFile(j);
    TrackerConfig cfg = ConfigManager::Load();
    CHECK(cfg.JiraBackends.size() == 3);
    cfg.JiraBackends[0].ApiToken = cfg.ApiToken = "first-site-token";
    REQUIRE(smatchet::jira_backends::SelectActive(cfg, "https://two.example.com"));
    CHECK(cfg.ApiToken.empty()); // a mark that cannot be read still withholds
}

TEST_CASE("settings that cannot be written as text are reported like any failed save (#3074)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    ConfigManager::Save(cfg);
    (void)ConfigManager::TakeConfigWriteFailureNotice();
    cfg.GitCommitRepos = "\xFF";
    CHECK_THROWS(ConfigManager::Save(cfg));
    CHECK(ConfigManager::TakeConfigWriteFailureNotice());
}
