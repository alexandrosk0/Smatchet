// A new Linear API key is asked for its account before its first sync (plan linear-account-identity).

#include "../support/FakeConnectivityDeps.h"
#include "../support/FakeTicketSyncDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/TestEnvGuard.h"

#include "ConfigManager.h"
#include "ConnectivityMonitorService.h"
#include "LinearAccount.h"
#include "Sync/TicketSyncService.h"
#include "Sync/TrackerAccountService.h"

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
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
    void IdentifyTrackerAccount(TrackerConfig& cfg) override {
        KeysAsked.push_back(cfg.LinearApiKey);
        (void)Service.Identify(cfg, Answers);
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
}

TEST_CASE("Tracker account: the sync goes ahead when the question itself throws") {
    class ThrowingDeps : public smatchet_tests::FakeTicketSyncDeps {
      public:
        void IdentifyTrackerAccount(TrackerConfig& /*cfg*/) override { throw std::runtime_error("scripted"); }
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
