// TEST_COVERAGE_GAP_MAP.md Tier 2 (coverage-gap-tier2-backend-shell-fixtures.md Slice 1) —
// fixture coverage for the audit-flagged `PlaneIssueSearch.cpp` HTTP shell. A real
// `PlaneClient` is driven at an in-process httplib loopback over real cpr HTTP (same
// pattern as `TrackerCatalogBuild.test.cpp` for Jira), pinning the orchestration the
// pure-mapper suites cannot see: cursor pagination + the bounded-loop page cap, response
// classification (non-200 / HTML / invalid JSON / empty body / missing results array),
// project-resolve failure surfaces, the structured-query key filter, streamed-batch
// cancellation, and the `ProbeReachability` status→kind matrix. These are
// characterization tests — they pin CURRENT behaviour of the shipped shell.

#include "JiraCatalogHttpFixture.h"
#include "PlaneClient.h"
#include "PlaneIssueMappingPure.h"
#include "ScopedLimits.h"
#include "TestEnvGuard.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr const char* kProjectUuid = "11111111-aaaa-bbbb-cccc-000000000001";

// A TrackerConfig pointed at the loopback with the Plane fields populated. The
// structured query carries the project UUID so ResolvePlaneOperationProject never
// falls back to ListProjects() (which reads ConfigManager::Load()).
TrackerConfig PlaneConfig(const JiraCatalogHttpFixture& fx, const std::string& jqlQuery = std::string()) {
    TrackerConfig cfg;
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.PlaneWorkspaceSlug = "ws";
    cfg.PlaneApiKey = "fixture-key";
    cfg.JqlQuery = jqlQuery.empty() ? std::string(R"({"project_id":")") + kProjectUuid + "\"}" : jqlQuery;
    return cfg;
}

nlohmann::json ProjectsBody() {
    return nlohmann::json{{"results", {{{"id", kProjectUuid}, {"identifier", "SMT"}, {"name", "Smatchet"}}}}};
}

nlohmann::json StatesBody() { return nlohmann::json{{"results", {{{"id", "state-1"}, {"name", "Backlog"}}}}}; }

// One minimal work-item row the pure mapper accepts (visual key = SMT-<sequence_id>).
nlohmann::json WorkItem(int sequenceId, const std::string& name) {
    return nlohmann::json{{"id", "99999999-aaaa-bbbb-cccc-00000000000" + std::to_string(sequenceId)},
                          {"sequence_id", sequenceId},
                          {"name", name},
                          {"state_detail", {{"id", "state-1"}, {"name", "Backlog"}}}};
}

const std::string kProjectsPath = "/api/v1/workspaces/ws/projects/";
const std::string kStatesPath = std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid + "/states/";
const std::string kItemsPath = std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid + "/work-items/";

// Script the happy-path resolve + states routes shared by most cases.
void ScriptResolveAndStates(JiraCatalogHttpFixture& fx) {
    fx.ScriptJson(kProjectsPath, ProjectsBody());
    fx.ScriptJson(kStatesPath, StatesBody());
}

// Serves `total` work items, 100 to a page, chained by the cursors "1", "2", ...
void ScriptPagedItems(JiraCatalogHttpFixture& fx, int total) {
    fx.ScriptHandler(kItemsPath, [total](const httplib::Request& req) {
        const std::string cursor = req.get_param_value("cursor");
        const int page = cursor.empty() ? 0 : std::stoi(cursor);
        const int last = std::min(total, (page + 1) * 100);
        nlohmann::json answer = nlohmann::json::object();
        answer["results"] = nlohmann::json::array();
        for (int number = page * 100 + 1; number <= last; ++number) {
            answer["results"].push_back(WorkItem(number, "issue"));
        }
        answer["next_page_results"] = last < total;
        answer["next_cursor"] = std::to_string(page + 1);
        return answer;
    });
}

} // namespace

TEST_CASE("Plane fetch — two-page cursor pagination streams batches and completes the sync") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    fx.ScriptHandler(kItemsPath, [](const httplib::Request& req) {
        const std::string cursor = req.get_param_value("cursor");
        if (cursor.empty()) {
            return nlohmann::json{{"results", {WorkItem(1, "first"), WorkItem(2, "second")}},
                                  {"next_page_results", true},
                                  {"next_cursor", "cursor-page-2"}};
        }
        // Serve page 2 only for the advertised cursor; anything else falls out as an
        // empty page (assertions stay on the test thread — doctest is not thread-safe).
        if (cursor != "cursor-page-2") {
            return nlohmann::json{{"results", nlohmann::json::array()}, {"next_page_results", false}};
        }
        return nlohmann::json{{"results", {WorkItem(3, "third")}}, {"next_page_results", false}, {"next_cursor", ""}};
    });

    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    bool fullSync = false;
    std::string fetchError;
    std::string warning;
    const std::vector<CachedTicket> tickets = client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, &warning);

    CHECK(fetchError.empty());
    CHECK(warning.empty());
    CHECK(fullSync);
    REQUIRE(tickets.size() == 3);
    CHECK(tickets[0].id == "SMT-1");
    CHECK(tickets[1].id == "SMT-2");
    CHECK(tickets[2].id == "SMT-3");
    CHECK(fx.RequestCount(kItemsPath) == 2);
    CHECK(fx.RequestCount(kProjectsPath) == 1);
    CHECK(fx.RequestCount(kStatesPath) == 1);
}

TEST_CASE("Plane fetch — a list that was not read to its end is not a full sync") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    std::size_t rows = 0;
    bool complete = false;
    SUBCASE("a row that is not an issue") {
        fx.ScriptJson(kItemsPath,
                      nlohmann::json{{"results", {WorkItem(1, "first"), "broken"}}, {"next_page_results", false}});
        rows = 1;
    }
    SUBCASE("more pages, and no cursor to them") {
        fx.ScriptJson(kItemsPath, nlohmann::json{{"results", {WorkItem(1, "first")}}, {"next_page_results", true}});
        rows = 1;
    }
    SUBCASE("no word about more pages") {
        fx.ScriptJson(kItemsPath, nlohmann::json{{"results", {WorkItem(1, "first")}}});
        rows = 1;
    }
    SUBCASE("an empty page that says more follow") {
        fx.ScriptJson(kItemsPath, nlohmann::json{{"results", nlohmann::json::array()}, {"next_page_results", true}});
    }
    SUBCASE("an empty page before the last one is read past") {
        fx.ScriptHandler(kItemsPath, [](const httplib::Request& req) {
            return req.get_param_value("cursor").empty()
                       ? nlohmann::json{{"results", nlohmann::json::array()},
                                        {"next_page_results", true},
                                        {"next_cursor", "c2"}}
                       : nlohmann::json{{"results", {WorkItem(2, "second")}}, {"next_page_results", false}};
        });
        rows = 1;
        complete = true;
    }
    SUBCASE("an empty project") {
        fx.ScriptJson(kItemsPath, nlohmann::json{{"results", nlohmann::json::array()}, {"next_page_results", false}});
        complete = true;
    }
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    bool fullSync = !complete;
    std::string fetchError;
    std::string warning;
    const std::vector<CachedTicket> tickets = client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, &warning);
    CHECK(fetchError.empty());
    CHECK(tickets.size() == rows);
    CHECK(fullSync == complete);
    CHECK(warning.empty() == complete);
    // Read by key: the issue is not known to be missing when the list was not read to its end.
    const auto byKey = client.FetchIssuesForKeys(cfg, {"SMT-8", "SMT-9"}, ViewsStore());
    CHECK(byKey.has_value() == complete);
    CHECK((byKey.has_value() || byKey.error().Kind == TrackerErrorKind::Parse));
}

TEST_CASE("Plane fetch — self-referential cursor is bounded by the 50-page cap (soft warning)") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    // A misbehaving server that always advertises the same next cursor. Without the
    // outer page cap this loop never terminates — the bounded-loop guard the audit
    // class calls for.
    fx.ScriptHandler(kItemsPath, [](const httplib::Request&) {
        return nlohmann::json{
            {"results", {WorkItem(1, "loop")}}, {"next_page_results", true}, {"next_cursor", "same-cursor"}};
    });

    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    bool fullSync = true;
    std::string fetchError;
    std::string warning;
    const std::vector<CachedTicket> tickets = client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, &warning);

    CHECK(fetchError.empty()); // partial success, not a fetch failure
    CHECK(warning.find("outer page cap (50)") != std::string::npos);
    CHECK_FALSE(fullSync);
    CHECK(tickets.size() == 50); // one ticket per page, capped
    CHECK(fx.RequestCount(kItemsPath) == 50);
}

TEST_CASE("Plane fetch — a view loads 5,000 issues at the default limits, as v0.7.0 did") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    int total = 5000;
    SUBCASE("a view of exactly that size is complete") {}
    SUBCASE("a larger one stops there with one warning") { total = 5100; }
    ScriptPagedItems(fx, total);
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    bool fullSync = false;
    std::string fetchError;
    std::string warning;
    const std::vector<CachedTicket> tickets = client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, &warning);
    CHECK(fetchError.empty());
    CHECK(tickets.size() == 5000);
    CHECK(fx.RequestCount(kItemsPath) == 50);
    CHECK(fullSync == (total == 5000));
    CHECK(warning.empty() == (total == 5000));
    CHECK((total == 5000 || warning.find("result count reached 5000") != std::string::npos));
    CHECK(warning.find("page cap") == std::string::npos);
}

TEST_CASE("Plane fetch — the background time limit ends a probe and a read by key, not a view load") {
    // The first page takes longer than a background read may take.
    const smatchet_tests::ScopedLimits limits(
        [](smatchet::limits::LimitsConfig& l) { l.MembershipProbeMaxTotalSeconds = 1; });
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    ScriptPagedItems(fx, 200);
    fx.SetRequestObserver([](const httplib::Request& req) {
        if (req.path == kItemsPath && req.get_param_value("cursor").empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        }
    });
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    SUBCASE("a probe") {
        CHECK_FALSE(client.FetchIssueKeysForView(cfg, ViewsStore()).has_value());
        CHECK(fx.RequestCount(kItemsPath) == 1);
    }
    SUBCASE("a read by key") {
        CHECK_FALSE(client.FetchIssuesForKeys(cfg, {"SMT-1", "SMT-150"}, ViewsStore()).has_value());
        CHECK(fx.RequestCount(kItemsPath) == 1);
    }
    SUBCASE("a view load") {
        bool fullSync = false;
        CHECK(client.FetchIssues(&fullSync, &cfg).size() == 200);
        CHECK(fullSync);
    }
}

TEST_CASE("Plane fetch — project-resolve failures surface before any work-items request") {
    JiraCatalogHttpFixture fx;
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    std::string fetchError;

    SUBCASE("project missing from the workspace list names the available identifiers") {
        fx.ScriptJson(kProjectsPath,
                      nlohmann::json{{"results", {{{"id", "other-uuid"}, {"identifier", "OTH"}, {"name", "Other"}}}}});
        client.FetchIssues(nullptr, &cfg, nullptr, &fetchError, nullptr);
        CHECK(fetchError.find("was not found in workspace 'ws'") != std::string::npos);
        CHECK(fetchError.find("OTH") != std::string::npos);
    }
    SUBCASE("non-200 on the project list is a resolve error") {
        // 403 (not 5xx) so TrackerGetLogged's retry engine doesn't back off — the
        // retry semantics themselves are pinned by TrackerHttpRetry/Faults.test.cpp.
        fx.ScriptStatus(kProjectsPath, 403);
        client.FetchIssues(nullptr, &cfg, nullptr, &fetchError, nullptr);
        CHECK(fetchError.find("Plane API error 403 resolving project") != std::string::npos);
    }
    CHECK(fx.RequestCount(kItemsPath) == 0);
}

TEST_CASE("Plane fetch — work-items response classification") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    bool fullSync = true;
    std::string fetchError;

    SUBCASE("non-200 extracts the JSON detail and appends the 404 config hint") {
        fx.ScriptRaw(kItemsPath, 404, R"({"detail":"Project not found."})", "application/json");
        client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, nullptr);
        CHECK(fetchError.find("Plane API error 404 fetching issues") != std::string::npos);
        CHECK(fetchError.find("[detail: Project not found.]") != std::string::npos);
        CHECK(fetchError.find("Check Workspace Slug and Project ID") != std::string::npos);
    }
    SUBCASE("HTML body on HTTP 200 is rejected with the api-origin guidance") {
        fx.ScriptRaw(kItemsPath, 200, "<!DOCTYPE html><html><body>login</body></html>", "text/html");
        client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, nullptr);
        CHECK(fetchError.find("Plane returned HTML instead of JSON (HTTP 200)") != std::string::npos);
    }
    SUBCASE("empty body on HTTP 200 is rejected") {
        fx.ScriptRaw(kItemsPath, 200, "", "application/json");
        client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, nullptr);
        CHECK(fetchError.find("empty response body") != std::string::npos);
    }
    SUBCASE("invalid JSON on HTTP 200 is rejected") {
        fx.ScriptRaw(kItemsPath, 200, "{\"results\": [truncated", "application/json");
        client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, nullptr);
        CHECK(fetchError.find("invalid JSON") != std::string::npos);
    }
    SUBCASE("object without a results array reports the top-level keys") {
        fx.ScriptJson(kItemsPath, nlohmann::json{{"count", 3}, {"detail", "wrong endpoint"}});
        client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, nullptr);
        CHECK(fetchError.find("no results array") != std::string::npos);
        CHECK(fetchError.find("count") != std::string::npos);
    }
    CHECK_FALSE(fullSync);
    CHECK_FALSE(fetchError.empty());
}

TEST_CASE("Plane fetch — structured-query key filter narrows the stream client-side") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    fx.ScriptJson(kItemsPath, nlohmann::json{{"results", {WorkItem(1, "first"), WorkItem(2, "second")}},
                                             {"next_page_results", false},
                                             {"next_cursor", ""}});

    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx, std::string(R"({"project_id":")") + kProjectUuid + R"(","key":"SMT-2"})");
    std::string fetchError;
    const std::vector<CachedTicket> tickets = client.FetchIssues(nullptr, &cfg, nullptr, &fetchError, nullptr);

    CHECK(fetchError.empty());
    REQUIRE(tickets.size() == 1);
    CHECK(tickets[0].id == "SMT-2");
}

TEST_CASE("Plane fetch — the query for one issue names the key's own project and lists only that issue") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    fx.ScriptJson(kItemsPath, nlohmann::json{{"results", {WorkItem(1, "first"), WorkItem(2, "second")}},
                                             {"next_page_results", false},
                                             {"next_cursor", ""}});
    PlaneClient client;
    std::string fetchError;

    const std::string query = client.BuildIssueKeyQuery("smt-2"); // as a commit message may spell it
    CHECK(nlohmann::json::parse(query) == nlohmann::json{{"project_id", "SMT"}, {"key", "SMT-2"}});
    const TrackerConfig byIdentifier = PlaneConfig(fx, query);
    const std::vector<CachedTicket> one = client.FetchIssues(nullptr, &byIdentifier, nullptr, &fetchError, nullptr);
    CHECK(fetchError.empty());
    REQUIRE(one.size() == 1);
    CHECK(one[0].id == "SMT-2");

    // The Jira text User Info used to write is not Plane's query form: it names no key.
    CHECK(smatchet::plane::ExtractKeyFromPlaneQuery("key = \"SMT-2\"").empty());
    CHECK(smatchet::plane::ExtractKeyFromPlaneQuery("key:SMT-2").empty());

    CHECK(client.BuildIssueKeyQuery(kProjectUuid).empty()); // a bare id names no project
    CHECK(client.BuildIssueKeyQuery("").empty());
    CHECK_FALSE(client.BuildIssueKeyQuery("\xff-7").empty()); // bytes that are not UTF-8 do not throw
    CHECK(client.BuildQueryBrowseUrl(byIdentifier, query).empty());
}

TEST_CASE("Plane fetch — FetchIssuesForKeys cancels pagination once every key is found") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    fx.ScriptHandler(kItemsPath, [](const httplib::Request& req) {
        const std::string cursor = req.get_param_value("cursor");
        if (cursor.empty()) {
            return nlohmann::json{{"results", {WorkItem(1, "first"), WorkItem(2, "second")}},
                                  {"next_page_results", true},
                                  {"next_cursor", "cursor-page-2"}};
        }
        return nlohmann::json{{"results", {WorkItem(3, "third")}}, {"next_page_results", false}, {"next_cursor", ""}};
    });

    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    const ViewsStore views;
    const auto result = client.FetchIssuesForKeys(cfg, {"SMT-1"}, views);

    REQUIRE(result.has_value());
    REQUIRE(result.value().size() == 1);
    CHECK(result.value()[0].id == "SMT-1");
    // The wanted key lives on page 1; the early-exit cancel must stop before page 2.
    CHECK(fx.RequestCount(kItemsPath) == 1);
}

TEST_CASE("Plane fetch — one key is asked for directly, with every assignee") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    const std::string byKey = "/api/v1/workspaces/ws/work-items/OPS-7/";
    nlohmann::json item = WorkItem(7, "seventh");
    item["assignees"] = {{{"id", "u1"}, {"display_name", "Alice"}}, {{"id", "u2"}, {"display_name", "Bob"}}};
    PlaneClient client;

    SUBCASE("found, in any project") {
        fx.ScriptJson(byKey, item);
        const auto rows = client.FetchIssuesForKeys(PlaneConfig(fx), {"OPS-7"}, ViewsStore());
        REQUIRE(rows.has_value());
        REQUIRE(rows.value().size() == 1);
        CHECK(rows.value().front().id == "OPS-7");
        CHECK(rows.value().front().GetFieldValue("assignee") == "Alice, Bob");
        CHECK(fx.RequestCount(kItemsPath) == 0);
    }
    SUBCASE("a server without the route falls back to the list") {
        fx.ScriptStatus("/api/v1/workspaces/ws/work-items/SMT-7/", 404);
        fx.ScriptJson(kItemsPath, nlohmann::json{{"results", nlohmann::json::array()}, {"next_page_results", false}});
        const auto rows = client.FetchIssuesForKeys(PlaneConfig(fx), {"SMT-7"}, ViewsStore());
        REQUIRE(rows.has_value());
        CHECK(rows.value().empty());
        CHECK(fx.RequestCount(kItemsPath) == 1);
    }
    SUBCASE("a list walk stopped by a limit does not say the issue is gone") {
        fx.ScriptJson(
            kItemsPath,
            nlohmann::json{{"results", {WorkItem(2, "other")}}, {"next_page_results", true}, {"next_cursor", "again"}});
        const auto result = client.FetchIssuesForKeys(PlaneConfig(fx), {"SMT-1"}, ViewsStore());
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error().Kind == TrackerErrorKind::Unknown);
    }
    SUBCASE("a walk stopped by a limit after it met one of two issues") {
        fx.ScriptJson(
            kItemsPath,
            nlohmann::json{{"results", {WorkItem(2, "other")}}, {"next_page_results", true}, {"next_cursor", "again"}});
        const auto rows = client.FetchIssuesForKeys(PlaneConfig(fx), {"SMT-1", "SMT-2"}, ViewsStore());
        REQUIRE_FALSE(rows.has_value()); // SMT-1 may exist, and this server has no address for it
        CHECK(rows.error().Kind == TrackerErrorKind::Unknown);
        CHECK(fx.RequestCount("/api/v1/workspaces/ws/work-items/SMT-1/") == 1);
    }
    SUBCASE("a cancel sends nothing") {
        fx.ScriptJson(byKey, item);
        const auto rows =
            client.FetchIssuesForKeysCancellable(PlaneConfig(fx), {"OPS-7"}, ViewsStore(), []() { return true; });
        REQUIRE_FALSE(rows.has_value());
        CHECK(rows.error().Kind == TrackerErrorKind::Cancelled);
        CHECK(fx.RequestCount(byKey) == 0);
    }
    SUBCASE("the parent is asked for") {
        std::string expand;
        fx.ScriptHandler(byKey, [&expand, item](const httplib::Request& req) {
            expand = req.get_param_value("expand");
            return item;
        });
        const auto rows = client.FetchIssuesForKeys(PlaneConfig(fx), {"OPS-7"}, ViewsStore());
        REQUIRE(rows.has_value());
        CHECK(expand == "assignees,labels,state,parent");
        CHECK(rows.value().front().GetFieldValue("parent").empty());
    }
    SUBCASE("any other failure keeps its kind") {
        fx.ScriptStatus(byKey, 401);
        const auto rows = client.FetchIssuesForKeys(PlaneConfig(fx), {"OPS-7"}, ViewsStore());
        REQUIRE_FALSE(rows.has_value());
        CHECK(rows.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("an answer that is another issue is refused") {
        fx.ScriptJson(byKey, WorkItem(8, "eighth"));
        const auto rows = client.FetchIssuesForKeys(PlaneConfig(fx), {"OPS-7"}, ViewsStore());
        REQUIRE_FALSE(rows.has_value());
        CHECK(rows.error().Kind == TrackerErrorKind::Parse);
    }
}

TEST_CASE("Plane catalog — several assignees, five priorities, no commas in names, custom fields read-only") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    const std::string project = std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid;
    fx.ScriptJson(project + "/members/", nlohmann::json::array({{{"id", "u1"}, {"display_name", "Doe, Jane"}}}));
    fx.ScriptJson(project + "/work-item-types/", nlohmann::json::array({{{"id", "t1"}, {"is_active", true}}}));
    fx.ScriptJson(project + "/work-item-types/t1/work-item-properties/",
                  nlohmann::json::array({{{"id", "p1"}, {"display_name", "Points"}, {"property_type", "NUMBER"}}}));
    PlaneClient client;
    const auto catalog = client.FetchFieldCatalog(PlaneConfig(fx), kProjectUuid);
    REQUIRE(catalog.has_value());
    const auto find = [&catalog](const std::string& id) {
        for (const TrackerField& field : catalog.value().Fields) {
            if (field.Id == id) {
                return field;
            }
        }
        return TrackerField();
    };
    CHECK(find("assignee").Family == TrackerFieldFamily::UserMulti);
    REQUIRE(find("assignee").AllowedValueOptions.size() == 1);
    CHECK(find("assignee").AllowedValueOptions.front().Value == "Doe Jane");
    CHECK(find("priority").AllowedValueOptions.size() == 5);
    CHECK(find("p1").ReadOnly);

    // With the members loaded, names become ids and an unknown name is refused.
    const auto people = client.BuildFieldPayload(find("assignee"), {"Doe Jane"});
    REQUIRE(people.has_value());
    CHECK(people.value() == nlohmann::json{{"assignee", "u1"}});
    CHECK_FALSE(client.BuildFieldPayload(find("assignee"), {"Doe Jane", "Zed"}).has_value());
    const TrackerField assignee = find("assignee");
    CHECK(client.ResolveDisplayValue("assignee", &assignee, "u1, Zed") == "Doe Jane, Zed");
}

TEST_CASE("Plane fetch — FetchIssuesForKeys reads each key from its own project (#2928)") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    const std::string webUuid = "33333333-aaaa-bbbb-cccc-000000000003";
    const std::string webItems = "/api/v1/workspaces/ws/projects/" + webUuid + "/work-items/";
    nlohmann::json projects = ProjectsBody();
    projects["results"].push_back({{"id", webUuid}, {"identifier", "WEB"}, {"name", "Website"}});
    fx.ScriptJson(kProjectsPath, projects);
    fx.ScriptJson(kItemsPath, nlohmann::json{{"results", {WorkItem(1, "first")}}, {"next_page_results", false}});
    fx.ScriptJson(webItems, nlohmann::json{{"results", {WorkItem(9, "web")}}, {"next_page_results", false}});

    PlaneClient client;
    const auto result = client.FetchIssuesForKeys(PlaneConfig(fx), {"WEB-9", "SMT-1", "GONE-3"}, ViewsStore());
    REQUIRE(result.has_value());
    REQUIRE(result.value().size() == 2);
    CHECK(result.value()[0].id == "SMT-1");
    CHECK(result.value()[1].id == "WEB-9");
    CHECK(fx.RequestCount(webItems) == 1);

    // A project this account may not read hides only its own issues.
    fx.ScriptStatus(webItems, 403);
    const auto partial = client.FetchIssuesForKeys(PlaneConfig(fx), {"WEB-9", "SMT-1"}, ViewsStore());
    REQUIRE(partial.has_value());
    REQUIRE(partial.value().size() == 1);
    CHECK(partial.value()[0].id == "SMT-1");
    const auto refused = client.FetchIssuesForKeys(PlaneConfig(fx), {"WEB-9", "WEB-8"}, ViewsStore());
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().Kind == TrackerErrorKind::Auth);

    // The deletion probe asks the project the issue was seen in.
    fx.ScriptStatus(webItems + "99999999-aaaa-bbbb-cccc-000000000009/", 404);
    const auto exists = client.ProbeIssueExists(PlaneConfig(fx), "WEB-9");
    REQUIRE(exists.has_value());
    CHECK_FALSE(exists.value());
}

TEST_CASE("Plane catalog — a list that failed never replaces the options already there (#2932)") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    const std::string project = std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid;
    const nlohmann::json label = {{{"id", "aaaaaaaa-0000-0000-0000-000000000001"}, {"name", "ui"}}};
    fx.ScriptJson(project + "/labels/", nlohmann::json{{"results", label}});
    PlaneClient client;
    const auto loaded = client.FetchFieldCatalog(PlaneConfig(fx), kProjectUuid);
    REQUIRE(loaded.has_value());

    bool fails = true;
    bool retryable = true;
    SUBCASE("a server error") { fx.ScriptStatus(project + "/labels/", 503); }
    SUBCASE("a rate limit on the first list") { fx.ScriptStatus(project + "/states/", 429); }
    SUBCASE("a refused key") {
        fx.ScriptStatus(project + "/members/", 401);
        retryable = false;
    }
    SUBCASE("an answer that is not JSON") {
        fx.ScriptRaw(project + "/cycles/", 200, "<html>", "text/html");
        retryable = false;
    }
    SUBCASE("a second page that is refused") {
        fx.ScriptHandler(project + "/labels/", [label](const httplib::Request& req) {
            return req.has_param("cursor")
                       ? nlohmann::json("cut")
                       : nlohmann::json{{"results", label}, {"next_page_results", true}, {"next_cursor", "2"}};
        });
        retryable = false;
    }
    SUBCASE("the properties of a custom field type") {
        fx.ScriptJson(project + "/work-item-types/", nlohmann::json::array({{{"id", "t1"}, {"is_active", true}}}));
        fx.ScriptStatus(project + "/work-item-types/t1/work-item-properties/", 503);
    }
    SUBCASE("custom fields the plan does not include are no failure") {
        fx.ScriptStatus(project + "/work-item-types/", 402);
        fails = false;
    }
    SUBCASE("a list this account may not read is only a warning") {
        fx.ScriptStatus(project + "/cycles/", 403);
        fails = false;
    }
    const auto again = client.FetchFieldCatalog(PlaneConfig(fx), kProjectUuid);
    CHECK(again.has_value() == !fails);
    if (!again) {
        CHECK(again.error().IsRetryable() == retryable);
    }
    TrackerField labels;
    labels.Id = "labels";
    CHECK(client.ResolveDisplayValue("labels", &labels, "aaaaaaaa-0000-0000-0000-000000000001") == "ui");
}

TEST_CASE("Plane probe — status → reachability-kind classification matrix") {
    JiraCatalogHttpFixture fx;
    PlaneClient client;
    TrackerConfig cfg = PlaneConfig(fx);
    const std::string mePath = "/api/v1/users/me/";

    SUBCASE("200 is AuthenticatedReachable") {
        fx.ScriptJson(mePath, nlohmann::json{{"id", "me"}});
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::AuthenticatedReachable);
        CHECK(r.Diagnostic == "HTTP 200");
    }
    SUBCASE("401 is a reachable auth/config error") {
        fx.ScriptStatus(mePath, 401);
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(r.Diagnostic.find("401") != std::string::npos);
    }
    SUBCASE("404 from a stale base URL is auth/config, NOT TransportDown (the §2.1 P1 fix)") {
        fx.ScriptStatus(mePath, 404);
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
    }
    SUBCASE("empty URL/key is auth/config without any HTTP") {
        cfg.PlaneApiKey.clear();
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(fx.RequestCount(mePath) == 0);
    }
}

TEST_CASE("Plane ListProjectsTyped — rows on success; a failure keeps its kind") {
    // Quality Pillar 6 (offline-first S12): cfg-less, so the loopback config is saved into the guard's dir.
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg = PlaneConfig(fx);
    ConfigManager::Save(cfg);

    SUBCASE("200: the workspace's projects") {
        fx.ScriptJson(kProjectsPath, ProjectsBody());
        PlaneClient client;
        const auto listed = client.ListProjectsTyped();
        REQUIRE(static_cast<bool>(listed));
        REQUIRE(listed.value().size() == 1u);
        CHECK(listed.value()[0].id == kProjectUuid);
        CHECK(listed.value()[0].key == "SMT");
    }
    SUBCASE("401 is Auth") {
        fx.ScriptStatus(kProjectsPath, 401);
        PlaneClient client;
        const auto listed = client.ListProjectsTyped();
        REQUIRE_FALSE(static_cast<bool>(listed));
        CHECK(listed.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("a response with no results array is Parse") {
        fx.ScriptJson(kProjectsPath, nlohmann::json{{"detail", "odd"}});
        PlaneClient client;
        const auto listed = client.ListProjectsTyped();
        REQUIRE_FALSE(static_cast<bool>(listed));
        CHECK(listed.error().Kind == TrackerErrorKind::Parse);
    }
    SUBCASE("an unreachable host is Transport") {
        cfg.PlaneUrl = "http://127.0.0.1:9";
        ConfigManager::Save(cfg);
        PlaneClient client;
        const auto listed = client.ListProjectsTyped();
        REQUIRE_FALSE(static_cast<bool>(listed));
        CHECK(listed.error().Kind == TrackerErrorKind::Transport);
    }
}

TEST_CASE("Plane sync — a view without a project keeps the kind of a failed project lookup") {
    TrackerConfig cfg;
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "http://127.0.0.1:1";
    cfg.PlaneWorkspaceSlug = "ws";
    cfg.PlaneApiKey = "key";
    PlaneClient client;
    const TrackerIssueFetchSummary summary =
        client.FetchIssuesStreamed([](std::vector<CachedTicket>&&) {}, nullptr, &cfg, nullptr);
    CHECK(summary.Error.Kind == TrackerErrorKind::Transport); // offline, not a configuration mistake
    CHECK_FALSE(summary.FetchError.empty());
}

TEST_CASE("Plane sync — the only project is looked up with the sync's own settings (#2970)") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    fx.ScriptJson(kItemsPath, nlohmann::json{{"results", {WorkItem(1, "first")}}, {"next_page_results", false}});
    const std::string otherProjects = "/api/v1/workspaces/other/projects/";
    const std::string otherUuid = "33333333-aaaa-bbbb-cccc-000000000003";
    fx.ScriptJson(otherProjects, nlohmann::json{{"results", {{{"id", otherUuid}, {"identifier", "OTH"}}}}});
    fx.ScriptJson(otherProjects + otherUuid + "/work-items/",
                  nlohmann::json{{"results", {WorkItem(2, "second")}}, {"next_page_results", false}});
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = PlaneConfig(fx);
    cfg.JqlQuery.clear(); // a view that names no project
    ConfigManager::Save(cfg);
    PlaneClient client;
    std::string error;
    REQUIRE(client.FetchIssues(nullptr, &cfg, nullptr, &error, nullptr).size() == 1);

    cfg.PlaneWorkspaceSlug = "other"; // changed in Preferences, not saved yet
    const std::vector<CachedTicket> rows = client.FetchIssues(nullptr, &cfg, nullptr, &error, nullptr);
    REQUIRE(rows.size() == 1);
    CHECK(rows.front().id == "OTH-2");
}

TEST_CASE("Plane FetchIssues — a failed fetch fills every out-param") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    fx.ScriptStatus(kItemsPath, 503);
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    bool fullSync = true;
    std::string fetchError;
    TrackerError structured;
    const std::vector<CachedTicket> tickets =
        client.FetchIssues(&fullSync, &cfg, nullptr, &fetchError, nullptr, &structured);
    CHECK(tickets.empty());
    CHECK_FALSE(fullSync);
    CHECK_FALSE(fetchError.empty());
    CHECK(structured.Kind == TrackerErrorKind::ServerError);
}

TEST_CASE("Plane changed-since probe — collects every page; a failed or capped walk is an error") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    const ViewsStore views;
    const auto probe = [&]() { return client.FetchIssuesChangedSince(cfg, views, std::chrono::seconds(120), {}); };

    SUBCASE("two pages come back in order") {
        fx.ScriptHandler(kItemsPath, [](const httplib::Request& req) {
            if (req.get_param_value("cursor").empty()) {
                return nlohmann::json{
                    {"results", {WorkItem(1, "first")}}, {"next_page_results", true}, {"next_cursor", "c2"}};
            }
            return nlohmann::json{{"results", {WorkItem(2, "second")}}, {"next_page_results", false}};
        });
        const auto r = probe();
        REQUIRE(r.has_value());
        REQUIRE(r.value().size() == 2);
        CHECK(r.value()[0].id == "SMT-1");
        CHECK(r.value()[1].id == "SMT-2");
    }
    SUBCASE("a rejected page keeps its kind") {
        fx.ScriptStatus(kItemsPath, 401);
        const auto r = probe();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("a walk stopped by the page cap is refused") {
        fx.ScriptHandler(kItemsPath, [](const httplib::Request&) {
            return nlohmann::json{
                {"results", {WorkItem(1, "loop")}}, {"next_page_results", true}, {"next_cursor", "same"}};
        });
        const auto r = probe();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Detail == "changed-since probe returned a partial/warned fetch");
    }
}

TEST_CASE("Plane activity feed — a rejected or unreadable discovery page is a classified error") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    TrackerActivityProgress progress;
    const auto fetch = [&]() {
        return client.FetchUserActivity(cfg, "user-1", "2026-01-01", "2026-01-31", kProjectUuid, progress);
    };

    SUBCASE("403 is Auth and names the request and the status") {
        fx.ScriptStatus(kItemsPath, 403);
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
        CHECK(r.error().Detail == "activity discovery failed: HTTP 403");
    }
    SUBCASE("invalid JSON is Parse") {
        fx.ScriptRaw(kItemsPath, 200, "<html>", "text/html", "GET");
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Parse);
        CHECK(r.error().Detail.find("activity discovery parse error: ") == 0);
    }
    SUBCASE("a body that is not an object ends the scan without an error") {
        fx.ScriptJson(kItemsPath, nlohmann::json::array());
        const auto r = fetch();
        REQUIRE(r.has_value());
        CHECK(r.value().empty());
    }
}

TEST_CASE("Plane fetch — a view without a project keeps why the project list could not be read (#3008)") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg = PlaneConfig(fx, " "); // no project in the query: the workspace's only project is looked up
    TrackerErrorKind expected = TrackerErrorKind::InvalidRequest;
    SUBCASE("the tracker is unreachable") {
        cfg.PlaneUrl = "http://127.0.0.1:9";
        expected = TrackerErrorKind::Transport;
    }
    SUBCASE("throttled") {
        fx.ScriptRaw(kProjectsPath, 403, "{}", "application/json", "GET", {{"Retry-After", "60"}});
        expected = TrackerErrorKind::RateLimited;
    }
    SUBCASE("read, but there is no single project to pick") {
        fx.ScriptJson(kProjectsPath, nlohmann::json{{"results", nlohmann::json::array()}});
    }
    SUBCASE("not configured") { cfg.PlaneWorkspaceSlug.clear(); }
    ConfigManager::Save(cfg);
    PlaneClient client;
    std::string fetchError;
    TrackerError structured;
    client.FetchIssues(nullptr, &cfg, nullptr, &fetchError, nullptr, &structured);
    CHECK_FALSE(fetchError.empty());
    CHECK(structured.Kind == expected);
    CHECK(fx.RequestCount(kItemsPath) == 0);
}

TEST_CASE("Plane fetch — a throttled work-items page is not a refused sign-in (#3008)") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    fx.ScriptRaw(kItemsPath, 403, "{}", "application/json", "GET", {{"Retry-After", "60"}});
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    TrackerError structured;
    client.FetchIssues(nullptr, &cfg, nullptr, nullptr, nullptr, &structured);
    CHECK(structured.Kind == TrackerErrorKind::RateLimited);
}

namespace {

const std::string kMembersPath = std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid + "/members/";

nlohmann::json Member(const std::string& id, const std::string& displayName, const std::string& first,
                      const std::string& last, const std::string& email) {
    return nlohmann::json{
        {"id", id}, {"display_name", displayName}, {"first_name", first}, {"last_name", last}, {"email", email}};
}

const char* const kJane = "aaaaaaaa-0000-4000-8000-000000000001";
const char* const kOmar = "aaaaaaaa-0000-4000-8000-000000000002";

} // namespace

TEST_CASE("Plane members — every row shape becomes the same person") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    nlohmann::json row = nlohmann::json::object();
    std::string name = "jane";
    std::string email = "jane@example.com";
    SUBCASE("the person itself") { row = Member(kJane, "jane", "Jane", "Doe", email); }
    SUBCASE("nested as member, next to the membership's own id") {
        row["id"] = "membership-1";
        row["member"] = Member(kJane, "jane", "Jane", "Doe", email);
    }
    SUBCASE("nested as user") {
        row["id"] = "membership-1";
        row["user"] = Member(kJane, "jane", "Jane", "Doe", email);
    }
    SUBCASE("nested without a display name: the one of the membership") {
        row["display_name"] = "jane";
        row["member"] = Member(kJane, "", "Jane", "Doe", email);
    }
    SUBCASE("nested without an id: the one of the membership") {
        row["id"] = kJane;
        row["member"] = nlohmann::json{{"display_name", "jane"}, {"email", email}};
    }
    SUBCASE("without a display name: the full name") {
        row = Member(kJane, "", "Jane", "Doe", email);
        name = "Jane Doe";
    }
    SUBCASE("with a blank display name: the full name") {
        row = Member(kJane, " ", "Jane", "Doe", email);
        name = "Jane Doe";
    }
    SUBCASE("nested as user, next to somebody's bare id") {
        row["member"] = kOmar;
        row["user"] = Member(kJane, "jane", "Jane", "Doe", email);
    }
    SUBCASE("with a last name only") {
        row = Member(kJane, "", "", "Doe", email);
        name = "Doe";
    }
    SUBCASE("without any name: the email") {
        row = Member(kJane, "", "", "", email);
        name = email;
    }
    SUBCASE("without a name or an email: the id") {
        row["id"] = kJane;
        name = kJane;
        email.clear();
    }
    SUBCASE("a name with a comma, which lists of names cannot hold") {
        row = Member(kJane, "Doe, Jane", "", "", email);
        name = "Doe Jane";
    }
    fx.ScriptJson(kMembersPath, nlohmann::json::array({row, "no person", nlohmann::json::object()}));
    PlaneClient client;
    const auto catalog = client.FetchFieldCatalog(PlaneConfig(fx), kProjectUuid);
    REQUIRE(catalog.has_value());
    REQUIRE(catalog.value().Users.size() == 1);
    CHECK(catalog.value().Users[0].AccountId == kJane);
    CHECK(catalog.value().Users[0].DisplayName == name);
    CHECK(catalog.value().Users[0].EmailAddress == email);
}

TEST_CASE("Plane members — a bare id as member, and a list that cannot be read") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    PlaneClient client;
    SUBCASE("the id stands for the person") {
        nlohmann::json row = {{"member", kOmar}, {"display_name", "omar"}};
        SUBCASE("alone") {}
        SUBCASE("next to the membership's own id") { row["id"] = "membership-1"; }
        fx.ScriptJson(kMembersPath, nlohmann::json::array({row}));
        const auto catalog = client.FetchFieldCatalog(PlaneConfig(fx), kProjectUuid);
        REQUIRE(catalog.has_value());
        REQUIRE(catalog.value().Users.size() == 1);
        CHECK(catalog.value().Users[0].AccountId == kOmar);
        CHECK(catalog.value().Users[0].DisplayName == "omar");
    }
    SUBCASE("the field list still loads, with a warning") {
        fx.ScriptStatus(kMembersPath, 403);
        const auto catalog = client.FetchFieldCatalog(PlaneConfig(fx), kProjectUuid);
        REQUIRE(catalog.has_value());
        CHECK(catalog.value().Users.empty());
        CHECK(catalog.value().Warning.find("members: Members: permission denied (HTTP 403)") != std::string::npos);
    }
}

TEST_CASE("Plane people search — the project's members by name or email") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    const char* const kBare = "aaaaaaaa-0000-4000-8000-000000000003";
    const char* const kOuter = "aaaaaaaa-0000-4000-8000-000000000005";
    const char* const kNameless = "aaaaaaaa-0000-4000-8000-000000000004";
    fx.ScriptHandler(kMembersPath, [&](const httplib::Request& req) {
        if (req.get_param_value("cursor") == "page-2") {
            return nlohmann::json{{"results", {Member(kOmar, "Khan, Omar", "Omar", "Khan", "omar.k@example.com")}},
                                  {"next_page_results", false}};
        }
        return nlohmann::json{
            {"results",
             {{{"id", "membership-1"}, {"member", Member(kJane, "jd", "Jane", "Doe", "jane@example.com")}},
              Member("no-uuid", "jd too", "", "", ""),
              Member(kNameless, "", "", "", "ops@example.com"),
              {{"display_name", "outer"}, {"member", Member(kOuter, "", "", "", "")}},
              {{"id", "membership-3"}, {"member", kBare}}}},
            {"next_page_results", true},
            {"next_cursor", "page-2"}};
    });
    PlaneClient client;
    const TrackerConfig cfg = PlaneConfig(fx);
    const auto idsFor = [&](const std::string& query) {
        const auto found = client.SearchUsersByQuery(cfg, query);
        REQUIRE(found.has_value());
        std::string ids;
        for (const TrackerUser& user : found.value()) {
            ids += user.AccountId + ";";
        }
        return ids;
    };
    const std::string jane = std::string(kJane) + ";";
    const std::string omar = std::string(kOmar) + ";";
    CHECK(idsFor(" JD ") == jane);                       // display name; whoever has no account id is left out
    CHECK(idsFor("ane do") == jane);                     // full name
    CHECK(idsFor("Jane@Ex") == jane);                    // start of the email
    CHECK(idsFor("example.com").empty());                // not the rest of it
    CHECK(idsFor("khan omar") == omar);                  // second page; the name as it is shown
    CHECK(idsFor("Khan, O") == omar);                    // and as Plane has it
    CHECK(idsFor("outer") == std::string(kOuter) + ";"); // the name on the membership
    CHECK(idsFor("ops@") == std::string(kNameless) + ";");
    CHECK(idsFor("aaaaaaaa").empty()); // ids are not names
    CHECK(idsFor("zed").empty());
    CHECK_FALSE(client.SupportsMentions());

    const auto found = client.SearchUsersByQuery(cfg, "omar");
    REQUIRE(found.has_value());
    REQUIRE(found.value().size() == 1);
    CHECK(found.value()[0].DisplayName == "Khan Omar");
    CHECK(found.value()[0].EmailAddress == "omar.k@example.com");

    const std::size_t before = fx.RequestCount(kMembersPath);
    CHECK(idsFor("  ").empty());
    CHECK(fx.RequestCount(kMembersPath) == before);
}

TEST_CASE("Plane people search — uses the loaded project without asking for it") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    fx.ScriptJson(kMembersPath, nlohmann::json::array({Member(kJane, "jane", "", "", "")}));
    PlaneClient client;
    REQUIRE(client.FetchFieldCatalog(PlaneConfig(fx), kProjectUuid).has_value());
    const auto resolved = fx.RequestCount(kProjectsPath);
    TrackerConfig cfg = PlaneConfig(fx);
    cfg.JqlQuery.clear();
    const auto found = client.SearchUsersByQuery(cfg, "jane");
    REQUIRE(found.has_value());
    CHECK(found.value().size() == 1);
    CHECK(fx.RequestCount(kProjectsPath) == resolved);
}

TEST_CASE("Plane people search — a failure keeps its kind and is never an empty answer") {
    JiraCatalogHttpFixture fx;
    ScriptResolveAndStates(fx);
    TrackerConfig cfg = PlaneConfig(fx);
    TrackerErrorKind kind = TrackerErrorKind::Unknown;
    std::size_t requests = 4; // the tries of one page
    SUBCASE("server error") {
        fx.ScriptStatus(kMembersPath, 503);
        kind = TrackerErrorKind::ServerError;
    }
    SUBCASE("refused") {
        fx.ScriptStatus(kMembersPath, 403);
        kind = TrackerErrorKind::Auth;
    }
    SUBCASE("an answer without a list") {
        fx.ScriptJson(kMembersPath, nlohmann::json{{"results", "none"}});
        kind = TrackerErrorKind::Parse;
    }
    SUBCASE("a later page") {
        fx.ScriptHandler(kMembersPath, [](const httplib::Request& req) {
            if (!req.get_param_value("cursor").empty()) {
                return nlohmann::json{{"results", 1}};
            }
            return nlohmann::json{{"results", {Member(kJane, "jane", "", "", "")}},
                                  {"next_page_results", true},
                                  {"next_cursor", "page-2"}};
        });
        kind = TrackerErrorKind::Parse;
    }
    SUBCASE("more members announced, but not where they start") {
        fx.ScriptJson(kMembersPath,
                      nlohmann::json{{"results", {Member(kJane, "jane", "", "", "")}}, {"next_page_results", true}});
        kind = TrackerErrorKind::Parse;
    }
    SUBCASE("an empty page that announces more") {
        fx.ScriptJson(kMembersPath, nlohmann::json{{"results", nlohmann::json::array()},
                                                   {"next_page_results", true},
                                                   {"next_cursor", "page-2"}});
        kind = TrackerErrorKind::Parse;
        requests = 1;
    }
    SUBCASE("pages without end, a new cursor on each") {
        fx.ScriptHandler(kMembersPath, [](const httplib::Request& req) {
            return nlohmann::json{{"results", {Member(kJane, "jane", "", "", "")}},
                                  {"next_page_results", true},
                                  {"next_cursor", req.get_param_value("cursor") + "x"}};
        });
        kind = TrackerErrorKind::InvalidRequest;
        requests = 200;
    }
    SUBCASE("a list that never ends") {
        fx.ScriptJson(kMembersPath, nlohmann::json{{"results", {Member(kJane, "jane", "", "", "")}},
                                                   {"next_page_results", true},
                                                   {"next_cursor", "same"}});
        kind = TrackerErrorKind::Parse;
    }
    SUBCASE("more members than are read") {
        nlohmann::json rows = nlohmann::json::array();
        for (int i = 0; i < 10000; ++i) {
            rows.push_back(nlohmann::json{{"id", i}});
        }
        fx.ScriptJson(kMembersPath,
                      nlohmann::json{{"results", rows}, {"next_page_results", true}, {"next_cursor", "page-2"}});
        kind = TrackerErrorKind::InvalidRequest;
    }
    SUBCASE("the app is closing") {
        fx.ScriptStatus(kMembersPath, 503);
        kind = TrackerErrorKind::Cancelled;
    }
    SUBCASE("the project cannot be looked up") {
        fx.ScriptStatus(kProjectsPath, 503);
        kind = TrackerErrorKind::ServerError;
    }
    SUBCASE("unreachable") {
        cfg.PlaneUrl = "http://127.0.0.1:1";
        kind = TrackerErrorKind::Transport;
    }
    SUBCASE("no key") {
        cfg.PlaneApiKey.clear();
        kind = TrackerErrorKind::Auth;
    }
    SUBCASE("no workspace") {
        cfg.PlaneWorkspaceSlug.clear();
        kind = TrackerErrorKind::InvalidRequest;
    }
    SUBCASE("no project") {
        cfg.JqlQuery = "{}";
        kind = TrackerErrorKind::InvalidRequest;
    }
    PlaneClient client;
    if (kind == TrackerErrorKind::Cancelled) {
        client.SetMutationCancelToken(std::make_shared<std::atomic<bool>>(true));
    }
    const auto found = client.SearchUsersByQuery(cfg, "jane");
    REQUIRE_FALSE(found.has_value());
    CHECK(found.error().Kind == kind);
    CHECK(static_cast<std::size_t>(fx.RequestCount(kMembersPath)) <= requests);
    CHECK_FALSE(found.error().Detail.empty());
}
