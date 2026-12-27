// The ticket monitor on GitHub: what changed, what left the view, and why it left.

#include "ScopedLimits.h"
#include "ScriptedGitHub.h"
#include "Sync/LeftViewReasonPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <vector>

using namespace smatchet_tests::github;

namespace {

Result<std::vector<CachedTicket>, TrackerError> Changed(GitHubSite& github) {
    return github.Client.FetchIssuesChangedSince(github.Config, ViewsStore(), std::chrono::minutes(5), {"status"});
}

Result<std::vector<std::string>, TrackerError> KeysOfView(GitHubSite& github) {
    return github.Client.FetchIssueKeysForView(github.Config, ViewsStore());
}

Result<std::vector<TrackerFieldChange>, TrackerError> History(GitHubSite& github,
                                                              const std::vector<std::string>& keys) {
    return github.Client.FetchIssueFieldChanges(github.Config, keys, []() { return false; });
}

} // namespace

TEST_CASE("GitHub refresh: the changed issues and the keys of the view come from every page") {
    GitHubSite github;
    github.Config.JqlQuery = "is:issue is:open";
    github.Answer = [](const nlohmann::json& request) {
        const bool first = request["variables"]["after"].is_null();
        nlohmann::json page = SearchPage({first ? Node("r", 1, "One") : Node("r", 2, "Two")});
        page["data"]["search"]["issueCount"] = 2;
        page["data"]["search"]["pageInfo"]["hasNextPage"] = first;
        page["data"]["search"]["pageInfo"]["endCursor"] = "c1";
        return page;
    };
    SUBCASE("changed issues") {
        const auto rows = Changed(github);
        REQUIRE(rows.has_value());
        REQUIRE(rows.value().size() == 2);
        CHECK(rows.value()[1].id == "o/r#2");
        CHECK(rows.value()[1].GetFieldValue("summary") == "Two");
    }
    SUBCASE("keys") {
        const auto keys = KeysOfView(github);
        REQUIRE(keys.has_value());
        CHECK(keys.value() == std::vector<std::string>{"o/r#1", "o/r#2"});
    }
    CHECK(github.Fixture.RequestCount(kGraphQlPath) == 2);
}

TEST_CASE("GitHub refresh: a view with a part GitHub cannot search by is not checked") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return SearchPage({Node("r", 1, "One")}); };
    SUBCASE("sorted") { github.Config.JqlQuery = "is:open ORDER BY updated DESC"; }
    SUBCASE("a field GitHub does not have") { github.Config.JqlQuery = "is:open AND sprint = 5"; }
    std::string error;
    bool complete = false;
    CHECK(github.View(error, complete).size() == 1);
    CHECK(complete);
    CHECK_FALSE(Changed(github).has_value());
    CHECK_FALSE(KeysOfView(github).has_value());
}

TEST_CASE("GitHub refresh: a view that was not read to the end is refused") {
    smatchet_tests::ScopedLimits limits;
    GitHubSite github;
    github.Config.JqlQuery = "is:open";
    nlohmann::json page = SearchPage({Node("r", 1, "One")});
    SUBCASE("more matches than GitHub serves") { page["data"]["search"]["issueCount"] = 1500; }
    SUBCASE("no cursor for the next page") { page["data"]["search"]["pageInfo"]["hasNextPage"] = true; }
    SUBCASE("more pages than are read") {
        page["data"]["search"]["pageInfo"]["hasNextPage"] = true;
        page["data"]["search"]["pageInfo"]["endCursor"] = "next";
        limits.Update([](smatchet::limits::LimitsConfig& cfg) { cfg.GitHubSearchMaxPages = 1; });
    }
    SUBCASE("an issue that cannot be read") { page = SearchPage({Node("r", 1, "One"), nlohmann::json::object()}); }
    github.Answer = [page](const nlohmann::json&) { return page; };
    CHECK_FALSE(Changed(github).has_value());
    CHECK_FALSE(KeysOfView(github).has_value());
}

TEST_CASE("GitHub refresh: the keys of a view include pull requests only when the view does") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) {
        nlohmann::json pullRequest = Node("r", 2, "Two");
        pullRequest["__typename"] = "PullRequest";
        return SearchPage({Node("r", 1, "One"), pullRequest});
    };
    std::vector<std::string> expected{"o/r#1"};
    SUBCASE("issues") { github.Config.JqlQuery = "is:issue"; }
    SUBCASE("pull requests as well") {
        github.Config.JqlQuery = "is:pr";
        expected.push_back("o/r#2");
    }
    const auto keys = KeysOfView(github);
    REQUIRE(keys.has_value());
    CHECK(keys.value() == expected);
}

TEST_CASE("GitHub refresh: a project board that cannot be read stops the check for issues that left") {
    GitHubSite github;
    github.Config.JqlQuery = "is:open";
    github.Config.GitHubProjectNumber = 5;
    github.Answer = [](const nlohmann::json& request) {
        return Asks(request, "projectV2") ? nlohmann::json::parse(R"({"errors":[{"message":"no board"}]})")
                                          : SearchPage({Node("r", 1, "One")});
    };
    CHECK_FALSE(KeysOfView(github).has_value());
}

TEST_CASE("GitHub refresh: a load during which the list changed counts as complete") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        const bool first = request["variables"]["after"].is_null();
        nlohmann::json page = SearchPage({Node("r", first ? 1 : 3, "An issue")}); // #1 left, so #2 is never served
        page["data"]["search"]["issueCount"] = first ? 3 : 2;
        page["data"]["search"]["pageInfo"]["hasNextPage"] = first;
        page["data"]["search"]["pageInfo"]["endCursor"] = "c1";
        return page;
    };
    std::string error;
    bool complete = false;
    CHECK(github.View(error, complete).size() == 2);
    CHECK(complete);
}

TEST_CASE("GitHub refresh: a failed request keeps its kind") {
    GitHubSite github;
    github.Config.JqlQuery = "is:open";
    TrackerErrorKind expected = TrackerErrorKind::Auth;
    SUBCASE("no access") { github.Fixture.ScriptStatus(kGraphQlPath, 401, "POST"); }
    SUBCASE("a rate limit") {
        github.Fixture.ScriptStatus(kGraphQlPath, 429, "POST");
        expected = TrackerErrorKind::RateLimited;
    }
    SUBCASE("a lost connection") {
        github.Fixture.ScriptCutOff(kGraphQlPath, 200, "{\"data\":", "POST");
        expected = TrackerErrorKind::Transport;
    }
    const auto rows = Changed(github);
    REQUIRE_FALSE(rows.has_value());
    CHECK(rows.error().Kind == expected);
    const auto keys = KeysOfView(github);
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().Kind == expected);
}

TEST_CASE("GitHub refresh: without a token nothing is asked") {
    GitHubSite github;
    github.Config.GitHubPat.clear();
    const auto rows = Changed(github);
    REQUIRE_FALSE(rows.has_value());
    CHECK(rows.error().Kind == TrackerErrorKind::Auth);
    const auto keys = KeysOfView(github);
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().Kind == TrackerErrorKind::InvalidRequest);
    CHECK(github.Fixture.RequestCount(kGraphQlPath) == 0);
}

TEST_CASE("GitHub refresh: the history of an issue is not read") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return nlohmann::json::object(); };
    const auto changes = History(github, {"o/r#1"});
    REQUIRE(changes.has_value());
    CHECK(changes.value().empty());
    CHECK(github.Fixture.RequestCount(kGraphQlPath) == 0);
}

TEST_CASE("GitHub refresh: the words GitHub uses for a state and a label do not count as naming the field") {
    CHECK_FALSE(smatchet::QueryNamesField("is:open", "status", "State"));
    CHECK_FALSE(smatchet::QueryNamesField("label:bug", "labels", "Labels"));
    CHECK(smatchet::QueryNamesField("milestone:v2", "milestone", "Milestone"));
}
