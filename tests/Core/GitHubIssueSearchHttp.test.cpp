// TEST_COVERAGE_GAP_MAP.md Tier 2 (coverage-gap-tier2-backend-shell-fixtures.md Slice 2) —
// fixture coverage for the `GitHubIssueSearch.cpp` shell (the largest untested backend
// shell). The free functions `smatchet::github::FetchIssuesViaRestApi` /
// `FetchIssuesForKeysViaRestApi` are driven at an in-process httplib loopback over real
// cpr HTTP, pinning what the pure suites (GitHubQueryFromJql / GitHubFetchPlan /
// GitHubIssueSearchMapping) cannot see: the GraphQL search page loop + 10-page cap, the
// two-source (search + REST commits) orchestration with its single-terminal-emit
// contract, fatal page classification, the `key =` post-filter, and the per-key single
// -issue GET loop with its error taxonomy. Characterization tests — they pin CURRENT
// behaviour of the shipped shell.

#include "GitHubIssueSearch.h"
#include "HttpRequestCapture.h"
#include "JiraCatalogHttpFixture.h"
#include "Logger.h"
#include "TrackerHttpClient.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using smatchet::github::FetchIssuesForKeysViaRestApi;
using smatchet::github::FetchIssuesViaRestApi;
using smatchet_tests::HttpRequestCapture;

namespace {

const std::string kGraphQlPath = "/graphql";
const std::string kCommitsPath = "/repos/o/r/commits";

// One minimal GraphQL search node the mapper accepts (ticket id = o/r#<number>).
nlohmann::json IssueNode(int number, const std::string& title) {
    return nlohmann::json{{"__typename", "Issue"},
                          {"number", number},
                          {"title", title},
                          {"state", "OPEN"},
                          {"repository", {{"name", "r"}, {"owner", {{"login", "o"}}}}}};
}

nlohmann::json SearchPage(const nlohmann::json& nodes, bool hasNext, const std::string& endCursor, int issueCount = 0) {
    return nlohmann::json{{"data",
                           {{"search",
                             {{"issueCount", issueCount},
                              {"nodes", nodes},
                              {"pageInfo", {{"hasNextPage", hasNext}, {"endCursor", endCursor}}}}}}}};
}

std::string Loopback(const JiraCatalogHttpFixture& fx) { return "http://127.0.0.1:" + std::to_string(fx.Port()); }

} // namespace

TEST_CASE("GitHub search — PAT missing fails fast with zero HTTP calls") {
    JiraCatalogHttpFixture fx;
    std::string fetchError;
    bool fullSync = true;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "", "o", "r", "", &fullSync, &fetchError, nullptr);
    CHECK(tickets.empty());
    CHECK_FALSE(fullSync);
    CHECK(fetchError.find("GitHub PAT not configured") != std::string::npos);
    CHECK(fx.RequestCount(kGraphQlPath) == 0);
}

TEST_CASE("GitHub search — every assignee is requested and shown, sorted") {
    JiraCatalogHttpFixture fx;
    HttpRequestCapture capture;
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            nlohmann::json issue = IssueNode(1, "shared");
            issue["assignees"] = {{"nodes", nlohmann::json::array({{{"login", "bob"}}, {{"login", "alice"}}})}};
            return SearchPage(nlohmann::json::array({issue}), false, "");
        },
        "POST");
    bool fullSync = false;
    std::string fetchError;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, &fetchError, nullptr);
    CHECK(fetchError.empty());
    REQUIRE(tickets.size() == 1);
    CHECK(tickets[0].fieldValues.at("assignee") == "alice, bob");

    // Both halves of the search, issues and pull requests, ask for as many as GitHub allows on an issue.
    REQUIRE_FALSE(capture.Snapshot().empty());
    const std::string query = nlohmann::json::parse(capture.Snapshot()[0])["query"].get<std::string>();
    const std::string ten = "assignees(first: 10)";
    const std::size_t issueHalf = query.find(ten);
    REQUIRE(issueHalf != std::string::npos);
    CHECK(query.find(ten, issueHalf + ten.size()) != std::string::npos);
}

TEST_CASE("GitHub search — two-page GraphQL pagination, cursor threading, wire shape") {
    JiraCatalogHttpFixture fx;
    HttpRequestCapture capture;
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            const nlohmann::json body = nlohmann::json::parse(req.body, nullptr, false);
            const nlohmann::json after =
                body.is_object() ? body["variables"].value("after", nlohmann::json()) : nlohmann::json();
            if (after.is_string() && after.get<std::string>() == "c2") {
                return SearchPage(nlohmann::json::array({IssueNode(3, "third")}), false, "");
            }
            return SearchPage(nlohmann::json::array({IssueNode(1, "first"), IssueNode(2, "second")}), true, "c2");
        },
        "POST");

    bool fullSync = false;
    std::string fetchError;
    std::string warning;
    std::vector<std::pair<size_t, bool>> emissions;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, &fetchError, &warning,
                              [&emissions](const std::vector<CachedTicket>& page, bool isLast) {
                                  emissions.push_back({page.size(), isLast});
                              });

    CHECK(fetchError.empty());
    CHECK(warning.empty());
    CHECK(fullSync);
    REQUIRE(tickets.size() == 3);
    CHECK(tickets[0].id == "o/r#1");
    CHECK(tickets[2].id == "o/r#3");
    REQUIRE(emissions.size() == 2);
    CHECK(emissions[0] == std::pair<size_t, bool>{2, false});
    CHECK(emissions[1] == std::pair<size_t, bool>{1, true});
    CHECK(fx.RequestCount(kGraphQlPath) == 2);

    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 2);
    const nlohmann::json first = nlohmann::json::parse(bodies[0]);
    CHECK(first["variables"]["after"].is_null());
    CHECK(first["variables"]["first"].get<int>() == 100);
    CHECK(first["variables"]["q"].get<std::string>().find("repo:o/r") != std::string::npos);
    const nlohmann::json second = nlohmann::json::parse(bodies[1]);
    CHECK(second["variables"]["after"].get<std::string>() == "c2");
}

TEST_CASE("GitHub search — a state: view probes with the qualifier and no warning (#3022)") {
    JiraCatalogHttpFixture fx;
    HttpRequestCapture capture;
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            return SearchPage(nlohmann::json::array(), false, "");
        },
        "POST");

    bool fullSync = false;
    std::string fetchError;
    std::string warning;
    FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "is:issue state:open", &fullSync, &fetchError, &warning,
                          nullptr, nullptr, "updated:>=2026-01-01T00:00:00Z");

    CHECK(fetchError.empty());
    // FetchIssuesChangedSince rejects a warned fetch.
    CHECK(warning.empty());
    CHECK(fullSync);
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 1);
    CHECK(nlohmann::json::parse(bodies[0])["variables"]["q"].get<std::string>() ==
          "repo:o/r is:issue is:open updated:>=2026-01-01T00:00:00Z");
}

TEST_CASE("GitHub search — fatal page classification still emits exactly one terminal page") {
    JiraCatalogHttpFixture fx;
    std::string fetchError;
    bool fullSync = true;
    std::vector<std::pair<size_t, bool>> emissions;
    const auto onPage = [&emissions](const std::vector<CachedTicket>& page, bool isLast) {
        emissions.push_back({page.size(), isLast});
    };

    SUBCASE("GraphQL errors[] on HTTP 200 is fatal with the joined message") {
        fx.ScriptJson(kGraphQlPath, nlohmann::json{{"errors", {{{"message", "Bad cursor"}}}}}, "POST");
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, &fetchError, nullptr, onPage);
        CHECK(fetchError == "GitHub GraphQL error: Bad cursor");
    }
    SUBCASE("non-200 extracts the GitHub message field") {
        fx.ScriptRaw(kGraphQlPath, 401, R"({"message":"Bad credentials"})", "application/json", "POST");
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, &fetchError, nullptr, onPage);
        CHECK(fetchError == "GitHub fetch error (HTTP 401): Bad credentials");
    }
    SUBCASE("invalid JSON is fatal") {
        fx.ScriptRaw(kGraphQlPath, 200, "{\"data\": {truncated", "application/json", "POST");
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, &fetchError, nullptr, onPage);
        CHECK(fetchError == "GitHub returned invalid JSON");
    }
    SUBCASE("missing data.search is fatal") {
        fx.ScriptJson(kGraphQlPath, nlohmann::json{{"data", nlohmann::json::object()}}, "POST");
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, &fetchError, nullptr, onPage);
        CHECK(fetchError == "GitHub GraphQL response missing data.search");
    }

    CHECK_FALSE(fullSync);
    CHECK_FALSE(fetchError.empty());
    // The single-terminal-emit contract: a fatal first page still closes the stream.
    REQUIRE(emissions.size() == 1);
    CHECK(emissions[0] == std::pair<size_t, bool>{0, true});
}

TEST_CASE("GitHub search — endCursor missing while hasNextPage=true stops early with a warning") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath, SearchPage(nlohmann::json::array({IssueNode(1, "only")}), true, ""), "POST");

    bool fullSync = true;
    std::string warning;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, nullptr, &warning);

    CHECK(tickets.size() == 1);
    CHECK_FALSE(fullSync); // never reached a short page
    CHECK(warning.find("endCursor missing") != std::string::npos);
    CHECK(fx.RequestCount(kGraphQlPath) == 1);
}

TEST_CASE("GitHub search — results past GitHub's 1000-result window are reported, not dropped (#3315)") {
    JiraCatalogHttpFixture fx;
    int issueCount = 0;
    bool complete = false;
    SUBCASE("more rows match than were served") { issueCount = 3; }
    SUBCASE("every match was served") {
        issueCount = 2;
        complete = true;
    }
    fx.ScriptJson(
        kGraphQlPath,
        SearchPage(nlohmann::json::array({IssueNode(1, "first"), IssueNode(2, "second")}), false, "", issueCount),
        "POST");

    bool fullSync = !complete;
    std::string fetchError;
    std::string warning;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, &fetchError, &warning);

    CHECK(tickets.size() == 2);
    CHECK(fetchError.empty());
    CHECK(fullSync == complete); // a complete walk prunes the cached rows it did not see
    CHECK(warning.empty() == complete);
}

TEST_CASE("GitHub search — a view without pull requests does not spend the result window on them (#3315)") {
    const auto queryFor = [](const std::string& jql) {
        JiraCatalogHttpFixture fx;
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kGraphQlPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return SearchPage(nlohmann::json::array(), false, "");
            },
            "POST");
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", jql, nullptr, nullptr, nullptr);
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        return nlohmann::json::parse(bodies[0])["variables"]["q"].get<std::string>();
    };
    CHECK(queryFor("is:open") == "repo:o/r is:open is:issue");
    CHECK(queryFor("is:issue is:open") == "repo:o/r is:issue is:open");
    CHECK(queryFor("is:pr is:open") == "repo:o/r is:pr is:open");
}

TEST_CASE("GitHub search — page cap (10) bounds an always-hasNextPage server with a warning") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath, SearchPage(nlohmann::json::array({IssueNode(1, "loop")}), true, "same"), "POST");

    bool fullSync = true;
    std::string warning;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, nullptr, &warning);

    CHECK(tickets.size() == 10); // one node per page, capped
    CHECK_FALSE(fullSync);
    CHECK(warning.find("page cap (10)") != std::string::npos);
    CHECK(fx.RequestCount(kGraphQlPath) == 10);
}

TEST_CASE("GitHub search — `key =` clause narrows streamed pages and the aggregate") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath,
                  SearchPage(nlohmann::json::array({IssueNode(1, "first"), IssueNode(2, "second")}), false, ""),
                  "POST");

    std::vector<std::pair<size_t, bool>> emissions;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "key = \"o/r#2\"", nullptr, nullptr, nullptr,
                              [&emissions](const std::vector<CachedTicket>& page, bool isLast) {
                                  emissions.push_back({page.size(), isLast});
                              });

    REQUIRE(tickets.size() == 1);
    CHECK(tickets[0].id == "o/r#2");
    REQUIRE(emissions.size() == 1);
    CHECK(emissions[0] == std::pair<size_t, bool>{1, true}); // page narrowed before emission
}

TEST_CASE("GitHub search — commits-only view uses the REST commit source, not GraphQL") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kCommitsPath,
                  nlohmann::json::array({{{"sha", "abc1234def"}, {"commit", {{"message", "fix: things"}}}},
                                         {{"sha", "9876543210"}, {"commit", {{"message", "feat: stuff"}}}}}));

    bool fullSync = false;
    std::string fetchError;
    std::string warning;
    std::vector<std::pair<size_t, bool>> emissions;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "type = commit", &fullSync, &fetchError, &warning,
                              [&emissions](const std::vector<CachedTicket>& page, bool isLast) {
                                  emissions.push_back({page.size(), isLast});
                              });

    CHECK(fetchError.empty());
    CHECK(warning.empty());
    CHECK(fullSync);
    REQUIRE(tickets.size() == 2);
    CHECK(tickets[0].id == "o/r@abc1234def");
    CHECK(fx.RequestCount(kGraphQlPath) == 0);
    CHECK(fx.RequestCount(kCommitsPath) == 1);
    REQUIRE(emissions.size() == 1);
    CHECK(emissions[0] == std::pair<size_t, bool>{2, true});
}

TEST_CASE("GitHub search — a failed commits-only fetch is a fetch error, not an empty success (#3310)") {
    std::string fetchError;
    std::string warning;
    TrackerError structured;
    bool fullSync = true;
    std::vector<std::pair<size_t, bool>> emissions;
    const auto fetch = [&](const std::string& baseUrl) {
        return FetchIssuesViaRestApi(
            baseUrl, "pat", "o", "r", "type = commit", &fullSync, &fetchError, &warning,
            [&emissions](const std::vector<CachedTicket>& page, bool isLast) {
                emissions.push_back({page.size(), isLast});
            },
            &structured);
    };

    SUBCASE("server unreachable") {
        // Bind and drop a fixture, so the port is one nobody listens on.
        std::string deadUrl;
        {
            JiraCatalogHttpFixture gone;
            deadUrl = Loopback(gone);
        }
        CHECK(fetch(deadUrl).empty());
        CHECK(structured.Kind == TrackerErrorKind::Transport);
        CHECK(structured.IsRetryable());
    }
    SUBCASE("expired token") {
        JiraCatalogHttpFixture fx;
        fx.ScriptRaw(kCommitsPath, 401, R"({"message":"Bad credentials"})", "application/json");
        CHECK(fetch(Loopback(fx)).empty());
        CHECK(structured.Kind == TrackerErrorKind::Auth);
        CHECK(fetchError == "GitHub commit fetch failed (HTTP 401): Bad credentials");
    }
    SUBCASE("invalid JSON") {
        JiraCatalogHttpFixture fx;
        fx.ScriptRaw(kCommitsPath, 200, "[{truncated", "application/json");
        CHECK(fetch(Loopback(fx)).empty());
        CHECK(structured.Kind == TrackerErrorKind::Parse);
    }

    CHECK_FALSE(fetchError.empty());
    CHECK(warning.empty());
    CHECK_FALSE(fullSync);
    REQUIRE(emissions.size() == 1);
    CHECK(emissions[0] == std::pair<size_t, bool>{0, true});
}

TEST_CASE("GitHub search — a commits-only view of a repository without commits is not a failure") {
    JiraCatalogHttpFixture fx;
    fx.ScriptRaw(kCommitsPath, 409, R"({"message":"Git Repository is empty."})", "application/json");

    bool fullSync = true;
    std::string fetchError;
    std::string warning;
    CHECK(FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "type = commit", &fullSync, &fetchError, &warning)
              .empty());
    CHECK(fetchError.empty());
    CHECK(warning.find("Git Repository is empty.") != std::string::npos);
    CHECK_FALSE(fullSync);
}

TEST_CASE("GitHub search — commit-fetch failure is a soft warning; issue rows survive") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath, SearchPage(nlohmann::json::array({IssueNode(1, "issue")}), false, ""), "POST");
    fx.ScriptRaw(kCommitsPath, 404, R"({"message":"Not Found"})", "application/json");

    bool fullSync = true;
    std::string fetchError;
    std::string warning;
    std::vector<std::pair<size_t, bool>> emissions;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "type = all", &fullSync, &fetchError, &warning,
                              [&emissions](const std::vector<CachedTicket>& page, bool isLast) {
                                  emissions.push_back({page.size(), isLast});
                              });

    CHECK(fetchError.empty()); // commit failure is non-fatal by design
    CHECK(warning.find("cached commit rows preserved") != std::string::npos);
    CHECK_FALSE(fullSync); // but never claim a full sync (would prune cached commit rows)
    REQUIRE(tickets.size() == 1);
    CHECK(tickets[0].id == "o/r#1");
    // Issue page emitted non-terminal (commits owned isLast), commit source closed the stream.
    REQUIRE(emissions.size() == 2);
    CHECK(emissions[0] == std::pair<size_t, bool>{1, false});
    CHECK(emissions[1] == std::pair<size_t, bool>{0, true});
}

TEST_CASE("GitHub key fetch — a missing or malformed key does not cost the caller the others (#2961)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptRaw("/repos/o/r/issues/9", 404, R"({"message":"Not Found"})", "application/json");
    fx.ScriptRaw("/repos/o/r/issues/8", 410, R"({"message":"This issue was deleted"})", "application/json");
    fx.ScriptJson("/repos/o/r/issues/7", nlohmann::json{{"number", 7}, {"title", "seventh"}, {"state", "open"}});
    const auto r = FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {"o/r#9", "not-a-key", "o/r#8", "o/r#7"});
    REQUIRE(r.has_value());
    REQUIRE(r.value().size() == 1);
    CHECK(r.value()[0].id == "o/r#7");

    // A failure that is not about one key still stops the read.
    fx.ScriptRaw("/repos/o/r/issues/9", 403, "{}", "application/json");
    const auto refused = FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {"o/r#9", "o/r#7"});
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().Kind == TrackerErrorKind::Auth);
    // Names that would move the request to another path are no key.
    CHECK_FALSE(FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {"../..#7"}).has_value());
}

TEST_CASE("GitHub search — a cancel stops the page walk (#2919)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(
        kGraphQlPath,
        [](const httplib::Request&) { return SearchPage(nlohmann::json::array({IssueNode(1, "one")}), true, "c2"); },
        "POST");
    bool cancelled = false;
    bool fullSync = true;
    int terminalPages = 0;
    std::string fetchError;
    FetchIssuesViaRestApi(
        Loopback(fx), "pat", "o", "r", "type:all", &fullSync, &fetchError, nullptr,
        [&](const std::vector<CachedTicket>&, bool isLast) {
            cancelled = true; // after the first page
            terminalPages += isLast ? 1 : 0;
        },
        nullptr, std::string(), [&cancelled]() { return cancelled; });
    CHECK(fx.RequestCount(kGraphQlPath) == 1);
    CHECK(fx.RequestCount(kCommitsPath) == 0);
    CHECK_FALSE(fullSync);
    CHECK(fetchError.empty());
    CHECK(terminalPages == 1);
}

TEST_CASE("GitHub search — a page cut off inside its body is asked for again and is a connection error (#2929)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptCutOff(kGraphQlPath, 200, R"({"data": {"search")", "POST");
    bool fullSync = true;
    std::string fetchError;
    TrackerError error;
    const std::vector<CachedTicket> tickets =
        FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, &fetchError, nullptr, nullptr, &error,
                              std::string(), []() { return false; });
    CHECK(tickets.empty());
    CHECK_FALSE(fullSync);
    CHECK_FALSE(fetchError.empty());
    CHECK(error.Kind == TrackerErrorKind::Transport);
    CHECK(fx.RequestCount(kGraphQlPath) == TrackerHttpDefaultMaxAttempts());
}

TEST_CASE("GitHub search — a cut-off page is asked for again before it counts as unreadable (#2929)") {
    JiraCatalogHttpFixture fx;
    bool secondPageReadable = true;
    fx.ScriptHandler(
        kGraphQlPath,
        [&secondPageReadable](const httplib::Request& req) -> nlohmann::json {
            const nlohmann::json body = nlohmann::json::parse(req.body, nullptr, false);
            if (!body["variables"].contains("after") || !body["variables"]["after"].is_string()) {
                return SearchPage(nlohmann::json::array({IssueNode(1, "first")}), true, "c2");
            }
            if (!secondPageReadable) {
                return nlohmann::json{{"data", {{"search", {{"issueCount", 2}}}}}}; // complete, but without a list
            }
            return SearchPage(nlohmann::json::array({IssueNode(2, "second")}), false, "");
        },
        "POST");
    int cutOffTimes = 1;
    // The connection breaks inside the second page.
    const auto breakAfterFirstPage = [&fx, &cutOffTimes](const std::vector<CachedTicket>&, bool isLast) {
        if (!isLast) {
            fx.ScriptCutOff(kGraphQlPath, 200, R"({"data": {"search")", "POST", cutOffTimes);
        }
    };
    bool fullSync = false;
    std::string fetchError;
    TrackerError error;
    const auto search = [&] {
        return FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", &fullSync, &fetchError, nullptr,
                                     breakAfterFirstPage, &error, std::string(), []() { return false; });
    };
    SUBCASE("the next answer is whole: a full sync") {
        CHECK(search().size() == 2);
        CHECK(fullSync);
        CHECK(fetchError.empty());
        CHECK(fx.RequestCount(kGraphQlPath) == 3);
    }
    SUBCASE("the next answer is whole but unreadable: a Parse error, not asked for again") {
        secondPageReadable = false;
        fullSync = true;
        search();
        CHECK_FALSE(fullSync);
        CHECK_FALSE(fetchError.empty());
        CHECK(error.Kind == TrackerErrorKind::Parse);
        CHECK(error.KeepsCachedData());
        CHECK(fx.RequestCount(kGraphQlPath) == 3);
    }
    SUBCASE("it stays cut off: a connection error") {
        cutOffTimes = 0;
        fullSync = true;
        search();
        CHECK_FALSE(fullSync);
        CHECK_FALSE(fetchError.empty());
        CHECK(error.Kind == TrackerErrorKind::Transport);
        CHECK(error.KeepsCachedData());
        CHECK(fx.RequestCount(kGraphQlPath) == 1 + TrackerHttpDefaultMaxAttempts());
    }
}

TEST_CASE("GitHub commits — a list cut off inside its body is asked for again and is a connection error (#2929)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptCutOff(kCommitsPath, 200, "[{");
    bool fullSync = true;
    std::string fetchError;
    TrackerError error;
    const std::vector<CachedTicket> tickets = FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "type:commit",
                                                                    &fullSync, &fetchError, nullptr, nullptr, &error);
    CHECK(tickets.empty());
    CHECK_FALSE(fullSync);
    CHECK_FALSE(fetchError.empty());
    CHECK(error.Kind == TrackerErrorKind::Transport);
    CHECK(fx.RequestCount(kCommitsPath) == TrackerHttpDefaultMaxAttempts());
}

TEST_CASE("GitHub commits — a cancel during the request is not reported as a failure (#2919)") {
    JiraCatalogHttpFixture fx;
    std::atomic<bool> cancelled{false};
    // A 500 is asked for again unless the request itself knows that it was cancelled.
    fx.ScriptHandler(kCommitsPath, [&cancelled](const httplib::Request&) -> nlohmann::json {
        cancelled = true;
        throw std::runtime_error("no answer");
    });
    bool fullSync = true;
    std::string fetchError;
    std::string warning;
    int terminalPages = 0;
    FetchIssuesViaRestApi(
        Loopback(fx), "pat", "o", "r", "type:commit", &fullSync, &fetchError, &warning,
        [&terminalPages](const std::vector<CachedTicket>&, bool isLast) { terminalPages += isLast ? 1 : 0; }, nullptr,
        std::string(), [&cancelled]() { return cancelled.load(); });
    CHECK(fx.RequestCount(kCommitsPath) == 1);
    CHECK_FALSE(fullSync);
    CHECK(fetchError.empty());
    CHECK(warning.empty());
    CHECK(terminalPages == 1);
}

TEST_CASE("GitHub search — an empty change probe logs no warning about its is: qualifier (#3025)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath, SearchPage(nlohmann::json::array(), false, ""), "POST");
    std::string changedSince;
    bool warns = true;
    SUBCASE("a whole view that maps no row") {}
    SUBCASE("a change probe") {
        changedSince = "updated:>=2026-01-01T00:00:00Z";
        warns = false;
    }
    Logger::Instance().Clear();
    FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "is:pr", nullptr, nullptr, nullptr, nullptr, nullptr,
                          changedSince);
    REQUIRE(fx.RequestCount(kGraphQlPath) == 1);
    const std::vector<LogEntry> entries = Logger::Instance().GetEntriesSnapshot();
    const bool warned = std::any_of(entries.begin(), entries.end(), [](const LogEntry& entry) {
        return entry.message.find("0 rows for an is:-qualified query") != std::string::npos;
    });
    CHECK(warned == warns);
}

TEST_CASE("GitHub key fetch — a moved issue stops the read") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/repos/o/r/issues/7", nlohmann::json{{"number", 7}, {"title", "seventh"}, {"state", "open"}});
    for (const int status : {301, 307, 308}) {
        CAPTURE(status);
        fx.ScriptRaw("/repos/o/r/issues/8", status, R"({"message":"Moved Permanently"})", "application/json", "GET",
                     {{"Location", Loopback(fx) + "/repositories/1/issues/8"}});
        const auto r = FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {"o/r#7", "o/r#8"});
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Unknown); // not NotFound, which would count both issues as gone
        CHECK(r.error().HttpStatus == status);
        CHECK(fx.RequestCount("/repositories/1/issues/8") == 0); // a redirect is never followed
    }
}

TEST_CASE("GitHub key fetch — the repository of a row is the one the answer names") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/repos/o/r/issues/7", nlohmann::json{{"number", 7},
                                                        {"title", "seventh"},
                                                        {"state", "open"},
                                                        {"repository_url", "https://api.github.com/repos/New/Name"}});
    const auto r = FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {"o/r#7"});
    REQUIRE(r.has_value());
    REQUIRE(r.value().size() == 1);
    CHECK(r.value()[0].id == "New/Name#7");
}

TEST_CASE("GitHub key fetch — error taxonomy of the single-issue GET loop") {
    JiraCatalogHttpFixture fx;

    SUBCASE("empty key list is Ok with zero HTTP calls") {
        const auto r = FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {});
        REQUIRE(r.has_value());
        CHECK(r.value().empty());
    }
    SUBCASE("missing PAT is an Auth error") {
        const auto r = FetchIssuesForKeysViaRestApi(Loopback(fx), "", {"o/r#1"});
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("malformed key is InvalidRequest naming the key") {
        const auto r = FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {"not-a-key"});
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(r.error().Detail.find("not-a-key") != std::string::npos);
    }
    SUBCASE("404 maps to NotFound with the GitHub message and the key in the detail") {
        fx.ScriptRaw("/repos/o/r/issues/9", 404, R"({"message":"Not Found"})", "application/json");
        const auto r = FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {"o/r#9"});
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::NotFound);
        CHECK(r.error().Detail.find("o/r#9") != std::string::npos);
        CHECK(r.error().Detail.find("Not Found") != std::string::npos);
    }
    SUBCASE("invalid JSON on 200 is a Parse error") {
        fx.ScriptRaw("/repos/o/r/issues/3", 200, "{truncated", "application/json");
        const auto r = FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {"o/r#3"});
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Parse);
    }
    SUBCASE("good key maps the REST issue to a ticket") {
        fx.ScriptJson("/repos/o/r/issues/7", nlohmann::json{{"number", 7}, {"title", "seventh"}, {"state", "open"}});
        const auto r = FetchIssuesForKeysViaRestApi(Loopback(fx), "pat", {"o/r#7"});
        REQUIRE(r.has_value());
        REQUIRE(r.value().size() == 1);
        CHECK(r.value()[0].id == "o/r#7");
        CHECK(fx.RequestCount("/repos/o/r/issues/7") == 1);
    }
}

TEST_CASE("GitHub search — a failed page keeps the kind that decides whether the pane asks again (#3008)") {
    JiraCatalogHttpFixture fx;
    TrackerErrorKind expected = TrackerErrorKind::RateLimited;
    const auto graphQlError = [&fx](const char* type) {
        const nlohmann::json error = {{"type", type}, {"message", "refused"}};
        fx.ScriptJson(kGraphQlPath, nlohmann::json{{"errors", nlohmann::json::array({error})}}, "POST");
    };
    SUBCASE("a secondary limit: 403 with Retry-After") {
        fx.ScriptRaw(kGraphQlPath, 403, "{}", "application/json", "POST", {{"Retry-After", "60"}});
    }
    SUBCASE("a refused token: 403 without it") {
        fx.ScriptRaw(kGraphQlPath, 403, "{}", "application/json", "POST");
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("the GraphQL limit, answered with HTTP 200") { graphQlError("RATE_LIMITED"); }
    SUBCASE("the GraphQL limit, in its other spelling") { graphQlError("RATE_LIMIT"); }
    SUBCASE("a token without the scope, answered with HTTP 200") {
        graphQlError("INSUFFICIENT_SCOPES");
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("a throttle beside another error wins: the query must be sent again") {
        const nlohmann::json errors = {{{"type", "FORBIDDEN"}, {"message", "a"}},
                                       {{"type", "RATE_LIMITED"}, {"message", "b"}}};
        fx.ScriptJson(kGraphQlPath, nlohmann::json{{"errors", errors}}, "POST");
    }
    SUBCASE("no access, answered with HTTP 200") {
        graphQlError("FORBIDDEN");
        expected = TrackerErrorKind::Auth;
    }
    SUBCASE("a repository that is not there, answered with HTTP 200") {
        graphQlError("NOT_FOUND");
        expected = TrackerErrorKind::NotFound;
    }
    SUBCASE("a type this code does not know") {
        graphQlError("SOMETHING_ELSE");
        expected = TrackerErrorKind::Parse;
    }
    std::string fetchError;
    TrackerError structured;
    FetchIssuesViaRestApi(Loopback(fx), "pat", "o", "r", "", nullptr, &fetchError, nullptr, nullptr, &structured);
    CHECK_FALSE(fetchError.empty());
    CHECK(structured.Kind == expected);
}
