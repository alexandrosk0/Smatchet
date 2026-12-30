// TEST_COVERAGE_GAP_MAP.md Tier 2 (coverage-gap-tier2-backend-shell-fixtures.md Slice 2) —
// fixture coverage for the `GitHubClient.cpp` shell methods that carry an explicit
// TrackerConfig (probe, comment post, the streamed-fetch shim, per-key fetch). A real
// `GitHubClient` is driven at an in-process httplib loopback over real cpr HTTP. The
// cfg-less MUTATION paths (FetchIssueComments / CreateIssue / UpdateField) live in
// GitHubIssueMutationHttp.test.cpp; the one cfg-less READ path covered here
// (ListProjects) runs under TestEnvGuard so the rig never touches the container's
// real config file.
// Characterization tests — they pin CURRENT behaviour of the shipped shell.

#include "FieldEditPipelineService.h"
#include "GitHubClient.h"
#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "Sync/ChangeMonitorRosterProbe.h"
#include "TestEnvGuard.h"
#include "TrackerQuerySuggestCommon.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <string>
#include <vector>

using smatchet_tests::HttpRequestCapture;

namespace {

// A TrackerConfig pointed at the loopback. Per issue #979 the live cfg wins over the
// ctor snapshot, so tests construct the client with a bogus ctor base URL to prove the
// cfg-resolution path is the one hitting the wire.
TrackerConfig GitHubConfigOnPort(int port) {
    TrackerConfig cfg;
    cfg.TrackerType = "github";
    cfg.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(port);
    cfg.GitHubPat = "live-pat";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    return cfg;
}

TrackerConfig GitHubConfig(const JiraCatalogHttpFixture& fx) { return GitHubConfigOnPort(fx.Port()); }

nlohmann::json SinglePageSearch() {
    return nlohmann::json{
        {"data",
         {{"search",
           {{"issueCount", 1},
            {"nodes",
             nlohmann::json::array({nlohmann::json{{"__typename", "Issue"},
                                                   {"number", 5},
                                                   {"title", "five"},
                                                   {"state", "OPEN"},
                                                   {"repository", {{"name", "r"}, {"owner", {{"login", "o"}}}}}}})},
            {"pageInfo", {{"hasNextPage", false}, {"endCursor", ""}}}}}}}};
}

} // namespace

TEST_CASE("GitHubClient::IssueEditMetaVariesPerIssue — only a commit row differs from its siblings") {
    GitHubClient client("http://bogus.invalid", "pat");
    CHECK(client.IssueEditMetaVariesPerIssue("o/r@a1b2c3d4"));
    CHECK_FALSE(client.IssueEditMetaVariesPerIssue("o/r#7"));
    CHECK_FALSE(client.IssueEditMetaVariesPerIssue(""));
}

TEST_CASE("GitHub probe — /rate_limit status → reachability-kind classification matrix") {
    JiraCatalogHttpFixture fx;
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    TrackerConfig cfg = GitHubConfig(fx);

    SUBCASE("missing live PAT fails fast without HTTP (no ctor-snapshot fallback — #979)") {
        cfg.GitHubPat.clear();
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(r.Diagnostic.find("PAT not configured") != std::string::npos);
        CHECK(fx.RequestCount("/rate_limit") == 0);
    }
    SUBCASE("200 is AuthenticatedReachable and surfaces the core quota") {
        fx.ScriptJson("/rate_limit", nlohmann::json{{"resources", {{"core", {{"limit", 5000}, {"remaining", 4990}}}}}});
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::AuthenticatedReachable);
        CHECK(r.Diagnostic == "HTTP 200 (core 4990/5000)");
    }
    SUBCASE("401 is auth with the expired-PAT hint") {
        fx.ScriptStatus("/rate_limit", 401);
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(r.Diagnostic.find("invalid or expired PAT") != std::string::npos);
    }
    SUBCASE("403 is auth with the scope / secondary-rate-limit hint") {
        fx.ScriptStatus("/rate_limit", 403);
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(r.Diagnostic.find("secondary rate-limit") != std::string::npos);
    }
    SUBCASE("404 is a base-URL config error, not TransportDown") {
        fx.ScriptStatus("/rate_limit", 404);
        fx.ScriptStatus("/user", 404);
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(r.Diagnostic.find("check Base URL") != std::string::npos);
    }
    SUBCASE("429 says rate limited, not a wrong Base URL") {
        fx.ScriptStatus("/rate_limit", 429);
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ServiceUnavailable);
        CHECK(r.Diagnostic.find("rate limited") != std::string::npos);
        CHECK(r.Diagnostic.find("Base URL") == std::string::npos);
        CHECK(fx.RequestCount("/user") == 0);
    }
}

TEST_CASE("GitHub probe — an Enterprise Server with rate limits off is judged by /user (#3316)") {
    JiraCatalogHttpFixture fx;
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const TrackerConfig cfg = GitHubConfig(fx);
    fx.ScriptRaw("/rate_limit", 404, R"({"message":"Rate limiting is not enabled."})", "application/json");

    SUBCASE("a valid token connects") {
        fx.ScriptJson("/user", nlohmann::json{{"login", "octocat"}});
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::AuthenticatedReachable);
    }
    SUBCASE("an expired token is an auth error") {
        fx.ScriptStatus("/user", 401);
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(r.Diagnostic.find("invalid or expired PAT") != std::string::npos);
    }
    SUBCASE("a 200 page that is not GitHub's stays a Base URL error") {
        fx.ScriptRaw("/user", 200, "<html>login</html>", "text/html");
        const TrackerReachabilityProbeResult r = client.ProbeReachability(cfg);
        CHECK(r.Kind == TrackerReachabilityProbeKind::ReachableAuthOrConfigError);
        CHECK(r.Diagnostic.find("check Base URL") != std::string::npos);
    }
    CHECK(fx.RequestCount("/user") == 1);
}

TEST_CASE("GitHub catalog — every built-in field an issue lets you edit can wait in the offline queue (#3299)") {
    GitHubClient client("http://bogus.invalid", "pat");
    TrackerConfig cfg; // no board configured, so neither call goes to the network
    cfg.TrackerType = "github";
    cfg.GitHubPat = "pat";
    const auto catalog = client.FetchFieldCatalog(cfg, "o/r");
    REQUIRE(catalog);
    const auto editMeta = client.FetchIssueEditMeta(cfg, "o/r#7");
    REQUIRE(editMeta);

    int editable = 0;
    for (const TrackerField& field : catalog.value().Fields) {
        CAPTURE(field.Id);
        const auto it = editMeta.value().find(field.Id);
        const bool canEdit = it != editMeta.value().end() && it->second;
        CHECK(FieldEditPipelineService::FieldEditSupportsOfflineQueue(field) == canEdit);
        editable += canEdit ? 1 : 0;
        // GitHub has no user search and no membersOf(), so the query box must not offer them.
        CHECK_FALSE(tracker_query_suggest::IsQueryUserField(field));
    }
    CHECK(editable == 6);
}

TEST_CASE("GitHub comment post — wire shape and error taxonomy") {
    JiraCatalogHttpFixture fx;
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const TrackerConfig cfg = GitHubConfig(fx);
    const std::string commentsPath = "/repos/o/r/issues/7/comments";

    SUBCASE("2xx posts {\"body\": text} to /repos/o/r/issues/N/comments") {
        HttpRequestCapture capture;
        fx.ScriptHandler(
            commentsPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json{{"id", 1}};
            },
            "POST");
        const TrackerError err = client.AddIssueCommentPlain(cfg, "o/r#7", "hello from the fixture");
        CHECK(err.IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        const nlohmann::json body = nlohmann::json::parse(bodies[0]);
        CHECK(body["body"].get<std::string>() == "hello from the fixture");
    }
    SUBCASE("malformed issue key is InvalidRequest with zero HTTP calls") {
        const TrackerError err = client.AddIssueCommentPlain(cfg, "TICKET-7", "text");
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("owner/repo#N") != std::string::npos);
        CHECK(fx.RequestCount(commentsPath) == 0);
    }
    SUBCASE("cleared live PAT is Auth even though the ctor snapshot had one (#979)") {
        TrackerConfig noPat = cfg;
        noPat.GitHubPat.clear();
        const TrackerError err = client.AddIssueCommentPlain(noPat, "o/r#7", "text");
        CHECK(err.Kind == TrackerErrorKind::Auth);
        CHECK(fx.RequestCount(commentsPath) == 0);
    }
    SUBCASE("a 403 with Retry-After is a rate limit, so a queued comment is sent again (#2937)") {
        fx.ScriptRaw(commentsPath, 403, R"({"message":"secondary rate limit"})", "application/json", "POST",
                     httplib::Headers{{"Retry-After", "1"}});
        const TrackerError err = client.AddIssueCommentPlain(cfg, "o/r#7", "text");
        CHECK(err.Kind == TrackerErrorKind::RateLimited);
        CHECK(err.IsRetryable());
    }
    SUBCASE("422 maps to InvalidRequest carrying the extracted GitHub message") {
        fx.ScriptRaw(commentsPath, 422, R"({"message":"Validation Failed"})", "application/json", "POST");
        const TrackerError err = client.AddIssueCommentPlain(cfg, "o/r#7", "text");
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail == "Validation Failed");
    }
}

TEST_CASE("GitHub create — a project key that is no plain owner/repo is refused before any request (#3329)") {
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    IssueDraft draft;
    draft.FieldValues["summary"] = "t";
    for (const char* key : {"o/r/../../user", "../r", "o/..", "o/r?x=1", "o/r#1", "o r/x", "o/", "/r"}) {
        CAPTURE(key);
        draft.ProjectKey = key;
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE_FALSE(payload.has_value());
        CHECK(payload.error().Kind == TrackerErrorKind::InvalidRequest);
    }
    draft.ProjectKey = "my-org/my.repo_1";
    CHECK(client.BuildCreatePayload(draft, {}).has_value());
}

TEST_CASE("GitHub streamed fetch — the class shim wires pages, summary, and live-cfg auth") {
    JiraCatalogHttpFixture fx;
    // Bogus ctor base URL: if the shim resolved auth from the ctor snapshot instead of
    // the live cfg, the request would never reach the loopback and this test would fail.
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const TrackerConfig cfg = GitHubConfig(fx);
    fx.ScriptJson("/graphql", SinglePageSearch(), "POST");

    std::vector<size_t> batchSizes;
    const TrackerIssueFetchSummary summary = client.FetchIssuesStreamed(
        [&batchSizes](std::vector<CachedTicket>&& batch) { batchSizes.push_back(batch.size()); },
        []() { return false; }, &cfg, nullptr);

    CHECK(summary.FetchError.empty());
    CHECK(summary.FullSyncCompleted);
    CHECK(summary.FetchedCount == 1);
    REQUIRE(batchSizes.size() == 1);
    CHECK(batchSizes[0] == 1);
    CHECK(fx.RequestCount("/graphql") == 1);
}

TEST_CASE("GitHub per-key fetch — the class shim resolves live-cfg credentials") {
    JiraCatalogHttpFixture fx;
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const ViewsStore views;

    SUBCASE("cleared live PAT is Auth (no ctor fallback)") {
        TrackerConfig cfg = GitHubConfig(fx);
        cfg.GitHubPat.clear();
        const auto r = client.FetchIssuesForKeys(cfg, {"o/r#1"}, views);
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("good key round-trips through the loopback") {
        fx.ScriptJson("/repos/o/r/issues/4", nlohmann::json{{"number", 4}, {"title", "four"}, {"state", "open"}});
        const auto r = client.FetchIssuesForKeys(GitHubConfig(fx), {"o/r#4"}, views);
        REQUIRE(r.has_value());
        REQUIRE(r.value().size() == 1);
        CHECK(r.value()[0].id == "o/r#4");
    }
}

TEST_CASE("GitHub ListProjects — paginated /user/repos → owner/repo picker rows") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    {
        // ListProjects is cfg-less (interface has no cfg parameter) — persist the
        // loopback config into the guard's private dir so ResolveAuth finds it.
        TrackerConfig cfg = ConfigManager::Load();
        cfg.TrackerType = "github";
        cfg.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
        cfg.GitHubPat = "loopback-pat";
        ConfigManager::Save(cfg);
    }
    GitHubClient client("http://bogus.invalid", "ctor-pat");

    SUBCASE("short page ends the walk; rows carry full_name as key and displayName") {
        fx.ScriptJson("/user/repos", nlohmann::json::array({nlohmann::json{{"id", 42}, {"full_name", "acme/widgets"}},
                                                            nlohmann::json{{"id", 7}, {"full_name", "acme/tools"}}}));
        const std::vector<RemoteProject> projects = client.ListProjects();
        REQUIRE(projects.size() == 2);
        CHECK(projects[0].id == "42");
        CHECK(projects[0].key == "acme/widgets"); // feeds IssueDraft::ProjectKey
        CHECK(projects[1].displayName == "acme/tools");
        CHECK(fx.RequestCount("/user/repos") == 1); // 2 < per_page → no second page requested
    }
    SUBCASE("an HTTP error degrades to an empty list (picker falls back to configured repo)") {
        fx.ScriptStatus("/user/repos", 401);
        CHECK(client.ListProjects().empty());
    }
    SUBCASE("a cleared PAT fails fast without HTTP") {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.GitHubPat.clear();
        ConfigManager::Save(cfg);
        CHECK(client.ListProjects().empty());
        CHECK(fx.RequestCount("/user/repos") == 0);
    }
    SUBCASE("typed: a 401 keeps Auth and GitHub's message; the picker can tell it from no repos") {
        fx.ScriptStatus("/user/repos", 401);
        const auto listed = client.ListProjectsTyped();
        REQUIRE_FALSE(static_cast<bool>(listed));
        CHECK(listed.error().Kind == TrackerErrorKind::Auth);
        CHECK(listed.error().Detail.find("HTTP 401") != std::string::npos);
    }
    SUBCASE("typed: an unreachable host is Transport (offline, not empty)") {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.GitHubBaseUrl = "http://127.0.0.1:9";
        ConfigManager::Save(cfg);
        const auto listed = client.ListProjectsTyped();
        REQUIRE_FALSE(static_cast<bool>(listed));
        CHECK(listed.error().Kind == TrackerErrorKind::Transport);
    }
}

TEST_CASE("GitHub activity feed — a rejected or unreadable events page is a classified error") {
    JiraCatalogHttpFixture fx;
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const TrackerConfig cfg = GitHubConfig(fx);
    const std::string eventsPath = "/repos/o/r/issues/events";
    TrackerActivityProgress progress;
    const auto fetch = [&]() {
        return client.FetchUserActivity(cfg, "octocat", "2026-01-01", "2026-01-31", "o/r", progress);
    };

    SUBCASE("403 is Auth and names the request and the status") {
        fx.ScriptStatus(eventsPath, 403);
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
        CHECK(r.error().HttpStatus == 403);
        CHECK(r.error().Detail == "issue-events fetch failed: HTTP 403");
    }
    SUBCASE("a 2xx other than 200 is never Ok") {
        fx.ScriptStatus(eventsPath, 202);
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Unknown);
        CHECK(r.error().HttpStatus == 202);
    }
    SUBCASE("invalid JSON is Parse") {
        fx.ScriptRaw(eventsPath, 200, "<html>", "text/html", "GET");
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Parse);
        CHECK(r.error().Detail.find("issue-events") == 0);
        CHECK(r.error().Detail.find("parse error: ") != std::string::npos);
    }
    SUBCASE("a body that is not an array is Parse") {
        fx.ScriptJson(eventsPath, nlohmann::json{{"message", "moved"}});
        const auto r = fetch();
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Parse);
        CHECK(r.error().Detail == "issue-events: expected array.");
    }
}

TEST_CASE("GitHub streamed fetch — a cancel drops the batch, a failed page fills the summary") {
    JiraCatalogHttpFixture fx;
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const TrackerConfig cfg = GitHubConfig(fx);
    int batches = 0;
    const auto onBatch = [&batches](std::vector<CachedTicket>&&) { ++batches; };

    SUBCASE("cancelled before the first page: no request, no error, no full sync (#2919)") {
        fx.ScriptJson("/graphql", SinglePageSearch(), "POST");
        const TrackerIssueFetchSummary summary =
            client.FetchIssuesStreamed(onBatch, []() { return true; }, &cfg, nullptr);
        CHECK(batches == 0);
        CHECK(fx.RequestCount("/graphql") == 0);
        CHECK(summary.FetchError.empty());
        CHECK_FALSE(summary.FullSyncCompleted);
    }
    SUBCASE("cancelled while the page is on its way: the page is not posted") {
        std::atomic<bool> cancelled{false};
        fx.ScriptHandler(
            "/graphql",
            [&cancelled](const httplib::Request&) {
                cancelled = true;
                return SinglePageSearch();
            },
            "POST");
        const TrackerIssueFetchSummary summary =
            client.FetchIssuesStreamed(onBatch, [&cancelled]() { return cancelled.load(); }, &cfg, nullptr);
        CHECK(batches == 0);
        CHECK_FALSE(summary.FullSyncCompleted);
    }
    SUBCASE("401: error text and its kind reach the summary") {
        fx.ScriptStatus("/graphql", 401, "POST");
        const TrackerIssueFetchSummary summary =
            client.FetchIssuesStreamed(onBatch, []() { return false; }, &cfg, nullptr);
        CHECK(batches == 0);
        CHECK_FALSE(summary.FullSyncCompleted);
        CHECK_FALSE(summary.FetchError.empty());
        CHECK(summary.Error.Kind == TrackerErrorKind::Auth);
    }
}

TEST_CASE("GitHub changed-since probe — a complete list with a warning is used, a cut one is refused (#2941)") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg = GitHubConfig(fx);
    cfg.JqlQuery = "status = open ORDER BY updated DESC"; // the dropped ORDER BY is a warning
    GitHubClient client("http://bogus.invalid", "pat");
    const auto probe = [&]() {
        return client.FetchIssuesChangedSince(cfg, ViewsStore(), std::chrono::seconds(120), {});
    };
    SUBCASE("complete") {
        fx.ScriptJson("/graphql", SinglePageSearch(), "POST");
        const auto changed = probe();
        REQUIRE(changed.has_value());
        REQUIRE(changed.value().size() == 1u);
        CHECK(changed.value()[0].id == "o/r#5");
    }
    SUBCASE("cut short: the next page has no cursor") {
        nlohmann::json page = SinglePageSearch();
        page["data"]["search"]["pageInfo"]["hasNextPage"] = true;
        fx.ScriptJson("/graphql", page, "POST");
        CHECK_FALSE(probe().has_value());
    }
}

namespace {

// One changed-since monitor cycle (Sync/ChangeMonitorRosterProbe.h) of a real client at the loopback.
struct GitHubMonitorCycle {
    bool Applied = false;
    bool AddNewRows = false;
    std::vector<CachedTicket> Fetched;
    std::vector<smatchet::MembershipRemovalVerdict> Verdicts;

    GitHubMonitorCycle(TrackerConfig cfg, const std::string& query, const std::vector<std::string>& residentKeys) {
        cfg.JqlQuery = query;
        GitHubClient client("http://bogus.invalid", "ctor-pat");
        Applied =
            smatchet::sync::RunChangeProbeCycle(client, cfg, ViewsStore(), /*useRoster=*/false, {}, residentKeys,
                                                std::chrono::seconds(120), {}, "pane", Fetched, Verdicts, AddNewRows);
    }
};

const std::string kMonitorSearchPath = "/graphql";
const std::string kMonitorCommitsPath = "/repos/o/r/commits";

// The view holds issue 5 and one new commit; issue 9 was closed, issue 10 was deleted.
void ScriptMonitorCycle(JiraCatalogHttpFixture& fx) {
    fx.ScriptJson(kMonitorSearchPath, SinglePageSearch(), "POST");
    fx.ScriptJson(kMonitorCommitsPath,
                  nlohmann::json::array({nlohmann::json{{"sha", "newsha"}, {"commit", {{"message", "m"}}}}}));
    fx.ScriptJson("/repos/o/r/issues/9", nlohmann::json{{"number", 9}, {"title", "nine"}, {"state", "closed"}});
    fx.ScriptRaw("/repos/o/r/issues/10", 404, "{}", "application/json");
}

} // namespace

TEST_CASE("GitHub change monitor — an issue that left the view is reported, with or without commit rows") {
    JiraCatalogHttpFixture fx;
    ScriptMonitorCycle(fx);
    const std::vector<std::string> queries{"is:issue is:open", "type:all is:open", "type = any", "type:all"};
    for (const std::string& query : queries) {
        CAPTURE(query);
        const GitHubMonitorCycle cycle(GitHubConfig(fx), query, {"o/r#5", "o/r#9", "o/r#10"});
        CHECK(cycle.Applied);
        CHECK_FALSE(cycle.AddNewRows);
        REQUIRE_FALSE(cycle.Fetched.empty());
        CHECK(cycle.Fetched[0].id == "o/r#5");
        REQUIRE(cycle.Verdicts.size() == 2);
        CHECK(cycle.Verdicts[0].issueKey == "o/r#9");
        CHECK(cycle.Verdicts[0].stillExists);
        CHECK(cycle.Verdicts[1].issueKey == "o/r#10");
        CHECK_FALSE(cycle.Verdicts[1].stillExists);
    }
}

TEST_CASE("GitHub change monitor — an unreachable tracker skips the cycle and removes nothing") {
    TrackerConfig cfg = GitHubConfigOnPort(1); // a closed port; one that was just released could be taken again
    const std::vector<std::string> queries{"is:issue is:open", "type:all"};
    for (const std::string& query : queries) {
        CAPTURE(query);
        const GitHubMonitorCycle cycle(cfg, query, {"o/r#5", "o/r@oldsha"});
        CHECK_FALSE(cycle.Applied);
        CHECK(cycle.Fetched.empty());
        CHECK(cycle.Verdicts.empty());

        cfg.JqlQuery = query;
        GitHubClient client("http://bogus.invalid", "ctor-pat");
        const auto probe = client.FetchIssuesChangedSince(cfg, ViewsStore(), std::chrono::seconds(120), {});
        REQUIRE_FALSE(probe);
        CHECK(probe.error().Kind == TrackerErrorKind::Transport);
    }
}

TEST_CASE("GitHub change monitor — a commit that left the latest page is not removed (#3022)") {
    JiraCatalogHttpFixture fx;
    ScriptMonitorCycle(fx);

    SUBCASE("mixed views: only the issue is reported, and the probe asks for no commits") {
        // More old commits than one cycle may probe: they must not keep the issue from being looked at.
        std::vector<std::string> resident{"o/r#5"};
        for (std::size_t i = 0; i <= smatchet::sync::kMaxVanishedProbesPerCycle; ++i) {
            resident.push_back("o/r@old" + std::to_string(i));
        }
        resident.push_back("o/r#9");
        const std::vector<std::string> queries{"type:all state:open", "type:any state:closed", "type:all",
                                               "type:all is:open"};
        for (const std::string& query : queries) {
            CAPTURE(query);
            const int commitRequestsBefore = fx.RequestCount(kMonitorCommitsPath);
            const GitHubMonitorCycle cycle(GitHubConfig(fx), query, resident);
            CHECK(cycle.Applied);
            CHECK(cycle.Fetched.size() == 1); // the issue, no commit row
            CHECK(cycle.Verdicts.size() == 1);
            CHECK((!cycle.Verdicts.empty() && cycle.Verdicts[0].issueKey == "o/r#9"));
            CHECK(fx.RequestCount(kMonitorCommitsPath) == commitRequestsBefore + 1); // the key list only
        }
    }
    SUBCASE("a view of commits only has nothing to probe: skipped without a request") {
        const std::vector<std::string> queries{"type:commit", "type = commit", "type:commit state:open"};
        for (const std::string& query : queries) {
            CAPTURE(query);
            const GitHubMonitorCycle cycle(GitHubConfig(fx), query, {"o/r@oldsha"});
            CHECK_FALSE(cycle.Applied);
            CHECK(cycle.Verdicts.empty());
        }
        CHECK(fx.RequestCount(kMonitorSearchPath) == 0);
        CHECK(fx.RequestCount(kMonitorCommitsPath) == 0);
    }
}

TEST_CASE("GitHubClient::FetchLabels — reads the pages of the project's own repository") {
    JiraCatalogHttpFixture fx;
    GitHubClient client("http://bogus.invalid", "pat");
    const TrackerConfig cfg = GitHubConfig(fx);
    const char* const path = "/repos/other/repo/labels";
    SUBCASE("a full page is followed by the next one") {
        fx.ScriptHandler(path, [](const httplib::Request& req) {
            nlohmann::json rows = nlohmann::json::array();
            const std::string page = req.get_param_value("page");
            for (int i = 0; i < (page == "1" ? 100 : 1); ++i) {
                rows.push_back(nlohmann::json{{"name", "p" + page + "-" + std::to_string(i)}});
            }
            return rows;
        });
        const auto labels = client.FetchLabels(cfg, "other/repo");
        REQUIRE(labels.has_value());
        REQUIRE(labels.value().size() == 101);
        CHECK(labels.value().back() == "p2-0");
        CHECK(fx.RequestCount(path) == 2);
    }
    SUBCASE("a server error is not an empty list") {
        fx.ScriptStatus(path, 404);
        const auto labels = client.FetchLabels(cfg, "other/repo");
        REQUIRE_FALSE(labels.has_value());
        CHECK(labels.error().Kind == TrackerErrorKind::NotFound);
    }
    SUBCASE("a project key that is no repository asks nothing") {
        const auto labels = client.FetchLabels(cfg, "not-a-repository");
        REQUIRE_FALSE(labels.has_value());
        CHECK(labels.error().Kind == TrackerErrorKind::InvalidRequest);
    }
}

TEST_CASE("GitHubClient: the search page of a query") {
    const GitHubClient client("http://bogus.invalid", "pat");
    TrackerConfig cfg;
    cfg.GitHubBaseUrl = "https://api.github.com";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    cfg.Domain = "acme.atlassian.net"; // a configured Jira site must not leak into the address

    CHECK(client.BuildQueryBrowseUrl(cfg, "status = Open") ==
          "https://github.com/search?q=repo%3Ao%2Fr%20is%3Aopen&type=issues");
    CHECK(client.BuildQueryBrowseUrl(cfg, "type:pr") ==
          "https://github.com/search?q=repo%3Ao%2Fr%20is%3Apr&type=pullrequests");
    CHECK(client.BuildQueryBrowseUrl(cfg, "is:merged") ==
          "https://github.com/search?q=repo%3Ao%2Fr%20is%3Amerged&type=pullrequests");
    CHECK(client.BuildQueryBrowseUrl(cfg, "type:all") == "https://github.com/search?q=repo%3Ao%2Fr&type=issues");
    CHECK(client.BuildQueryBrowseUrl(cfg, "key = \"o/r#7\"") == "https://github.com/o/r/issues/7");
    CHECK(client.BuildQueryBrowseUrl(cfg, "key in (\"o/r#7\",\"o/r#8\")") ==
          "https://github.com/search?q=repo%3Ao%2Fr&type=issues");
    CHECK(client.BuildQueryBrowseUrl(cfg, "type:commit").empty());
    CHECK(client.BuildQueryBrowseUrl(cfg, "").empty());
    CHECK(client.BuildQueryBrowseUrl(cfg, "labels = \"unclosed").empty());

    cfg.GitHubBaseUrl = "https://git.acme.com/api/v3";
    CHECK(client.BuildQueryBrowseUrl(cfg, "status = Open") ==
          "https://git.acme.com/search?q=repo%3Ao%2Fr%20is%3Aopen&type=issues");
}

TEST_CASE("GitHubClient: the query for one issue") {
    const GitHubClient client("http://bogus.invalid", "pat");
    CHECK(client.BuildIssueKeyQuery("o/r#7") == "key = \"o/r#7\"");
    CHECK(client.BuildIssueKeyQuery("o/r@a1b2c3d4").empty()); // a commit row
    CHECK(client.BuildIssueKeyQuery("PROJ-1").empty());
}

TEST_CASE("GitHub teams of a person - one question per team") {
    std::atomic<bool> gaveUp{false}; // before the fixture, whose server thread uses it until it is joined
    const std::function<bool()> cancelled = [&gaveUp]() { return gaveUp.load(); };
    JiraCatalogHttpFixture fx;
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const TrackerConfig cfg = GitHubConfig(fx);
    nlohmann::json teams = nlohmann::json::array();
    for (const char* name : {"Core", "Docs", "Ops"}) {
        nlohmann::json team = nlohmann::json::object();
        team["name"] = name;
        team["slug"] = std::string(1, static_cast<char>(name[0] - 'A' + 'a')) + (name + 1);
        teams.push_back(std::move(team));
    }
    fx.ScriptJson("/orgs/o/teams", teams);
    fx.ScriptJson("/orgs/o/teams/core/memberships/octocat", nlohmann::json::object());
    fx.ScriptStatus("/orgs/o/teams/docs/memberships/octocat", 404); // not a member
    fx.ScriptJson("/orgs/o/teams/ops/memberships/octocat", nlohmann::json::object());

    SUBCASE("the teams with a membership are listed") {
        const auto names = client.FetchUserGroupNames(cfg, "octocat");
        REQUIRE(names.has_value());
        CHECK(names.value() == std::vector<std::string>{"Core", "Ops"});
    }
    SUBCASE("a refused question is an error, not a shorter list, and ends the round") {
        fx.ScriptStatus("/orgs/o/teams/docs/memberships/octocat", 401);
        const auto names = client.FetchUserGroupNames(cfg, "octocat");
        REQUIRE_FALSE(names.has_value());
        CHECK(names.error().Kind == TrackerErrorKind::Auth);
        CHECK(fx.RequestCount("/orgs/o/teams/ops/memberships/octocat") == 0);
    }
    SUBCASE("a bad token on the list of teams is an error, not no teams") {
        fx.ScriptStatus("/orgs/o/teams", 401);
        const auto names = client.FetchUserGroupNames(cfg, "octocat");
        REQUIRE_FALSE(names.has_value());
        CHECK(names.error().Kind == TrackerErrorKind::Auth);
        const auto members = client.FetchGroupMembers(cfg, "Core");
        REQUIRE_FALSE(members.has_value());
        CHECK(members.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("members: refused is an error, withheld is empty") {
        fx.ScriptStatus("/orgs/o/teams/core/members", 401);
        const auto refused = client.FetchGroupMembers(cfg, "Core");
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().Kind == TrackerErrorKind::Auth);
        fx.ScriptStatus("/orgs/o/teams/core/members", 403);
        const auto withheld = client.FetchGroupMembers(cfg, "Core");
        REQUIRE(withheld.has_value());
        CHECK(withheld.value().empty());
    }
    SUBCASE("a used-up request limit is an error, not a withheld list") {
        const httplib::Headers usedUp = {{"X-RateLimit-Remaining", "0"}};
        fx.ScriptRaw("/orgs/o/teams/core/members", 403, "{}", "application/json", "GET", usedUp);
        const auto members = client.FetchGroupMembers(cfg, "Core");
        REQUIRE_FALSE(members.has_value());
        CHECK(members.error().Kind == TrackerErrorKind::RateLimited);
        fx.ScriptRaw("/orgs/o/teams", 403, "{}", "application/json", "GET", usedUp);
        const auto names = client.FetchUserGroupNames(cfg, "octocat");
        REQUIRE_FALSE(names.has_value());
        CHECK(names.error().Kind == TrackerErrorKind::RateLimited);
    }
    SUBCASE("a connection lost in the middle is an error") {
        fx.ScriptHandler("/orgs/o/teams/core/memberships/octocat", [&fx](const httplib::Request&) {
            fx.StopListening();
            return nlohmann::json::object();
        });
        const auto names = client.FetchUserGroupNames(cfg, "octocat");
        REQUIRE_FALSE(names.has_value());
        CHECK(names.error().Kind == TrackerErrorKind::Transport);
    }
    SUBCASE("a cancel ends the round, even when an activity read starts after it") {
        TrackerActivityProgress progress;
        std::promise<bool> laterRead;
        std::future<bool> laterReadOk = laterRead.get_future();
        fx.ScriptJson("/repos/o/r/issues/events", nlohmann::json::array());
        fx.ScriptHandler("/orgs/o/teams/core/memberships/octocat", [&](const httplib::Request&) {
            gaveUp.store(true);
            laterRead.set_value(
                client.FetchUserActivity(cfg, "octocat", "2026-01-01", "2026-01-31", "o/r", progress).has_value());
            return nlohmann::json::object();
        });
        const auto names = client.FetchUserGroupNames(cfg, "octocat", cancelled);
        // The cancelled read can return first; the handler still uses the client and the server.
        REQUIRE(fx.RequestCount("/orgs/o/teams/core/memberships/octocat") == 1); // else get() has no end
        CHECK(laterReadOk.get());
        REQUIRE_FALSE(names.has_value());
        CHECK(names.error().Kind == TrackerErrorKind::Cancelled);
        CHECK(fx.RequestCount("/orgs/o/teams/docs/memberships/octocat") == 0);
    }
    SUBCASE("a cancel while the list of teams is read") {
        fx.ScriptHandler("/orgs/o/teams", [&gaveUp, teams](const httplib::Request&) {
            gaveUp.store(true);
            return teams;
        });
        const auto names = client.FetchUserGroupNames(cfg, "octocat", cancelled);
        REQUIRE_FALSE(names.has_value());
        CHECK(names.error().Kind == TrackerErrorKind::Cancelled);
        CHECK(fx.RequestCount("/orgs/o/teams/core/memberships/octocat") == 0);
        gaveUp.store(false);
        const auto members = client.FetchGroupMembers(cfg, "Core", cancelled);
        REQUIRE_FALSE(members.has_value());
        CHECK(members.error().Kind == TrackerErrorKind::Cancelled);
        CHECK(fx.RequestCount("/orgs/o/teams/core/members") == 0);
    }
    SUBCASE("a cancel while the members are read") {
        fx.ScriptHandler("/orgs/o/teams/core/members", [&gaveUp](const httplib::Request&) {
            gaveUp.store(true);
            return nlohmann::json::array();
        });
        const auto members = client.FetchGroupMembers(cfg, "Core", cancelled);
        REQUIRE_FALSE(members.has_value());
        CHECK(members.error().Kind == TrackerErrorKind::Cancelled);
    }
    SUBCASE("the end of an activity read does not end the reads of another window") {
        fx.ScriptHandler("/orgs/o/teams", [&client, teams](const httplib::Request&) {
            client.ClearUserActivity();
            return teams;
        });
        const auto names = client.FetchUserGroupNames(cfg, "octocat");
        REQUIRE(names.has_value());
        CHECK(names.value().size() == 2);
    }
    SUBCASE("a cancelled activity read is no feed") {
        TrackerActivityProgress progress;
        fx.ScriptHandler("/repos/o/r/issues/events", [&client](const httplib::Request&) {
            client.ClearUserActivity();
            return nlohmann::json::array();
        });
        const auto feed = client.FetchUserActivity(cfg, "octocat", "2026-01-01", "2026-01-31", "o/r", progress);
        REQUIRE_FALSE(feed.has_value());
        CHECK(feed.error().Kind == TrackerErrorKind::Cancelled);
    }
}
