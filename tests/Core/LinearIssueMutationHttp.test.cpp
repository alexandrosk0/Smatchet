// TEST_COVERAGE_GAP_MAP.md Tier 2 (coverage-gap-tier2-backend-shell-fixtures.md Slice 3) —
// fixture coverage for the `LinearIssueMutation.cpp` write shell: the identifier→UUID
// resolve hop that fronts every write, issueUpdate / issueCreate / commentCreate
// orchestration, and the error taxonomy. A real `LinearClient` is driven at an
// in-process httplib loopback over real cpr HTTP. The cfg-less paths (UpdateIssueFields /
// CreateIssue) resolve from on-disk ConfigManager, so those cases run under TestEnvGuard
// with the loopback config saved to the guard's private dir. Characterization tests —
// they pin CURRENT behaviour of the shipped shell.

#include "AuditEventWindow.h"
#include "Config/CacheBackendKeyPure.h"
#include "DefaultTrackerBackendFactory.h"
#include "HttpRequestCapture.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "ITrackerBackend.h"
#include "JiraCatalogHttpFixture.h"
#include "LinearAccount.h"
#include "LinearClient.h"
#include "Persistence/FieldEditAuditSource.h"
#include "TestEnvGuard.h"
#include "TrackerFieldPayloadPure.h"
#include "TrackerFieldSchema.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <initializer_list>
#include <memory>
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
    SUBCASE("a key Linear repeats in its error is not shown, logged or audited") {
        SaveLoopbackLinearConfig(fx);
        fx.ScriptJson(
            kGraphQlPath,
            nlohmann::json{{"errors", {{{"message", "refused: invalid Authorization: lin_api_reflected1234567890"}}}}},
            "POST");
        LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
        const TrackerError err = client.UpdateIssueFields("ENG-123", nlohmann::json{{"title", "x"}});
        CHECK(err.Detail.find("refused") != std::string::npos);
        CHECK(err.Detail.find("lin_api_reflected") == std::string::npos);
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

TEST_CASE("Linear create — a reply that leaves open whether the issue was made is never safe to resend") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackLinearConfig(fx);
    LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
    const nlohmann::json input = {{"teamId", "t"}, {"title", "x"}};
    LinearGraphQlScript script;
    const nlohmann::json internalError = {{{"message", "Internal error"}}};

    SUBCASE("made, with an error about one field of the reply: a success") {
        script.MutationResponse = {{"data", {{"issueCreate", {{"success", true}, {"issue", nullptr}}}}},
                                   {"errors", internalError}};
        script.Install(fx);
        const auto created = client.CreateIssue(input);
        REQUIRE(created.has_value());
        CHECK(created.value().empty());
    }
    SUBCASE("Linear says the input is wrong: refused") {
        script.MutationResponse = {
            {"data", nullptr}, {"errors", {{{"message", "Title too long"}, {"extensions", {{"userError", true}}}}}}};
        script.Install(fx);
        const auto created = client.CreateIssue(input);
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(created.error().ProvablyNotApplied());
    }
    SUBCASE("may have been made") {
        SUBCASE("an internal error") { script.MutationResponse = {{"data", nullptr}, {"errors", internalError}}; }
        SUBCASE("an empty reply") { script.MutationResponse = nlohmann::json::object(); }
        SUBCASE("made, but the new issue could not be read back") {
            script.MutationResponse = {{"data", nullptr},
                                       {"errors",
                                        {{{"message", "no access"},
                                          {"path", {"issueCreate", "issue"}},
                                          {"extensions", {{"code", "FORBIDDEN"}, {"userError", true}}}}}}};
        }
        SUBCASE("success of another type") {
            script.MutationResponse = {{"data", {{"issueCreate", {{"success", nullptr}}}}}};
        }
        script.Install(fx);
        const auto created = client.CreateIssue(input);
        REQUIRE_FALSE(created.has_value());
        CHECK_FALSE(created.error().ProvablyNotApplied());
        CHECK_FALSE(created.error().RequestNotSent);
    }
    SUBCASE("HTTP 400 beside a payload that says it failed: refused") {
        const nlohmann::json reply = {{"data", {{"issueCreate", {{"success", false}}}}}, {"errors", internalError}};
        fx.ScriptRaw(kGraphQlPath, 400, reply.dump(), "application/json", "POST");
        const auto created = client.CreateIssue(input);
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::InvalidRequest);
    }
    SUBCASE("an unreadable reply and a 503 may have been made too, and are sent once") {
        SUBCASE("unreadable") { fx.ScriptRaw(kGraphQlPath, 200, "<html>", "text/html", "POST"); }
        SUBCASE("HTTP 400 beside a payload that says it ran") {
            const nlohmann::json reply = {{"data", {{"issueCreate", {{"success", true}}}}}, {"errors", internalError}};
            fx.ScriptRaw(kGraphQlPath, 400, reply.dump(), "application/json", "POST");
        }
        SUBCASE("503") { fx.ScriptStatus(kGraphQlPath, 503, "POST"); }
        const auto created = client.CreateIssue(input);
        REQUIRE_FALSE(created.has_value());
        CHECK_FALSE(created.error().ProvablyNotApplied());
        CHECK(fx.RequestCount(kGraphQlPath) == 1);
    }
}

TEST_CASE("Linear BuildCreatePayload — the configured team id is used for its own team, else the team key goes along") {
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
        error = "missing data.teams";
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

TEST_CASE("Linear comment — a failure keeps its kind, and says whether the comment may be there") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg;
    cfg.LinearBaseUrl = LoopbackGraphQlUrl(fx);
    cfg.LinearApiKey = "live-key";
    LinearClient client("http://bogus.invalid", "ctor-key");
    std::size_t expectedPosts = 1; // a failed lookup of the issue id stops before the comment
    TrackerErrorKind kind = TrackerErrorKind::ServerError;
    bool notApplied = true;

    SUBCASE("an unreachable host") {
        cfg.LinearBaseUrl = "http://127.0.0.1:1/graphql";
        expectedPosts = 0;
        kind = TrackerErrorKind::Transport;
    }
    SUBCASE("HTTP 503 while finding the issue id") { fx.ScriptStatus(kGraphQlPath, 503, "POST"); }
    SUBCASE("an expired key (HTTP 401)") {
        fx.ScriptStatus(kGraphQlPath, 401, "POST");
        kind = TrackerErrorKind::Auth;
    }
    SUBCASE("Linear's rate limit, which it reports as a GraphQL error with HTTP 400") {
        const nlohmann::json limited = {{"errors", {{{"message", "slow"}, {"extensions", {{"code", "RATELIMITED"}}}}}}};
        fx.ScriptRaw(kGraphQlPath, 400, limited.dump(), "application/json", "POST");
        kind = TrackerErrorKind::RateLimited;
    }
    SUBCASE("an answer to the comment that does not say whether it ran") {
        nlohmann::json answer = {{"data", {{"commentCreate", nullptr}}}};
        kind = TrackerErrorKind::Parse;
        SUBCASE("no payload") {}
        SUBCASE("an internal error") {
            answer["errors"] = {{{"message", "oops"}, {"extensions", {{"code", "INTERNAL_SERVER_ERROR"}}}}};
            kind = TrackerErrorKind::ServerError;
        }
        SUBCASE("a rate limit beside data, so the write had started") {
            answer["errors"] = {{{"message", "slow"}, {"extensions", {{"code", "RATELIMITED"}}}}};
            kind = TrackerErrorKind::ServerError;
        }
        SUBCASE("an access error beside data") {
            answer["errors"] = {{{"message", "no"}, {"extensions", {{"type", "forbidden"}}}}};
            kind = TrackerErrorKind::Unknown;
        }
        fx.ScriptHandler(
            kGraphQlPath,
            [answer](const httplib::Request& req) {
                return req.body.find("commentCreate") != std::string::npos
                           ? answer
                           : nlohmann::json{{"data", {{"issue", {{"id", kIssueUuid}}}}}};
            },
            "POST");
        expectedPosts = 2;
        notApplied = false;
    }
    SUBCASE("HTTP 503 on the comment itself, which may have been posted") {
        fx.ScriptHandler(
            kGraphQlPath,
            [&fx](const httplib::Request&) {
                fx.ScriptStatus(kGraphQlPath, 503, "POST"); // answers the next POST
                return nlohmann::json{{"data", {{"issue", {{"id", kIssueUuid}}}}}};
            },
            "POST");
        expectedPosts = 2;
        notApplied = false;
    }

    const TrackerError err = client.AddIssueCommentPlain(cfg, "ENG-123", "text");
    CHECK(err.Kind == kind);
    CHECK(err.ProvablyNotApplied() == notApplied);
    CHECK_FALSE(err.Detail.empty());
    CHECK(static_cast<std::size_t>(fx.RequestCount(kGraphQlPath)) == expectedPosts);
}

TEST_CASE("Linear comments — read across pages, oldest first, and never as a cut list") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackLinearConfig(fx);
    LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
    HttpRequestCapture capture;
    const auto page = [](const nlohmann::json& nodes, const nlohmann::json& pageInfo) {
        nlohmann::json answer;
        answer["data"]["issue"]["comments"] = {{"nodes", nodes}, {"pageInfo", pageInfo}};
        return answer;
    };
    const nlohmann::json newer = {{"id", "c2"},
                                  {"body", "**two**"},
                                  {"createdAt", "2026-01-02T00:00:00.000Z"},
                                  {"updatedAt", "2026-01-03T00:00:00.000Z"},
                                  {"user", {{"name", "bob"}, {"displayName", "Bob"}}}};
    const nlohmann::json older = {
        {"id", "c1"}, {"body", "one"}, {"createdAt", "2026-01-01T00:00:00.000Z"}, {"user", nullptr}};
    nlohmann::json firstInfo = {{"hasNextPage", true}, {"endCursor", "cur"}};
    const auto script = [&](const nlohmann::json& secondPage) {
        const nlohmann::json firstPage = page(nlohmann::json::array({newer, 7}), firstInfo);
        fx.ScriptHandler(
            kGraphQlPath,
            [&capture, firstPage, secondPage](const httplib::Request& req) {
                capture.Push(req.body);
                return req.body.find("\"after\":\"cur\"") != std::string::npos ? secondPage : firstPage;
            },
            "POST");
    };

    SUBCASE("two pages") {
        script(page(nlohmann::json::array({older}), {{"hasNextPage", false}, {"endCursor", "end"}}));
        const auto comments = client.FetchIssueComments("ENG-123");
        REQUIRE(comments.has_value());
        REQUIRE(comments.value().size() == 2);
        CHECK(comments.value()[0].Id == "c1");
        CHECK(comments.value()[0].Author.empty());
        CHECK(comments.value()[0].UpdatedAtSec == comments.value()[0].CreatedAtSec);
        CHECK(comments.value()[1].Author == "Bob");
        CHECK(comments.value()[1].Body == "**two**");
        CHECK(comments.value()[1].CreatedAtSec == 1767312000);
        CHECK(comments.value()[1].UpdatedAtSec == 1767398400);
        CHECK(nlohmann::json::parse(capture.Snapshot().at(0))["variables"] == nlohmann::json{{"id", "ENG-123"}});
    }
    SUBCASE("a cut list is a failure that leaves a queued comment waiting") {
        SUBCASE("the second page has no list") { script(nlohmann::json{{"data", {{"issue", nullptr}}}}); }
        SUBCASE("more pages, but no cursor") {
            firstInfo.erase("endCursor");
            script(nlohmann::json::object());
        }
        SUBCASE("a list that never ends") { script(page(nlohmann::json::array(), firstInfo)); }
        const auto comments = client.FetchIssueComments("ENG-123");
        REQUIRE_FALSE(comments.has_value());
        CHECK(comments.error().Kind == TrackerErrorKind::Parse);
    }
    SUBCASE("unreachable stays Transport") {
        SaveUnreachableLinearConfig();
        const auto comments = client.FetchIssueComments("ENG-123");
        REQUIRE_FALSE(comments.has_value());
        CHECK(comments.error().IsTransport());
    }
    SUBCASE("no key") {
        SaveLinearConfig(LoopbackGraphQlUrl(fx));
        TrackerConfig cfg = ConfigManager::Load();
        cfg.LinearApiKey.clear();
        ConfigManager::Save(cfg);
        const auto comments = client.FetchIssueComments("ENG-123");
        REQUIRE_FALSE(comments.has_value());
        CHECK(comments.error().Kind == TrackerErrorKind::Auth);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
    }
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
    cfg.LinearTeamKey = "ENG";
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
        CHECK(field.Family != TrackerFieldFamily::Unknown); // an offline edit of such a field is not queued
        if (field.Id == "summary" || field.Id == "description") {
            CHECK(field.Family == TrackerFieldFamily::Text);
            // The offline conflict dialog finds the queued text under the field's id.
            const auto payload = client.BuildFieldPayload(field, {"mine"});
            REQUIRE(payload.has_value());
            std::string mine;
            CHECK(TrackerFieldPayloadPure::TryDescribeQueuedFieldValue(field.Id, payload.value(), false, mine));
            CHECK(mine == "mine");
        }
        if (field.Id == "assignee") {
            CHECK(field.AllowedValues == std::vector<std::string>{"Alice"});
        }
    }
    CHECK(ids ==
          std::vector<std::string>{"summary", "description", "status", "assignee", "labels", "project", "priority"});
    REQUIRE(capture.Snapshot().size() == 1);
    const std::string query = nlohmann::json::parse(capture.Snapshot()[0])["query"].get<std::string>();
    for (const char* list : {"states", "members", "labels", "projects"}) {
        CHECK(query.find(std::string(list) + "(first:250){") != std::string::npos);
    }
    // Every field of the catalog can be edited, which takes no request.
    const auto editable = client.FetchIssueEditMeta(cfg, "ENG-1");
    REQUIRE(editable.has_value());
    CHECK(editable.value().size() == ids.size());
    for (const std::string& id : ids) {
        CHECK(editable.value().count(id) == 1);
        TrackerField field;
        field.Id = id;
        CHECK(client.BuildFieldPayload(field, {id == "priority" ? "High" : "x"}).has_value());
    }
    CHECK(capture.Snapshot().size() == 1);
}

TEST_CASE("Linear FetchFieldCatalog — a long option list is read page by page, up to a limit") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg;
    cfg.LinearBaseUrl = LoopbackGraphQlUrl(fx);
    cfg.LinearApiKey = "live-key";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearTeamId = "team-uuid";
    LinearClient client("http://bogus.invalid", "ctor-key");
    // Every answer holds one more option of `list` and says that another page follows, `pages` times.
    std::string list = "members";
    std::string fieldId = "assignee";
    int pages = 3;
    std::size_t expected = 3;
    bool failSecond = false;
    SUBCASE("three pages of members") {}
    SUBCASE("members stop at four pages") {
        pages = 9;
        expected = 4;
    }
    SUBCASE("labels stop at one page, whose size the grid can draw") {
        list = fieldId = "labels";
        expected = 1;
    }
    SUBCASE("a failed page fails the refresh, so the saved list is not replaced by a cut one") { failSecond = true; }
    HttpRequestCapture capture;
    int answered = 0; // the fixture answers one request at a time
    fx.ScriptHandler(
        kGraphQlPath,
        [&, pages, failSecond](const httplib::Request& req) {
            capture.Push(req.body);
            ++answered;
            if (failSecond && answered > 1) {
                return nlohmann::json{{"errors", {{{"message", "page refused"}}}}};
            }
            nlohmann::json team = {{"id", "team-uuid"}};
            const std::string id = "id" + std::to_string(answered);
            team[list] = {{"nodes", nlohmann::json::array({{{"id", id}, {"name", id}}, {{"id", nullptr}}})},
                          {"pageInfo", {{"hasNextPage", answered < pages}, {"endCursor", "after-" + id}}}};
            return nlohmann::json{{"data", {{"team", team}}}};
        },
        "POST");

    const auto catalog = client.FetchFieldCatalog(cfg, "ENG");
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(catalog.has_value() == !failSecond);
    if (failSecond) {
        CHECK(catalog.error().Detail.find("page refused") != std::string::npos);
        return;
    }
    for (const TrackerField& field : catalog.value().Fields) {
        if (field.Id == fieldId) {
            CHECK(field.AllowedValueOptions.size() == expected);
        }
    }
    REQUIRE(bodies.size() == expected);
    for (std::size_t i = 1; i < bodies.size(); ++i) {
        CHECK(nlohmann::json::parse(bodies[i])["variables"]["after"] == "after-id" + std::to_string(i));
    }
}

TEST_CASE("Linear FetchFieldCatalog — a server that ignores the page size cannot flood an option list") {
    JiraCatalogHttpFixture fx;
    TrackerConfig cfg;
    cfg.LinearBaseUrl = LoopbackGraphQlUrl(fx);
    cfg.LinearApiKey = "live-key";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearTeamId = "team-uuid";
    LinearClient client("http://bogus.invalid", "ctor-key");
    nlohmann::json nodes = nlohmann::json::array();
    for (int i = 0; i < 300; ++i) {
        nodes.push_back({{"id", "id" + std::to_string(i)}, {"name", "n"}});
    }
    fx.ScriptJson(kGraphQlPath,
                  nlohmann::json{{"data", {{"team", {{"id", "team-uuid"}, {"labels", {{"nodes", nodes}}}}}}}}, "POST");
    const auto catalog = client.FetchFieldCatalog(cfg, "ENG");
    REQUIRE(catalog.has_value());
    for (const TrackerField& field : catalog.value().Fields) {
        if (field.Id == "labels") {
            CHECK(field.AllowedValueOptions.size() == 250);
        }
    }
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

namespace {

// Two teams: ENG = "team-eng", OPS = "7c9e6679-7425-40de-944b-e07fc1f90ae7".
nlohmann::json TwoTeamReply(const std::string& body) {
    const nlohmann::json request = nlohmann::json::parse(body, nullptr, false);
    const std::string doc = request.value("query", std::string());
    const nlohmann::json& vars = request["variables"];
    const nlohmann::json lastPage = {{"hasNextPage", false}, {"endCursor", nullptr}};
    if (doc.find("issueCreate") != std::string::npos) {
        return MutationOk("issueCreate", nlohmann::json{{"id", kIssueUuid}, {"identifier", "OPS-1"}});
    }
    if (doc.find("teams(") != std::string::npos) {
        nlohmann::json nodes = nlohmann::json::array();
        if (vars.value("key", std::string()) == "OPS") {
            nodes.push_back({{"id", "7c9e6679-7425-40de-944b-e07fc1f90ae7"}, {"key", "OPS"}});
        }
        return nlohmann::json{{"data", {{"teams", {{"nodes", nodes}}}}}};
    }
    const std::string team = vars.value("id", std::string());
    const nlohmann::json empty = {{"nodes", nlohmann::json::array()}, {"pageInfo", lastPage}};
    const nlohmann::json states = {{"nodes", nlohmann::json::array({{{"id", "s-1"}, {"name", team + " todo"}}})},
                                   {"pageInfo", lastPage}};
    return nlohmann::json{
        {"data",
         {{"team", {{"id", team}, {"states", states}, {"members", empty}, {"labels", empty}, {"projects", empty}}}}}};
}

void InstallTwoTeams(JiraCatalogHttpFixture& fx, HttpRequestCapture& capture) {
    fx.ScriptHandler(
        kGraphQlPath,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            return TwoTeamReply(req.body);
        },
        "POST");
}

TrackerConfig SaveEngTeamConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg = SaveLinearConfig(LoopbackGraphQlUrl(fx));
    cfg.LinearTeamKey = "ENG";
    cfg.LinearTeamId = "team-eng";
    ConfigManager::Save(cfg);
    return cfg;
}

} // namespace

TEST_CASE("Linear catalog — the requested team's own lists, not the configured team's (#2957)") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    HttpRequestCapture capture;
    InstallTwoTeams(fx, capture);
    const TrackerConfig cfg = SaveEngTeamConfig(fx);
    LinearClient client(cfg);

    std::string asked = "eng"; // the configured team: no lookup
    std::string expectedState = "team-eng todo";
    int requests = 1;
    SUBCASE("the configured team") {}
    SUBCASE("another team is looked up by its key") {
        asked = "OPS";
        expectedState = "7c9e6679-7425-40de-944b-e07fc1f90ae7 todo";
        requests = 2;
    }
    SUBCASE("another team by its id") {
        asked = "7c9e6679-7425-40de-944b-e07fc1f90ae7";
        expectedState = "7c9e6679-7425-40de-944b-e07fc1f90ae7 todo";
    }
    const auto catalog = client.FetchFieldCatalog(cfg, asked);
    REQUIRE(catalog.has_value());
    CHECK(fx.RequestCount(kGraphQlPath) == requests);
    std::string state;
    for (const TrackerField& field : catalog.value().Fields) {
        if (field.Id == "status" && field.AllowedValueOptions.size() == 1) {
            state = field.AllowedValueOptions.front().Value;
        }
    }
    CHECK(state == expectedState);
}

TEST_CASE("Linear catalog — an unknown team is refused, never answered with the configured one") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    HttpRequestCapture capture;
    InstallTwoTeams(fx, capture);
    const TrackerConfig cfg = SaveEngTeamConfig(fx);
    const auto catalog = LinearClient(cfg).FetchFieldCatalog(cfg, "NOPE");
    REQUIRE_FALSE(catalog.has_value());
    CHECK(catalog.error().Detail.find("NOPE") != std::string::npos);
}

TEST_CASE("Linear teams — a name with a hyphen is not taken for a team id") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    HttpRequestCapture capture;
    InstallTwoTeams(fx, capture);
    const TrackerConfig cfg = SaveEngTeamConfig(fx);
    LinearClient client(cfg);
    const auto catalog = client.FetchFieldCatalog(cfg, "Mobile-App");
    REQUIRE_FALSE(catalog.has_value());
    CHECK(catalog.error().Detail.find("Mobile-App") != std::string::npos);
    IssueDraft draft;
    draft.ProjectKey = "Mobile-App";
    draft.FieldValues["summary"] = "hello";
    const auto payload = client.BuildCreatePayload(draft, std::vector<TrackerField>());
    REQUIRE(payload.has_value());
    CHECK_FALSE(payload.value().contains("teamId"));
    CHECK_FALSE(client.CreateIssue(payload.value()).has_value());
    for (const std::string& body : capture.Snapshot()) {
        CHECK(body.find("issueCreate") == std::string::npos);
    }
}

TEST_CASE("Linear edit meta — a fixed answer without a request (#2958)") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    const TrackerConfig cfg = SaveEngTeamConfig(fx);
    const auto meta = LinearClient(cfg).FetchIssueEditMeta(cfg, "ENG-1");
    REQUIRE(meta.has_value());
    CHECK(meta.value().at("summary"));
    CHECK(meta.value().at("status"));
    CHECK(fx.RequestCount(kGraphQlPath) == 0);
}

TEST_CASE("Linear create — the draft's own team gets the issue (#2957)") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    HttpRequestCapture capture;
    InstallTwoTeams(fx, capture);
    LinearClient client(SaveEngTeamConfig(fx));
    IssueDraft draft;
    draft.FieldValues["summary"] = "hello";
    std::string expected = "team-eng";
    std::string project;
    SUBCASE("no team named: the client's team") {}
    SUBCASE("the form wrote the team into the project field: no project") {
        draft.ProjectKey = "ENG";
        draft.FieldValues["project"] = "ENG";
    }
    SUBCASE("a real project is kept") {
        draft.ProjectKey = "ENG";
        draft.FieldValues["project"] = "p-1";
        project = "p-1";
    }
    SUBCASE("another team") {
        draft.ProjectKey = "OPS";
        expected = "7c9e6679-7425-40de-944b-e07fc1f90ae7";
    }
    const auto payload = client.BuildCreatePayload(draft, std::vector<TrackerField>());
    REQUIRE(payload.has_value());
    REQUIRE(client.CreateIssue(payload.value()).has_value());
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE_FALSE(bodies.empty());
    const nlohmann::json input = nlohmann::json::parse(bodies.back())["variables"]["input"];
    CHECK(input.value("teamId", std::string()) == expected);
    CHECK_FALSE(input.contains("__teamKey"));
    CHECK(input.value("projectId", std::string()) == project);
}

TEST_CASE("Linear create — an imported row's Project column may name a project instead of a team") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    LinearClient client(SaveEngTeamConfig(fx));
    TrackerField projects;
    projects.Id = "project";
    for (const char* name : {"Apollo", "OPS"}) {
        TrackerFieldOption option;
        option.Value = name;
        option.Id = std::string("uuid-") + name;
        projects.AllowedValueOptions.push_back(option);
    }
    IssueDraft draft;
    draft.FieldValues["summary"] = "imported";
    SUBCASE("a listed project: the client's team, in that project") {
        draft.ProjectKey = "Apollo";
        const auto payload = client.BuildCreatePayload(draft, {projects});
        REQUIRE(payload.has_value());
        CHECK(payload.value() ==
              nlohmann::json{{"teamId", "team-eng"}, {"title", "imported"}, {"projectId", "uuid-Apollo"}});
    }
    SUBCASE("what can be a team key stays one, also when a project has that name") {
        draft.ProjectKey = "OPS";
        const auto payload = client.BuildCreatePayload(draft, {projects});
        REQUIRE(payload.has_value());
        CHECK(payload.value() == nlohmann::json{{"__teamKey", "OPS"}, {"title", "imported"}});
    }
    SUBCASE("a project the row sets itself wins") {
        draft.ProjectKey = "Apollo";
        draft.FieldValues["project"] = "OPS";
        const auto payload = client.BuildCreatePayload(draft, {projects});
        REQUIRE(payload.has_value());
        CHECK(payload.value() ==
              nlohmann::json{{"teamId", "team-eng"}, {"title", "imported"}, {"projectId", "uuid-OPS"}});
    }
    SUBCASE("a team id is sent as one") {
        draft.ProjectKey = "7c9e6679-7425-40de-944b-e07fc1f90ae7";
        const auto payload = client.BuildCreatePayload(draft, {projects});
        REQUIRE(payload.has_value());
        CHECK(payload.value() == nlohmann::json{{"teamId", draft.ProjectKey}, {"title", "imported"}});
    }
}

TEST_CASE("Linear writes — a client never sends to a team configured after it was made (#2922)") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    HttpRequestCapture capture;
    InstallTwoTeams(fx, capture);
    TrackerConfig cfg = SaveEngTeamConfig(fx);
    const std::unique_ptr<ITrackerBackend> client = DefaultTrackerBackendFactory().Create("Linear", cfg);
    REQUIRE(client);
    IssueDraft draft;
    draft.FieldValues["summary"] = "queued for ENG";

    // The user switches to another team while a replay pass still holds the client.
    cfg.LinearTeamKey = "OPS";
    cfg.LinearTeamId = "7c9e6679-7425-40de-944b-e07fc1f90ae7";
    ConfigManager::Save(cfg);

    TrackerError err;
    SUBCASE("create") {
        const auto payload = client->Mutations()->BuildCreatePayload(draft, std::vector<TrackerField>());
        REQUIRE(payload.has_value());
        CHECK(payload.value().value("teamId", std::string()) == "team-eng");
        const auto created = client->Mutations()->CreateIssue(payload.value());
        REQUIRE_FALSE(created.has_value());
        err = created.error();
    }
    SUBCASE("field update") { err = client->Mutations()->UpdateIssueFields("ENG-1", nlohmann::json{{"title", "x"}}); }
    SUBCASE("comment") { err = client->Collaboration()->AddIssueCommentPlain(cfg, "ENG-1", "x"); }
    SUBCASE("comments, matched before a comment is resent") {
        const auto comments = client->Collaboration()->FetchIssueComments("ENG-1");
        REQUIRE_FALSE(comments.has_value());
        err = comments.error();
    }
    SUBCASE("people search") {
        const auto people = client->Collaboration()->SearchUsersByQuery(cfg, "jane");
        REQUIRE_FALSE(people.has_value());
        err = people.error();
    }
    SUBCASE("issues by key, read for a queued edit's conflict check") {
        const auto issues = client->Reader().FetchIssuesForKeys(cfg, {"ENG-1"}, ViewsStore());
        REQUIRE_FALSE(issues.has_value());
        err = issues.error();
    }
    CHECK(err.Kind == TrackerErrorKind::Transport);
    CHECK(err.RequestNotSent);
    CHECK(fx.RequestCount(kGraphQlPath) == 0);
}

TEST_CASE("Linear update by key — a draft that names an existing issue changes only what it sets") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackLinearConfig(fx);
    LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
    LinearGraphQlScript script;
    script.MutationResponse = MutationOk("issueUpdate");
    script.Install(fx);
    const auto listField = [](const char* id, std::initializer_list<const char*> names) {
        TrackerField field;
        field.Id = id;
        for (const char* name : names) {
            TrackerFieldOption option;
            option.Value = name;
            option.Id = std::string("uuid-") + name;
            field.AllowedValueOptions.push_back(option);
        }
        return field;
    };
    const std::vector<TrackerField> catalog = {listField("status", {"Done"}), listField("labels", {"bug", "p1"}),
                                               listField("project", {"Apollo"})};
    IssueDraft draft;
    draft.ExistingIssueKey = "ENG-123";
    draft.FieldValues["summary"] = "renamed";

    SUBCASE("names become ids, several labels stay several") {
        draft.FieldValues["status"] = "Done";
        draft.FieldValues["labels"] = "bug, p1";
        draft.FieldValues["project"] = "Apollo";
        draft.FieldValues["priority"] = "High";
        draft.FieldValues["description"] = "";
        const auto result = IssueCreatePipeline::Run(client, nullptr, "Linear", draft, RequiredFieldSet(), catalog);
        CHECK(result.Ok);
        const std::vector<std::string> bodies = script.Capture.Snapshot();
        REQUIRE(bodies.size() == 2); // the id lookup, then one update
        CHECK(nlohmann::json::parse(bodies[1])["variables"]["input"] ==
              nlohmann::json{{"title", "renamed"},
                             {"stateId", "uuid-Done"},
                             {"labelIds", nlohmann::json::array({"uuid-bug", "uuid-p1"})},
                             {"projectId", "uuid-Apollo"},
                             {"priority", 2}});
    }
    SUBCASE("a field Linear cannot edit is refused, not dropped") {
        draft.FieldValues["estimate"] = "3";
        const auto result = IssueCreatePipeline::Run(client, nullptr, "Linear", draft, RequiredFieldSet(), catalog);
        CHECK_FALSE(result.Ok);
        CHECK(result.Error.find("'estimate'") != std::string::npos);
        CHECK(fx.RequestCount(kGraphQlPath) == 0);
    }
}

TEST_CASE("Linear update (#3421): a client without a team does not send with another API key nobody identified") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = SaveLinearConfig(LoopbackGraphQlUrl(fx));
    smatchet::linear_account::LinearAccount older; // the entry an older version's settings give: no workspace
    older.KeyHash = smatchet::linear_account::KeyHashOf(cfg.LinearApiKey);
    older.Host = smatchet::cache_keys::LinearApiHost(cfg);
    cfg.LinearAccounts = {older};
    REQUIRE(smatchet::cache_keys::TrackerCacheBackendKey(cfg) == "Linear");
    LinearClient client(cfg);
    LinearGraphQlScript script;
    script.MutationResponse = MutationOk("issueUpdate");
    script.Install(fx);
    CHECK(client.UpdateIssueFields("ENG-123", nlohmann::json{{"title", "x"}}).IsOk());
    const int sent = static_cast<int>(fx.RequestCount(kGraphQlPath));

    cfg.LinearApiKey = "key-of-another-workspace";
    ConfigManager::Save(cfg);
    const TrackerError err = client.UpdateIssueFields("ENG-123", nlohmann::json{{"title", "x"}});
    CHECK(err.RequestNotSent);
    CHECK(static_cast<int>(fx.RequestCount(kGraphQlPath)) == sent);
}

TEST_CASE("Linear audit — a comment and a create each leave a pair of rows that names who asked") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackLinearConfig(fx);
    LinearClient client(LoopbackGraphQlUrl(fx), "fixture-key");
    const TrackerConfig cfg = ConfigManager::Load();
    const std::vector<std::string> sent = {"begin linear_client mcp", "result linear_client mcp"};
    const std::vector<std::string> refused = {"begin linear_client mcp", "result linear_client mcp failed"};
    LinearGraphQlScript script;
    script.Install(fx);
    const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
    {
        const smatchet_tests::AuditEventWindow audit;
        script.MutationResponse = MutationOk("commentCreate");
        CHECK(client.AddIssueCommentPlain(cfg, "ENG-123", "a private remark").IsOk());
        CHECK(audit.Attributions("issue_add_comment") == sent);
        CHECK_FALSE(audit.Holds("issue_add_comment", "private remark"));
    }
    {
        const smatchet_tests::AuditEventWindow audit;
        script.MutationResponse = nlohmann::json{{"errors", {{{"message", "comment: forbidden"}}}}};
        CHECK_FALSE(client.AddIssueCommentPlain(cfg, "ENG-123", "a private remark").IsOk());
        CHECK(audit.Attributions("issue_add_comment") == refused);
        CHECK_FALSE(audit.Holds("issue_add_comment", "private remark"));
    }
    {
        const smatchet_tests::AuditEventWindow audit; // refused before a request
        TrackerConfig noKey = cfg;
        noKey.LinearApiKey.clear();
        CHECK_FALSE(client.AddIssueCommentPlain(noKey, "ENG-123", "text").IsOk());
        CHECK(audit.Attributions("issue_add_comment") == refused);
    }
    const smatchet_tests::AuditEventWindow audit;
    script.MutationResponse = MutationOk("issueCreate", nlohmann::json{{"id", kIssueUuid}, {"identifier", "ENG-42"}});
    CHECK(client.CreateIssue(nlohmann::json{{"teamId", "team-uuid"}, {"title", "new issue"}}).has_value());
    CHECK(audit.Attributions("issue_create") == sent);
}
