// The ticket monitor on GitHub: what changed, what left the view, and why it left.

#include "GitHubHistoryPure.h"
#include "ScopedLimits.h"
#include "ScriptedGitHub.h"
#include "Sync/LeftViewReasonPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace smatchet_tests::github;
using smatchet::github::FieldChangesFromGitHubTimeline;
using smatchet::github::GitHubTimelineSelection;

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

nlohmann::json Timeline(const std::vector<nlohmann::json>& events) {
    nlohmann::json issue = nlohmann::json::object();
    issue["timelineItems"]["nodes"] = events;
    return issue;
}

nlohmann::json Closed() { return nlohmann::json::parse(R"({"__typename":"ClosedEvent"})"); }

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

TEST_CASE("GitHub refresh: a view with a part GitHub cannot search by is checked without it") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return SearchPage({Node("r", 1, "One")}); };
    SUBCASE("sorted") { github.Config.JqlQuery = "is:open ORDER BY updated DESC"; }
    SUBCASE("a field GitHub does not have") { github.Config.JqlQuery = "is:open AND sprint = 5"; }
    std::string error;
    bool complete = false;
    CHECK(github.View(error, complete).size() == 1);
    CHECK(complete);
    const auto rows = Changed(github);
    REQUIRE(rows.has_value());
    CHECK(rows.value().size() == 1);
    const auto keys = KeysOfView(github);
    REQUIRE(keys.has_value());
    CHECK(keys.value() == std::vector<std::string>{"o/r#1"});
    // The monitor asks for the view as the grid does, so that both see one list.
    const std::vector<std::string> sent = github.Capture.Snapshot();
    REQUIRE(sent.size() == 3);
    const std::string query = nlohmann::json::parse(sent[0])["variables"]["q"].get<std::string>();
    CHECK(nlohmann::json::parse(sent[1])["variables"]["q"].get<std::string>().find(query + " updated:>=") == 0);
    CHECK(nlohmann::json::parse(sent[2])["variables"]["q"] == query);
}

TEST_CASE("GitHub refresh: a view with a list of keys is the whole repository") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return SearchPage({Node("r", 1, "One"), Node("r", 2, "Two")}); };
    github.Config.JqlQuery = "key in (\"o/r#1\")";
    std::string error;
    bool complete = false;
    CHECK(github.View(error, complete).size() == 2);
    CHECK(complete);
    const auto rows = Changed(github);
    REQUIRE(rows.has_value());
    CHECK(rows.value().size() == 2);
    const auto keys = KeysOfView(github);
    REQUIRE(keys.has_value());
    CHECK(keys.value().size() == 2);
    // Nor does the search itself name the issue.
    for (const std::string& body : github.Capture.Snapshot()) {
        CHECK(nlohmann::json::parse(body)["variables"]["q"].get<std::string>().find("repo:o/r") == 0);
        CHECK(body.find("#1") == std::string::npos);
    }
}

TEST_CASE("GitHub refresh: the check for issues that left asks for keys only") {
    GitHubSite github;
    github.Config.JqlQuery = "type:all is:open";
    github.Config.GitHubProjectNumber = 5; // the board is not read either
    github.Fixture.ScriptJson("/repos/o/r/commits", nlohmann::json::array());
    github.Answer = [](const nlohmann::json&) {
        nlohmann::json pullRequest = Node("r", 2, "Two");
        pullRequest["__typename"] = "PullRequest";
        return SearchPage({Node("r", 1, "One"), pullRequest});
    };
    const auto keys = KeysOfView(github);
    REQUIRE(keys.has_value());
    CHECK(keys.value() == std::vector<std::string>{"o/r#1", "o/r#2"});
    const std::vector<std::string> sent = github.Capture.Snapshot();
    REQUIRE(sent.size() == 1);
    for (const char* field : {"title", "body", "parent", "labels", "assignees", "mergeable"}) {
        CAPTURE(field);
        CHECK_FALSE(Asks(nlohmann::json::parse(sent[0]), field));
    }
    // The scripted server gives a number unasked; GitHub does not.
    CHECK(Asks(nlohmann::json::parse(sent[0]), "... on Issue { number repository"));
    CHECK(Asks(nlohmann::json::parse(sent[0]), "... on PullRequest { number repository"));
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
    SUBCASE("more issues than are loaded") {
        page = SearchPage({Node("r", 1, "One"), Node("r", 2, "Two")});
        page["data"]["search"]["issueCount"] = 3;
        page["data"]["search"]["pageInfo"]["hasNextPage"] = true;
        page["data"]["search"]["pageInfo"]["endCursor"] = "next";
        limits.Update([](smatchet::limits::LimitsConfig& cfg) { cfg.GitHubSearchMaxResults = 1; });
    }
    SUBCASE("more data than is loaded") {
        page["padding"] = std::string(1100000, 'x');
        limits.Update([](smatchet::limits::LimitsConfig& cfg) { cfg.GitHubSearchMaxFetchMiB = 1; });
    }
    SUBCASE("an issue that cannot be read") { page = SearchPage({Node("r", 1, "One"), nlohmann::json::object()}); }
    github.Answer = [page](const nlohmann::json&) { return page; };
    CHECK_FALSE(Changed(github).has_value());
    CHECK_FALSE(KeysOfView(github).has_value());
}

TEST_CASE("GitHub refresh: a view loads the 1,000 issues GitHub's search serves, as v0.7.0 did") {
    GitHubSite github;
    github.Config.JqlQuery = "is:open";
    int matches = 1000;
    bool moreAfterTheLastPage = false;
    std::string expected;
    SUBCASE("a view of exactly that size is complete") {}
    SUBCASE("GitHub ends the list while more issues match") {
        matches = 1100;
        expected = "1000";
    }
    SUBCASE("GitHub offers one more page: one warning") {
        matches = 1100;
        moreAfterTheLastPage = true;
        expected = "result count reached 1000";
    }
    github.Answer = [matches, moreAfterTheLastPage](const nlohmann::json& request) {
        const nlohmann::json& after = request["variables"]["after"];
        const int page = after.is_null() ? 0 : std::stoi(after.get<std::string>());
        std::vector<nlohmann::json> nodes;
        for (int number = page * 100 + 1; number <= (page + 1) * 100; ++number) {
            nodes.push_back(Node("r", number, "Issue"));
        }
        nlohmann::json answer = SearchPage(nodes);
        answer["data"]["search"]["issueCount"] = matches;
        answer["data"]["search"]["pageInfo"]["hasNextPage"] = page < 9 || moreAfterTheLastPage;
        answer["data"]["search"]["pageInfo"]["endCursor"] = std::to_string(page + 1);
        return answer;
    };
    bool complete = false;
    std::string error;
    std::string warning;
    const std::vector<CachedTicket> rows =
        github.Client.FetchIssues(&complete, &github.Config, nullptr, &error, &warning, nullptr);
    CHECK(error.empty());
    CHECK(rows.size() == 1000);
    CHECK(github.Fixture.RequestCount(kGraphQlPath) == 10);
    CHECK(complete == expected.empty());
    CHECK(warning.empty() == expected.empty());
    CHECK(warning.find(expected) != std::string::npos);
    CHECK(warning.find("page cap") == std::string::npos);
}

TEST_CASE("GitHub refresh: the background time limit ends a walk of the ticket monitor, not a view load") {
    // The first page takes longer than a background read may take.
    const smatchet_tests::ScopedLimits limits(
        [](smatchet::limits::LimitsConfig& l) { l.MembershipProbeMaxTotalSeconds = 1; });
    GitHubSite github;
    github.Config.JqlQuery = "is:issue is:open";
    github.Answer = [](const nlohmann::json& request) {
        const bool first = request["variables"]["after"].is_null();
        if (first) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        }
        nlohmann::json page = SearchPage({Node("r", first ? 1 : 2, "Issue")});
        page["data"]["search"]["issueCount"] = 2;
        page["data"]["search"]["pageInfo"]["hasNextPage"] = first;
        page["data"]["search"]["pageInfo"]["endCursor"] = "c1";
        return page;
    };
    SUBCASE("the keys of the view") {
        const auto keys = KeysOfView(github);
        REQUIRE_FALSE(keys.has_value());
        CHECK(keys.error().Detail.find("time limit reached") != std::string::npos);
        CHECK(github.Fixture.RequestCount(kGraphQlPath) == 1);
    }
    SUBCASE("a view load") {
        std::string error;
        bool complete = false;
        CHECK(github.View(error, complete).size() == 2);
        CHECK(complete);
    }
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

TEST_CASE("GitHub refresh: a project board that cannot be read does not stop the check for issues that left") {
    GitHubSite github;
    github.Config.JqlQuery = "is:open";
    github.Config.GitHubProjectNumber = 5;
    github.Answer = [](const nlohmann::json& request) {
        return Asks(request, "projectV2") ? nlohmann::json::parse(R"({"errors":[{"message":"no board"}]})")
                                          : SearchPage({Node("r", 1, "One")});
    };
    const auto keys = KeysOfView(github);
    REQUIRE(keys.has_value());
    CHECK(keys.value() == std::vector<std::string>{"o/r#1"});
}

TEST_CASE("GitHub refresh: a list that changed between two pages is shown, but proves nothing gone") {
    GitHubSite github;
    github.Config.JqlQuery = "is:open";
    int lastCount = 2;
    int lastNumber = 2;
    bool steady = false;
    SUBCASE("unchanged") { steady = true; }
    SUBCASE("a match went away, and the next one was never served") { lastCount = 1; }
    SUBCASE("a match moved to the front") { lastNumber = 1; }
    github.Answer = [lastCount, lastNumber](const nlohmann::json& request) {
        const bool first = request["variables"]["after"].is_null();
        nlohmann::json page = SearchPage({Node("r", first ? 1 : lastNumber, "An issue")});
        page["data"]["search"]["issueCount"] = first ? 2 : lastCount;
        page["data"]["search"]["pageInfo"]["hasNextPage"] = first;
        page["data"]["search"]["pageInfo"]["endCursor"] = "c1";
        return page;
    };
    CHECK(Changed(github).has_value() == steady);
    CHECK(KeysOfView(github).has_value() == steady);
    github.Config.JqlQuery = "key = o/r#9"; // the other rows are dropped only after the list was read
    CHECK(KeysOfView(github).has_value() == steady);
    github.Config.JqlQuery = "is:open";
    std::string error;
    bool complete = false;
    CHECK(github.View(error, complete).size() == 2);
    CHECK(error.empty());
    CHECK(complete == steady); // or the sync would delete the cached row that was not served
}

TEST_CASE("GitHub refresh: an unclear answer is no proof that an issue left") {
    GitHubSite github;
    github.Config.JqlQuery = "is:open";
    nlohmann::json page = SearchPage({Node("r", 1, "One")});
    SUBCASE("no number of matches") { page["data"]["search"].erase("issueCount"); }
    SUBCASE("a number of matches that is none") { page["data"]["search"]["issueCount"] = "1"; }
    SUBCASE("an error without a message") { page["errors"] = nlohmann::json::array({nlohmann::json::object()}); }
    SUBCASE("errors that are no list") { page["errors"]["message"] = "no"; }
    SUBCASE("a result of another kind") {
        nlohmann::json other = Node("r", 2, "Two");
        other["__typename"] = "Discussion";
        page = SearchPage({Node("r", 1, "One"), other});
    }
    SUBCASE("more results than a page has") {
        std::vector<nlohmann::json> nodes;
        for (int i = 1; i <= 101; ++i) {
            nodes.push_back(Node("r", i, "An issue"));
        }
        page = SearchPage(nodes);
    }
    github.Answer = [page](const nlohmann::json&) { return page; };
    CHECK_FALSE(Changed(github).has_value());
    CHECK_FALSE(KeysOfView(github).has_value());
    std::string error;
    bool complete = true;
    CHECK_FALSE(github.View(error, complete).empty());
    CHECK(error.empty());
    CHECK_FALSE(complete);
}

TEST_CASE("GitHub refresh: a hidden parent does not make the list unclear, and a long error is cut") {
    GitHubSite github;
    github.Config.JqlQuery = "is:open";
    nlohmann::json page = SearchPage({Node("r", 1, "One")});
    page["errors"] =
        nlohmann::json::parse(R"([{"type":"FORBIDDEN","message":"no","path":["search","nodes",0,"parent"]}])");
    github.Answer = [&page](const nlohmann::json&) { return page; };
    CHECK(Changed(github).has_value());

    page = nlohmann::json::object();
    page["errors"][0]["message"] = std::string(100000, 'x');
    const auto keys = KeysOfView(github);
    REQUIRE_FALSE(keys.has_value());
    CHECK(keys.error().Detail.size() < 2000);

    // Nor does a warning carry a long answer on: here the list of commits.
    page = SearchPage({});
    github.Config.JqlQuery = "type:all";
    nlohmann::json refused;
    refused["message"] = std::string(100000, 'x');
    github.Fixture.ScriptRaw("/repos/o/r/commits", 500, refused.dump(), "application/json");
    const auto all = KeysOfView(github);
    REQUIRE_FALSE(all.has_value());
    CHECK(all.error().Detail.size() < 2000);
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
    CHECK(keys.error().Kind == TrackerErrorKind::Auth);
    const auto changes = History(github, {"o/r#1"});
    REQUIRE_FALSE(changes.has_value());
    CHECK(changes.error().Kind == TrackerErrorKind::Auth);
    CHECK(github.Fixture.RequestCount(kGraphQlPath) == 0);
}

TEST_CASE("GitHub refresh: every kind of change, with its date and author") {
    enum Kind { OfBoth, OfIssues, OfPullRequests };
    struct Expected {
        const char* Event; // without the date and the author
        const char* Field;
        const char* From;
        const char* To;
        Kind Of = OfBoth;
    };
    const std::vector<Expected> all = {
        {R"({"__typename":"ClosedEvent"})", "status", "open", "closed"},
        {R"({"__typename":"ReopenedEvent"})", "status", "closed", "open"},
        {R"({"__typename":"MergedEvent"})", "status", "open", "merged-PR", OfPullRequests},
        {R"({"__typename":"ConvertToDraftEvent"})", "pr.draft", "false", "true", OfPullRequests},
        {R"({"__typename":"ReadyForReviewEvent"})", "pr.draft", "true", "false", OfPullRequests},
        {R"({"__typename":"AssignedEvent","assignee":{"login":"sam"}})", "assignee", "", "+sam"},
        {R"({"__typename":"UnassignedEvent","assignee":null})", "assignee", "", "-unavailable"},
        {R"({"__typename":"LabeledEvent","label":{"name":"ui"}})", "labels", "", "+ui"},
        {R"({"__typename":"UnlabeledEvent","label":{"name":"ui"}})", "labels", "", "-ui"},
        {R"({"__typename":"MilestonedEvent","milestoneTitle":"v2"})", "milestone", "", "v2"},
        {R"({"__typename":"DemilestonedEvent","milestoneTitle":"v2"})", "milestone", "v2", ""},
        {R"({"__typename":"RenamedTitleEvent","previousTitle":"A","currentTitle":"B"})", "summary", "A", "B"},
        {R"({"__typename":"ParentIssueAddedEvent","parent":{"number":9,"title":"Epic",
             "repository":{"name":"r","owner":{"login":"o"}}}})",
         "parent", "", "o/r#9 - Epic", OfIssues},
        {R"({"__typename":"ParentIssueRemovedEvent","parent":null})", "parent", "unavailable", "", OfIssues},
    };
    for (const Expected& expected : all) {
        CAPTURE(expected.Event);
        nlohmann::json event = nlohmann::json::parse(expected.Event);
        event["createdAt"] = "2026-12-01T10:00:00Z";
        event["actor"]["login"] = "kim";
        const auto changes = FieldChangesFromGitHubTimeline(Timeline({event}), "o/r#1");
        REQUIRE(changes.size() == 1);
        CHECK(changes[0].issueKey == "o/r#1");
        CHECK(changes[0].fieldId == expected.Field);
        CHECK(changes[0].fromValue == expected.From);
        CHECK(changes[0].toValue == expected.To);
        CHECK(changes[0].author == "kim");
        CHECK(changes[0].changedAt == "2026-12-01T10:00:00Z");
        // Each of them is asked for, of the kind of issue that can have it.
        const std::string type = "... on " + event["__typename"].get<std::string>() + "{";
        const bool ofIssue = GitHubTimelineSelection(false, true).find(type) != std::string::npos;
        const bool ofPullRequest = GitHubTimelineSelection(true, false).find(type) != std::string::npos;
        // GitHub refuses a query that names an event the kind cannot have.
        CHECK(ofIssue == (expected.Of != OfPullRequests));
        CHECK(ofPullRequest == (expected.Of != OfIssues));
    }
}

TEST_CASE("GitHub refresh: a merge is one change, although GitHub also lists the closing") {
    const auto merged = nlohmann::json::parse(R"({"__typename":"MergedEvent"})");
    const auto closed = nlohmann::json::parse(R"({"__typename":"ClosedEvent"})");
    CHECK(FieldChangesFromGitHubTimeline(Timeline({merged, closed}), "o/r#1").size() == 1);
    CHECK(FieldChangesFromGitHubTimeline(Timeline({closed, merged}), "o/r#1").size() == 2);
}

TEST_CASE("GitHub refresh: a timeline is read within limits, whatever it holds") {
    const auto closed = nlohmann::json::parse(R"({"__typename":"ClosedEvent","actor":null})");
    CHECK(FieldChangesFromGitHubTimeline(Timeline(std::vector<nlohmann::json>(30, closed)), "o/r#1").size() == 25);
    CHECK(FieldChangesFromGitHubTimeline(Timeline({closed}), "o/r#1")[0].author.empty());
    for (const char* strange : {"null", "7", "[]", R"({"__typename":7})", R"({"__typename":"LockedEvent"})"}) {
        CAPTURE(strange);
        CHECK(FieldChangesFromGitHubTimeline(Timeline({nlohmann::json::parse(strange)}), "o/r#1").empty());
    }
    CHECK(FieldChangesFromGitHubTimeline(nlohmann::json(), "o/r#1").empty());
    nlohmann::json renamed = nlohmann::json::parse(R"({"__typename":"RenamedTitleEvent","previousTitle":"A"})");
    renamed["currentTitle"] = std::string(5000, 'x');
    CHECK(FieldChangesFromGitHubTimeline(Timeline({renamed}), "o/r#1")[0].toValue.size() < 1010);
}

TEST_CASE("GitHub refresh: the history of 25 issues is read per request") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        return PerIssue(request, [](int number) { return number == 3 ? nlohmann::json() : Timeline({Closed()}); });
    };
    std::vector<std::string> keys{"o/r@abcdef0", "not a key"}; // a commit and a mistyped key have no history
    for (int i = 1; i <= 26; ++i) {
        keys.push_back("o/r#" + std::to_string(i));
    }
    const auto changes = History(github, keys);
    REQUIRE(changes.has_value());
    REQUIRE(changes.value().size() == 25); // one of the 26 is gone
    const auto sent = nlohmann::json::parse(github.Capture.Snapshot().at(0));
    CHECK(Asks(sent, ("... on Issue{" + GitHubTimelineSelection(false, true) + "}").c_str()));
    CHECK(Asks(sent, ("... on PullRequest{" + GitHubTimelineSelection(true, false) + "}").c_str()));
    CHECK(Asks(sent, "timelineItems(last:25,itemTypes:["));
    CHECK(changes.value().front().issueKey == "o/r#1");
    CHECK(changes.value().back().issueKey == "o/r#26");
    CHECK(github.Fixture.RequestCount(kGraphQlPath) == 2);
    CHECK(History(github, {"o/r@abcdef0"}).has_value());
    CHECK(github.Fixture.RequestCount(kGraphQlPath) == 2);
}

TEST_CASE("GitHub refresh: a server that does not know sub-issues is asked without the parent events") {
    GitHubSite github;
    const char* code = "undefinedField";
    bool knowsTimelines = true;
    SUBCASE("a value of the filter") { code = "argumentLiteralsIncompatible"; }
    SUBCASE("a type") { code = "undefinedType"; }
    SUBCASE("nor the timeline") { knowsTimelines = false; }
    github.Answer = [code, &knowsTimelines](const nlohmann::json& request) {
        if (!knowsTimelines || Asks(request, "ParentIssueAddedEvent")) {
            auto refused = nlohmann::json::parse(R"({"errors":[{"message":"unknown name"}]})");
            refused["errors"][0]["extensions"]["code"] = code;
            return refused;
        }
        return PerIssue(request, [](int) { return Timeline({Closed()}); });
    };
    std::vector<std::string> keys;
    for (int i = 1; i <= 26; ++i) {
        keys.push_back("o/r#" + std::to_string(i));
    }
    const auto changes = History(github, keys);
    REQUIRE(changes.has_value() == knowsTimelines);
    CHECK((!knowsTimelines || changes.value().size() == 26));
    CHECK(github.Fixture.RequestCount(kGraphQlPath) == (knowsTimelines ? 3 : 2)); // found out once
}

TEST_CASE("GitHub refresh: errors beside the history") {
    GitHubSite github;
    std::vector<nlohmann::json> path{"i0", "issueOrPullRequest", "timelineItems", "nodes", 0, "parent"};
    bool answered = false;
    SUBCASE("about a parent the user may not see") { answered = true; }
    SUBCASE("about the whole timeline") { path.resize(3); }
    SUBCASE("about an event") { path.resize(5); }
    github.Answer = [path](const nlohmann::json& request) {
        nlohmann::json answer = PerIssue(request, [](int) {
            return Timeline({nlohmann::json::parse(R"({"__typename":"ParentIssueAddedEvent","parent":null})")});
        });
        answer["errors"] = nlohmann::json::parse(R"([{"type":"FORBIDDEN","message":"no"}])");
        answer["errors"][0]["path"] = path;
        return answer;
    };
    const auto changes = History(github, {"o/r#1"});
    REQUIRE(changes.has_value() == answered);
    CHECK((!answered || changes.value().at(0).toValue == "unavailable"));
}

TEST_CASE("GitHub refresh: a history that cannot be read is an error, never about single keys") {
    GitHubSite github;
    TrackerErrorKind expected = TrackerErrorKind::RateLimited;
    bool cancel = false;
    SUBCASE("a rate limit") { github.Fixture.ScriptStatus(kGraphQlPath, 429, "POST"); }
    SUBCASE("a refusal") {
        github.Fixture.ScriptStatus(kGraphQlPath, 400, "POST");
        expected = TrackerErrorKind::Unknown;
    }
    SUBCASE("a lost connection") {
        github.Fixture.ScriptCutOff(kGraphQlPath, 200, "{\"data\":", "POST");
        expected = TrackerErrorKind::Transport;
    }
    SUBCASE("a cancel") {
        cancel = true;
        expected = TrackerErrorKind::Cancelled;
    }
    const auto changes = github.Client.FetchIssueFieldChanges(github.Config, {"o/r#1"}, [cancel]() { return cancel; });
    REQUIRE_FALSE(changes.has_value());
    CHECK(changes.error().Kind == expected);
}

TEST_CASE("GitHub refresh: the words GitHub uses for a state and a label name the field") {
    CHECK(smatchet::QueryNamesField("is:open", "status", "State"));
    CHECK(smatchet::QueryNamesField("repo:o/r is:closed", "status", "State"));
    CHECK(smatchet::QueryNamesField("is:merged", "status", "State"));
    CHECK_FALSE(smatchet::QueryNamesField("is:issue", "status", "State"));
    CHECK_FALSE(smatchet::QueryNamesField("is:open", "labels", "Labels"));
    CHECK_FALSE(smatchet::QueryNamesField("label:bug", "status", "State"));
    CHECK(smatchet::QueryNamesField("label:bug", "labels", "Labels"));
    CHECK(smatchet::QueryNamesField("milestone:v2", "milestone", "Milestone"));
}
