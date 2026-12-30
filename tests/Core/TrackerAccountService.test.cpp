// A new Linear API key is asked for its account before its first sync (plan linear-account-identity).

#include "../support/FakeConnectivityDeps.h"
#include "../support/FakeTicketSyncDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/LinearTestAccounts.h"
#include "../support/TestEnvGuard.h"

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "ConnectivityMonitorService.h"
#include "LinearAccount.h"
#include "LocalCacheManager.h"
#include "Sync/MonitorProbeConfigPure.h"
#include "Sync/TicketSyncService.h"
#include "Sync/TrackerAccountService.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace account = smatchet::linear_account;
using smatchet::sync::AccountIdentification;
using smatchet::sync::NeedsAccountIdentification;
using smatchet::sync::TrackerAccountService;
using smatchet_tests::FakeTrackerClient;

TrackerConfig LinearConfig(const std::string& apiKey) {
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = apiKey;
    return cfg;
}

TrackerAccountIdentity Someone() {
    TrackerAccountIdentity identity;
    identity.WorkspaceId = "org-1";
    identity.WorkspaceName = "Acme";
    identity.WorkspaceUrlName = "acme";
    identity.UserId = "user-1";
    return identity;
}

// Answers every reachability check the same way, and counts them.
class AnsweringFactory : public ITrackerBackendFactory {
  public:
    TrackerReachabilityProbeKind Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
    TrackerAccountIdentity Account;
    std::chrono::milliseconds Delay{0};
    bool Throws = false;
    std::atomic<int> Asked{0};

    std::unique_ptr<ITrackerBackend> Create(const std::string& kind, const TrackerConfig& /*cfg*/) override {
        ++Asked;
        std::this_thread::sleep_for(Delay);
        if (Throws) {
            throw std::runtime_error("scripted");
        }
        std::unique_ptr<FakeTrackerClient> client(new FakeTrackerClient(kind));
        client->SetReachabilityResult(Kind, "scripted");
        client->SetReachabilityAccount(Account);
        return std::move(client);
    }
};

// The production adapter's behaviour over the fake sync deps.
class IdentifyingDeps : public smatchet_tests::FakeTicketSyncDeps {
  public:
    TrackerAccountService Service;
    AnsweringFactory Answers;
    std::vector<std::string> KeysAsked;
    std::vector<std::string> AdoptedFor; ///< the cache keys queued writes were adopted for (on the sync's worker)
    bool IdentifyTrackerAccount(TrackerConfig& cfg) override {
        KeysAsked.push_back(cfg.LinearApiKey);
        return Service.Identify(cfg, Answers) != AccountIdentification::Unreachable;
    }
    void AdoptProvenQueuedWrites(const TrackerConfig& cfg) override {
        AdoptedFor.push_back(smatchet::cache_keys::TrackerCacheBackendKey(cfg));
    }
};

template <class Condition> bool WaitFor(Condition condition) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!condition()) {
        if (std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

} // namespace

TEST_CASE("Tracker account: only a Linear key without a known account is asked about") {
    smatchet_tests::TestEnvGuard env;
    AnsweringFactory factory;
    factory.Account = Someone();
    TrackerAccountService service;

    TrackerConfig jira = LinearConfig("key");
    jira.TrackerType = "Jira";
    CHECK(service.Identify(jira, factory) == AccountIdentification::Known);
    TrackerConfig noKey = LinearConfig("");
    CHECK(service.Identify(noKey, factory) == AccountIdentification::Known);
    CHECK(factory.Asked == 0);

    TrackerConfig cfg = LinearConfig("key");
    CHECK(NeedsAccountIdentification(cfg));
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Known);
    CHECK(factory.Asked == 1);
    CHECK_FALSE(NeedsAccountIdentification(cfg)); // the caller's config has the answer
    CHECK_FALSE(NeedsAccountIdentification([] {
        TrackerConfig saved = ConfigManager::Load();
        saved.TrackerType = "Linear";
        saved.LinearApiKey = "key";
        return saved;
    }()));

    // A config copied before the answer came is served from the settings.
    TrackerConfig older = LinearConfig("key");
    CHECK(service.Identify(older, factory) == AccountIdentification::Known);
    CHECK(factory.Asked == 1);
    CHECK_FALSE(NeedsAccountIdentification(older));
}

TEST_CASE("Tracker account: a failed question changes nothing and is asked again") {
    smatchet_tests::TestEnvGuard env;
    AnsweringFactory factory;
    TrackerAccountService service;
    TrackerConfig cfg = LinearConfig("key");

    factory.Kind = TrackerReachabilityProbeKind::TransportDown;
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Unreachable);
    factory.Kind = TrackerReachabilityProbeKind::ServiceUnavailable;
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Unreachable);
    factory.Throws = true;
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Unreachable);
    factory.Throws = false;
    factory.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Refused);
    factory.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable; // the workspace could not be read
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Refused);
    CHECK(ConfigManager::Load().LinearAccounts.empty());
    CHECK(NeedsAccountIdentification(cfg));

    factory.Account = Someone();
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Known);
    CHECK(factory.Asked == 6);
}

TEST_CASE("Tracker account: panes that ask at the same time share one request, also when it fails") {
    smatchet_tests::TestEnvGuard env;
    AnsweringFactory factory;
    factory.Delay = std::chrono::milliseconds(300);
    AccountIdentification expected = AccountIdentification::Known;
    SUBCASE("answered") { factory.Account = Someone(); }
    SUBCASE("not reachable") {
        factory.Kind = TrackerReachabilityProbeKind::TransportDown;
        expected = AccountIdentification::Unreachable;
    }
    TrackerAccountService service;
    std::vector<AccountIdentification> results(3, AccountIdentification::Refused);
    std::thread first([&] {
        TrackerConfig cfg = LinearConfig("key");
        results[0] = service.Identify(cfg, factory);
    });
    REQUIRE(WaitFor([&] { return factory.Asked == 1; }));
    std::vector<std::thread> others;
    for (std::size_t i = 1; i < results.size(); ++i) {
        others.emplace_back([&, i] {
            TrackerConfig cfg = LinearConfig("key");
            results[i] = service.Identify(cfg, factory);
        });
    }
    first.join();
    for (std::thread& other : others) {
        other.join();
    }
    for (const AccountIdentification result : results) {
        CHECK(result == expected);
    }
    CHECK(factory.Asked == 1);
}

TEST_CASE("Tracker account: a sync asks for a new Linear key's account first, and syncs whatever comes of it") {
    smatchet_tests::TestEnvGuard env;
    IdentifyingDeps deps;
    deps.CacheBackendKeyImpl = "Linear@api.linear.app/eng";
    TicketSyncService sync(deps);
    const ViewsStore views;
    TrackerConfig cfg = LinearConfig("key");
    std::size_t expectedQuestions = 1;
    SUBCASE("answered") { deps.Answers.Account = Someone(); }
    SUBCASE("not reachable") { deps.Answers.Kind = TrackerReachabilityProbeKind::TransportDown; }
    SUBCASE("another tracker is not asked") {
        cfg.TrackerType = "Jira";
        expectedQuestions = 0;
    }
    const std::uint64_t before = sync.SessionEpoch();
    sync.SyncWithBackend(&cfg, &views, smatchet::sync::SyncMode::Full);
    CHECK(deps.KeysAsked.size() == expectedQuestions);
    CHECK(deps.Answers.Asked == static_cast<int>(expectedQuestions));
    CHECK(sync.SessionEpoch() == before + 1); // one session, not a loop back to the question
    sync.CancelAndJoinActiveStreamingSync();
}

TEST_CASE("Tracker account: the connection check of the live key saves the account too") {
    smatchet_tests::TestEnvGuard env;
    smatchet_tests::FakeConnectivityDeps deps;
    const std::shared_ptr<FakeTrackerClient> client = std::make_shared<FakeTrackerClient>("Linear");
    client->SetReachabilityAccount(Someone());
    deps.BackendImpl = client;
    ConnectivityMonitorService monitor(deps);
    const TrackerConfig cfg = LinearConfig("key");
    REQUIRE(WaitFor([&] {
        monitor.TickTrackerConnectivityMonitor(cfg);
        return monitor.GetLastState() == TrackerConnectivityState::AuthenticatedReachable;
    }));
    const std::vector<account::LinearAccount> saved = ConfigManager::Load().LinearAccounts;
    REQUIRE(saved.size() == 1u);
    CHECK(saved[0].KeyHash == account::KeyHashOf("key"));
    CHECK(saved[0].WorkspaceHash == account::IdHashOf("workspace", "org-1"));
    CHECK(saved[0].UserHash == account::IdHashOf("user", "user-1"));
    CHECK(saved[0].WorkspaceUrlName == "acme");

    TrackerAccountIdentity renamed = Someone(); // a later check of the known key (#3518)
    renamed.WorkspaceUrlName = "acme-corp";
    client->SetReachabilityAccount(renamed);
    TrackerConfig known = cfg;
    known.LinearAccounts = saved;
    CHECK(WaitFor([&] {
        monitor.RequestProbeNow();
        monitor.TickTrackerConnectivityMonitor(known);
        return ConfigManager::Load().LinearAccounts.at(0).WorkspaceUrlName == "acme-corp";
    }));
}

TEST_CASE("Tracker account: the connection check follows a renamed Linear workspace (#3518)") {
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = LinearConfig("key");
    smatchet::sync::NoteProbedAccount(cfg, Someone());
    cfg.LinearAccounts = ConfigManager::Load().LinearAccounts;
    REQUIRE(cfg.LinearAccounts.size() == 1u);
    TrackerConfig live = cfg; // the settings of the running app, which never read the file again
    const std::string rowsKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    TrackerAccountIdentity now = Someone();
    std::string expected = "acme-corp";
    SUBCASE("a new address is taken over") { now.WorkspaceUrlName = expected; }
    SUBCASE("an answer without an address keeps the one that is known") {
        now.WorkspaceUrlName.clear();
        expected = "acme";
    }
    SUBCASE("an address that cannot be one is not taken") {
        now.WorkspaceUrlName = "acme/../x";
        expected = "acme";
    }
    SUBCASE("a far too long address is not taken") {
        now.WorkspaceUrlName.assign(account::kMaxTextBytes + 1, 'a');
        expected = "acme";
    }
    SUBCASE("another workspace under the same key is not believed") {
        now.WorkspaceUrlName = expected;
        now.WorkspaceId = "org-2";
        expected = "acme";
    }
    SUBCASE("another user under the same key is not believed") {
        now.WorkspaceUrlName = expected;
        now.UserId = "user-2";
        expected = "acme";
    }
    SUBCASE("another tracker changes nothing") {
        now.WorkspaceUrlName = expected;
        cfg.TrackerType = "Jira";
        expected = "acme";
    }
    smatchet::sync::NoteProbedAccount(cfg, now);
    cfg.TrackerType = "Linear";
    cfg.LinearAccounts = ConfigManager::Load().LinearAccounts;
    REQUIRE(cfg.LinearAccounts.size() == 1u);
    CHECK(cfg.LinearAccounts[0].WorkspaceUrlName == expected);
    CHECK(smatchet::cache_keys::LinearIssueUrlPrefix(cfg) == "https://linear.app/" + expected + "/");
    CHECK(smatchet::cache_keys::TrackerCacheBackendKey(cfg) == rowsKey); // the saved rows stay reachable
    CHECK(ConfigManager::AdoptLinearAccounts(live) == (expected != "acme"));
    CHECK(smatchet::cache_keys::LinearIssueUrlPrefix(live) == "https://linear.app/" + expected + "/");
    CHECK_FALSE(ConfigManager::AdoptLinearAccounts(live)); // once
}

TEST_CASE("Tracker account: the sync goes ahead when the question itself throws") {
    class ThrowingDeps : public smatchet_tests::FakeTicketSyncDeps {
      public:
        bool IdentifyTrackerAccount(TrackerConfig& /*cfg*/) override { throw std::runtime_error("scripted"); }
    };
    smatchet_tests::TestEnvGuard env;
    ThrowingDeps deps;
    deps.CacheBackendKeyImpl = "Linear@api.linear.app/eng";
    TicketSyncService sync(deps);
    const ViewsStore views;
    const TrackerConfig cfg = LinearConfig("key");
    const std::uint64_t before = sync.SessionEpoch();
    CHECK_NOTHROW(sync.SyncWithBackend(&cfg, &views, smatchet::sync::SyncMode::Full));
    CHECK(sync.SessionEpoch() == before + 1);
    sync.CancelAndJoinActiveStreamingSync();
}

namespace {

// A pane that shows ENG-1 of workspace "acme" and OLD-1 of another one, through a Linear client bound to `Key`.
struct ShownPane {
    smatchet_tests::TestEnvGuard Env;
    IdentifyingDeps Deps;
    TicketSyncService Sync{Deps};
    TrackerConfig Cfg = LinearConfig("key");
    const ITrackerConnectivity* Client = nullptr;

    explicit ShownPane(const std::string& key) {
        std::unique_ptr<FakeTrackerClient> client(new FakeTrackerClient("Linear"));
        // What the production client says to an API key it is not bound to.
        client->SetFetchIssuesResult({}, false, "nothing was sent");
        Client = client.get();
        Deps.SetBackend(std::move(client), key);
        Deps.ActiveTicketsImpl = {Row("ENG-1", "https://linear.app/acme/issue/ENG-1"),
                                  Row("OLD-1", "https://linear.app/acme-two/issue/OLD-1"), Row("NEW-1", "")};
    }
    static CachedTicket Row(const std::string& id, const std::string& url) {
        CachedTicket row;
        row.id = id;
        row.fieldValues["url"] = url;
        return row;
    }
    void SyncOnce() {
        const ViewsStore views;
        Sync.SyncWithBackend(&Cfg, &views, smatchet::sync::SyncMode::Full);
    }
    std::vector<std::string> Shown() {
        std::lock_guard<std::mutex> lock(Deps.ActiveTicketsMutexImpl);
        std::vector<std::string> ids;
        for (const CachedTicket& row : Deps.ActiveTicketsImpl) {
            ids.push_back(row.id);
        }
        return ids;
    }
    bool SameClient() { return Deps.BackendConnectivity() == Client; }
};

account::LinearAccount Known(const std::string& apiKey, const std::string& workspace, const std::string& urlName) {
    account::LinearAccount known = smatchet_tests::KnownLinearAccount(apiKey, workspace, "user-1");
    known.WorkspaceUrlName = urlName;
    return known;
}

} // namespace

TEST_CASE("Linear workspace (#3421): a key that turns out to be of the shown workspace keeps its rows on screen") {
    ShownPane pane("Linear@api.linear.app/eng"); // the key of older versions
    {
        std::ofstream olderFile(ConfigManager::GetConfigPath(), std::ios::binary | std::ios::trunc);
        olderFile << R"({"tracker_type":"Linear","linear_team_key":"ENG","linear_api_key":"key"})";
    }
    ConfigManager::InvalidateCache();
    pane.Cfg.LinearAccounts = ConfigManager::Load().LinearAccounts;
    REQUIRE(pane.Cfg.LinearAccounts.size() == 1u);
    pane.Deps.Answers.Account = Someone();
    pane.SyncOnce();
    CHECK(pane.Shown() == std::vector<std::string>{"ENG-1"}); // only what is proven to be of this workspace
    CHECK(pane.Deps.CacheBackendKeyImpl == smatchet::cache_keys::TrackerCacheBackendKey([&pane] {
              TrackerConfig known = pane.Cfg;
              known.LinearAccounts = {smatchet_tests::ReadOlderRows(Known("key", "org-1", "acme"))};
              return known;
          }()));
    CHECK_FALSE(pane.SameClient());
    pane.Sync.CancelAndJoinActiveStreamingSync();
    CHECK(pane.Deps.AdoptedFor == std::vector<std::string>{pane.Deps.CacheBackendKeyImpl});
}

TEST_CASE("Linear workspace (#3421): a new API key of the same user keeps the client and all rows") {
    TrackerConfig before = LinearConfig("old key");
    before.LinearAccounts = {Known("old key", "org-1", "acme")};
    ShownPane pane(smatchet::cache_keys::TrackerCacheBackendKey(before));
    pane.Cfg.LinearAccounts = before.LinearAccounts;
    pane.Deps.Answers.Account = Someone();
    pane.SyncOnce();
    CHECK(pane.SameClient());
    CHECK(pane.Shown().size() == 3u);
    pane.Sync.CancelAndJoinActiveStreamingSync();
}

TEST_CASE("Linear account: a key of another workspace or another user takes the rows off the grid") {
    TrackerConfig before = LinearConfig("old key");
    before.LinearAccounts = {Known("old key", "org-1", "acme")};
    ShownPane pane(smatchet::cache_keys::TrackerCacheBackendKey(before));
    pane.Cfg.LinearAccounts = before.LinearAccounts;
    pane.Deps.Answers.Account = Someone();
    SUBCASE("another workspace") {
        pane.Deps.Answers.Account.WorkspaceId = "org-9";
        pane.Deps.Answers.Account.WorkspaceUrlName = "nine";
    }
    SUBCASE("another user of the workspace") { pane.Deps.Answers.Account.UserId = "user-2"; }
    pane.SyncOnce();
    CHECK(pane.Shown().empty());
    CHECK_FALSE(pane.SameClient());
    CHECK(pane.Deps.CacheBackendKeyImpl != smatchet::cache_keys::TrackerCacheBackendKey(before));
    pane.Sync.CancelAndJoinActiveStreamingSync();
}

TEST_CASE("Linear account: while nobody knows whose key it is, the pane shows no rows of another key") {
    TrackerConfig before = LinearConfig("old key");
    before.LinearAccounts = {Known("old key", "org-1", "acme")};
    const std::string shownKey = smatchet::cache_keys::TrackerCacheBackendKey(before);
    ShownPane pane(shownKey);
    pane.Cfg.LinearAccounts = before.LinearAccounts;
    SUBCASE("not reachable") {
        pane.Deps.Answers.Kind = TrackerReachabilityProbeKind::TransportDown;
        pane.SyncOnce();
        CHECK_FALSE(pane.SameClient());
        CHECK(pane.Deps.CacheBackendKeyImpl ==
              smatchet::cache_keys::UnidentifiedLinearCacheKey(pane.Cfg, account::KeyHashOf("key")));
        CHECK(pane.Shown().empty());
        // The next sync asks again, and then the answer counts.
        REQUIRE(WaitFor([&] {
            pane.Sync.TickStreamingApply();
            return !pane.Sync.HasPendingWork();
        }));
        pane.Deps.Answers.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
        pane.Deps.Answers.Account = Someone();
        pane.SyncOnce();
        CHECK(pane.Deps.KeysAsked.size() == 2u);
        CHECK(pane.Deps.CacheBackendKeyImpl ==
              shownKey); // the same user after all: the next read of the cache finds their rows
    }
    SUBCASE("not reachable, and the settings name another team") {
        pane.Cfg.LinearTeamKey = "OPS";
        pane.Deps.Answers.Kind = TrackerReachabilityProbeKind::TransportDown;
        pane.SyncOnce();
        CHECK_FALSE(pane.SameClient());
        CHECK(pane.Shown().empty());
    }
    SUBCASE("refused") {
        pane.Deps.Answers.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError;
        pane.SyncOnce();
        CHECK_FALSE(pane.SameClient());
        CHECK(pane.Shown().empty());
        CHECK(pane.Deps.CacheBackendKeyImpl ==
              smatchet::cache_keys::UnidentifiedLinearCacheKey(pane.Cfg, account::KeyHashOf("key")));
    }
    pane.Sync.CancelAndJoinActiveStreamingSync();
}

TEST_CASE("Linear workspace (#3421): queued writes move to their workspace once it is known, and only then") {
    smatchet_tests::TestEnvGuard env;
    LocalCacheManager cache(":memory:");
    TrackerConfig cfg = LinearConfig("key");
    const std::string mine = smatchet::cache_keys::UnidentifiedLinearCacheKey(cfg, account::KeyHashOf("key"));
    const std::string sameUser =
        smatchet::cache_keys::UnidentifiedLinearCacheKey(cfg, account::KeyHashOf("second key"));
    const std::string colleague =
        smatchet::cache_keys::UnidentifiedLinearCacheKey(cfg, account::KeyHashOf("colleague"));
    const std::string elsewhere = smatchet::cache_keys::UnidentifiedLinearCacheKey(cfg, account::KeyHashOf("other"));
    const std::string unknown = smatchet::cache_keys::UnidentifiedLinearCacheKey(cfg, account::KeyHashOf("unknown"));
    for (const std::string& key : {mine, sameUser, colleague, elsewhere, unknown}) {
        REQUIRE(cache.EnqueuePendingCreate(key, "{}") > 0);
    }
    CHECK(smatchet::sync::AdoptProvenLinearWrites(cache, cfg) == 0u); // not known yet

    cfg.LinearAccounts = {Known("key", "org-1", "acme"), Known("second key", "org-1", "acme"),
                          Known("other", "org-9", "nine"),
                          smatchet_tests::KnownLinearAccount("colleague", "org-1", "user-2")};
    TrackerConfig jira = cfg;
    jira.TrackerType = "Jira";
    CHECK(smatchet::sync::AdoptProvenLinearWrites(cache, jira) == 0u);
    CHECK(smatchet::sync::AdoptProvenLinearWrites(cache, cfg) == 2u);
    const std::string workspace = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    std::vector<std::string> keys;
    for (const PendingCreate& row : cache.LoadPendingCreates()) {
        keys.push_back(row.BackendKey);
    }
    CHECK(keys == std::vector<std::string>{workspace, workspace, colleague, elsewhere, unknown});
    CHECK(smatchet::sync::AdoptProvenLinearWrites(cache, cfg) == 0u);
}

TEST_CASE("Linear workspace (#3421): the change monitor takes a new API key over only within the same workspace") {
    TrackerConfig session = LinearConfig("old key");
    session.LinearAccounts = {Known("old key", "org-1", "acme")};
    const std::string shown = smatchet::cache_keys::TrackerCacheBackendKey(session);
    TrackerConfig saved = LinearConfig("key");
    saved.LinearAccounts = {Known("old key", "org-1", "acme"), Known("key", "org-1", "acme")};

    const TrackerConfig rotated = smatchet::sync::ChooseMonitorProbeConfig(saved, session);
    CHECK(rotated.LinearApiKey == "key");
    CHECK(smatchet::cache_keys::ConfigNamesCacheKeySite(rotated, shown)); // so the pane's client accepts it

    saved.LinearAccounts[1] = smatchet_tests::KnownLinearAccount("key", "org-1", "user-2");
    CHECK(smatchet::sync::ChooseMonitorProbeConfig(saved, session).LinearApiKey == "old key");
    saved.LinearAccounts[1] = Known("key", "org-9", "nine");
    CHECK(smatchet::sync::ChooseMonitorProbeConfig(saved, session).LinearApiKey == "old key");
    saved.LinearAccounts.pop_back(); // not known yet
    CHECK(smatchet::sync::ChooseMonitorProbeConfig(saved, session).LinearApiKey == "old key");
}

TEST_CASE("Linear workspace (#3421): a sync queued behind a running one shows no rows of the older key either") {
    TrackerConfig before = LinearConfig("old key");
    before.LinearAccounts = {Known("old key", "org-1", "acme")};
    const std::string shownKey = smatchet::cache_keys::TrackerCacheBackendKey(before);
    ShownPane pane(shownKey);
    pane.Cfg = before;
    pane.SyncOnce(); // its session stays busy until it is ticked
    pane.Cfg.LinearApiKey = "key";
    pane.Deps.Answers.Kind = TrackerReachabilityProbeKind::TransportDown;
    pane.SyncOnce();
    REQUIRE(pane.Deps.KeysAsked.size() == 1u);
    REQUIRE(WaitFor([&] {
        pane.Sync.TickStreamingApply();
        return !pane.Sync.HasPendingWork();
    }));
    CHECK(pane.Deps.CacheBackendKeyImpl ==
          smatchet::cache_keys::UnidentifiedLinearCacheKey(pane.Cfg, account::KeyHashOf("key")));
    CHECK(pane.Shown().empty());
    pane.Sync.CancelAndJoinActiveStreamingSync();
}

TEST_CASE("Linear workspace (#3421): an edit of an older version moves when its issue is of the workspace") {
    smatchet_tests::TestEnvGuard env;
    LocalCacheManager cache(":memory:");
    TrackerConfig cfg = LinearConfig("key");
    const std::string older = smatchet::cache_keys::UnprovenLinearCacheKey(cfg);
    cache.SaveTicket(older, ShownPane::Row("ENG-1", "https://linear.app/acme/issue/ENG-1"));
    cache.SaveTicket(older, ShownPane::Row("ENG-2", "https://linear.app/nine/issue/ENG-2"));
    const auto edit = [&cache, &older](const std::string& issue, const std::string& mark) {
        REQUIRE(cache.EnqueuePendingFieldEdit(older, issue, "title", "{}", "", "", /*hasOriginalValue=*/true, mark) >
                0);
    };
    const std::string mine = smatchet::cache_keys::QueuedAccountMark(cfg, older); // before the account was known
    edit("ENG-1", mine);
    edit("ENG-2", mine);
    edit("ENG-1", account::KeyHashOf("colleague"));
    edit("ENG-1", ""); // an older version did not note who wrote it
    cfg.LinearAccounts = {Known("key", "org-1", "acme"),
                          smatchet_tests::KnownLinearAccount("colleague", "org-1", "user-2")};
    CHECK(smatchet::sync::AdoptProvenLinearWrites(cache, cfg) == 1u);
    CHECK(smatchet::sync::AdoptProvenLinearWrites(cache, cfg) == 0u);
}

TEST_CASE("Linear workspace (#3421): queued writes for another API host stay where they are") {
    smatchet_tests::TestEnvGuard env;
    LocalCacheManager cache(":memory:");
    TrackerConfig cfg = LinearConfig("key");
    cfg.LinearAccounts = {Known("second key", "org-1", "acme"), Known("key", "org-1", "acme")};
    cfg.LinearAccounts[0].Host = "linear.example.com";
    const std::string second = smatchet::cache_keys::UnidentifiedLinearCacheKey(cfg, account::KeyHashOf("second key"));
    REQUIRE(cache.EnqueuePendingCreate(second, "{}") > 0);
    CHECK(smatchet::sync::AdoptProvenLinearWrites(cache, cfg) == 0u);
}

TEST_CASE("Linear workspace (#3421): another team of the same workspace takes the rows off the grid") {
    TrackerConfig before = LinearConfig("key");
    before.LinearAccounts = {Known("key", "org-1", "acme")};
    ShownPane pane(smatchet::cache_keys::TrackerCacheBackendKey(before));
    pane.Cfg = before;
    pane.Cfg.LinearTeamKey = "OPS";
    pane.SyncOnce();
    CHECK(pane.Shown().empty());
    pane.Sync.CancelAndJoinActiveStreamingSync();
}

TEST_CASE("Linear workspace (#3421): rows of an older version are added only where they are proven and missing") {
    smatchet_tests::TestEnvGuard env;
    LocalCacheManager cache(":memory:");
    TrackerConfig cfg = LinearConfig("key");
    const std::string older = smatchet::cache_keys::UnprovenLinearCacheKey(cfg);
    cache.SaveTicket(older, ShownPane::Row("ENG-1", "https://linear.app/acme/issue/ENG-1"));
    cache.SaveTicket(older, ShownPane::Row("ENG-2", "https://linear.app/acme/issue/ENG-2"));
    cache.SaveTicket(older, ShownPane::Row("ENG-3", "https://linear.app/acme-two/issue/ENG-3"));
    cache.SaveTicket(older, ShownPane::Row("ENG-4", ""));
    std::vector<CachedTicket> rows = {ShownPane::Row("ENG-1", "newer")};
    const std::string notKnown = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    smatchet::sync::AddProvenLinearRows(cache, cfg, notKnown, rows);
    CHECK(rows.size() == 1u);
    cfg.LinearAccounts = {Known("key", "org-1", "acme")};
    const std::string workspace = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    smatchet::sync::AddProvenLinearRows(cache, cfg, workspace, rows);
    CHECK(rows.size() == 1u); // nothing says that this user read them
    cfg.LinearAccounts[0].ReadOlderRows = true;
    for (const std::string& other : {older, notKnown, std::string("Jira@a.example.com")}) {
        smatchet::sync::AddProvenLinearRows(cache, cfg, other, rows);
        CHECK(rows.size() == 1u);
    }
    smatchet::sync::AddProvenLinearRows(cache, cfg, workspace, rows);
    REQUIRE(rows.size() == 2u);
    CHECK(rows[0].GetFieldValue("url") == "newer");
    CHECK(rows[1].id == "ENG-2");

    // An older version read them, for whichever key it held: with two users known, nobody can tell for whom.
    cfg.LinearAccounts.push_back(smatchet_tests::KnownLinearAccount("colleague", "org-1", "user-2"));
    for (const char* user : {"key", "colleague"}) {
        cfg.LinearApiKey = user;
        std::vector<CachedTicket> none;
        smatchet::sync::AddProvenLinearRows(cache, cfg, smatchet::cache_keys::TrackerCacheBackendKey(cfg), none);
        CHECK(none.empty());
    }
}

TEST_CASE("Tracker account: a known account that is used again becomes the one used last") {
    smatchet_tests::TestEnvGuard env;
    REQUIRE(ConfigManager::RememberLinearAccount(Known("first", "org-1", "acme")));
    REQUIRE(ConfigManager::RememberLinearAccount(Known("second", "org-9", "nine")));
    TrackerConfig live = ConfigManager::Load();
    TrackerConfig cfg = LinearConfig("first");
    cfg.LinearAccounts = live.LinearAccounts;
    AnsweringFactory factory;
    TrackerAccountService service;
    REQUIRE(service.Identify(cfg, factory) == AccountIdentification::Known);
    CHECK(factory.Asked == 0);
    CHECK(ConfigManager::Load().LinearAccounts.back().KeyHash == account::KeyHashOf("first"));
    CHECK(ConfigManager::AdoptLinearAccounts(live)); // the live settings follow, once
    CHECK(live.LinearAccounts.back().KeyHash == account::KeyHashOf("first"));
    CHECK_FALSE(ConfigManager::AdoptLinearAccounts(live));
    const std::uint64_t saved = ConfigManager::ChangeCount();
    REQUIRE(service.Identify(cfg, factory) == AccountIdentification::Known);
    CHECK(ConfigManager::ChangeCount() == saved); // no write per sync
}

TEST_CASE("Tracker account: a key of an older version that Linear does not name still writes") {
    using smatchet::cache_keys::HoldsLiveWrite;
    using smatchet::cache_keys::QueuedAccountMark;
    using smatchet::cache_keys::TrackerCacheBackendKey;
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = LinearConfig("key");
    ConfigManager::Save(cfg);
    // Another key's account, so that what this process learned belongs to this settings file and not to an earlier
    // test.
    REQUIRE(ConfigManager::RememberLinearAccount(smatchet_tests::KnownLinearAccount("other", "org-9", "user-9")));
    REQUIRE(ConfigManager::UpdateConfigJson([](nlohmann::json& j) { j.erase("linear_accounts"); }));
    cfg = ConfigManager::Load();
    REQUIRE(cfg.LinearAccounts.size() == 2u); // the upgrade gave "key" an entry
    const std::string older = smatchet::cache_keys::UnprovenLinearCacheKey(cfg);
    REQUIRE(TrackerCacheBackendKey(cfg) == older);
    TrackerConfig live = cfg;
    AnsweringFactory factory;
    TrackerAccountService service;

    factory.Kind = TrackerReachabilityProbeKind::ReachableAuthOrConfigError; // a key that does not work: rows stay
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Refused);
    CHECK(TrackerCacheBackendKey(cfg) == older);
    CHECK_FALSE(ConfigManager::AdoptLinearAccounts(live));

    factory.Kind = TrackerReachabilityProbeKind::AuthenticatedReachable;
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Refused);
    const std::string own = TrackerCacheBackendKey(cfg);
    CHECK(own == smatchet::cache_keys::UnidentifiedLinearCacheKey(cfg, account::KeyHashOf("key")));
    CHECK_FALSE(HoldsLiveWrite(cfg, own, QueuedAccountMark(cfg, own)));
    CHECK(TrackerCacheBackendKey(ConfigManager::Load()) == own);
    // The file itself no longer names the key: the next start does not begin with the older cache key again.
    std::size_t inFile = 99;
    REQUIRE(ConfigManager::UpdateConfigJson([&inFile](nlohmann::json& j) {
        inFile = 0;
        for (const nlohmann::json& item : j.at("linear_accounts")) {
            inFile += item.dump().find(account::KeyHashOf("key")) != std::string::npos ? 1u : 0u;
        }
    }));
    CHECK(inFile == 0u);
    CHECK(ConfigManager::AdoptLinearAccounts(live)); // the live settings follow, once
    CHECK(TrackerCacheBackendKey(live) == own);
    CHECK_FALSE(ConfigManager::AdoptLinearAccounts(live));

    const std::uint64_t saved = ConfigManager::ChangeCount();
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Refused);
    CHECK(ConfigManager::ChangeCount() == saved); // no write per sync

    factory.Account = Someone(); // later it is named after all
    CHECK(service.Identify(cfg, factory) == AccountIdentification::Known);
    CHECK(ConfigManager::AdoptLinearAccounts(live));
    CHECK(TrackerCacheBackendKey(live) == TrackerCacheBackendKey(cfg));
    CHECK(TrackerCacheBackendKey(live) != own);
}
