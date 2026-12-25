// AppController::SearchUsersForBackendTyped, the people search behind the mention popup: an account id belongs to one
// tracker site, so a search must not be sent to, nor its answer credited to, any site but the pane's the caller
// latched. The refusal decision itself is pure (CollaborationPreconditionPure.test.cpp); these cases pin its wiring: a
// refused search sends nothing, an accepted one goes to the latched site, and an answer is dropped when the pane moved
// to another site during the call. Not covered: a site switch saved between the check and the send (the code loads the
// configuration once for both, and there is no seam between them). Linked into SmatchetCommandsTests: it needs the real
// (headless) AppController, which only the posix-core-check archive provides.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/JiraBackendInstancesPure.h"
#include "ConfigManager.h"
#include "GridLiveContext.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

/// A tracker with mentions that finds one person, records the domain each search was sent with, and runs `OnSearch`
/// while the search is in flight.
class SearchBackend : public smatchet_tests::FakeTrackerClient {
  public:
    std::function<void()> OnSearch;
    std::vector<std::string> SentDomains;

    SearchBackend() {
        EnableCollaboration(true);
        SetSupportsMentions(true);
    }

    Result<std::vector<TrackerUser>, TrackerError> SearchUsersByQuery(const TrackerConfig& cfg,
                                                                      const std::string& /*query*/) override {
        if (OnSearch) {
            OnSearch();
        }
        SentDomains.push_back(cfg.Domain);
        TrackerUser jo;
        jo.AccountId = "acc-jo";
        jo.DisplayName = "Jo";
        return Result<std::vector<TrackerUser>, TrackerError>::Ok(std::vector<TrackerUser>(1, jo));
    }

    Result<std::vector<TrackerUser>, TrackerError>
    FetchUsersByAccountIds(const TrackerConfig& cfg, const std::vector<std::string>& accountIds) override {
        SentIds = accountIds;
        return SearchUsersByQuery(cfg, std::string());
    }
    std::vector<std::string> SentIds;
};

/// Two Jira sites with `activeDomain` active.
TrackerConfig TwoSites(const std::string& activeDomain) {
    TrackerConfig cfg;
    cfg.TrackerType = "Jira";
    cfg.Domain = "first.atlassian.net";
    cfg.Email = "a@example.com";
    smatchet::jira_backends::EnsureHydrated(cfg);
    JiraBackendInstance extra;
    extra.Domain = "second.atlassian.net";
    REQUIRE(smatchet::jira_backends::AddExtra(cfg, extra));
    REQUIRE(smatchet::jira_backends::SelectActive(cfg, activeDomain));
    return cfg;
}

void SaveActiveSite(const std::string& activeDomain) {
    ConfigManager::Save(TwoSites(activeDomain));
    ConfigManager::InvalidateCache();
}

std::string KeyOf(const std::string& domain) { return smatchet::cache_keys::ActiveJiraSiteCacheKey(TwoSites(domain)); }

/// The focused Jira pane on the first site, with `backend` as its tracker.
GridLiveContext* FocusedPane(AppController& app, const std::shared_ptr<SearchBackend>& backend) {
    GridLiveContext* const pane = app.EnsurePaneContextLive("jira", "Jira");
    REQUIRE(pane != nullptr);
    std::atomic_store(&pane->Backend, std::shared_ptr<ITrackerBackend>(backend));
    pane->SetCacheBackendKey(KeyOf("first.atlassian.net"));
    app.SetFocusedPane("jira");
    return pane;
}

} // namespace

TEST_CASE("Pane-bound people search: the latched pane's own site is searched") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SaveActiveSite("first.atlassian.net");
    const auto backend = std::make_shared<SearchBackend>();
    AppController app;
    FocusedPane(app, backend);

    CHECK(app.FocusedBackendSupportsMentions());
    const auto found = app.SearchUsersForBackendTyped(KeyOf("first.atlassian.net"), "jo");
    REQUIRE(found.has_value());
    REQUIRE(found.value().size() == 1u);
    CHECK(found.value()[0].AccountId == "acc-jo");
    REQUIRE(backend->SentDomains.size() == 1u);
    CHECK(backend->SentDomains[0] == "first.atlassian.net");
}

TEST_CASE("Pane-bound people search: a refused search sends nothing") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SaveActiveSite("first.atlassian.net");
    const auto backend = std::make_shared<SearchBackend>();
    AppController app;
    FocusedPane(app, backend);

    // Latched on another site, or not latched at all.
    CHECK_FALSE(app.SearchUsersForBackendTyped(KeyOf("second.atlassian.net"), "jo").has_value());
    CHECK_FALSE(app.SearchUsersForBackendTyped(std::string(), "jo").has_value());
    // The active site was switched and the pane has not synced yet: the request would reach the new site.
    SaveActiveSite("second.atlassian.net");
    CHECK_FALSE(app.SearchUsersForBackendTyped(KeyOf("first.atlassian.net"), "jo").has_value());
    CHECK(backend->SentDomains.empty());
}

TEST_CASE("Pane-bound people search: an answer is dropped when the pane moved to another site during the search") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SaveActiveSite("first.atlassian.net");
    const auto backend = std::make_shared<SearchBackend>();
    AppController app;
    GridLiveContext* const pane = FocusedPane(app, backend);
    backend->OnSearch = [pane]() { pane->SetCacheBackendKey(KeyOf("second.atlassian.net")); };

    CHECK_FALSE(app.SearchUsersForBackendTyped(KeyOf("first.atlassian.net"), "jo").has_value());
    CHECK(backend->SentDomains.size() == 1u);
}

TEST_CASE("Pane-bound account-id lookup: the latched site is asked, and only that site") {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    SaveActiveSite("first.atlassian.net");
    const auto backend = std::make_shared<SearchBackend>();
    AppController app;
    GridLiveContext* const pane = FocusedPane(app, backend);
    const std::vector<std::string> ids{"acc-jo"};

    const auto found = app.FetchUsersByAccountIdsForBackendTyped(KeyOf("first.atlassian.net"), ids);
    REQUIRE(found.has_value());
    CHECK(backend->SentIds == ids);
    CHECK(backend->SentDomains == std::vector<std::string>{"first.atlassian.net"});

    CHECK_FALSE(app.FetchUsersByAccountIdsForBackendTyped(KeyOf("second.atlassian.net"), ids).has_value());
    CHECK_FALSE(app.FetchUsersByAccountIdsForBackendTyped(std::string(), ids).has_value());
    CHECK(backend->SentDomains.size() == 1u); // refused: nothing was sent

    backend->OnSearch = [pane]() { pane->SetCacheBackendKey(KeyOf("second.atlassian.net")); };
    CHECK_FALSE(app.FetchUsersByAccountIdsForBackendTyped(KeyOf("first.atlassian.net"), ids).has_value());
    CHECK(backend->SentDomains.size() == 2u); // sent, and its answer dropped
}
