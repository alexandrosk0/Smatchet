// Watching an issue on Linear and GitHub: AddIssueWatcher and FetchIssueWatchers of the real clients, against an
// in-process loopback over real HTTP. Jira's are in JiraUserAndMetaHttp.test.cpp.

#include "ConfigManager.h"
#include "GitHubClient.h"
#include "HttpRequestCapture.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "TestEnvGuard.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>

namespace {

const char* const kGraphQl = "/graphql";

// Both trackers behind one GraphQL address.
struct WatchSite {
    smatchet_tests::TestEnvGuard Guard;
    smatchet_tests::HttpRequestCapture Requests;
    nlohmann::json Answer = nlohmann::json::object();
    TrackerConfig Cfg;
    JiraCatalogHttpFixture Http; // after what its thread uses, so it stops first

    WatchSite() {
        const std::string host = "http://127.0.0.1:" + std::to_string(Http.Port());
        Cfg = ConfigManager::Load();
        Cfg.LinearBaseUrl = host + kGraphQl;
        Cfg.LinearApiKey = "loopback-key";
        Cfg.LinearTeamId = "team-uuid";
        Cfg.GitHubBaseUrl = host;
        Cfg.GitHubPat = "loopback-pat";
        Cfg.GitHubOwner = "o";
        Cfg.GitHubRepo = "r";
        Http.ScriptHandler(
            kGraphQl,
            [this](const httplib::Request& request) {
                Requests.Push(request.body);
                return Answer;
            },
            "POST");
    }
};

} // namespace

TEST_CASE("Watch — Linear") {
    WatchSite site;
    site.Cfg.TrackerType = "Linear";
    LinearClient client(site.Cfg.LinearBaseUrl, site.Cfg.LinearApiKey);

    SUBCASE("is refused without a request") {
        CHECK_FALSE(client.SupportsWatch());
        CHECK(client.AddIssueWatcher(site.Cfg, "ENG-1").Kind == TrackerErrorKind::InvalidRequest);
        CHECK(site.Requests.Snapshot().empty());
    }
    SUBCASE("the list of watchers is refused without a request") {
        const auto watchers = client.FetchIssueWatchers(site.Cfg, "ENG-1");
        REQUIRE_FALSE(watchers.has_value());
        CHECK(watchers.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(site.Requests.Snapshot().empty());
    }
}

TEST_CASE("Watch — GitHub") {
    WatchSite site;
    site.Cfg.TrackerType = "github";
    GitHubClient client(site.Cfg.GitHubBaseUrl, site.Cfg.GitHubPat);

    SUBCASE("is refused without a request") {
        CHECK_FALSE(client.SupportsWatch());
        CHECK(client.AddIssueWatcher(site.Cfg, "o/r#7").Kind == TrackerErrorKind::InvalidRequest);
        CHECK(site.Requests.Snapshot().empty());
    }
    SUBCASE("there is no list of watchers") {
        const auto watchers = client.FetchIssueWatchers(site.Cfg, "o/r#7");
        REQUIRE_FALSE(watchers.has_value());
        CHECK(watchers.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(site.Requests.Snapshot().empty());
    }
}
