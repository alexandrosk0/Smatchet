// Parents and sub-issues on GitHub. A scripted server on the loopback address stands in for GitHub.

#include "ConfigManager.h"
#include "GitHubClient.h"
#include "GitHubIssueHierarchy.h"
#include "GitHubIssueSearchMapping.h"
#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "TestEnvGuard.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <atomic>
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

nlohmann::json Parent(const std::string& repo, int number, const std::string& title) {
    nlohmann::json parent = Node(repo, number, title);
    parent.erase("__typename");
    parent.erase("state");
    return parent;
}

nlohmann::json UnknownField() {
    return nlohmann::json::parse(
        R"({"errors":[{"message":"Field 'parent' doesn't exist on type 'Issue'","extensions":{"code":"undefinedField"}}]})");
}

nlohmann::json NotFound(const std::string& alias) {
    nlohmann::json error = nlohmann::json::object();
    error["type"] = "NOT_FOUND";
    error["message"] = "Could not resolve to a Repository";
    error["path"] = std::vector<std::string>{alias};
    return error;
}

bool Asks(const nlohmann::json& request, const char* what) {
    return request["query"].get<std::string>().find(what) != std::string::npos;
}

// Answers a query over aliased issues: `issueOf(number)` for each of them, null when it is gone.
nlohmann::json PerIssue(const nlohmann::json& request, const std::function<nlohmann::json(int)>& issueOf) {
    nlohmann::json answer = nlohmann::json::object();
    for (int i = 0; request["variables"].contains("n" + std::to_string(i)); ++i) {
        const std::string alias = "i" + std::to_string(i);
        const nlohmann::json issue = issueOf(request["variables"]["n" + std::to_string(i)].get<int>());
        answer["data"][alias]["issueOrPullRequest"] = issue;
        if (issue.is_null()) {
            answer["errors"].push_back(NotFound(alias));
        }
    }
    return answer;
}

nlohmann::json Count(int total) {
    nlohmann::json issue = nlohmann::json::object();
    issue["subIssuesSummary"]["total"] = total;
    return issue;
}

nlohmann::json SubIssues(const std::vector<nlohmann::json>& nodes, bool more = false) {
    nlohmann::json issue = nlohmann::json::object();
    issue["subIssues"]["nodes"] = nodes;
    issue["subIssues"]["pageInfo"]["hasNextPage"] = more;
    return issue;
}

std::vector<std::string> Ids(const std::vector<CachedTicket>& rows) {
    std::vector<std::string> ids;
    for (const CachedTicket& row : rows) {
        ids.push_back(row.id);
    }
    return ids;
}

std::vector<std::string> Keys(int count) {
    std::vector<std::string> keys;
    for (int i = 1; i <= count; ++i) {
        keys.push_back("o/r#" + std::to_string(i));
    }
    return keys;
}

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

TEST_CASE("GitHub parents: a view shows the parent, also from another repository") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) {
        nlohmann::json child = Node("r", 2, "Two");
        child["parent"] = Parent("other", 1, "The epic");
        return SearchPage({child});
    };
    std::string error;
    bool complete = false;
    const std::vector<CachedTicket> rows = github.View(error, complete);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].GetFieldValue("parent") == "o/other#1 - The epic");
    CHECK(complete);
}

TEST_CASE("GitHub parents: a parent the user may not see does not cost them the view") {
    GitHubSite github;
    nlohmann::json answer = SearchPage({Node("r", 2, "Two")});
    answer["errors"] =
        nlohmann::json::parse(R"([{"type":"FORBIDDEN","path":["search","nodes",0,"parent"],"message":"SAML"}])");
    bool loads = true;
    SUBCASE("the parent") {}
    SUBCASE("another part of the issue") {
        answer["errors"][0]["path"][3] = "assignees";
        loads = false;
    }
    SUBCASE("the whole search") {
        answer["errors"][0]["path"] = std::vector<std::string>{"search"};
        loads = false;
    }
    SUBCASE("another kind of error") {
        answer["errors"][0]["type"] = "INTERNAL";
        loads = false;
    }
    SUBCASE("a second error") {
        answer["errors"].push_back(nlohmann::json{{"message", "Something went wrong"}});
        loads = false;
    }
    github.Answer = [answer](const nlohmann::json&) { return answer; };
    std::string error;
    bool complete = false;
    const std::vector<CachedTicket> rows = github.View(error, complete);
    CHECK(rows.size() == (loads ? 1U : 0U));
    CHECK(error.empty() == loads);
    CHECK(complete == loads);
}

TEST_CASE("GitHub parents: a server without sub-issues still loads its views") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        if (Asks(request, "parent")) {
            return UnknownField();
        }
        nlohmann::json page = SearchPage({Node("r", request["variables"]["after"].is_null() ? 1 : 2, "Title")});
        if (request["variables"]["after"].is_null()) {
            page["data"]["search"]["pageInfo"]["hasNextPage"] = true;
            page["data"]["search"]["pageInfo"]["endCursor"] = "c2";
        }
        return page;
    };
    std::string error;
    bool complete = false;
    const std::vector<CachedTicket> rows = github.View(error, complete);
    CHECK(error.empty());
    CHECK(complete);
    CHECK(rows.size() == 2);
    CHECK(github.Fixture.RequestCount(kPath) == 3); // refused once, then a request for each page
}

TEST_CASE("GitHub parents: the parent in a REST answer is its address") {
    const auto parentOf = [](const char* url) {
        nlohmann::json issue = nlohmann::json::object();
        issue["number"] = 2;
        issue["parent_issue_url"] = url;
        return smatchet::github::MapIssueOrPullRequestJsonToCachedTicket(issue, "o", "r").GetFieldValue("parent");
    };
    CHECK(parentOf("https://api.github.com/repos/o/other/issues/1") == "o/other#1");
    CHECK(parentOf("https://ghe.example/api/v3/repos/o/other/issues/1") == "o/other#1");
    CHECK(parentOf("https://api.github.com/repos/o/other/issues/x").empty());
    CHECK(parentOf("https://api.github.com/repos/o/issues/1").empty());
    CHECK(parentOf("/issues/1/repos/").empty());
    CHECK(parentOf("").empty());
}

TEST_CASE("GitHub parents: an issue looked up by key gets its parent's title") {
    GitHubSite github;
    nlohmann::json issue = nlohmann::json::object();
    issue["number"] = 2;
    issue["title"] = "Two";
    issue["state"] = "open";
    issue["parent_issue_url"] = "https://api.github.com/repos/o/r/issues/1";
    github.Fixture.ScriptJson("/repos/o/r/issues/2", issue);
    std::string expected = "o/r#1 - The epic";
    SUBCASE("read") {
        github.Answer = [](const nlohmann::json& request) {
            return PerIssue(request, [](int) { return nlohmann::json{{"title", "The epic"}}; });
        };
    }
    SUBCASE("not readable: the key is enough for the tree") {
        expected = "o/r#1";
        SUBCASE("gone") {
            github.Answer = [](const nlohmann::json& request) {
                return PerIssue(request, [](int) { return nlohmann::json(); });
            };
        }
        SUBCASE("no sub-issues") {
            github.Answer = [](const nlohmann::json&) { return UnknownField(); };
        }
        SUBCASE("failure") { github.Fixture.ScriptStatus(kPath, 502, "POST"); }
    }
    const auto rows = github.Client.FetchIssuesForKeys(github.Config, {"o/r#2"}, ViewsStore());
    REQUIRE(rows.has_value());
    REQUIRE(rows.value().size() == 1);
    CHECK(rows.value()[0].GetFieldValue("parent") == expected);
}

TEST_CASE("GitHub parents: sub-issues are read only for issues that have some") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        if (Asks(request, "subIssuesSummary")) {
            return PerIssue(request, [](int number) {
                // 3 is a pull request, 4 is gone
                return number == 3   ? nlohmann::json::object()
                       : number == 4 ? nlohmann::json()
                                     : Count(number == 101 ? 1 : 0);
            });
        }
        return PerIssue(request, [](int number) {
            nlohmann::json child = Node("other", number + 1000, "Child");
            child["parent"] = Parent("r", number, "The epic");
            return SubIssues({child, nlohmann::json()}); // the second one is not for this user
        });
    };
    bool truncated = true;
    std::vector<std::string> parents = Keys(101);
    parents.push_back("o/r@0123456789");
    const auto children = github.Children(parents, truncated);
    REQUIRE(children.has_value());
    CHECK(Ids(children.value()) == std::vector<std::string>{"o/other#1101"});
    CHECK(children.value()[0].GetFieldValue("parent") == "o/r#101 - The epic");
    CHECK_FALSE(truncated);
    CHECK(github.Fixture.RequestCount(kPath) == 3); // two to count, one to read
}

TEST_CASE("GitHub parents: one request reads the sub-issues of ten parents or about 100 rows") {
    int each = 1;
    int parents = 21;
    int requests = 3;
    SUBCASE("ten parents") {}
    SUBCASE("100 rows") {
        each = 50;
        parents = 20;
        requests = 10;
    }
    GitHubSite github;
    github.Answer = [each](const nlohmann::json& request) {
        const bool counting = Asks(request, "subIssuesSummary");
        return PerIssue(request, [&](int number) {
            return counting ? Count(each) : SubIssues({Node("r", number + 1000, "Child")});
        });
    };
    bool truncated = true;
    const auto children = github.Children(Keys(parents), truncated);
    REQUIRE(children.has_value());
    CHECK(children.value().size() == static_cast<std::size_t>(parents));
    CHECK(github.Fixture.RequestCount(kPath) == 1 + requests);
}

TEST_CASE("GitHub parents: sub-issues that were not all read are reported") {
    GitHubSite github;
    nlohmann::json issue = SubIssues({Node("r", 2, "Two")}, true);
    std::size_t rows = 1;
    SUBCASE("more pages") {}
    SUBCASE("an unreadable one") { issue = SubIssues({Node("r", 2, "Two"), nlohmann::json::object()}); }
    SUBCASE("one without a repository, so without a key") {
        nlohmann::json nameless = Node("r", 3, "Three");
        nameless.erase("repository");
        issue = SubIssues({Node("r", 2, "Two"), nameless});
    }
    SUBCASE("no list") {
        issue = nlohmann::json{{"subIssues", "?"}};
        rows = 0;
    }
    SUBCASE("an empty issue") {
        issue = nlohmann::json::object();
        rows = 0;
    }
    SUBCASE("more than were asked for") {
        issue = SubIssues(std::vector<nlohmann::json>(101, Node("r", 2, "Two")));
        rows = 0;
    }
    SUBCASE("a server that forgot about sub-issues") {
        issue = nlohmann::json();
        rows = 0;
    }
    github.Answer = [issue](const nlohmann::json& request) {
        const bool counting = Asks(request, "subIssuesSummary");
        if (!counting && issue.is_null()) {
            return UnknownField();
        }
        return PerIssue(request, [&](int) { return counting ? Count(1) : issue; });
    };
    bool truncated = false;
    const auto children = github.Children({"o/r#1"}, truncated);
    REQUIRE(children.has_value());
    CHECK(children.value().size() == rows);
    CHECK(truncated);
}

TEST_CASE("GitHub parents: a parent deleted after its sub-issues were counted has none") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        if (Asks(request, "subIssuesSummary")) {
            return PerIssue(request, [](int) { return Count(1); });
        }
        nlohmann::json answer = PerIssue(request, [](int) { return nlohmann::json(); });
        answer["errors"] = nlohmann::json::parse(R"([{"type":"NOT_FOUND","path":["i0","issueOrPullRequest"]}])");
        return answer;
    };
    bool truncated = true;
    const auto children = github.Children({"o/r#1"}, truncated);
    REQUIRE(children.has_value());
    CHECK(children.value().empty());
    CHECK_FALSE(truncated);
}

TEST_CASE("GitHub parents: a sub-issue the user may not see is left out") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        const bool counting = Asks(request, "subIssuesSummary");
        nlohmann::json answer = PerIssue(
            request, [&](int) { return counting ? Count(2) : SubIssues({Node("r", 2, "Two"), nlohmann::json()}); });
        if (!counting) {
            answer["errors"] = nlohmann::json::parse(
                R"([{"type":"FORBIDDEN","path":["i0","issueOrPullRequest","subIssues","nodes",1],"message":"SAML"}])");
        }
        return answer;
    };
    bool truncated = true;
    const auto children = github.Children({"o/r#1"}, truncated);
    REQUIRE(children.has_value());
    CHECK(Ids(children.value()) == std::vector<std::string>{"o/r#2"});
    CHECK_FALSE(truncated);
}

TEST_CASE("GitHub parents: a sub-issue list with a refused part is an error, not a shorter list") {
    GitHubSite github;
    std::string path;
    SUBCASE("the list") { path = R"(["i0","issueOrPullRequest","subIssues"])"; }
    SUBCASE("a person in it") { path = R"(["i0","issueOrPullRequest","subIssues","nodes",0,"assignees"])"; }
    github.Answer = [path](const nlohmann::json& request) {
        const bool counting = Asks(request, "subIssuesSummary");
        nlohmann::json answer =
            PerIssue(request, [&](int) { return counting ? Count(5) : SubIssues({Node("r", 2, "Two")}); });
        if (!counting) {
            answer["errors"] = nlohmann::json::parse(R"([{"type":"FORBIDDEN","message":"no","path":)" + path + "}]");
        }
        return answer;
    };
    bool truncated = false;
    CHECK_FALSE(github.Children({"o/r#1"}, truncated).has_value());
}

TEST_CASE("GitHub parents: a server's error text is cut and cleaned") {
    GitHubSite github;
    const std::string text = "Bearer abcdefghijklmnopqrstuvwxyz0123456789 " + std::string(100000, 'x');
    github.Answer = [text](const nlohmann::json&) {
        nlohmann::json answer = nlohmann::json::object();
        answer["errors"].push_back(nlohmann::json{{"message", text}});
        return answer;
    };
    bool truncated = false;
    const auto children = github.Children({"o/r#1"}, truncated);
    REQUIRE_FALSE(children.has_value());
    CHECK(children.error().Detail.size() < 5000);
    CHECK(children.error().Detail.find("abcdefghijklmnop") == std::string::npos);
}

TEST_CASE("GitHub parents: a server without sub-issues has none") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return UnknownField(); };
    bool truncated = true;
    const auto children = github.Children({"o/r#1"}, truncated);
    REQUIRE(children.has_value());
    CHECK(children.value().empty());
    CHECK_FALSE(truncated);
}

TEST_CASE("GitHub parents: a failed request is an error, but never about single keys") {
    GitHubSite github;
    TrackerErrorKind expected = TrackerErrorKind::Unknown;
    github.Answer = [](const nlohmann::json&) {
        return nlohmann::json::parse(R"({"data":{"i0":null},"errors":[{"type":"FORBIDDEN","message":"no"}]})");
    };
    SUBCASE("an error beside the data") {}
    SUBCASE("an answer without the issue") {
        github.Answer = [](const nlohmann::json&) { return nlohmann::json::parse(R"({"data":{}})"); };
        expected = TrackerErrorKind::Parse;
    }
    SUBCASE("answers that only look like no sub-issues") {
        expected = TrackerErrorKind::Parse;
        std::string answer;
        SUBCASE("nothing, and no error") { answer = R"({"data":{"i0":null}})"; }
        SUBCASE("a text") { answer = R"({"data":{"i0":"?"}})"; }
        SUBCASE("a negative count") {
            answer = R"({"data":{"i0":{"issueOrPullRequest":{"subIssuesSummary":{"total":-1}}}}})";
        }
        SUBCASE("errors that are no list") {
            answer = R"({"data":{"i0":null},"errors":{"type":"NOT_FOUND"}})";
            expected = TrackerErrorKind::Unknown;
        }
        SUBCASE("an unknown field beside data") {
            answer = R"({"data":{"i0":null},"errors":[{"message":"m","extensions":{"code":"undefinedField"}}]})";
            expected = TrackerErrorKind::Unknown;
        }
        SUBCASE("a repository that is refused") {
            answer = R"({"data":{"i0":null},"errors":[{"type":"FORBIDDEN","path":["i0"]}]})";
            expected = TrackerErrorKind::Unknown;
        }
        SUBCASE("a part of the issue that is refused") {
            answer = R"({"data":{"i0":{"issueOrPullRequest":null}},
                "errors":[{"type":"FORBIDDEN","path":["i0","issueOrPullRequest","subIssuesSummary"]}]})";
            expected = TrackerErrorKind::Unknown;
        }
        github.Answer = [answer](const nlohmann::json&) { return nlohmann::json::parse(answer); };
    }
    SUBCASE("400") { github.Fixture.ScriptStatus(kPath, 400, "POST"); }
    SUBCASE("404") { github.Fixture.ScriptStatus(kPath, 404, "POST"); }
    SUBCASE("401") {
        github.Fixture.ScriptStatus(kPath, 401, "POST");
        expected = TrackerErrorKind::Auth;
    }
    bool truncated = false;
    const auto children = github.Children({"o/r#1"}, truncated);
    REQUIRE_FALSE(children.has_value());
    CHECK(children.error().Kind == expected);
}

TEST_CASE("GitHub parents: a cancel ends a read before its next request") {
    GitHubSite github;
    std::atomic<bool> cancelled{false};
    const auto shouldCancel = [&cancelled]() { return cancelled.load(); };
    // The first answer raises the cancel, as a closed view does while a request runs.
    github.Answer = [&cancelled](const nlohmann::json& request) {
        cancelled = true;
        return PerIssue(request, [](int) { return Count(1); });
    };
    bool truncated = false;
    TrackerErrorKind kind = TrackerErrorKind::None;
    SUBCASE("between the count and the sub-issues") {
        const auto children = github.Client.FetchChildrenOfKeysReportingTruncation(
            github.Config, {"o/r#1"}, ViewsStore(), shouldCancel, truncated);
        REQUIRE_FALSE(children.has_value());
        kind = children.error().Kind;
    }
    SUBCASE("between two requests for many issues") {
        const auto rows =
            github.Client.FetchIssuesForKeysCancellable(github.Config, Keys(101), ViewsStore(), shouldCancel);
        REQUIRE_FALSE(rows.has_value());
        kind = rows.error().Kind;
    }
    CHECK(kind == TrackerErrorKind::Cancelled);
    CHECK(github.Fixture.RequestCount(kPath) == 1);
}

TEST_CASE("GitHub parents: a cancel ends the look-ups one by one") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json&) { return UnknownField(); }; // so nothing is read together
    std::atomic<bool> cancelled{false};
    github.Fixture.ScriptHandler("/repos/o/r/issues/1", [&cancelled](const httplib::Request&) {
        cancelled = true;
        return nlohmann::json{{"number", 1}};
    });
    const auto rows = github.Client.FetchIssuesForKeysCancellable(github.Config, Keys(3), ViewsStore(),
                                                                  [&cancelled]() { return cancelled.load(); });
    REQUIRE_FALSE(rows.has_value());
    CHECK(rows.error().Kind == TrackerErrorKind::Cancelled);
    CHECK(github.Fixture.RequestCount("/repos/o/r/issues/1") == 1);
    CHECK(github.Fixture.RequestCount("/repos/o/r/issues/2") == 0);
}

TEST_CASE("GitHub parents: several issues are read together, with their parents") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        return PerIssue(request, [](int number) {
            if (number == 2) {
                return nlohmann::json::object(); // a pull request
            }
            if (number == 3) {
                return nlohmann::json(); // gone
            }
            nlohmann::json node = Node(number == 4 ? "renamed" : "r", number, "Title");
            node["parent"] = Parent("r", 9, "The epic");
            return node;
        });
    };
    github.Fixture.ScriptJson("/repos/o/r/issues/2", nlohmann::json{{"number", 2}, {"title", "Two"}});
    github.Fixture.ScriptStatus("/repos/o/r/issues/3", 404);
    github.Fixture.ScriptJson("/repos/o/r/issues/4", nlohmann::json{{"number", 4}, {"title", "Four"}});
    const auto rows = github.Client.FetchIssuesForKeys(github.Config, Keys(5), ViewsStore());
    REQUIRE(rows.has_value());
    CHECK(Ids(rows.value()) == std::vector<std::string>{"o/r#1", "o/r#5", "o/r#2", "o/r#4"});
    CHECK(rows.value()[0].GetFieldValue("parent") == "o/r#9 - The epic");
    CHECK(Asks(nlohmann::json::parse(github.Capture.Snapshot().at(0)), "parent {"));
    CHECK(github.Fixture.RequestCount(kPath) == 1);
    CHECK(github.Fixture.RequestCount("/repos/o/r/issues/1") == 0);
}

TEST_CASE("GitHub parents: a look-up that stops at one key does not pass for complete") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        return PerIssue(request, [](int number) { return number == 1 ? Node("r", 1, "One") : nlohmann::json(); });
    };
    github.Fixture.ScriptJson("/repos/o/r/issues/3", nlohmann::json{{"number", 3}, {"title", "Three"}});
    int status = 404;
    bool answered = false;
    SUBCASE("not found") { answered = true; }
    SUBCASE("deleted") {
        status = 410;
        answered = true;
    }
    SUBCASE("blocked for legal reasons") { status = 451; }
    SUBCASE("refused") { status = 400; }
    SUBCASE("no access") { status = 401; }
    github.Fixture.ScriptStatus("/repos/o/r/issues/2", status);
    // Once with a key after it that can be read, and once as the last key.
    const std::vector<std::vector<std::string>> found = {{"o/r#1", "o/r#3"}, {"o/r#1"}};
    for (std::size_t last = 0; last < found.size(); ++last) {
        CAPTURE(last);
        const auto rows =
            github.Client.FetchIssuesForKeys(github.Config, Keys(3 - static_cast<int>(last)), ViewsStore());
        REQUIRE(rows.has_value() == answered);
        CHECK((!answered || Ids(rows.value()) == found[last]));
    }
}

TEST_CASE("GitHub parents: a mistyped key does not cost the caller the other issues") {
    GitHubSite github;
    github.Answer = [](const nlohmann::json& request) {
        return PerIssue(request, [](int number) { return Node("r", number, "One"); });
    };
    const auto rows = github.Client.FetchIssuesForKeys(github.Config, {"ENG-1", "o/r#1", "#5"}, ViewsStore());
    REQUIRE(rows.has_value());
    CHECK(Ids(rows.value()) == std::vector<std::string>{"o/r#1"});

    const auto none = github.Client.FetchIssuesForKeys(github.Config, {"ENG-1", "#5"}, ViewsStore());
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("GitHub parents: when GitHub cannot be asked for several issues at once") {
    GitHubSite github;
    const std::string single = "/repos/o/r/issues/1";
    github.Fixture.ScriptJson(single, nlohmann::json{{"number", 1}, {"title", "One"}});
    github.Fixture.ScriptStatus("/repos/o/r/issues/2", 404);
    TrackerErrorKind expected = TrackerErrorKind::None;
    github.Answer = [](const nlohmann::json&) { return nlohmann::json{{"data", {{"i0", nullptr}}}}; };
    SUBCASE("an unreadable answer: one by one") {}
    SUBCASE("no sub-issues: one by one") {
        github.Answer = [](const nlohmann::json&) { return UnknownField(); };
    }
    SUBCASE("a rate limit: no further request") {
        github.Fixture.ScriptStatus(kPath, 429, "POST");
        expected = TrackerErrorKind::RateLimited;
    }
    SUBCASE("a lost connection: no further request") {
        github.Fixture.ScriptCutOff(kPath, 200, "{\"data\":", "POST");
        expected = TrackerErrorKind::Transport;
    }
    const auto rows = github.Client.FetchIssuesForKeys(github.Config, Keys(2), ViewsStore());
    if (expected == TrackerErrorKind::None) {
        REQUIRE(rows.has_value());
        CHECK(Ids(rows.value()) == std::vector<std::string>{"o/r#1"});
    } else {
        REQUIRE_FALSE(rows.has_value());
        CHECK(rows.error().Kind == expected);
        CHECK(github.Fixture.RequestCount(single) == 0);
    }
}

TEST_CASE("GitHub parents: sub-issues carry the values of the project board") {
    GitHubSite github;
    github.Config.GitHubProjectNumber = 5;
    github.Answer = [](const nlohmann::json& request) {
        if (Asks(request, "organization(login:")) {
            return nlohmann::json::parse(R"({"data":{"organization":{"projectV2":{"id":"PVT_1","title":"Board",
                "fields":{"nodes":[{"__typename":"ProjectV2Field","id":"F1","name":"Team Notes","dataType":"TEXT"}]}}}}})");
        }
        if (Asks(request, "fieldValues")) {
            return nlohmann::json::parse(R"({"data":{"node":{"items":{"pageInfo":{"hasNextPage":false},
                "nodes":[{"content":{"number":2,"repository":{"name":"r","owner":{"login":"o"}}},
                          "fieldValues":{"nodes":[{"text":"ours","field":{"id":"F1"}}]}}]}}}})");
        }
        const bool counting = Asks(request, "subIssuesSummary");
        return PerIssue(request, [&](int) { return counting ? Count(1) : SubIssues({Node("r", 2, "Two")}); });
    };
    bool truncated = true;
    const auto children = github.Children({"o/r#1"}, truncated);
    REQUIRE(children.has_value());
    REQUIRE(children.value().size() == 1);
    CHECK(children.value()[0].GetFieldValue("pv2.team-notes") == "ours");
}

TEST_CASE("GitHub parents: a pull request has no parent, and a very long title is cut") {
    nlohmann::json issue = nlohmann::json::object();
    issue["number"] = 2;
    issue["parent_issue_url"] = "https://api.github.com/repos/o/r/issues/1";
    issue["pull_request"] = nlohmann::json::object();
    CHECK(smatchet::github::MapIssueOrPullRequestJsonToCachedTicket(issue, "o", "r").GetFieldValue("parent").empty());
    CHECK(smatchet::github::ParentFieldValue("o/r#1", std::string(100000, 'x')).size() < 1100);
}

namespace {

// A new issue "Child" in o/r under `parent`, sent to `github`.
struct NewSubIssue {
    smatchet_tests::TestEnvGuard Env;
    GitHubSite GitHub;
    smatchet_tests::HttpRequestCapture Linked;

    NewSubIssue() {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "github";
        cfg.GitHubBaseUrl = GitHub.Config.GitHubBaseUrl;
        cfg.GitHubPat = "live-pat";
        cfg.GitHubOwner = "o";
        cfg.GitHubRepo = "r";
        ConfigManager::Save(cfg);
        GitHub.Answer = [](const nlohmann::json& request) {
            return PerIssue(request, [](int) { return nlohmann::json{{"id", "node-1"}}; });
        };
        GitHub.Fixture.ScriptJson("/repos/o/r/issues", nlohmann::json{{"number", 5}, {"id", 5005}}, "POST");
        GitHub.Fixture.ScriptHandler(
            "/repos/o/other/issues/1/sub_issues",
            [this](const httplib::Request& req) {
                Linked.Push(req.body);
                return nlohmann::json::object();
            },
            "POST");
    }

    Result<nlohmann::json, TrackerError> Payload(const std::string& parent) {
        IssueDraft draft;
        draft.ProjectKey = "o/r";
        draft.ParentKey = parent;
        draft.FieldValues["summary"] = "Child";
        return GitHub.Client.BuildCreatePayload(draft, {});
    }

    Result<std::string, TrackerError> Create(const std::string& parent) {
        const auto payload = Payload(parent);
        REQUIRE(payload.has_value());
        return GitHub.Client.CreateIssue(payload.value());
    }

    int Created() const { return GitHub.Fixture.RequestCount("/repos/o/r/issues"); }
};

} // namespace

TEST_CASE("GitHub parents: a new issue is put under its parent") {
    NewSubIssue child;
    const auto created = child.Create("o/other#1 - The epic");
    REQUIRE(created.has_value());
    CHECK(created.value() == "o/r#5");
    const std::vector<std::string> linked = child.Linked.Snapshot();
    REQUIRE(linked.size() == 1);
    CHECK(nlohmann::json::parse(linked[0]) == nlohmann::json{{"sub_issue_id", 5005}});
}

TEST_CASE("GitHub parents: a new issue without a parent asks for nothing more") {
    NewSubIssue child;
    REQUIRE(child.Create("").has_value());
    CHECK(child.GitHub.Fixture.RequestCount(kPath) == 0);
    CHECK(child.Linked.Snapshot().empty());
}

TEST_CASE("GitHub parents: a parent GitHub cannot take is refused before anything is sent") {
    NewSubIssue child;
    std::string parent;
    SUBCASE("no issue key") { parent = "ENG-1"; }
    SUBCASE("another owner") { parent = "someone/r#1"; }
    const auto payload = child.Payload(parent);
    REQUIRE_FALSE(payload.has_value());
    CHECK(payload.error().Kind == TrackerErrorKind::InvalidRequest);
    CHECK(payload.error().Detail.find(parent) != std::string::npos);
}

TEST_CASE("GitHub parents: nothing is created when the parent cannot be used") {
    NewSubIssue child;
    TrackerErrorKind expected = TrackerErrorKind::InvalidRequest;
    SUBCASE("gone") {
        child.GitHub.Answer = [](const nlohmann::json& request) {
            return PerIssue(request, [](int) { return nlohmann::json(); });
        };
    }
    SUBCASE("a pull request") {
        child.GitHub.Answer = [](const nlohmann::json& request) {
            return PerIssue(request, [](int) { return nlohmann::json::object(); });
        };
    }
    SUBCASE("a server without sub-issues") {
        child.GitHub.Answer = [](const nlohmann::json&) { return UnknownField(); };
    }
    SUBCASE("the server cannot be asked") {
        child.GitHub.Fixture.ScriptStatus(kPath, 502, "POST");
        expected = TrackerErrorKind::ServerError;
    }
    const auto created = child.Create("o/other#1");
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().Kind == expected);
    CHECK(created.error().ProvablyNotApplied()); // so the draft can be sent again
    CHECK(child.Created() == 0);
}

TEST_CASE("GitHub parents: the owner of a parent is compared as GitHub does") {
    NewSubIssue child;
    CHECK(child.Payload("O/other#1").has_value());
}

TEST_CASE("GitHub parents: no failed link lets the draft be sent again") {
    TrackerError unsent = TrackerErrorTransport("no connection");
    unsent.RequestNotSent = true; // of the link request only: the issue exists
    const TrackerError error = smatchet::github::NotLinkedError(unsent, "o/r#5", "o/r#1");
    CHECK_FALSE(error.ProvablyNotApplied());
    CHECK_FALSE(error.IsRetryable());
    CHECK(error.Detail.find("o/r#5 was created") != std::string::npos);
    CHECK(error.Detail.find("o/r#1") != std::string::npos);
}

TEST_CASE("GitHub parents: an issue that was created but not linked is named, and not created twice") {
    NewSubIssue child;
    SUBCASE("refused") { child.GitHub.Fixture.ScriptStatus("/repos/o/other/issues/1/sub_issues", 403, "POST"); }
    SUBCASE("no readable id") {
        child.GitHub.Fixture.ScriptJson("/repos/o/r/issues", nlohmann::json{{"number", 5}, {"id", "?"}}, "POST");
    }
    const auto created = child.Create("o/other#1");
    REQUIRE_FALSE(created.has_value());
    CHECK(created.error().Detail.find("o/r#5 was created") != std::string::npos);
    CHECK_FALSE(created.error().ProvablyNotApplied());
    CHECK_FALSE(created.error().IsRetryable());
    CHECK(child.Created() == 1);
}
