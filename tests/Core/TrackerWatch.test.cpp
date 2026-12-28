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

#include <cstddef>
#include <string>
#include <vector>

namespace {

const char* const kGraphQl = "/graphql";

nlohmann::json Data(const char* key, const nlohmann::json& value) {
    nlohmann::json answer = nlohmann::json::object();
    answer["data"][key] = value;
    return answer;
}

nlohmann::json GraphQlError(const std::string& text) {
    nlohmann::json error = nlohmann::json::object();
    error["message"] = text;
    nlohmann::json answer = nlohmann::json::object();
    answer["errors"] = nlohmann::json::array({error});
    return answer;
}

// Both trackers behind one GraphQL address. The answers are given in order; the last one is repeated.
struct WatchSite {
    smatchet_tests::TestEnvGuard Guard;
    smatchet_tests::HttpRequestCapture Requests;
    std::vector<nlohmann::json> Answers{nlohmann::json::object()};
    std::size_t Next = 0; // used by the server thread only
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
                const std::size_t at = Next < Answers.size() ? Next : Answers.size() - 1;
                ++Next;
                return Answers[at];
            },
            "POST");
    }

    std::vector<nlohmann::json> Sent() {
        std::vector<nlohmann::json> sent;
        for (const std::string& body : Requests.Snapshot()) {
            sent.push_back(nlohmann::json::parse(body));
        }
        return sent;
    }
};

bool Names(const nlohmann::json& request, const char* word) {
    return request.value("query", std::string()).find(word) != std::string::npos;
}

const char* const kUuid = "11111111-aaaa-bbbb-cccc-000000000001";

nlohmann::json Watchers(const nlohmann::json& nodes, const std::string& nextPage = std::string()) {
    nlohmann::json list = nlohmann::json::object();
    list["nodes"] = nodes;
    list["pageInfo"]["hasNextPage"] = !nextPage.empty();
    list["pageInfo"]["endCursor"] = nextPage;
    nlohmann::json issue = nlohmann::json::object();
    issue["subscribers"] = list;
    return Data("issue", issue);
}

nlohmann::json GitHubIssue(const char* subscription) {
    nlohmann::json repository = nlohmann::json::object();
    repository["issueOrPullRequest"]["id"] = "I_1";
    repository["issueOrPullRequest"]["viewerSubscription"] = subscription;
    return Data("repository", repository);
}

nlohmann::json GitHubWatched(const char* subscription) {
    nlohmann::json payload = nlohmann::json::object();
    payload["subscribable"]["viewerSubscription"] = subscription;
    return Data("updateSubscription", payload);
}

} // namespace

TEST_CASE("Watch — Linear subscribes the owner of the key") {
    WatchSite site;
    site.Cfg.TrackerType = "Linear";
    LinearClient client(site.Cfg.LinearBaseUrl, site.Cfg.LinearApiKey);
    CHECK(client.SupportsWatch());
    const nlohmann::json found = Data("issue", nlohmann::json{{"id", kUuid}, {"identifier", "ENG-1"}});

    SUBCASE("by the issue's UUID, naming nobody") {
        site.Answers = {found, Data("issueSubscribe", nlohmann::json{{"success", true}})};
        CHECK(client.AddIssueWatcher(site.Cfg, "ENG-1").IsOk());
        const std::vector<nlohmann::json> sent = site.Sent();
        REQUIRE(sent.size() == 2);
        CHECK(sent[0]["variables"]["id"] == "ENG-1");
        CHECK(Names(sent[1], "issueSubscribe"));
        CHECK(sent[1]["variables"] == nlohmann::json{{"id", kUuid}});
    }
    SUBCASE("an issue that is not there is an error, and nothing is written") {
        site.Answers = {GraphQlError("Entity not found")};
        const TrackerError error = client.AddIssueWatcher(site.Cfg, "ENG-1");
        CHECK(error.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(error.RequestNotSent);
        CHECK(site.Sent().size() == 1);
    }
    SUBCASE("a refusal is an error") {
        site.Answers = {found, GraphQlError("Not allowed")};
        CHECK(client.AddIssueWatcher(site.Cfg, "ENG-1").Kind == TrackerErrorKind::InvalidRequest);
    }
}

TEST_CASE("Watch — Linear lists who watches an issue") {
    WatchSite site;
    site.Cfg.TrackerType = "Linear";
    LinearClient client(site.Cfg.LinearBaseUrl, site.Cfg.LinearApiKey);
    const nlohmann::json jo = {{"id", "u1"}, {"name", "Jo Doe"}, {"displayName", "jdoe"}, {"email", "jo@example.com"}};
    const nlohmann::json ann = {{"id", "u2"}, {"name", "Ann Lee"}, {"displayName", ""}};

    SUBCASE("from every page, by the name rows show") {
        site.Answers = {Watchers(nlohmann::json::array({jo}), "next"), Watchers(nlohmann::json::array({ann, 7}))};
        const auto watchers = client.FetchIssueWatchers(site.Cfg, "ENG-1");
        REQUIRE(watchers.has_value());
        REQUIRE(watchers.value().size() == 2);
        CHECK(watchers.value()[0].AccountId == "u1");
        CHECK(watchers.value()[0].DisplayName == "jdoe");
        CHECK(watchers.value()[0].EmailAddress == "jo@example.com");
        CHECK(watchers.value()[1].DisplayName == "Ann Lee");
        const std::vector<nlohmann::json> sent = site.Sent();
        REQUIRE(sent.size() == 2);
        CHECK_FALSE(sent[0]["variables"].contains("after"));
        CHECK(sent[1]["variables"]["after"] == "next");
    }
    SUBCASE("nobody watches") {
        site.Answers = {Watchers(nlohmann::json::array())};
        const auto watchers = client.FetchIssueWatchers(site.Cfg, "ENG-1");
        REQUIRE(watchers.has_value());
        CHECK(watchers.value().empty());
    }
    SUBCASE("a list that cannot be read to its end is an error, not a short list") {
        nlohmann::json noCursor = Watchers(nlohmann::json::array({jo}), "next");
        noCursor["data"]["issue"]["subscribers"]["pageInfo"]["endCursor"] = nullptr;
        for (const nlohmann::json& last :
             {noCursor, Watchers(nlohmann::json()), Data("issue", nlohmann::json::object()),
              Watchers(nlohmann::json::array({jo}), "always more")}) {
            CAPTURE(last.dump());
            site.Answers = {last};
            const auto watchers = client.FetchIssueWatchers(site.Cfg, "ENG-1");
            REQUIRE_FALSE(watchers.has_value());
            CHECK(watchers.error().Kind == TrackerErrorKind::Parse);
        }
    }
    SUBCASE("a refusal keeps its kind") {
        site.Answers = {GraphQlError("Entity not found")};
        const auto watchers = client.FetchIssueWatchers(site.Cfg, "ENG-1");
        REQUIRE_FALSE(watchers.has_value());
        CHECK(watchers.error().Kind == TrackerErrorKind::InvalidRequest);
    }
}

TEST_CASE("Watch — GitHub subscribes the signed-in user") {
    WatchSite site;
    site.Cfg.TrackerType = "github";
    GitHubClient client(site.Cfg.GitHubBaseUrl, site.Cfg.GitHubPat);
    CHECK(client.SupportsWatch());

    SUBCASE("by the node id, also after notifications were ignored") {
        site.Answers = {GitHubIssue("IGNORED"), GitHubWatched("SUBSCRIBED")};
        CHECK(client.AddIssueWatcher(site.Cfg, "o/r#7").IsOk());
        const std::vector<nlohmann::json> sent = site.Sent();
        REQUIRE(sent.size() == 2);
        CHECK(sent[0]["variables"] == nlohmann::json{{"owner", "o"}, {"repo", "r"}, {"number", 7}});
        CHECK(Names(sent[1], "updateSubscription"));
        CHECK(sent[1]["variables"] == nlohmann::json{{"id", "I_1"}});
    }
    SUBCASE("an issue already watched is left alone") {
        site.Answers = {GitHubIssue("SUBSCRIBED")};
        CHECK(client.AddIssueWatcher(site.Cfg, "o/r#7").IsOk());
        CHECK(site.Sent().size() == 1);
    }
    SUBCASE("a lookup without the issue is an error, and nothing is written") {
        site.Answers = {Data("repository", nlohmann::json::object())};
        const TrackerError unreadable = client.AddIssueWatcher(site.Cfg, "o/r#7");
        CHECK(unreadable.Kind == TrackerErrorKind::Parse);
        CHECK(unreadable.RequestNotSent);
        site.Answers = {GraphQlError("Could not resolve to an issue")};
        const TrackerError missing = client.AddIssueWatcher(site.Cfg, "o/r#7");
        CHECK(missing.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(missing.RequestNotSent);
        CHECK(site.Sent().size() == 2);
    }
    SUBCASE("an unconfirmed or refused watch is no success") {
        site.Answers = {GitHubIssue("UNSUBSCRIBED"), GitHubWatched("UNSUBSCRIBED")};
        CHECK(client.AddIssueWatcher(site.Cfg, "o/r#7").Kind == TrackerErrorKind::Parse);
        site.Answers = {GitHubIssue("UNSUBSCRIBED"), GitHubIssue("UNSUBSCRIBED"), GitHubIssue("UNSUBSCRIBED"),
                        GraphQlError("Resource not accessible")};
        const TrackerError refused = client.AddIssueWatcher(site.Cfg, "o/r#7");
        CHECK(refused.Kind == TrackerErrorKind::InvalidRequest);
        CHECK_FALSE(refused.RequestNotSent);
    }
    SUBCASE("a commit row or a missing token is refused unsent") {
        CHECK(client.AddIssueWatcher(site.Cfg, "o/r@abc1234").Kind == TrackerErrorKind::InvalidRequest);
        site.Cfg.GitHubPat.clear();
        CHECK(client.AddIssueWatcher(site.Cfg, "o/r#7").Kind == TrackerErrorKind::Auth);
        CHECK(site.Sent().empty());
    }
    SUBCASE("there is no list of watchers") {
        const auto watchers = client.FetchIssueWatchers(site.Cfg, "o/r#7");
        REQUIRE_FALSE(watchers.has_value());
        CHECK(watchers.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(watchers.error().Detail.find("GitHub does not say") != std::string::npos);
        CHECK(site.Sent().empty());
    }
}

TEST_CASE("Watch — a long GitHub error is shortened, and its kind is still read from all of it") {
    WatchSite site;
    site.Cfg.TrackerType = "github";
    GitHubClient client(site.Cfg.GitHubBaseUrl, site.Cfg.GitHubPat);
    const std::string filler(100000, 'x');
    const auto answer = [&](const std::string& message) {
        site.Answers = {GraphQlError(message)};
        return client.AddIssueWatcher(site.Cfg, "o/r#7");
    };
    const TrackerError refused = answer("Not allowed. " + filler);
    CHECK(refused.Kind == TrackerErrorKind::InvalidRequest);
    CHECK(refused.Detail.find("Not allowed.") != std::string::npos);
    CHECK(refused.Detail.size() < 1000u);
    const TrackerError limited = answer(filler + " API rate limit exceeded");
    CHECK(limited.Kind == TrackerErrorKind::RateLimited);
    CHECK(limited.Detail.size() < 1000u);
}

TEST_CASE("Watch — a long message of a refused GitHub request is shortened too") {
    JiraCatalogHttpFixture http;
    nlohmann::json body = nlohmann::json::object();
    body["message"] = "Forbidden. " + std::string(100000, 'x');
    http.ScriptRaw(kGraphQl, 403, body.dump(), "application/json", "POST");
    TrackerConfig cfg;
    cfg.TrackerType = "github";
    cfg.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(http.Port());
    cfg.GitHubPat = "loopback-pat";
    GitHubClient client(cfg.GitHubBaseUrl, cfg.GitHubPat);
    const TrackerError refused = client.AddIssueWatcher(cfg, "o/r#7");
    CHECK(refused.Kind == TrackerErrorKind::Auth);
    CHECK(refused.Detail.find("Forbidden.") != std::string::npos);
    CHECK(refused.Detail.size() < 1000u);
}
