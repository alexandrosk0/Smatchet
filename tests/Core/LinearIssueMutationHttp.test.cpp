// TEST_COVERAGE_GAP_MAP.md Tier 2 (coverage-gap-tier2-backend-shell-fixtures.md Slice 3) —
// fixture coverage for the `LinearIssueMutation.cpp` write shell: the identifier→UUID
// resolve hop that fronts every write, issueUpdate / issueCreate / commentCreate
// orchestration, and the error taxonomy. A real `LinearClient` is driven at an
// in-process httplib loopback over real cpr HTTP. The cfg-less paths (UpdateIssueFields /
// CreateIssue) resolve from on-disk ConfigManager, so those cases run under TestEnvGuard
// with the loopback config saved to the guard's private dir. Characterization tests —
// they pin CURRENT behaviour of the shipped shell.

#include "AuditEventWindow.h"
#include "HttpRequestCapture.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearClient.h"
#include "TestEnvGuard.h"
#include "TrackerFieldSchema.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using smatchet_tests::HttpRequestCapture;

namespace {

const std::string kGraphQlPath = "/graphql";
constexpr const char* kIssueUuid = "33333333-aaaa-bbbb-cccc-000000000003";

std::string LoopbackGraphQlUrl(const JiraCatalogHttpFixture& fx) {
    return "http://127.0.0.1:" + std::to_string(fx.Port()) + kGraphQlPath;
}

// The cfg-less paths read ConfigManager::Load() per request — persist a Linear config pointed at
// `baseUrl` into the TestEnvGuard-redirected dir so they resolve to it.
TrackerConfig SaveLinearConfig(const std::string& baseUrl) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearBaseUrl = baseUrl;
    cfg.LinearApiKey = "fixture-key";
    ConfigManager::Save(cfg);
    return cfg;
}

void SaveLoopbackLinearConfig(const JiraCatalogHttpFixture& fx) { SaveLinearConfig(LoopbackGraphQlUrl(fx)); }

// A closed port: cpr fails to connect (status 0), which is how an unreachable Linear looks.
TrackerConfig SaveUnreachableLinearConfig() { return SaveLinearConfig("http://127.0.0.1:1/graphql"); }

// One handler for the whole GraphQL surface: branch on the posted document so the
// resolve hop and the mutation land distinct scripted responses. Captures every body
// for on-test-thread wire-shape assertions.
struct LinearGraphQlScript {
    HttpRequestCapture Capture;
    nlohmann::json ResolveResponse = nlohmann::json{{"data", {{"issue", {{"id", kIssueUuid}}}}}};
    nlohmann::json MutationResponse;

    void Install(JiraCatalogHttpFixture& fx) {
        fx.ScriptHandler(
            kGraphQlPath,
            [this](const httplib::Request& req) {
                Capture.Push(req.body);
                const nlohmann::json body = nlohmann::json::parse(req.body, nullptr, false);
                const std::string doc = body.is_object() ? body.value("query", std::string()) : std::string();
                if (doc.find("issueUpdate") != std::string::npos || doc.find("issueCreate") != std::string::npos ||
                    doc.find("commentCreate") != std::string::npos) {
                    return MutationResponse;
                }
                return ResolveResponse;
            },
            "POST");
    }
};

nlohmann::json MutationOk(const char* mutationName, const nlohmann::json& issue = nlohmann::json::object()) {
    return nlohmann::json{{"data", {{mutationName, {{"success", true}, {"issue", issue}}}}}};
}

} // namespace

TEST_CASE("Linear update — resolve hop + issueUpdate wire shape and error taxonomy") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;

    SUBCASE("missing API key fails fast with zero HTTP calls (TestEnvGuard default config)") {
        LinearClient client(LoopbackGraphQlUrl(fx), "");
        const TrackerError err = client.UpdateIssueFields("ENG-123", nlohmann::json{{"title", "x"}});
        CHECK(err.Kind == TrackerErrorKind::Auth);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
    }

    SaveLoopbackLinearConfig(fx);
    LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");

    SUBCASE("empty IssueUpdateInput is InvalidRequest before any HTTP") {
        const TrackerError err = client.UpdateIssueFields("ENG-123", nlohmann::json::object());
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
    }
    SUBCASE("happy path: identifier resolves to the UUID, issueUpdate carries it + the input") {
        LinearGraphQlScript script;
        script.MutationResponse = MutationOk("issueUpdate");
        script.Install(fx);
        const nlohmann::json input = {{"title", "renamed"}};
        const TrackerError err = client.UpdateIssueFields("ENG-123", input);
        CHECK(err.IsOk());
        CHECK(fx.RequestCount(kGraphQlPath) == 2); // resolve + mutation, in that order
        const std::vector<std::string> bodies = script.Capture.Snapshot();
        REQUIRE(bodies.size() == 2);
        const nlohmann::json resolve = nlohmann::json::parse(bodies[0]);
        CHECK(resolve["variables"]["id"].get<std::string>() == "ENG-123");
        const nlohmann::json update = nlohmann::json::parse(bodies[1]);
        CHECK(update["variables"]["id"].get<std::string>() == kIssueUuid);
        CHECK(update["variables"]["input"] == input);
    }
    SUBCASE("UpdateField (interface default): the one-field IssueUpdateInput reaches issueUpdate") {
        LinearGraphQlScript script;
        script.MutationResponse = MutationOk("issueUpdate");
        script.Install(fx);
        TrackerField summary;
        summary.Id = "summary";
        const TrackerError err = client.UpdateField("ENG-123", summary, {"renamed"});
        CHECK(err.IsOk());
        CHECK(fx.RequestCount(kGraphQlPath) == 2); // resolve + mutation, in that order
        const std::vector<std::string> bodies = script.Capture.Snapshot();
        REQUIRE(bodies.size() == 2);
        CHECK(nlohmann::json::parse(bodies[0])["variables"]["id"].get<std::string>() == "ENG-123");
        const nlohmann::json update = nlohmann::json::parse(bodies[1]);
        CHECK(update["variables"]["id"].get<std::string>() == kIssueUuid);
        CHECK(update["variables"]["input"] == nlohmann::json{{"title", "renamed"}});
    }
    SUBCASE("UpdateField on a field Linear cannot edit fails before any HTTP") {
        TrackerField resolution;
        resolution.Id = "resolution";
        const TrackerError err = client.UpdateField("ENG-123", resolution, {"Done"});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
    }
    SUBCASE("unknown identifier: resolve returns no issue → InvalidRequest naming it") {
        LinearGraphQlScript script;
        script.ResolveResponse = nlohmann::json{{"data", {{"issue", nullptr}}}};
        script.Install(fx);
        const TrackerError err = client.UpdateIssueFields("ENG-999", nlohmann::json{{"title", "x"}});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("ENG-999") != std::string::npos);
        CHECK(fx.RequestCount(kGraphQlPath) == 1); // the mutation never fires
    }
    SUBCASE("issueUpdate success=false is surfaced as the stable message") {
        LinearGraphQlScript script;
        script.MutationResponse = nlohmann::json{{"data", {{"issueUpdate", {{"success", false}}}}}};
        script.Install(fx);
        const TrackerError err = client.UpdateIssueFields("ENG-123", nlohmann::json{{"title", "x"}});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail == "Linear issueUpdate returned success=false");
    }
    SUBCASE("GraphQL errors[] on the mutation is surfaced with the joined message") {
        LinearGraphQlScript script;
        script.MutationResponse = nlohmann::json{{"errors", {{{"message", "Field input is invalid"}}}}};
        script.Install(fx);
        const TrackerError err = client.UpdateIssueFields("ENG-123", nlohmann::json{{"title", "x"}});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail == "Field input is invalid");
    }
}

TEST_CASE("Linear update — a failure keeps its HTTP kind so an offline edit can be queued") {
    // Quality Pillar 6 (offline-first S6): UpdateIssueFields used to report every failure as
    // InvalidRequest, so an edit made while Linear was unreachable was never retryable and never
    // reached the offline queue. issueUpdate is a set-replace, so replaying it is safe.
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;

    SUBCASE("unreachable host is Transport (retryable)") {
        const TrackerConfig cfg = SaveUnreachableLinearConfig();
        LinearClient client(cfg.LinearBaseUrl, cfg.LinearApiKey);
        const TrackerError err = client.UpdateIssueFields("ENG-123", nlohmann::json{{"title", "x"}});
        CHECK(err.Kind == TrackerErrorKind::Transport);
        CHECK(err.IsRetryable());
    }
    SUBCASE("HTTP 503 on the resolve hop is ServerError (retryable); the mutation never fires") {
        SaveLoopbackLinearConfig(fx);
        fx.ScriptStatus(kGraphQlPath, 503, "POST");
        LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
        const TrackerError err = client.UpdateIssueFields("ENG-123", nlohmann::json{{"title", "x"}});
        CHECK(err.Kind == TrackerErrorKind::ServerError);
        CHECK(err.IsRetryable());
    }
    SUBCASE("HTTP 401 stays a non-retryable Auth error") {
        SaveLoopbackLinearConfig(fx);
        fx.ScriptStatus(kGraphQlPath, 401, "POST");
        LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
        const TrackerError err = client.UpdateIssueFields("ENG-123", nlohmann::json{{"title", "x"}});
        CHECK(err.Kind == TrackerErrorKind::Auth);
        CHECK_FALSE(err.IsRetryable());
    }
}

TEST_CASE("Linear create — payload guard, identifier extraction, created-key-unknown") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackLinearConfig(fx);
    LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");

    SUBCASE("payload without teamId/title is InvalidRequest before any HTTP") {
        const auto created = client.CreateIssue(nlohmann::json{{"title", "no team"}});
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
    }
    SUBCASE("issueCreate returns the identifier the grid keys by") {
        LinearGraphQlScript script;
        script.MutationResponse =
            MutationOk("issueCreate", nlohmann::json{{"id", kIssueUuid}, {"identifier", "ENG-42"}});
        script.Install(fx);
        const nlohmann::json input = {{"teamId", "team-uuid"}, {"title", "new issue"}};
        const auto created = client.CreateIssue(input);
        REQUIRE(created.has_value());
        CHECK(created.value() == "ENG-42");
        // issueCreate needs no resolve hop — exactly one POST, carrying the input.
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
        const std::vector<std::string> bodies = script.Capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0])["variables"]["input"] == input);
    }
    SUBCASE("issueCreate success with no identifier is Ok(empty) — created-key-unknown") {
        LinearGraphQlScript script;
        script.MutationResponse = MutationOk("issueCreate");
        script.Install(fx);
        const auto created = client.CreateIssue(nlohmann::json{{"teamId", "t"}, {"title", "x"}});
        REQUIRE(created.has_value());
        CHECK(created.value().empty());
    }
}

TEST_CASE("Linear BuildCreatePayload — a configured team id wins, else the team key goes along") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackLinearConfig(fx);
    LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
    IssueDraft draft;
    draft.ProjectKey = "ENG";
    draft.FieldValues["summary"] = "new issue";
    TrackerConfig cfg = ConfigManager::Load();
    cfg.LinearTeamKey = "ENG";

    SUBCASE("a team id lands in the payload") {
        cfg.LinearTeamId = "team-uuid";
        ConfigManager::Save(cfg);
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        const nlohmann::json expected = {{"teamId", "team-uuid"}, {"title", "new issue"}};
        CHECK(payload.value() == expected);
    }
    SUBCASE("without a team id the draft's own team key is carried, before the configured one") {
        cfg.LinearTeamId.clear();
        cfg.LinearTeamKey = "OPS";
        ConfigManager::Save(cfg);
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        CHECK(payload.value() == nlohmann::json{{"__teamKey", "ENG"}, {"title", "new issue"}});
        draft.ProjectKey.clear();
        const auto fromConfig = client.BuildCreatePayload(draft, {});
        REQUIRE(fromConfig.has_value());
        CHECK(fromConfig.value() == nlohmann::json{{"__teamKey", "OPS"}, {"title", "new issue"}});
    }
    SUBCASE("no team at all is refused") {
        cfg.LinearTeamId.clear();
        cfg.LinearTeamKey.clear();
        draft.ProjectKey.clear();
        ConfigManager::Save(cfg);
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE_FALSE(payload.has_value());
        CHECK(payload.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(payload.error().Detail.find("Team") != std::string::npos); // not the missing-title refusal
    }
    CHECK(fx.RequestCount(kGraphQlPath) == 0); // building a payload never touches the network
}

TEST_CASE("Linear create through the pipeline — the team key becomes the team id, and no issue type is asked for") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackLinearConfig(fx);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.LinearTeamId.clear();
    ConfigManager::Save(cfg);
    LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
    IssueDraft draft;
    draft.ProjectKey = "ENG";
    draft.FieldValues["summary"] = "new issue";
    LinearGraphQlScript script; // its ResolveResponse answers the team lookup
    script.MutationResponse = MutationOk("issueCreate", nlohmann::json{{"id", kIssueUuid}, {"identifier", "ENG-42"}});
    const nlohmann::json teams = nlohmann::json::array({{{"id", "ops-uuid"}, {"key", "OPS"}},
                                                        {{"id", nullptr}, {"key", nullptr}},
                                                        {{"id", "eng-uuid"}, {"key", "ENG"}}});
    script.ResolveResponse = nlohmann::json{{"data", {{"teams", {{"nodes", teams}}}}}};
    bool queueable = false;
    std::string error;

    SUBCASE("the team is found: one lookup, then the create with its id") { script.Install(fx); }
    SUBCASE("no team has that key") {
        draft.ProjectKey = "NOPE";
        error = "'NOPE' was not found";
        script.Install(fx);
    }
    SUBCASE("Linear refuses the lookup") {
        script.ResolveResponse = nlohmann::json{{"errors", {{{"message", "teams: forbidden"}}}}};
        error = "teams: forbidden";
        script.Install(fx);
    }
    SUBCASE("the lookup answer is unreadable") {
        script.ResolveResponse = nlohmann::json{{"data", nullptr}};
        error = "unreadable";
        script.Install(fx);
    }
    SUBCASE("Linear is down during the lookup: the draft can wait in the offline queue") {
        fx.ScriptStatus(kGraphQlPath, 503, "POST");
        error = "HTTP 503";
        queueable = true;
    }

    const smatchet_tests::AuditEventWindow audit;
    const auto result = IssueCreatePipeline::Run(client, nullptr, "linear", draft, RequiredFieldSet(), {});
    CHECK(result.Ok == error.empty());
    CHECK(result.Error.find(error) != std::string::npos);
    CHECK(IsOfflineQueueableFailure(result) == queueable);
    CHECK_FALSE(IsAmbiguousCreateFailure(result)); // a failed lookup never reaches issueCreate
    const std::vector<std::string> bodies = script.Capture.Snapshot();
    if (error.empty()) {
        CHECK(result.IssueKey == "ENG-42");
        REQUIRE(bodies.size() == 2);
        CHECK(nlohmann::json::parse(bodies[1])["variables"]["input"] ==
              nlohmann::json{{"teamId", "eng-uuid"}, {"title", "new issue"}});
    } else {
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
    bool auditRead = false;
    const std::vector<nlohmann::json> failedCreates = audit.FailedResults("issue_create", auditRead);
    REQUIRE(auditRead);
    CHECK(failedCreates.size() == (error.empty() ? 0U : 1U));
}

TEST_CASE("Linear comment — resolve hop + commentCreate wire shape (markdown verbatim)") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg;
    cfg.LinearBaseUrl = LoopbackGraphQlUrl(fx);
    cfg.LinearApiKey = "live-key";
    // cfg-carrying path: ctor'd with a bogus URL to prove the live cfg wins (#979).
    LinearClient client("http://bogus.invalid", "ctor-key");

    SUBCASE("happy path posts commentCreate with the resolved UUID and the raw markdown") {
        LinearGraphQlScript script;
        script.MutationResponse = MutationOk("commentCreate");
        script.Install(fx);
        const TrackerError err = client.AddIssueCommentPlain(cfg, "ENG-123", "some **bold** text");
        CHECK(err.IsOk());
        CHECK(fx.RequestCount(kGraphQlPath) == 2);
        const std::vector<std::string> bodies = script.Capture.Snapshot();
        REQUIRE(bodies.size() == 2);
        const nlohmann::json comment = nlohmann::json::parse(bodies[1]);
        CHECK(comment["variables"]["input"]["issueId"].get<std::string>() == kIssueUuid);
        CHECK(comment["variables"]["input"]["body"].get<std::string>() == "some **bold** text");
    }
    SUBCASE("cleared live key is Auth even though the ctor snapshot had one (#979)") {
        cfg.LinearApiKey.clear();
        const TrackerError err = client.AddIssueCommentPlain(cfg, "ENG-123", "text");
        CHECK(err.Kind == TrackerErrorKind::Auth);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
    }
}

TEST_CASE("Linear comment — current gap: every failure reads as a rejected request, so none can be queued") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg;
    cfg.LinearBaseUrl = LoopbackGraphQlUrl(fx);
    cfg.LinearApiKey = "live-key";
    LinearClient client("http://bogus.invalid", "ctor-key");
    std::size_t expectedPosts = 1; // a failed lookup of the issue id stops before the comment

    SUBCASE("an unreachable host") {
        cfg.LinearBaseUrl = "http://127.0.0.1:1/graphql";
        expectedPosts = 0;
    }
    SUBCASE("HTTP 503 while finding the issue id") { fx.ScriptStatus(kGraphQlPath, 503, "POST"); }
    SUBCASE("an expired key (HTTP 401)") { fx.ScriptStatus(kGraphQlPath, 401, "POST"); }
    SUBCASE("HTTP 503 on the comment itself, which may have been posted") {
        fx.ScriptHandler(
            kGraphQlPath,
            [&fx](const httplib::Request&) {
                fx.ScriptStatus(kGraphQlPath, 503, "POST"); // answers the next POST
                return nlohmann::json{{"data", {{"issue", {{"id", kIssueUuid}}}}}};
            },
            "POST");
        expectedPosts = 2;
    }

    const TrackerError err = client.AddIssueCommentPlain(cfg, "ENG-123", "text");
    CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
    CHECK_FALSE(err.IsRetryable());
    CHECK_FALSE(err.Detail.empty());
    CHECK(static_cast<std::size_t>(fx.RequestCount(kGraphQlPath)) == expectedPosts);
}

TEST_CASE("Linear comment — GraphQL errors on a 200 are a rejection that carries Linear's message") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg;
    cfg.LinearBaseUrl = LoopbackGraphQlUrl(fx);
    cfg.LinearApiKey = "live-key";
    LinearClient client("http://bogus.invalid", "ctor-key");
    LinearGraphQlScript script;
    script.MutationResponse = nlohmann::json{{"errors", {{{"message", "comment: forbidden"}}}}};
    script.Install(fx);

    const TrackerError err = client.AddIssueCommentPlain(cfg, "ENG-123", "text");
    CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
    CHECK(err.Detail.find("comment: forbidden") != std::string::npos);
    CHECK(fx.RequestCount(kGraphQlPath) == 2);
}

TEST_CASE("Linear FetchFieldCatalog — the fields and options the grid can edit") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg;
    cfg.LinearBaseUrl = LoopbackGraphQlUrl(fx);
    cfg.LinearApiKey = "live-key";
    cfg.LinearTeamId = "team-uuid";
    LinearClient client("http://bogus.invalid", "ctor-key");
    const auto nodes = [](const nlohmann::json& node) {
        return nlohmann::json{{"nodes", nlohmann::json::array({node})}};
    };
    const nlohmann::json team = {{"id", "team-uuid"},
                                 {"key", "ENG"},
                                 {"name", "Eng"},
                                 {"states", nodes({{"id", "s1"}, {"name", "Todo"}, {"type", "unstarted"}})},
                                 {"labels", nodes({{"id", "l1"}, {"name", "bug"}})},
                                 {"members", nodes({{"id", "u1"}, {"name", "alice"}, {"displayName", "Alice"}})},
                                 {"projects", nodes({{"id", "p1"}, {"name", "Launch"}})}};
    HttpRequestCapture capture;
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture, team](const httplib::Request& req) {
            capture.Push(req.body);
            return nlohmann::json{{"data", {{"team", team}}}};
        },
        "POST");

    const auto catalog = client.FetchFieldCatalog(cfg, "ENG");
    REQUIRE(catalog.has_value());
    std::vector<std::string> ids;
    for (const TrackerField& field : catalog.value().Fields) {
        ids.push_back(field.Id);
        if (field.Id == "assignee") {
            CHECK(field.AllowedValues == std::vector<std::string>{"Alice"});
        }
    }
    // Current gap: no summary or description, although UpdateIssueFields can write both.
    CHECK(ids == std::vector<std::string>{"status", "assignee", "labels", "priority", "project"});
    // Current gap: no page size, so a long option list is cut at Linear's default page.
    REQUIRE(capture.Snapshot().size() == 1);
    const nlohmann::json request = nlohmann::json::parse(capture.Snapshot()[0]);
    CHECK(request["query"].get<std::string>().find("first:") == std::string::npos);
}

TEST_CASE("Linear FetchFieldCatalog — with only a team key, the team's id is looked up first") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg;
    cfg.LinearBaseUrl = LoopbackGraphQlUrl(fx);
    cfg.LinearApiKey = "live-key";
    cfg.LinearTeamKey = "OPS";
    LinearClient client("http://bogus.invalid", "ctor-key");
    std::string projectKey = "ENG";
    HttpRequestCapture capture;
    const nlohmann::json teams = nlohmann::json::array(
        {{{"id", "ops-uuid"}, {"key", "OPS"}, {"name", "Ops"}}, {{"id", "eng-uuid"}, {"key", "ENG"}, {"name", "Eng"}}});
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture, teams](const httplib::Request& req) {
            capture.Push(req.body);
            if (req.body.find("teams(") != std::string::npos) {
                return nlohmann::json{{"data", {{"teams", {{"nodes", teams}}}}}};
            }
            return nlohmann::json{{"data", {{"team", {{"id", "any"}, {"key", "ENG"}, {"name", "Eng"}}}}}};
        },
        "POST");

    SUBCASE("found: the second request asks for that team") {
        std::string teamId = "eng-uuid";
        SUBCASE("the view's own team wins") {}
        SUBCASE("else the configured key") {
            projectKey.clear();
            teamId = "ops-uuid";
        }
        REQUIRE(client.FetchFieldCatalog(cfg, projectKey).has_value());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 2);
        CHECK(nlohmann::json::parse(bodies[1])["variables"]["id"] == teamId);
    }
    SUBCASE("a failure stops before the catalog request and keeps its kind") {
        TrackerErrorKind kind = TrackerErrorKind::InvalidRequest;
        std::string detail = "no Linear team configured";
        int requests = 1;
        SUBCASE("Linear is down") {
            fx.ScriptStatus(kGraphQlPath, 503, "POST");
            kind = TrackerErrorKind::ServerError;
            detail = "HTTP 503";
        }
        SUBCASE("no team has that key: the error names it") {
            projectKey = "NOPE";
            detail = "'NOPE' was not found";
        }
        SUBCASE("no key at all") {
            projectKey.clear();
            cfg.LinearTeamKey.clear();
            requests = 0;
        }
        const auto catalog = client.FetchFieldCatalog(cfg, projectKey);
        REQUIRE_FALSE(catalog.has_value());
        CHECK(catalog.error().Kind == kind);
        CHECK(catalog.error().Detail.find(detail) != std::string::npos);
        CHECK(fx.RequestCount(kGraphQlPath) == requests);
    }
}

TEST_CASE("Linear ListProjectsTyped — teams on success; a failure keeps its kind") {
    // Quality Pillar 6 (offline-first S12): the project picker lists Linear teams; a failure used to be
    // an empty list, so an unreachable Linear read as "No projects found.".
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;

    SUBCASE("teams become picker rows") {
        SaveLoopbackLinearConfig(fx);
        fx.ScriptJson(
            kGraphQlPath,
            nlohmann::json{{"data", {{"teams", {{"nodes", {{{"id", "t-1"}, {"key", "ENG"}, {"name", "Eng"}}}}}}}}},
            "POST");
        LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
        const auto listed = client.ListProjectsTyped();
        REQUIRE(static_cast<bool>(listed));
        REQUIRE(listed.value().size() == 1u);
        CHECK(listed.value()[0].key == "ENG");
        CHECK(listed.value()[0].displayName == "Eng");
    }
    SUBCASE("GraphQL errors on a 200 are a failure carrying Linear's message, never an empty success") {
        SaveLoopbackLinearConfig(fx);
        fx.ScriptJson(kGraphQlPath, nlohmann::json{{"errors", {{{"message", "teams: forbidden"}}}}}, "POST");
        LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
        const auto listed = client.ListProjectsTyped();
        REQUIRE_FALSE(static_cast<bool>(listed));
        CHECK(listed.error().Detail.find("teams: forbidden") != std::string::npos);
    }
    SUBCASE("401 is Auth") {
        SaveLoopbackLinearConfig(fx);
        fx.ScriptStatus(kGraphQlPath, 401, "POST");
        LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
        const auto listed = client.ListProjectsTyped();
        REQUIRE_FALSE(static_cast<bool>(listed));
        CHECK(listed.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("an unreachable host is Transport") {
        const TrackerConfig cfg = SaveUnreachableLinearConfig();
        LinearClient client(cfg.LinearBaseUrl, cfg.LinearApiKey);
        const auto listed = client.ListProjectsTyped();
        REQUIRE_FALSE(static_cast<bool>(listed));
        CHECK(listed.error().Kind == TrackerErrorKind::Transport);
        CHECK(listed.error().IsRetryable());
    }
}

TEST_CASE("Linear holds one assignee, so an assignee edit needs no re-read") {
    CHECK_FALSE(LinearClient("", "").ReplacesAllAssignees());
}
