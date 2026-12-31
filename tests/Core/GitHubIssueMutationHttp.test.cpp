// github-tracker-backend.md UpdateIssueFields slice — fixture coverage for the GitHub WRITE shell:
// UpdateIssueFields / UpdateField (PATCH + the label set-replace reconcile) driven at
// the in-process httplib loopback over real cpr HTTP, plus the BuildFieldPayload
// catalog-id keying. The cfg-less mutation paths load ConfigManager::Load() per
// request, so cases run under TestEnvGuard with the loopback config saved into the
// guard's private dir (JiraIssueMutationHttp / PlaneIssueMutationHttp precedent).

#include "AuditEventWindow.h"
#include "BackendAuditTrail.h"
#include "ConfigManager.h"
#include "DefaultTrackerBackendFactory.h"
#include "FieldCatalogCache.h"
#include "SalientRosterResolve.h"
#include "GitHubClient.h"
#include "HttpRequestCapture.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "Persistence/FieldEditAuditSource.h"
#include "TestEnvGuard.h"
#include "TrackerFieldSchema.h"

#include <algorithm>
#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <vector>

using smatchet_tests::HttpRequestCapture;

namespace {

const std::string kIssuePath = "/repos/o/r/issues/7";
const std::string kLabelsPath = "/repos/o/r/issues/7/labels";
const std::string kRepoLabelsPath = "/repos/o/r/labels";
const std::string kMilestonesPath = "/repos/o/r/milestones";

// The cfg-less mutation paths read ConfigManager::Load() per request — persist the
// loopback config into the TestEnvGuard-redirected dir so they resolve to the fixture.
void SaveLoopbackGitHubConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "github";
    cfg.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.GitHubPat = "loopback-pat";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    ConfigManager::Save(cfg);
}

TrackerField FieldWithId(const char* id) {
    TrackerField f;
    f.Id = id;
    return f;
}

nlohmann::json IssueWithLabels(const std::vector<std::string>& names) {
    nlohmann::json labels = nlohmann::json::array();
    for (const auto& n : names) {
        labels.push_back(nlohmann::json{{"name", n}});
    }
    return nlohmann::json{{"number", 7}, {"labels", labels}};
}

nlohmann::json RepoLabels(const std::vector<std::string>& names) { return IssueWithLabels(names)["labels"]; }

} // namespace

TEST_CASE("GitHub UpdateIssueFields — PATCH wire shape carries REST names, not catalog ids") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");

    HttpRequestCapture capture;
    fx.ScriptHandler(
        kIssuePath,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            return nlohmann::json{{"number", 7}};
        },
        "PATCH");
    const TrackerError err = client.UpdateIssueFields(
        "o/r#7", nlohmann::json{{"summary", "[PR] New title"}, {"status", "Closed"}, {"description", "b"}});
    CHECK(err.IsOk());
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 1);
    const nlohmann::json body = nlohmann::json::parse(bodies[0]);
    CHECK(body["title"].get<std::string>() == "New title"); // [PR] display prefix stripped
    CHECK(body["state"].get<std::string>() == "closed");
    CHECK(body["body"].get<std::string>() == "b");
    CHECK(body.find("summary") == body.end());
    CHECK(body.find("status") == body.end());
}

TEST_CASE("GitHub UpdateField labels — pre-fetch + diff issues one batch POST and per-name DELETE") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");

    SUBCASE("adds the missing labels, removes the stale one, leaves the overlap alone") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({"bug", "stale"}));
        fx.ScriptJson(kRepoLabelsPath, RepoLabels({"bug", "stale", "p0"}));
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kLabelsPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json::array();
            },
            "POST");
        fx.ScriptJson(kLabelsPath + "/stale", nlohmann::json::array(), "DELETE");

        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug, p0"});
        CHECK(err.IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"labels", nlohmann::json::array({"p0"})}});
        CHECK(fx.RequestCount(kLabelsPath + "/stale") == 1);
        CHECK(fx.RequestCount(kIssuePath) == 1); // the pre-fetch GET; no PATCH for a labels-only edit
    }
    SUBCASE("a label with a comma in its name is kept when another one is added (#2951)") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({"bug, urgent"}));
        fx.ScriptJson(kRepoLabelsPath, RepoLabels({"bug, urgent", "new"}));
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kLabelsPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json::array();
            },
            "POST");
        CHECK(client.UpdateField("o/r#7", FieldWithId("labels"), {"bug,new,urgent"}).IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"labels", nlohmann::json::array({"new"})}});
        CHECK(fx.RequestCount(kLabelsPath + "/bug, urgent") == 0);
    }
    SUBCASE("half of a label with a comma in its name is refused and nothing is written (#2951)") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({"bug, urgent"}));
        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug"});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("bug, urgent") != std::string::npos);
        CHECK(fx.RequestCount(kLabelsPath) == 0);
    }
    SUBCASE("a label with a comma in its name that the issue does not hold now is added whole (#2951)") {
        // An undo after the label was removed, or a paste onto another issue.
        fx.ScriptJson(kIssuePath, IssueWithLabels({"old"}));
        fx.ScriptJson(kRepoLabelsPath, RepoLabels({"bug, urgent", "old", "p, q"}));
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kLabelsPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json::array();
            },
            "POST");
        CHECK(client.UpdateField("o/r#7", FieldWithId("labels"), {"bug", "old", "urgent"}).IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"labels", nlohmann::json::array({"bug, urgent"})}});
    }
    SUBCASE("an added label that is also part of one with a comma in its name is refused (#2951)") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({}));
        fx.ScriptJson(kRepoLabelsPath, RepoLabels({"bug, urgent", "bug", "urgent"}));
        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug", "urgent"});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("bug, urgent") != std::string::npos);
        CHECK(fx.RequestCount(kLabelsPath) == 0);
    }
    SUBCASE("labels the issue already holds do not make another addition unclear (#2951)") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({"bug", "urgent"}));
        fx.ScriptJson(kRepoLabelsPath, RepoLabels({"bug, urgent", "bug", "urgent", "new"}));
        fx.ScriptJson(kLabelsPath, nlohmann::json::array(), "POST");
        CHECK(client.UpdateField("o/r#7", FieldWithId("labels"), {"bug", "new", "urgent"}).IsOk());
        CHECK(fx.RequestCount(kLabelsPath) == 1);
    }
    SUBCASE("a label is added beside one that is held, also when both are parts of a comma label (#2951)") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({"urgent"}));
        fx.ScriptJson(kRepoLabelsPath, RepoLabels({"bug, urgent", "bug,", "bug", "urgent"}));
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kLabelsPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json::array();
            },
            "POST");
        CHECK(client.UpdateField("o/r#7", FieldWithId("labels"), {"bug", "urgent"}).IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"labels", nlohmann::json::array({"bug"})}});
    }
    SUBCASE("a held part does not let the other part be created as a new label (#2951)") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({"urgent"}));
        fx.ScriptJson(kRepoLabelsPath, RepoLabels({"bug, urgent", "urgent"}));
        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug", "urgent"});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(fx.RequestCount(kLabelsPath) == 0);
    }
    SUBCASE("without the repository's label list nothing is added, and the edit can be sent again (#2951)") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({}));
        fx.ScriptStatus(kRepoLabelsPath, 503);
        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug", "urgent"});
        CHECK(err.IsRetryable());
        CHECK(fx.RequestCount(kLabelsPath) == 0);
    }
    SUBCASE("a label list that cannot be read lets a queued edit wait, as nothing was written (#2951)") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({}));
        fx.ScriptJson(kRepoLabelsPath, nlohmann::json{{"unexpected", true}});
        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug", "urgent"});
        CHECK(err.Kind == TrackerErrorKind::Parse);
        CHECK(err.RequestNotSent);
        CHECK(fx.RequestCount(kLabelsPath) == 0);
    }
    SUBCASE("a single added label needs no label list") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({}));
        fx.ScriptJson(kLabelsPath, nlohmann::json::array(), "POST");
        CHECK(client.UpdateField("o/r#7", FieldWithId("labels"), {"bug"}).IsOk());
        CHECK(fx.RequestCount(kRepoLabelsPath) == 0);
    }
    SUBCASE("a stale label already removed server-side (DELETE 404) still converges") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({"bug", "stale"}));
        fx.ScriptStatus(kLabelsPath + "/stale", 404, "DELETE");
        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug"});
        CHECK(err.IsOk());
        CHECK(fx.RequestCount(kLabelsPath + "/stale") == 1);
    }
    SUBCASE("a no-op edit (current == intended) makes zero write calls") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({"bug", "p0"}));
        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"p0, bug"});
        CHECK(err.IsOk());
        CHECK(fx.RequestCount(kLabelsPath) == 0);
    }
    SUBCASE("label pre-fetch failure classifies from the GET status") {
        fx.ScriptStatus(kIssuePath, 503);
        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug"});
        CHECK_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::ServerError);
        CHECK(err.IsRetryable());
        CHECK(err.RequestNotSent);
    }
    SUBCASE("unreadable current labels: nothing was sent, unless another field of the edit was") {
        fx.ScriptRaw(kIssuePath, 200, "<html>Sign in</html>", "text/html");
        const TrackerError unsent = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug"});
        CHECK(unsent.Kind == TrackerErrorKind::Parse);
        CHECK(unsent.RequestNotSent);
        fx.ScriptJson(kIssuePath, nlohmann::json::object(), "PATCH");
        const TrackerError partly =
            client.UpdateIssueFields("o/r#7", nlohmann::json{{"summary", "new"}, {"labels", {"bug"}}});
        CHECK(partly.Kind == TrackerErrorKind::Parse);
        CHECK_FALSE(partly.RequestNotSent);
        CHECK(fx.RequestCount(kIssuePath) == 3);
    }
    SUBCASE("no connection for the removal, after the new label was added: part of the edit was sent") {
        fx.ScriptJson(kIssuePath, IssueWithLabels({"stale"}));
        fx.ScriptHandler(
            kLabelsPath,
            [&fx](const httplib::Request&) {
                fx.StopListening();
                return nlohmann::json::array();
            },
            "POST");
        const TrackerError err = client.UpdateField("o/r#7", FieldWithId("labels"), {"bug"});
        CHECK(err.IsTransport());
        CHECK_FALSE(err.RequestNotSent);
        CHECK(fx.RequestCount(kLabelsPath) == 1);
        CHECK(fx.RequestCount(kLabelsPath + "/stale") == 0);
    }
    SUBCASE("a commit row is read-only: UpdateField refuses it before building a payload") {
        // `resolution` has no GitHub payload, so the read-only error can only win if the
        // commit-key guard runs before BuildFieldPayload (UpdateIssueFields never sees it).
        const TrackerError err = client.UpdateField("o/r@0123abcd", FieldWithId("resolution"), {"Done"});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("immutable history") != std::string::npos);
        CHECK(fx.RequestCount(kIssuePath) == 0);
        CHECK(fx.RequestCount(kLabelsPath) == 0);
    }
}

TEST_CASE("GitHub UpdateIssueFields — milestone title resolves to its number before the PATCH") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");

    SUBCASE("resolved number lands in the PATCH body") {
        fx.ScriptJson(kMilestonesPath, nlohmann::json::array({nlohmann::json{{"number", 3}, {"title", "v1.0"}}}));
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kIssuePath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json{{"number", 7}};
            },
            "PATCH");
        const TrackerError err = client.UpdateIssueFields("o/r#7", nlohmann::json{{"milestone", "v1.0"}});
        CHECK(err.IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"milestone", 3}});
    }
    SUBCASE("a title that looks like a number is still that title, not milestone 2024") {
        fx.ScriptJson(kMilestonesPath, nlohmann::json::array({{{"number", 3}, {"title", "2024"}}}));
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kIssuePath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json{{"number", 7}};
            },
            "PATCH");
        CHECK(client.UpdateIssueFields("o/r#7", nlohmann::json{{"milestone", "2024"}}).IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"milestone", 3}});
    }
    SUBCASE("an unreadable list of milestones: nothing was sent") {
        fx.ScriptRaw(kMilestonesPath, 200, "<html>Sign in</html>", "text/html");
        const TrackerError err = client.UpdateIssueFields("o/r#7", nlohmann::json{{"milestone", "v1.0"}});
        CHECK(err.Kind == TrackerErrorKind::Parse);
        CHECK(err.RequestNotSent);
        CHECK(fx.RequestCount(kIssuePath) == 0);
    }
    SUBCASE("an unknown title is InvalidRequest and the PATCH never fires") {
        fx.ScriptJson(kMilestonesPath, nlohmann::json::array());
        const TrackerError err = client.UpdateIssueFields("o/r#7", nlohmann::json{{"milestone", "v9.9"}});
        CHECK_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("v9.9") != std::string::npos);
        CHECK(fx.RequestCount(kIssuePath) == 0);
    }
}

TEST_CASE("GitHub UpdateIssueFields — failure statuses classify into the TrackerError kind") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const nlohmann::json fields = nlohmann::json{{"summary", "t"}};

    SUBCASE("HTTP 400 is InvalidRequest — non-retryable, never offline-queued") {
        fx.ScriptStatus(kIssuePath, 400, "PATCH");
        const TrackerError err = client.UpdateIssueFields("o/r#7", fields);
        CHECK_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK_FALSE(err.IsRetryable());
    }
    SUBCASE("HTTP 503 is ServerError — retryable, so the offline-queue fallback stays reachable") {
        fx.ScriptStatus(kIssuePath, 503, "PATCH");
        const TrackerError err = client.UpdateIssueFields("o/r#7", fields);
        CHECK_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::ServerError);
        CHECK(err.IsRetryable());
    }
    SUBCASE("commit keys are immutable — rejected with zero HTTP calls") {
        const TrackerError err = client.UpdateIssueFields("o/r@a1b2c3d", fields);
        CHECK_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("immutable") != std::string::npos);
        CHECK(fx.RequestCount(kIssuePath) == 0);
    }
    SUBCASE("malformed issue key is InvalidRequest with zero HTTP calls") {
        const TrackerError err = client.UpdateIssueFields("TICKET-7", fields);
        CHECK_FALSE(err.IsOk());
        CHECK(err.Detail.find("owner/repo#N") != std::string::npos);
        CHECK(fx.RequestCount(kIssuePath) == 0);
    }
    SUBCASE("a rejected PATCH records exactly one failed audit result carrying the returned detail") {
        fx.ScriptStatus(kIssuePath, 400, "PATCH");
        const smatchet_tests::AuditEventWindow audit;
        const TrackerError err = client.UpdateIssueFields("o/r#7", fields);
        REQUIRE_FALSE(err.IsOk());
        bool auditRead = false;
        const std::vector<nlohmann::json> failedResults = audit.FailedResults("issue_update_fields", auditRead);
        REQUIRE(auditRead);
        REQUIRE(failedResults.size() == 1);
        CHECK_FALSE(err.Detail.empty());
        CHECK(failedResults.front().value("error", std::string()) == err.Detail);
    }
}

TEST_CASE("GitHub BuildFieldPayload — catalog-id-keyed payloads for the edit pipeline") {
    GitHubClient client("http://bogus.invalid", "ctor-pat");

    SUBCASE("labels are sent as a list; the assignees stay one text, which the conflict dialog can show") {
        const auto r = client.BuildFieldPayload(FieldWithId("labels"), {"bug, p0"});
        REQUIRE(r);
        CHECK(r.value() == nlohmann::json{{"labels", nlohmann::json::array({"bug", "p0"})}});
        const auto a = client.BuildFieldPayload(FieldWithId("assignee"), {"alice"});
        REQUIRE(a);
        CHECK(a.value() == nlohmann::json{{"assignee", "alice"}});
        const auto several = client.BuildFieldPayload(FieldWithId("assignee"), {"alice, bob", "carol"});
        REQUIRE(several);
        CHECK(several.value() == nlohmann::json{{"assignee", "alice, bob, carol"}});
        const auto none = client.BuildFieldPayload(FieldWithId("assignee"), {});
        REQUIRE(none);
        CHECK(none.value() == nlohmann::json{{"assignee", ""}});
    }
    SUBCASE("scalar ids key the first value; empty values clear") {
        const auto r = client.BuildFieldPayload(FieldWithId("milestone"), {});
        REQUIRE(r);
        CHECK(r.value() == nlohmann::json{{"milestone", ""}});
    }
    SUBCASE("a value GitHub would refuse is refused before it can be queued") {
        for (const auto& bad : {std::make_pair("status", "Done"), std::make_pair("status", ""),
                                std::make_pair("summary", "  "), std::make_pair("summary", "[PR] ")}) {
            CAPTURE(std::string(bad.first) + "=" + bad.second);
            const auto r = client.BuildFieldPayload(FieldWithId(bad.first), {bad.second});
            REQUIRE_FALSE(r);
            CHECK(r.error().Kind == TrackerErrorKind::InvalidRequest);
        }
        CHECK(client.BuildFieldPayload(FieldWithId("status"), {"Closed"}).has_value());
    }
    SUBCASE("read-only ids are rejected before any audit/HTTP work") {
        const auto r = client.BuildFieldPayload(FieldWithId("comments"), {"3"});
        REQUIRE_FALSE(r);
        CHECK(r.error().Kind == TrackerErrorKind::InvalidRequest);
    }
}

TEST_CASE("GitHub create — which draft fields reach POST /issues") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    HttpRequestCapture capture;
    fx.ScriptHandler(
        "/repos/o/r/issues",
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            return nlohmann::json{{"number", 12}};
        },
        "POST");

    IssueDraft draft;
    draft.ProjectKey = "o/r";
    draft.FieldValues["summary"] = "Title";
    draft.FieldValues["description"] = "Body";
    draft.FieldValues["labels"] = "bug, p1";
    nlohmann::json expected = {{"title", "Title"}, {"body", "Body"}, {"labels", nlohmann::json::array({"bug", "p1"})}};

    SUBCASE("title, body and labels are sent, the target repo only shapes the URL") {}
    SUBCASE("the catalog's assignee and milestone title are sent, the title as its number") {
        draft.FieldValues["assignee"] = "octocat";
        draft.FieldValues["milestone"] = "v1.0";
        fx.ScriptJson(kMilestonesPath, nlohmann::json::array({{{"number", 4}, {"title", "v1.0"}}}));
        expected["assignees"] = nlohmann::json::array({"octocat"});
        expected["milestone"] = 4;
    }
    SUBCASE("a milestone number works when no milestone has it as its title, and so does GitHub's own `assignees`") {
        fx.ScriptJson(kMilestonesPath, nlohmann::json::array({{{"number", 7}, {"title", "v1.0"}}}));
        draft.FieldValues["assignees"] = "octocat, hubot";
        draft.FieldValues["milestone"] = "7";
        expected["assignees"] = nlohmann::json::array({"octocat", "hubot"});
        expected["milestone"] = 7;
    }

    const auto payload = client.BuildCreatePayload(draft, {});
    REQUIRE(payload.has_value());
    const auto created = client.CreateIssue(payload.value());
    REQUIRE(created.has_value());
    CHECK(created.value() == "o/r#12");
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 1);
    CHECK(nlohmann::json::parse(bodies[0]) == expected);
}

TEST_CASE("GitHub create — a milestone that cannot be looked up creates nothing, and the failure keeps its kind") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    fx.ScriptJson("/repos/o/r/issues", nlohmann::json{{"number", 12}}, "POST");
    IssueDraft draft;
    draft.ProjectKey = "o/r";
    draft.FieldValues["summary"] = "Title";
    draft.FieldValues["milestone"] = "v1.0";
    bool queueable = false;
    std::string detail = "Milestone";

    SUBCASE("GitHub is down: the draft can wait in the offline queue") {
        fx.ScriptStatus(kMilestonesPath, 503);
        queueable = true;
    }
    SUBCASE("GitHub throttles with a 403: it can wait too, it is not a login failure") {
        fx.ScriptRaw(kMilestonesPath, 403, R"({"message":"secondary rate limit"})", "application/json", "GET",
                     {{"Retry-After", "1"}});
        queueable = true;
    }
    SUBCASE("no milestone has that title") {
        fx.ScriptJson(kMilestonesPath, nlohmann::json::array());
        detail = "'v1.0' not found";
    }

    const smatchet_tests::AuditEventWindow audit;
    const auto result = IssueCreatePipeline::Run(client, nullptr, "github", draft, RequiredFieldSet(), {});
    CHECK_FALSE(result.Ok);
    CHECK(IsOfflineQueueableFailure(result) == queueable);
    CHECK_FALSE(IsAmbiguousCreateFailure(result));
    CHECK(result.Error.find(detail) != std::string::npos);
    CHECK(fx.RequestCount("/repos/o/r/issues") == 0);
    bool auditRead = false;
    const std::vector<nlohmann::json> failedCreates = audit.FailedResults("issue_create", auditRead);
    REQUIRE(auditRead);
    REQUIRE(failedCreates.size() == 1);
    CHECK(failedCreates.front().value("error", std::string()) == result.Error);
}

TEST_CASE("GitHub create through the pipeline — a draft status closes the issue after it is created") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    HttpRequestCapture created;
    HttpRequestCapture patched;
    const auto answerIssue7 = [](HttpRequestCapture& capture) {
        return [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            return nlohmann::json{{"number", 7}};
        };
    };
    fx.ScriptHandler("/repos/o/r/issues", answerIssue7(created), "POST");
    fx.ScriptHandler(kIssuePath, answerIssue7(patched), "PATCH");

    IssueDraft draft;
    draft.ProjectKey = "o/r";
    draft.FieldValues["summary"] = "Title";
    draft.FieldValues["status"] = "Closed";
    const auto result = IssueCreatePipeline::Run(client, nullptr, "github", draft, RequiredFieldSet(), {});
    CHECK(result.Ok);
    CHECK(result.IssueKey == "o/r#7");

    // POST /issues cannot create a closed issue, so the status must not travel in it.
    REQUIRE(created.Snapshot().size() == 1);
    CHECK_FALSE(nlohmann::json::parse(created.Snapshot()[0]).contains("state"));
    REQUIRE(patched.Snapshot().size() == 1);
    CHECK(nlohmann::json::parse(patched.Snapshot()[0]) == nlohmann::json{{"state", "closed"}});
}

namespace {

TrackerField CatalogFieldOf(const TrackerFieldCatalogResult& catalog, const std::string& id) {
    for (const TrackerField& field : catalog.Fields) {
        if (field.Id == id) {
            return field;
        }
    }
    return TrackerField();
}

TrackerField AssigneeFieldOf(const TrackerFieldCatalogResult& catalog) { return CatalogFieldOf(catalog, "assignee"); }

} // namespace

TEST_CASE("GitHub assignees — picked from the repository's people, or typed when there is no list") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.GitHubPat = "pat";
    cfg.TrackerType = "GitHub";
    GitHubClient client(cfg.GitHubBaseUrl, "pat");
    const std::string path = "/repos/o/r/assignees";
    CHECK(client.ReplacesAllAssignees());

    SUBCASE("listed: a multi-select, and a typed login takes the listed spelling") {
        fx.ScriptJson(path, nlohmann::json::array({{{"login", "Alice"}}, {{"login", "bob"}}, 7}));
        const auto catalog = client.FetchFieldCatalog(cfg, "o/r");
        REQUIRE(catalog.has_value());
        const TrackerField field = AssigneeFieldOf(catalog.value());
        CHECK(field.Family == TrackerFieldFamily::UserMulti);
        REQUIRE(field.AllowedValueOptions.size() == 2);
        CHECK(client.BuildFieldPayload(field, {"alice, zed"}).value() == nlohmann::json{{"assignee", "Alice, zed"}});
        CHECK(client.ResolveDisplayValue("assignee", &field, "BOB, alice") == "bob, Alice");
    }
    SUBCASE("the configured repository decides: the rows are its issues, whatever the view's query names") {
        cfg.GitHubOwner = "o";
        cfg.GitHubRepo = "r";
        fx.ScriptJson(path, nlohmann::json::array({{{"login", "bob"}}}));
        for (const char* projectKey : {"", "other/repo"}) {
            const auto catalog = client.FetchFieldCatalog(cfg, projectKey);
            REQUIRE(catalog.has_value());
            CHECK(AssigneeFieldOf(catalog.value()).AllowedValueOptions.size() == 1);
        }
        CHECK(fx.RequestCount("/repos/other/repo/assignees") == 0);
    }
    SUBCASE("a list that cannot be read keeps the saved people; only a refusal does not warn") {
        bool warns = true;
        bool offline = false;
        SUBCASE("server error") { fx.ScriptStatus(path, 503); }
        SUBCASE("network down") {
            cfg.GitHubBaseUrl = "http://127.0.0.1:9";
            offline = true;
        }
        SUBCASE("refused") {
            fx.ScriptStatus(path, 403);
            warns = false;
        }
        SUBCASE("not a list") { fx.ScriptJson(path, nlohmann::json::object()); }
        cfg.GitHubOwner = "o";
        cfg.GitHubRepo = "r";
        const auto first = client.FetchFieldCatalog(cfg, "");
        REQUIRE(first.has_value());
        CHECK(first.value().Fields.size() > 10); // every built-in field is there with nothing saved
        CHECK(AssigneeFieldOf(first.value()).AllowedValueOptions.empty());
        CHECK(AssigneeFieldOf(first.value()).Family != TrackerFieldFamily::UserMulti);
        CHECK(first.value().Warning.empty() != warns);

        TrackerFieldOption bob;
        bob.Id = bob.Value = "bob";
        TrackerField saved = FieldWithId("assignee");
        saved.AllowedValueOptions.push_back(bob);
        std::string error;
        REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, ""),
                                                            "GitHub", "e", "", 0, {saved}, {}, {}, error));
        const auto second = client.FetchFieldCatalog(cfg, "");
        if (offline) {
            // The caller restores the saved catalog; a success would read as "GitHub answered".
            REQUIRE_FALSE(second.has_value());
            CHECK(second.error().IsTransport());
            return;
        }
        REQUIRE(second.has_value());
        const TrackerField field = AssigneeFieldOf(second.value());
        CHECK(field.Family == TrackerFieldFamily::UserMulti);
        REQUIRE(field.AllowedValueOptions.size() == 1);
        CHECK(field.AllowedValueOptions[0].Value == "bob");
    }
    SUBCASE("more people than a picker is given: text box") {
        std::size_t people = 100;
        std::size_t requests = 2;
        SUBCASE("in pages") {}
        SUBCASE("at once, from a server that ignores the page size") {
            people = 101;
            requests = 1;
        }
        nlohmann::json page = nlohmann::json::array();
        for (std::size_t i = 0; i < people; ++i) {
            page.push_back({{"login", "u" + std::to_string(i)}});
        }
        fx.ScriptJson(path, page);
        const auto catalog = client.FetchFieldCatalog(cfg, "o/r");
        REQUIRE(catalog.has_value());
        CHECK(AssigneeFieldOf(catalog.value()).AllowedValueOptions.empty());
        CHECK(catalog.value().Warning.empty());
        CHECK(fx.RequestCount(path) == requests);
    }
    SUBCASE("no repository anywhere: nothing is asked") {
        CHECK(client.FetchFieldCatalog(cfg, "").has_value());
        CHECK(fx.RequestCount(path) == 0);
    }
}

TEST_CASE("GitHub field list — status offers open and closed, a milestone without a list is typed") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.GitHubPat = "pat";
    GitHubClient client(cfg.GitHubBaseUrl, "pat");
    const auto catalog = client.FetchFieldCatalog(cfg, "o/r"); // the repository's lists cannot be read here
    REQUIRE(catalog.has_value());

    const TrackerField status = CatalogFieldOf(catalog.value(), "status");
    CHECK(status.Family == TrackerFieldFamily::Status);
    // So a change of state is announced like a change of status on the other trackers.
    const auto roster = smatchet::ResolveSalientRoster(catalog.value().Fields);
    CHECK(std::count_if(roster.begin(), roster.end(),
                        [](const smatchet::SalientFieldRole& role) { return role.fieldId == "status"; }) == 1);
    REQUIRE(status.AllowedValueOptions.size() == 2);
    CHECK(status.AllowedValueOptions[0].Id == "open");
    CHECK(status.AllowedValueOptions[1].Id == "closed");
    CHECK(CatalogFieldOf(catalog.value(), "milestone").Family == TrackerFieldFamily::Text); // typed, without a list
}

TEST_CASE("GitHub labels and milestones — picked from the repository's lists") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubBaseUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.GitHubPat = "pat";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    GitHubClient client(cfg.GitHubBaseUrl, "pat");
    const std::string labelsPath = "/repos/o/r/labels";
    const auto namesOf = [&client, &cfg](const char* fieldId, TrackerFieldFamily& family, std::string& warning) {
        std::vector<std::string> names;
        const auto catalog = client.FetchFieldCatalog(cfg, "");
        REQUIRE(catalog.has_value());
        warning = catalog.value().Warning;
        const TrackerField field = CatalogFieldOf(catalog.value(), fieldId);
        family = field.Family;
        for (const TrackerFieldOption& option : field.AllowedValueOptions) {
            CHECK(option.Id == option.Value);
            names.push_back(option.Value);
        }
        return names;
    };
    TrackerFieldFamily family = TrackerFieldFamily::Unknown;
    std::string warning;
    fx.ScriptJson("/repos/o/r/assignees", nlohmann::json::array());

    SUBCASE("milestones: closed ones are offered too, last") {
        HttpRequestCapture queries;
        fx.ScriptHandler(
            kMilestonesPath,
            [&queries](const httplib::Request& req) {
                queries.Push(req.get_param_value("state"));
                return nlohmann::json::array({{{"title", "v1"}, {"state", "closed"}},
                                              {{"title", "2024"}, {"state", "open"}},
                                              {{"number", 9}},
                                              "junk"});
            },
            "GET");
        CHECK(namesOf("milestone", family, warning) == std::vector<std::string>{"2024", "v1"});
        CHECK(family == TrackerFieldFamily::SelectSingle);
        CHECK(queries.Snapshot() == std::vector<std::string>{"all"});
    }
    SUBCASE("labels: one whose name has a comma is left out, it would be written as two") {
        fx.ScriptJson(labelsPath, nlohmann::json::array({{{"name", "bug"}}, {{"name", "a, b"}}, {{"name", "p1"}}}));
        CHECK(namesOf("labels", family, warning) == std::vector<std::string>{"bug", "p1"});
        CHECK(family == TrackerFieldFamily::Labels);
    }
    SUBCASE("too many: labels keep the first ones, since others can be typed; milestones become a text box") {
        nlohmann::json labels = nlohmann::json::array();
        nlohmann::json milestones = nlohmann::json::array();
        for (int i = 0; i < 100; ++i) {
            labels.push_back({{"name", "l" + std::to_string(i)}});
            milestones.push_back({{"title", "m" + std::to_string(i)}});
        }
        fx.ScriptJson(labelsPath, labels);
        fx.ScriptJson(kMilestonesPath, milestones);
        CHECK(namesOf("labels", family, warning).size() == 200);
        CHECK(namesOf("milestone", family, warning).empty());
        CHECK(family == TrackerFieldFamily::Text);
        CHECK(warning.empty());
    }
    SUBCASE("a list that cannot be read keeps the saved choices, and one that can is not lost with it") {
        fx.ScriptJson(kMilestonesPath, nlohmann::json::array({{{"title", "v1"}}}));
        fx.ScriptStatus(labelsPath, 503);
        TrackerFieldOption bug;
        bug.Id = bug.Value = "bug";
        TrackerField saved = FieldWithId("labels");
        saved.AllowedValueOptions.push_back(bug);
        std::string error;
        REQUIRE(FieldCatalogCache::SaveFieldCatalogSnapshot(FieldCatalogCache::BuildFieldCatalogCacheKey(cfg, ""),
                                                            "GitHub", "e", "", 0, {saved}, {}, {}, error));
        CHECK(namesOf("labels", family, warning) == std::vector<std::string>{"bug"});
        CHECK(warning.find("labels of o/r") != std::string::npos);
        CHECK(namesOf("milestone", family, warning) == std::vector<std::string>{"v1"});
    }
}

TEST_CASE("GitHub writes — where a client sends once the settings name another place (#3444)") {
    smatchet_tests::TestEnvGuard guard;
    HttpRequestCapture writes;
    JiraCatalogHttpFixture fx;
    const auto answer = [&fx, &writes](const char* method, const std::string& path, const nlohmann::json& body) {
        fx.ScriptHandler(
            path,
            [&writes, method, body](const httplib::Request&) {
                writes.Push(method);
                return body;
            },
            method);
    };
    answer("PATCH", kIssuePath, IssueWithLabels({}));
    answer("POST", "/repos/o/r/issues", nlohmann::json{{"number", 12}});
    answer("POST", kIssuePath + "/comments", nlohmann::json::object());
    nlohmann::json watched = nlohmann::json::object();
    watched["data"]["repository"]["issueOrPullRequest"] = {{"id", "I_1"}, {"viewerSubscription", "SUBSCRIBED"}};
    answer("POST", "/graphql", watched);

    SaveLoopbackGitHubConfig(fx);
    const TrackerConfig now = ConfigManager::Load();
    TrackerConfig before = now; // what the client was made with
    std::size_t sent = 1;       // requests per write
    SUBCASE("the same server, another repository") { before.GitHubRepo = "elsewhere"; }
    SUBCASE("the same server, before a repository was set") { before.GitHubRepo.clear(); }
    SUBCASE("another server: nothing is sent") {
        before.GitHubBaseUrl = "https://git.example.com/api/v3";
        sent = 0;
    }
    const std::unique_ptr<ITrackerBackend> client = DefaultTrackerBackendFactory().Create("github", before);
    REQUIRE(client);

    TrackerError result;
    std::size_t total = 0;
    const auto check = [&](const char* what) {
        CAPTURE(what);
        CHECK(result.IsOk() == (sent == 1));
        CHECK(result.RequestNotSent == (sent == 0));
        CHECK(result.IsRetryable() == (sent == 0)); // the offline queue keeps it
        total += sent;
        CHECK(writes.Snapshot().size() == total);
    };
    result = client->Mutations()->UpdateIssueFields("o/r#7", nlohmann::json{{"summary", "x"}});
    check("field edit");
    IssueDraft draft;
    draft.ProjectKey = "o/r";
    draft.FieldValues["summary"] = "Title";
    const auto payload = client->Mutations()->BuildCreatePayload(draft, {});
    REQUIRE(payload.has_value());
    const auto created = client->Mutations()->CreateIssue(payload.value());
    result = created ? TrackerError::Ok() : created.error();
    check("create");
    result = client->Collaboration()->AddIssueCommentPlain(now, "o/r#7", "hello");
    check("comment");
    result = client->Collaboration()->AddIssueWatcher(now, "o/r#7");
    check("watch");
}

TEST_CASE("GitHub create — whose server and token a client uses (#3451)") {
    smatchet_tests::TestEnvGuard guard;
    HttpRequestCapture credentials;
    JiraCatalogHttpFixture fx;
    fx.ScriptHandler(
        "/repos/dev/reports/issues",
        [&credentials](const httplib::Request& req) {
            credentials.Push(req.get_header_value("Authorization"));
            return nlohmann::json{{"number", 12}};
        },
        "POST");
    SaveLoopbackGitHubConfig(fx);
    IssueDraft draft;
    draft.ProjectKey = "dev/reports";
    draft.FieldValues["summary"] = "Title";
    RequiredFieldSet required;
    required.RequiresIssueType = false;
    const std::string own = "http://127.0.0.1:" + std::to_string(fx.Port());

    SUBCASE("its own when it was made for its own account, whatever the settings hold") {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.GitHubBaseUrl = "http://bogus.invalid";
        ConfigManager::Save(cfg);
        GitHubClient client(own, "report-token", GitHubClient::Account::Own);
        const IssueCreateResult created = IssueCreatePipeline::Run(client, nullptr, std::string(), draft, required, {});
        CHECK(created.IssueKey == "dev/reports#12");
        CHECK(credentials.Snapshot() == std::vector<std::string>{"Bearer report-token"});
    }
    SUBCASE("else those of the settings") {
        GitHubClient client("http://bogus.invalid", "report-token");
        const IssueCreateResult created = IssueCreatePipeline::Run(client, nullptr, std::string(), draft, required, {});
        CHECK(created.IssueKey == "dev/reports#12");
        CHECK(credentials.Snapshot() == std::vector<std::string>{"Bearer loopback-pat"});
    }
    SUBCASE("else, without a token in the settings, it creates nothing") {
        TrackerConfig cfg = ConfigManager::Load();
        cfg.GitHubPat.clear();
        ConfigManager::Save(cfg);
        GitHubClient client(own, "report-token");
        const IssueCreateResult created = IssueCreatePipeline::Run(client, nullptr, std::string(), draft, required, {});
        CHECK_FALSE(created.Ok);
        CHECK(created.Error.find("PAT") != std::string::npos);
        CHECK(credentials.Snapshot().empty());
    }
}

TEST_CASE("GitHub update by key — a draft that names an existing issue changes only what it sets") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackGitHubConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    HttpRequestCapture patched;
    fx.ScriptHandler(
        kIssuePath,
        [&patched](const httplib::Request& req) {
            patched.Push(req.body);
            return nlohmann::json{{"number", 7}};
        },
        "PATCH");
    IssueDraft draft;
    draft.ExistingIssueKey = "o/r#7";
    const auto run = [&client, &draft]() {
        return IssueCreatePipeline::Run(client, nullptr, "github", draft, RequiredFieldSet(), {});
    };

    SUBCASE("title, people and state go out together; empty and server-made values do not") {
        draft.FieldValues["summary"] = "renamed";
        draft.FieldValues["assignee"] = "alice, bob";
        draft.FieldValues["status"] = "closed";
        draft.FieldValues["description"] = "";
        draft.FieldValues["created"] = "2026-01-01";
        draft.FieldValues["__local"] = "x";
        const auto result = run();
        CHECK(result.Ok);
        CHECK(result.IssueKey == "o/r#7");
        const std::vector<std::string> bodies = patched.Snapshot();
        REQUIRE(bodies.size() == 1); // the state is not sent a second time
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"title", "renamed"},
                                                                 {"assignees", nlohmann::json::array({"alice", "bob"})},
                                                                 {"state", "closed"}});
        CHECK(fx.RequestCount("/repos/o/r/issues") == 0); // nothing is created
    }
    SUBCASE("what GitHub cannot change is refused, not dropped") {
        draft.FieldValues["summary"] = "renamed";
        std::string named;
        SUBCASE("a read-only field") {
            draft.FieldValues["author"] = "mallory";
            named = "'author'";
        }
        SUBCASE("a state that is not one") {
            draft.FieldValues["status"] = "Done";
            named = "'done'";
        }
        SUBCASE("a parent") {
            draft.ParentKey = "o/r#1";
            named = "parent";
        }
        const auto result = run();
        CHECK_FALSE(result.Ok);
        CHECK_FALSE(IsOfflineQueueableFailure(result));
        CHECK(result.Error.find(named) != std::string::npos);
        CHECK(patched.Snapshot().empty());
    }
    SUBCASE("GitHub is down: the update can wait in the offline queue") {
        fx.ScriptStatus(kIssuePath, 503, "PATCH");
        draft.FieldValues["summary"] = "renamed";
        CHECK(IsOfflineQueueableFailure(run()));
    }
}

TEST_CASE("GitHub audit — a comment and a create each leave a pair of rows that names who asked") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackGitHubConfig(fx);
    GitHubClient client("http://bogus.invalid", "ctor-pat");
    const TrackerConfig cfg = ConfigManager::Load();
    const std::vector<std::string> sent = {"begin github_client mcp", "result github_client mcp"};
    const std::vector<std::string> refused = {"begin github_client mcp", "result github_client mcp failed"};
    const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
    {
        const smatchet_tests::AuditEventWindow audit;
        fx.ScriptJson("/repos/o/r/issues/7/comments", nlohmann::json{{"id", 1}}, "POST");
        CHECK(client.AddIssueCommentPlain(cfg, "o/r#7", "a private remark").IsOk());
        CHECK(audit.Attributions("issue_add_comment") == sent);
        CHECK_FALSE(audit.Holds("issue_add_comment", "private remark"));
    }
    {
        const smatchet_tests::AuditEventWindow audit;
        fx.ScriptStatus("/repos/o/r/issues/7/comments", 422, "POST");
        CHECK_FALSE(client.AddIssueCommentPlain(cfg, "o/r#7", "a private remark").IsOk());
        CHECK(audit.Attributions("issue_add_comment") == refused);
        CHECK_FALSE(audit.Holds("issue_add_comment", "private remark"));
    }
    {
        const smatchet_tests::AuditEventWindow audit; // refused before a request
        CHECK_FALSE(client.AddIssueCommentPlain(cfg, "TICKET-7", "text").IsOk());
        CHECK(audit.Attributions("issue_add_comment") == refused);
    }
    const smatchet_tests::AuditEventWindow audit;
    fx.ScriptJson("/repos/o/r/issues", nlohmann::json{{"number", 12}}, "POST");
    IssueDraft draft;
    draft.ProjectKey = "o/r";
    draft.FieldValues["summary"] = "Title";
    const auto payload = client.BuildCreatePayload(draft, {});
    REQUIRE(payload.has_value());
    CHECK(client.CreateIssue(payload.value()).has_value());
    CHECK(audit.Attributions("issue_create") == sent);
}
