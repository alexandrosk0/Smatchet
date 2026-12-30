// TEST_COVERAGE_GAP_MAP.md Tier 2 (coverage-gap-tier2-backend-shell-fixtures.md Slice 1) —
// fixture coverage for the security-flagged `LinearIssueSearch.cpp` GraphQL shell. The
// free functions `smatchet::linear::FetchIssuesViaGraphQl` / `FetchIssuesForKeysViaGraphQl`
// are driven at an in-process httplib loopback over real cpr HTTP, pinning what the pure
// helper suites (LinearClientHelpers / LinearIssueMappingPure / LinearQueryFromJql) cannot
// see: cursor pagination + the page cap, the onPage/isLast streaming protocol (including
// the terminal-emit guarantee on failure), 200-with-`errors[]` fatal classification, the
// request-body wire shape that actually reaches the server, and the key-fetch
// or-disjunction with its `first` clamp. Characterization tests — they pin CURRENT
// behaviour of the shipped shell.

#include "HttpRequestCapture.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "LinearIssueSearch.h"
#include "ScopedLimits.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

const std::string kGraphQlPath = "/graphql";

// One minimal issue node the pure mapper accepts.
nlohmann::json IssueNode(int number, const std::string& title) {
    return nlohmann::json{{"id", std::string("uuid-") + std::to_string(number)},
                          {"identifier", std::string("LIN-") + std::to_string(number)},
                          {"number", number},
                          {"title", title},
                          {"state", {{"id", "s1"}, {"name", "Todo"}, {"type", "unstarted"}}},
                          {"team", {{"id", "t1"}, {"key", "LIN"}, {"name", "Linear Team"}}}};
}

nlohmann::json IssuesPage(const nlohmann::json& nodes, bool hasNext, const std::string& endCursor) {
    return nlohmann::json{
        {"data", {{"issues", {{"nodes", nodes}, {"pageInfo", {{"hasNextPage", hasNext}, {"endCursor", endCursor}}}}}}}};
}

std::string LoopbackUrl(const JiraCatalogHttpFixture& fx) {
    return "http://127.0.0.1:" + std::to_string(fx.Port()) + kGraphQlPath;
}

} // namespace

TEST_CASE("Linear fetch — two-page pagination, onPage/isLast protocol, cursor threading") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::HttpRequestCapture capture;
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            const nlohmann::json body = nlohmann::json::parse(req.body, nullptr, false);
            const nlohmann::json after =
                body.is_object() ? body["variables"].value("after", nlohmann::json()) : nlohmann::json();
            if (after.is_string() && after.get<std::string>() == "cursor-2") {
                return IssuesPage(nlohmann::json::array({IssueNode(3, "third")}), false, "");
            }
            return IssuesPage(nlohmann::json::array({IssueNode(1, "first"), IssueNode(2, "second")}), true, "cursor-2");
        },
        "POST");

    bool fullSync = false;
    std::string fetchError;
    std::string warning;
    std::vector<std::pair<size_t, bool>> emissions; // (page size, isLast) per onPage call
    const std::vector<CachedTicket> tickets = smatchet::linear::FetchIssuesViaGraphQl(
        LoopbackUrl(fx), "api-key", "t1", "LIN", "", &fullSync, &fetchError, &warning,
        [&emissions](const std::vector<CachedTicket>& page, bool isLast) {
            emissions.push_back({page.size(), isLast});
        });

    CHECK(fetchError.empty());
    CHECK(warning.empty());
    CHECK(fullSync);
    REQUIRE(tickets.size() == 3);
    CHECK(tickets[0].id == "LIN-1");
    CHECK(tickets[2].id == "LIN-3");
    REQUIRE(emissions.size() == 2);
    CHECK(emissions[0] == std::pair<size_t, bool>{2, false});
    CHECK(emissions[1] == std::pair<size_t, bool>{1, true});
    CHECK(fx.RequestCount(kGraphQlPath) == 2);

    // Wire shape: page 1 sends after=null + the team-key scope; page 2 threads the cursor.
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 2);
    const nlohmann::json first = nlohmann::json::parse(bodies[0]);
    CHECK(first["variables"]["after"].is_null());
    CHECK(first["variables"]["first"].get<int>() == 50);
    CHECK(first["variables"]["filter"]["team"]["key"]["eq"].get<std::string>() == "LIN");
    const nlohmann::json second = nlohmann::json::parse(bodies[1]);
    CHECK(second["variables"]["after"].get<std::string>() == "cursor-2");
}

TEST_CASE("Linear fetch — fatal page classification still emits the terminal page") {
    JiraCatalogHttpFixture fx;
    std::string fetchError;
    std::vector<std::pair<size_t, bool>> emissions;
    const auto onPage = [&emissions](const std::vector<CachedTicket>& page, bool isLast) {
        emissions.push_back({page.size(), isLast});
    };

    SUBCASE("GraphQL errors[] on HTTP 200 is a failure with the joined message") {
        fx.ScriptJson(kGraphQlPath, nlohmann::json{{"errors", {{{"message", "Rate limit exceeded"}}}}}, "POST");
        smatchet::linear::FetchIssuesViaGraphQl(LoopbackUrl(fx), "k", "", "", "", nullptr, &fetchError, nullptr,
                                                onPage);
        CHECK(fetchError == "Rate limit exceeded");
    }
    SUBCASE("non-200 without errors[] falls back to the HTTP status message") {
        fx.ScriptRaw(kGraphQlPath, 400, "{}", "application/json", "POST");
        smatchet::linear::FetchIssuesViaGraphQl(LoopbackUrl(fx), "k", "", "", "", nullptr, &fetchError, nullptr,
                                                onPage);
        CHECK(fetchError == "HTTP 400");
    }
    SUBCASE("invalid JSON is rejected") {
        fx.ScriptRaw(kGraphQlPath, 200, "{\"data\": {truncated", "application/json", "POST");
        smatchet::linear::FetchIssuesViaGraphQl(LoopbackUrl(fx), "k", "", "", "", nullptr, &fetchError, nullptr,
                                                onPage);
        CHECK(fetchError == "Linear returned invalid JSON");
    }
    SUBCASE("missing data.issues is rejected") {
        fx.ScriptJson(kGraphQlPath, nlohmann::json{{"data", nlohmann::json::object()}}, "POST");
        smatchet::linear::FetchIssuesViaGraphQl(LoopbackUrl(fx), "k", "", "", "", nullptr, &fetchError, nullptr,
                                                onPage);
        CHECK(fetchError == "Linear GraphQL response missing data.issues");
    }

    // The streaming contract: consumers always see exactly one terminal (isLast) page,
    // even when page 1 fails outright.
    REQUIRE(emissions.size() == 1);
    CHECK(emissions[0] == std::pair<size_t, bool>{0, true});
    CHECK_FALSE(fetchError.empty());
}

TEST_CASE("Linear fetch — an answer without a list of issues is an error, not an empty view") {
    JiraCatalogHttpFixture fx;
    nlohmann::json page = IssuesPage(nlohmann::json::array(), false, "");
    page["data"]["issues"].erase("nodes");
    fx.ScriptJson(kGraphQlPath, page, "POST");
    bool fullSync = true;
    std::string fetchError;
    const auto tickets = smatchet::linear::FetchIssuesViaGraphQl(LoopbackUrl(fx), "k", "t1", "LIN", "", &fullSync,
                                                                 &fetchError, nullptr, nullptr);
    CHECK(tickets.empty());
    CHECK_FALSE(fullSync);
    CHECK_FALSE(fetchError.empty());
}

TEST_CASE("Linear fetch — an answer that does not say whether more follows is an error") {
    nlohmann::json page = IssuesPage(nlohmann::json::array({IssueNode(1, "first")}), true, "c2");
    nlohmann::json& issues = page["data"]["issues"];
    SUBCASE("no page info") { issues.erase("pageInfo"); }
    SUBCASE("page info is null") { issues["pageInfo"] = nullptr; }
    SUBCASE("no flag") { issues["pageInfo"].erase("hasNextPage"); }
    SUBCASE("the flag is text") { issues["pageInfo"]["hasNextPage"] = "true"; }
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath, page, "POST");
    bool fullSync = true;
    std::string fetchError;
    const auto tickets = smatchet::linear::FetchIssuesViaGraphQl(LoopbackUrl(fx), "k", "t1", "LIN", "", &fullSync,
                                                                 &fetchError, nullptr, nullptr);
    CHECK(tickets.empty());
    CHECK_FALSE(fullSync);
    CHECK_FALSE(fetchError.empty());
}

TEST_CASE("Linear fetch — a row that is no issue makes the view incomplete") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath,
                  IssuesPage(nlohmann::json::array({IssueNode(1, "first"), nullptr, {{"title", "no key"}}}), false, ""),
                  "POST");
    bool fullSync = true;
    std::string warning;
    const auto tickets = smatchet::linear::FetchIssuesViaGraphQl(LoopbackUrl(fx), "k", "t1", "LIN", "", &fullSync,
                                                                 nullptr, &warning, nullptr);
    REQUIRE(tickets.size() == 1);
    CHECK(tickets[0].id == "LIN-1");
    CHECK_FALSE(fullSync);
    CHECK_FALSE(warning.empty());
}

TEST_CASE("Linear fetch — endCursor missing while hasNextPage=true stops early with a warning") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath,
                  IssuesPage(nlohmann::json::array({IssueNode(1, "only")}), /*hasNext*/ true, /*endCursor*/ ""),
                  "POST");

    bool fullSync = true;
    std::string warning;
    const std::vector<CachedTicket> tickets = smatchet::linear::FetchIssuesViaGraphQl(
        LoopbackUrl(fx), "k", "", "", "", &fullSync, nullptr, &warning, nullptr);

    CHECK(tickets.size() == 1);
    CHECK_FALSE(fullSync); // never reached a short page
    CHECK(warning.find("endCursor missing") != std::string::npos);
    CHECK(fx.RequestCount(kGraphQlPath) == 1); // no second request without a cursor
}

TEST_CASE("Linear fetch — page cap (20) bounds an always-hasNextPage server with a warning") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson(kGraphQlPath, IssuesPage(nlohmann::json::array({IssueNode(1, "loop")}), true, "same-cursor"), "POST");

    bool fullSync = true;
    std::string warning;
    const std::vector<CachedTicket> tickets = smatchet::linear::FetchIssuesViaGraphQl(
        LoopbackUrl(fx), "k", "", "", "", &fullSync, nullptr, &warning, nullptr);

    CHECK(tickets.size() == 20); // one node per page, capped
    CHECK_FALSE(fullSync);
    CHECK(warning.find("page cap (20)") != std::string::npos);
    CHECK(fx.RequestCount(kGraphQlPath) == 20);
}

TEST_CASE("Linear key fetch — invalid key is an InvalidRequest error with zero HTTP calls") {
    JiraCatalogHttpFixture fx;
    const auto result = smatchet::linear::FetchIssuesForKeysViaGraphQl({LoopbackUrl(fx), "k"}, {"LIN-1", "not-a-key"});

    REQUIRE_FALSE(result.has_value());
    CHECK(result.error().Kind == TrackerErrorKind::InvalidRequest);
    CHECK(result.error().Detail.find("not-a-key") != std::string::npos);
    CHECK(fx.RequestCount(kGraphQlPath) == 0);
}

TEST_CASE("Linear key fetch — or-disjunction wire shape and result mapping") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::HttpRequestCapture capture;
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            nlohmann::json ninth = IssueNode(9, "ninth");
            ninth["identifier"] = "ABC-9";
            return IssuesPage(nlohmann::json::array({IssueNode(7, "seventh"), ninth}), false, "");
        },
        "POST");

    const auto result = smatchet::linear::FetchIssuesForKeysViaGraphQl({LoopbackUrl(fx), "k"}, {"LIN-7", "ABC-9"});

    REQUIRE(result.has_value());
    REQUIRE(result.value().size() == 2);
    CHECK(result.value()[0].id == "LIN-7");

    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 1);
    const nlohmann::json body = nlohmann::json::parse(bodies[0]);
    const nlohmann::json& orClauses = body["variables"]["filter"]["or"];
    REQUIRE(orClauses.is_array());
    REQUIRE(orClauses.size() == 2);
    CHECK(orClauses[0]["team"]["key"]["eq"].get<std::string>() == "LIN");
    CHECK(orClauses[0]["number"]["eq"].get<int>() == 7);
    CHECK(orClauses[1]["team"]["key"]["eq"].get<std::string>() == "ABC");
    CHECK(orClauses[1]["number"]["eq"].get<int>() == 9);
    CHECK(body["variables"]["first"].get<int>() == 50);
    CHECK(body["variables"]["after"].is_null());
}

TEST_CASE("LinearClient::FetchIssuesStreamed — the class shim posts each page and fills the summary") {
    JiraCatalogHttpFixture fx;
    LinearClient client("http://bogus.invalid", "ctor-key");
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = LoopbackUrl(fx);
    cfg.LinearApiKey = "live-key";
    cfg.LinearTeamKey = "LIN";
    std::vector<size_t> batchSizes;
    const auto onBatch = [&batchSizes](std::vector<CachedTicket>&& batch) { batchSizes.push_back(batch.size()); };

    SUBCASE("two pages, two batches") {
        fx.ScriptHandler(
            kGraphQlPath,
            [](const httplib::Request& req) {
                if (req.body.find("cursor-2") != std::string::npos) {
                    return IssuesPage(nlohmann::json::array({IssueNode(3, "third")}), false, "");
                }
                return IssuesPage(nlohmann::json::array({IssueNode(1, "first"), IssueNode(2, "second")}), true,
                                  "cursor-2");
            },
            "POST");
        const TrackerIssueFetchSummary summary =
            client.FetchIssuesStreamed(onBatch, []() { return false; }, &cfg, nullptr);
        CHECK(summary.FetchError.empty());
        CHECK(summary.FullSyncCompleted);
        CHECK(summary.FetchedCount == 3);
        CHECK(batchSizes == std::vector<size_t>{2, 1});
    }
    SUBCASE("cancelled after the first page: the second is never requested (#2919)") {
        fx.ScriptJson(kGraphQlPath, IssuesPage(nlohmann::json::array({IssueNode(1, "first")}), true, "cursor-2"),
                      "POST");
        const auto cancelled = [&fx]() { return fx.RequestCount(kGraphQlPath) > 0; };
        const TrackerIssueFetchSummary summary = client.FetchIssuesStreamed(onBatch, cancelled, &cfg, nullptr);
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
        CHECK_FALSE(summary.FullSyncCompleted);
        CHECK(summary.FetchError.empty());
        CHECK(batchSizes.empty());
    }
    SUBCASE("cancelled before the first page: nothing is requested") {
        fx.ScriptJson(kGraphQlPath, IssuesPage(nlohmann::json::array(), false, ""), "POST");
        const TrackerIssueFetchSummary summary =
            client.FetchIssuesStreamed(onBatch, []() { return true; }, &cfg, nullptr);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
        CHECK_FALSE(summary.FullSyncCompleted);
    }
    SUBCASE("an unreachable Linear is a connection error, not invalid JSON (#2959)") {
        cfg.LinearBaseUrl = "http://127.0.0.1:1/graphql";
        const TrackerIssueFetchSummary summary =
            client.FetchIssuesStreamed(onBatch, []() { return false; }, &cfg, nullptr);
        CHECK(summary.Error.Kind == TrackerErrorKind::Transport);
        CHECK(summary.FetchError.find("JSON") == std::string::npos);
        CHECK_FALSE(summary.FullSyncCompleted);
    }
    SUBCASE("a spent allowance is named in errors, not in the status (#2959)") {
        fx.ScriptJson(kGraphQlPath,
                      nlohmann::json{{"errors",
                                      {{{"message", "Rate limit exceeded"},
                                        {"extensions", {{"code", "RATELIMITED"}, {"type", "ratelimited"}}}}}}},
                      "POST");
        const TrackerIssueFetchSummary summary =
            client.FetchIssuesStreamed(onBatch, []() { return false; }, &cfg, nullptr);
        CHECK(summary.Error.Kind == TrackerErrorKind::RateLimited);
        CHECK(summary.FetchError.find("Rate limit exceeded") != std::string::npos);
    }
    SUBCASE("a refused page: text and kind reach the summary") {
        fx.ScriptStatus(kGraphQlPath, 401, "POST");
        const TrackerIssueFetchSummary summary =
            client.FetchIssuesStreamed(onBatch, []() { return false; }, &cfg, nullptr);
        CHECK(batchSizes.empty());
        CHECK_FALSE(summary.FetchError.empty());
        CHECK(summary.Error.Kind == TrackerErrorKind::Auth);
    }
}

TEST_CASE("Linear fetch — an exhausted request limit is not a rejected query (#3008)") {
    JiraCatalogHttpFixture fx;
    std::string code = "RATELIMITED";
    TrackerErrorKind expected = TrackerErrorKind::RateLimited;
    SUBCASE("the limit") {}
    SUBCASE("a query Linear does not accept") {
        code = "INVALID_INPUT";
        expected = TrackerErrorKind::InvalidRequest;
    }
    const nlohmann::json error = {{"message", "refused"}, {"extensions", {{"code", code}}}};
    fx.ScriptRaw(kGraphQlPath, 400, nlohmann::json{{"errors", {error}}}.dump(), "application/json", "POST");
    std::string fetchError;
    TrackerError classified;
    smatchet::linear::FetchIssuesViaGraphQl(LoopbackUrl(fx), "k", "", "", "", nullptr, &fetchError, nullptr, nullptr,
                                            &classified);
    CHECK(fetchError == "refused");
    CHECK(classified.Kind == expected);
}

TEST_CASE("Linear fetch — repeated and either-or conditions are sent beside the team scope") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::HttpRequestCapture capture;
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            return IssuesPage(nlohmann::json::array(), false, "");
        },
        "POST");
    std::string fetchError;
    smatchet::linear::FetchIssuesViaGraphQl(LoopbackUrl(fx), "k", "t1", "LIN",
                                            "labels = bug AND labels = ui AND text ~ crash", nullptr, &fetchError,
                                            nullptr, [](const std::vector<CachedTicket>&, bool) {});
    CHECK(fetchError.empty());
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 1);
    const nlohmann::json filter = nlohmann::json::parse(bodies[0])["variables"]["filter"];
    CHECK(filter["team"]["key"]["eq"] == "LIN");
    CHECK(filter["labels"]["name"]["eq"] == "bug");
    CHECK(filter["and"][0]["labels"]["name"]["eq"] == "ui");
    CHECK(filter["or"].size() == 2);
}

TEST_CASE("Linear fetch by keys keeps the kind of a failure (#2959)") {
    JiraCatalogHttpFixture fx;
    fx.ScriptRaw(kGraphQlPath, 400,
                 R"({"errors":[{"message":"Rate limit exceeded","extensions":{"code":"RATELIMITED"}}]})",
                 "application/json", "POST");
    const auto limited = smatchet::linear::FetchIssuesForKeysViaGraphQl({LoopbackUrl(fx), "k"}, {"LIN-1"});
    REQUIRE_FALSE(limited.has_value());
    CHECK(limited.error().Kind == TrackerErrorKind::RateLimited);
    const auto offline = smatchet::linear::FetchIssuesForKeysViaGraphQl({"http://127.0.0.1:1/graphql", "k"}, {"LIN-1"});
    REQUIRE_FALSE(offline.has_value());
    CHECK(offline.error().Kind == TrackerErrorKind::Transport);
    CHECK(offline.error().RequestNotSent);
}

TEST_CASE("LinearClient: the query for one issue asks for that team and number only") {
    JiraCatalogHttpFixture fx;
    std::string sent;
    fx.ScriptHandler(
        kGraphQlPath,
        [&sent](const httplib::Request& req) {
            sent = req.body;
            return IssuesPage(nlohmann::json::array({IssueNode(42, "one")}), false, "");
        },
        "POST");
    LinearClient client("http://bogus.invalid", "ctor-key");
    TrackerConfig cfg;
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = LoopbackUrl(fx);
    cfg.LinearApiKey = "live-key";
    cfg.LinearTeamId = "team-uuid"; // the configured team does not hide an issue of another one
    cfg.JqlQuery = client.BuildIssueKeyQuery("ENG-42");
    CHECK(cfg.JqlQuery == "key = \"ENG-42\"");

    std::string fetchError;
    client.FetchIssues(nullptr, &cfg, nullptr, &fetchError, nullptr);
    CHECK(fetchError.empty());
    const nlohmann::json filter = nlohmann::json::parse(sent)["variables"]["filter"];
    CHECK(filter == nlohmann::json::parse(R"({"team":{"key":{"eq":"ENG"}},"number":{"eq":42}})"));

    CHECK(client.BuildIssueKeyQuery("o/r#7").empty());
    CHECK(client.BuildIssueKeyQuery("").empty());
    CHECK(client.BuildQueryBrowseUrl(cfg, cfg.JqlQuery).empty());
}

TEST_CASE("Linear reachability — the answer names the key's account, and the log text names nobody") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::HttpRequestCapture capture;
    TrackerConfig cfg;
    cfg.LinearApiKey = "api-key";
    cfg.LinearBaseUrl = LoopbackUrl(fx);
    LinearClient client(cfg.LinearBaseUrl, cfg.LinearApiKey);
    const nlohmann::json viewer = {{"id", "user-1"}, {"name", "Someone"}};
    const nlohmann::json errors = nlohmann::json::array({{{"message", "organization cannot be read"}}});
    nlohmann::json whole;
    whole["data"]["viewer"] = viewer;
    whole["data"]["organization"] = {{"id", "org-1"}, {"name", "Acme"}, {"urlKey", "acme"}};

    SUBCASE("viewer and workspace") {
        fx.ScriptJson(kGraphQlPath, whole, "POST");
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::AuthenticatedReachable);
        CHECK(r.Diagnostic == "HTTP 200");
        CHECK(r.Account.IsKnown());
        CHECK(r.Account.UserId == "user-1");
        CHECK(r.Account.WorkspaceId == "org-1");
        CHECK(r.Account.WorkspaceName == "Acme");
        CHECK(r.Account.WorkspaceUrlName == "acme");
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
    SUBCASE("the workspace is missing: the key works, the account is not known") {
        nlohmann::json part;
        part["data"]["viewer"] = viewer;
        part["data"]["organization"] = nullptr;
        part["errors"] = errors;
        fx.ScriptJson(kGraphQlPath, part, "POST");
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::AuthenticatedReachable);
        CHECK_FALSE(r.Account.IsKnown());
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
    SUBCASE("the whole answer is lost over the workspace: the viewer is asked for alone") {
        fx.ScriptHandler(
            kGraphQlPath,
            [&capture, viewer, errors](const httplib::Request& req) {
                capture.Push(req.body);
                nlohmann::json answer;
                if (req.body.find("organization") != std::string::npos) {
                    answer["data"] = nullptr;
                    answer["errors"] = errors;
                } else {
                    answer["data"]["viewer"] = viewer;
                }
                return answer;
            },
            "POST");
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::AuthenticatedReachable);
        CHECK_FALSE(r.Account.IsKnown());
        CHECK(fx.RequestCount(kGraphQlPath) == 2);
    }
    SUBCASE("a spent allowance is not spent further") {
        fx.ScriptRaw(kGraphQlPath, 400,
                     R"({"errors":[{"message":"Rate limit exceeded","extensions":{"code":"RATELIMITED"}}]})",
                     "application/json", "POST");
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
    SUBCASE("a key refused in the errors is asked once, and the log text holds no key") {
        fx.ScriptRaw(
            kGraphQlPath, 400,
            R"({"errors":[{"message":"No access with Bearer abc123def456","extensions":{"code":"AUTHENTICATION_ERROR"}}]})",
            "application/json", "POST");
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(r.Diagnostic.find("No access") != std::string::npos);
        CHECK(r.Diagnostic.find("abc123def456") == std::string::npos);
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
    SUBCASE("Linear is down: one request") {
        fx.ScriptStatus(kGraphQlPath, 503, "POST");
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ServiceUnavailable);
        CHECK_FALSE(r.Account.IsKnown());
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
    SUBCASE("Linear goes down between the two requests") {
        fx.ScriptHandler(
            kGraphQlPath,
            [&fx, errors](const httplib::Request&) {
                fx.ScriptRaw(kGraphQlPath, 503, "", "text/plain", "POST");
                nlohmann::json answer;
                answer["data"] = nullptr;
                answer["errors"] = errors;
                return answer;
            },
            "POST");
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ServiceUnavailable);
        CHECK_FALSE(r.Account.IsKnown());
        CHECK(fx.RequestCount(kGraphQlPath) == 2);
    }
    SUBCASE("no connection") {
        cfg.LinearBaseUrl = "http://127.0.0.1:1/graphql"; // nothing listens there
        LinearClient offline(cfg.LinearBaseUrl, cfg.LinearApiKey);
        const TrackerReachabilityProbeResult r = offline.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::TransportDown);
        CHECK_FALSE(r.Account.IsKnown());
    }
    SUBCASE("a silent Linear is given the short limit of a check, once") {
        const smatchet_tests::ScopedLimits limits([](smatchet::limits::LimitsConfig& l) {
            l.TrackerProbeOverallTimeoutMs = 500; // a sync's own limit stays far longer
        });
        fx.ScriptHandler(
            kGraphQlPath,
            [](const httplib::Request&) {
                std::this_thread::sleep_for(std::chrono::seconds(3));
                return nlohmann::json::object();
            },
            "POST");
        const auto start = std::chrono::steady_clock::now();
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(2500));
        CHECK(r.Kind == TrackerReachabilityProbeKind::TransportDown);
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
    SUBCASE("a refused key is asked once and names no account") {
        fx.ScriptStatus(kGraphQlPath, 401, "POST");
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK_FALSE(r.Account.IsKnown());
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
    SUBCASE("answers of another shape") {
        for (const char* text : {"[]", "{\"data\":[]}", "{\"data\":{\"viewer\":\"x\",\"organization\":5}}"}) {
            CAPTURE(text);
            fx.ScriptRaw(kGraphQlPath, 200, text, "application/json", "POST");
            const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
            CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
            CHECK_FALSE(r.Account.IsKnown());
        }
    }
}
