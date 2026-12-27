// Parents and sub-issues on GitHub. A scripted server on the loopback address stands in for GitHub.

#include "GitHubClient.h"
#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace {

const char* const kPath = "/graphql";

nlohmann::json Node(const std::string& repo, int number, const std::string& title) {
    nlohmann::json node = nlohmann::json::object();
    node["__typename"] = "Issue";
    node["number"] = number;
    node["title"] = title;
    node["state"] = "OPEN";
    node["repository"]["name"] = repo;
    node["repository"]["owner"]["login"] = "o";
    return node;
}

nlohmann::json SearchPage(const std::vector<nlohmann::json>& nodes) {
    nlohmann::json page = nlohmann::json::object();
    page["data"]["search"]["issueCount"] = nodes.size();
    page["data"]["search"]["nodes"] = nodes;
    page["data"]["search"]["pageInfo"]["hasNextPage"] = false;
    return page;
}

struct GitHubSite {
    // Declared before the fixture, whose server thread uses them until it stops.
    std::function<nlohmann::json(const nlohmann::json&)> Answer;
    smatchet_tests::HttpRequestCapture Capture;
    JiraCatalogHttpFixture Fixture;
    TrackerConfig Config;
    GitHubClient Client{"http://bogus.invalid", "ctor-pat"};

    GitHubSite() {
        Config.TrackerType = "GitHub";
        Config.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(Fixture.Port());
        Config.GitHubPat = "live-pat";
        Config.GitHubOwner = "o";
        Config.GitHubRepo = "r";
        Fixture.ScriptHandler(
            kPath,
            [this](const httplib::Request& req) {
                Capture.Push(req.body);
                return Answer(nlohmann::json::parse(req.body));
            },
            "POST");
    }

    std::vector<CachedTicket> View(std::string& error, bool& complete) {
        return Client.FetchIssues(&complete, &Config, nullptr, &error, nullptr, nullptr);
    }

    Result<std::vector<CachedTicket>, TrackerError> Children(const std::vector<std::string>& parents, bool& truncated) {
        return Client.FetchChildrenOfKeysReportingTruncation(
            Config, parents, ViewsStore(), []() { return false; }, truncated);
    }
};

} // namespace

TEST_CASE("GitHub parents: a view without parents loads as before") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return SearchPage({Node("r", 1, "One")}); };
    std::string error;
    bool complete = false;
    const std::vector<CachedTicket> rows = github.View(error, complete);
    CHECK(error.empty());
    CHECK(complete);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].id == "o/r#1");
    CHECK(rows[0].GetFieldValue("summary") == "One");
    CHECK(rows[0].GetFieldValue("parent").empty());
    CHECK(github.Fixture.RequestCount(kPath) == 1);
}

TEST_CASE("GitHub parents: an issue looked up by key without a parent") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return nlohmann::json::object(); };
    nlohmann::json issue = nlohmann::json::object();
    issue["number"] = 1;
    issue["title"] = "One";
    issue["state"] = "open";
    github.Fixture.ScriptJson("/repos/o/r/issues/1", issue);
    const auto rows = github.Client.FetchIssuesForKeys(github.Config, {"o/r#1"}, ViewsStore());
    REQUIRE(rows.has_value());
    REQUIRE(rows.value().size() == 1);
    CHECK(rows.value()[0].GetFieldValue("parent").empty());
    CHECK(github.Fixture.RequestCount(kPath) == 0);
}

TEST_CASE("GitHub parents: commits have no sub-issues, and nothing is asked for them") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return nlohmann::json::object(); };
    bool truncated = true;
    const auto children = github.Children({"o/r@0123456789"}, truncated);
    REQUIRE(children.has_value());
    CHECK(children.value().empty());
    CHECK_FALSE(truncated);
    CHECK(github.Fixture.RequestCount(kPath) == 0);
}

TEST_CASE("GitHub parents: a view does not show the parent yet") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) {
        nlohmann::json child = Node("r", 2, "Two");
        child["parent"] = Node("other", 1, "The epic");
        return SearchPage({child});
    };
    std::string error;
    bool complete = false;
    const std::vector<CachedTicket> rows = github.View(error, complete);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].GetFieldValue("parent").empty());
}

TEST_CASE("GitHub parents: an issue has no sub-issues yet, and none are asked for") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return nlohmann::json::object(); };
    bool truncated = true;
    const auto children = github.Children({"o/r#1"}, truncated);
    REQUIRE(children.has_value());
    CHECK(children.value().empty());
    CHECK_FALSE(truncated);
    CHECK(github.Fixture.RequestCount(kPath) == 0);
}

TEST_CASE("GitHub parents: the parent of a new issue is not sent yet") {
    GitHubSite github;
    IssueDraft draft;
    draft.ProjectKey = "o/r";
    draft.FieldValues["summary"] = "Child";
    const auto without = github.Client.BuildCreatePayload(draft, {});
    draft.ParentKey = "o/r#1";
    const auto with = github.Client.BuildCreatePayload(draft, {});
    REQUIRE(without.has_value());
    REQUIRE(with.has_value());
    CHECK(with.value() == without.value());
}
