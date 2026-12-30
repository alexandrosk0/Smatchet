// N12 slice 3 (retire-transport-error-text.md) — kind-classification coverage for the Jira
// mutation shell: `UpdateIssueFields` (Via* helpers) and `AddIssueToSprint` now classify their
// failures into a structured TrackerError at the failure site instead of collapsing to Unknown.
// The field-edit chain's IsRetryable() consumers (13a/13b: OfflineQueueService replay,
// FieldEditPipelineService::ErrorTransient) branch on this kind, so a transport-shaped failure
// must classify retryable and a validation failure must not. A real `JiraClient` is driven at an
// in-process httplib loopback over real cpr HTTP. The cfg-less mutation paths load
// ConfigManager::Load() per request, so cases run under TestEnvGuard with the loopback config
// saved into the guard's private dir (PlaneIssueMutationHttp precedent).

#include "AuditEventWindow.h"
#include "HttpRequestCapture.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "JiraClient.h"
#include "TestEnvGuard.h"
#include "TrackerFieldCatalogPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <mutex>
#include <string>
#include <vector>

namespace {

const std::string kIssuePath = "/rest/api/3/issue/SMT-1";
const std::string kSprintPath = "/rest/agile/1.0/sprint/77/issue";
const std::string kTransitionsPath = "/rest/api/3/issue/SMT-1/transitions";

// The cfg-less mutation paths read ConfigManager::Load() per request — persist the loopback
// config into the TestEnvGuard-redirected dir so they resolve to the fixture.
void SaveLoopbackJiraConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg = ConfigManager::Load();
    const TrackerConfig loopback = fx.Config();
    cfg.TrackerType = loopback.TrackerType;
    cfg.Domain = loopback.Domain;
    cfg.Email = loopback.Email;
    cfg.ApiToken = loopback.ApiToken;
    ConfigManager::Save(cfg);
}

} // namespace

TEST_CASE("JiraClient::UpdateIssueFields classifies the PUT failure status into the TrackerError kind") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackJiraConfig(fx);
    JiraClient client;
    const nlohmann::json fields = {{"summary", "new title"}};

    SUBCASE("HTTP 400 is InvalidRequest — non-retryable, never offline-queued") {
        fx.ScriptStatus(kIssuePath, 400, "PUT");
        const TrackerError err = client.UpdateIssueFields("SMT-1", fields);
        CHECK_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK_FALSE(err.IsRetryable());
    }
    SUBCASE("HTTP 503 is ServerError — retryable, so the offline-queue fallback stays reachable") {
        fx.ScriptStatus(kIssuePath, 503, "PUT");
        const TrackerError err = client.UpdateIssueFields("SMT-1", fields);
        CHECK_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::ServerError);
        CHECK(err.IsRetryable());
    }
}

TEST_CASE("JiraClient: a merged status moves the issue through the transition of its own workflow") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackJiraConfig(fx);
    JiraClient client;

    TrackerField status;
    status.Id = "status";
    TrackerFieldCatalogPure::BuildSimpleCatalogOptions(
        nlohmann::json::array({{{"id", "3"}, {"name", "In Progress"}},
                               {{"id", "10023"}, {"name", "In Progress"}},
                               {{"id", "4"}, {"name", "Done"}}}),
        status);
    REQUIRE(status.AllowedValueOptions.size() == 2);

    // This issue's workflow has its own "In Progress" (10023), and a transition only NAMED "Done".
    fx.ScriptJson(
        kTransitionsPath,
        {{"transitions",
          nlohmann::json::array({{{"id", "51"}, {"name", "Begin"}, {"to", {{"id", "10023"}, {"name", "In Progress"}}}},
                                 {{"id", "61"}, {"name", "Done"}, {"to", {{"id", "90"}, {"name", "Closed"}}}}})}});
    std::mutex postedMutex;
    std::string posted;
    fx.ScriptHandler(
        kTransitionsPath,
        [&](const httplib::Request& req) {
            std::lock_guard<std::mutex> lock(postedMutex);
            posted = req.body;
            return nlohmann::json::object();
        },
        "POST");

    const auto move = [&](const std::string& value) {
        const Result<nlohmann::json, TrackerError> payload = client.BuildFieldPayload(status, {value});
        REQUIRE(payload.has_value());
        return client.UpdateIssueFields("SMT-1", payload.value());
    };
    const auto postedTransition = [&]() {
        std::lock_guard<std::mutex> lock(postedMutex);
        return posted;
    };
    const std::string transition51 = nlohmann::json{{"transition", {{"id", "51"}}}}.dump();

    SUBCASE("the catalog row's id belongs to another workflow: the name finds this issue's transition") {
        CHECK(move("3").IsOk());
        CHECK(postedTransition() == transition51);
    }
    SUBCASE("the id from this issue's own transitions") {
        CHECK(move("10023").IsOk());
        CHECK(postedTransition() == transition51);
    }
    SUBCASE("a name, as Ticket:transition and ticket.transition pass it") {
        CHECK(move("In Progress").IsOk());
        CHECK(postedTransition() == transition51);
    }
    SUBCASE("a picked status with no transition fails instead of following one that is only named like it") {
        CHECK_FALSE(move("4").IsOk());
        CHECK(postedTransition().empty());
    }
    SUBCASE("the issue is in the picked status already: nothing to do, and no error") {
        fx.ScriptJson(kIssuePath, {{"key", "SMT-1"}, {"fields", {{"status", {{"id", "4"}, {"name", "Done"}}}}}});
        CHECK(move("4").IsOk());
        CHECK(postedTransition().empty());
    }
    SUBCASE("the issue is in a third status: the move is refused") {
        fx.ScriptJson(kIssuePath, {{"key", "SMT-1"}, {"fields", {{"status", {{"id", "1"}, {"name", "To Do"}}}}}});
        const TrackerError err = move("4");
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail == "No valid transition found for requested status.");
    }
    SUBCASE("the status cannot be read right now: worth a retry") {
        fx.ScriptStatus(kIssuePath, 503);
        CHECK(move("4").IsRetryable());
    }
}

TEST_CASE("JiraClient: a status whose lookups gave no usable answer was not sent and can wait in the queue") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackJiraConfig(fx);
    JiraClient client;
    const nlohmann::json noTransition = {{"transitions", nlohmann::json::array()}};
    const std::string signInPage = "<html>Sign in</html>";
    smatchet_tests::HttpRequestCapture posted;
    fx.ScriptHandler(
        kTransitionsPath,
        [&posted](const httplib::Request& req) {
            posted.Push(req.body);
            return nlohmann::json::object();
        },
        "POST");
    TrackerErrorKind expected = TrackerErrorKind::Parse;

    SUBCASE("the transitions are a sign-in page") { fx.ScriptRaw(kTransitionsPath, 200, signInPage, "text/html"); }
    SUBCASE("the transitions have another shape") { fx.ScriptJson(kTransitionsPath, {{"transitions", 1}}); }
    SUBCASE("a transition's name is not text") {
        fx.ScriptJson(kTransitionsPath, {{"transitions", nlohmann::json::array({{{"id", "1"}, {"name", 5}}})}});
    }
    SUBCASE("the current status is a sign-in page") {
        fx.ScriptJson(kTransitionsPath, noTransition);
        fx.ScriptRaw(kIssuePath, 200, signInPage, "text/html");
    }
    SUBCASE("the current status is redirected to a sign-in page") {
        fx.ScriptJson(kTransitionsPath, noTransition);
        fx.ScriptStatus(kIssuePath, 302);
        expected = TrackerErrorFromHttpStatus(302, std::string()).Kind;
    }
    const TrackerError error = client.UpdateIssueFields("SMT-1", {{"status", {{"id", "4"}, {"name", "Done"}}}});
    CHECK(error.Kind == expected);
    CHECK(error.CanRepeatQueuedWrite());
    CHECK(posted.Snapshot().empty());
}

TEST_CASE("Jira create through the pipeline: the draft's status is reached by a transition") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackJiraConfig(fx);
    JiraClient client;

    // Rows as /rest/api/3/status returns them. The issue's workflow has its own id for "Done".
    TrackerField status;
    status.Id = "status";
    TrackerFieldCatalogPure::BuildSimpleCatalogOptions(
        nlohmann::json::array({{{"self", "https://example.invalid/rest/api/3/status/4"},
                                {"id", "4"},
                                {"name", "Done"},
                                {"statusCategory", {{"id", 3}, {"key", "done"}}}}}),
        status);
    fx.ScriptJson(
        kTransitionsPath,
        {{"transitions",
          nlohmann::json::array({{{"id", "61"}, {"name", "Finish"}, {"to", {{"id", "90"}, {"name", "Done"}}}}})}});
    smatchet_tests::HttpRequestCapture posted;
    fx.ScriptHandler(
        kTransitionsPath,
        [&posted](const httplib::Request& req) {
            posted.Push(req.body);
            return nlohmann::json::object();
        },
        "POST");
    fx.ScriptJson("/rest/api/3/issue", {{"id", "10001"}, {"key", "SMT-1"}}, "POST");

    IssueDraft draft;
    draft.ProjectKey = "SMT";
    draft.IssueTypeName = "Bug";
    draft.FieldValues["summary"] = "Title";
    SUBCASE("by name") { draft.FieldValues["status"] = "Done"; }
    SUBCASE("by catalog id") { draft.FieldValues["status"] = "4"; }

    const auto result = IssueCreatePipeline::Run(client, nullptr, "Jira", draft, RequiredFieldSet(), {status});
    CHECK(result.Ok);
    CHECK(result.IssueKey == "SMT-1");
    REQUIRE(posted.Snapshot().size() == 1);
    CHECK(nlohmann::json::parse(posted.Snapshot()[0]) == nlohmann::json{{"transition", {{"id", "61"}}}});
}

TEST_CASE("JiraClient::AddIssueToSprint classifies the POST failure status into the TrackerError kind") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackJiraConfig(fx);
    JiraClient client;

    SUBCASE("HTTP 400 is InvalidRequest — non-retryable") {
        fx.ScriptStatus(kSprintPath, 400, "POST");
        const TrackerError err = client.AddIssueToSprint("SMT-1", "77");
        CHECK_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK_FALSE(err.IsRetryable());
    }
    SUBCASE("empty sprint id is InvalidRequest (local validation, no HTTP)") {
        const TrackerError err = client.AddIssueToSprint("SMT-1", "");
        CHECK_FALSE(err.IsOk());
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK_FALSE(err.IsRetryable());
    }
}

TEST_CASE("Jira holds one assignee, so an assignee edit needs no re-read") {
    CHECK_FALSE(JiraClient().ReplacesAllAssignees());
}

TEST_CASE("JiraClient: a parent copied from a row is sent as its key") {
    JiraClient client;
    IssueDraft draft;
    draft.ProjectKey = "SMT";
    draft.IssueTypeName = "Task";
    draft.ParentKey = "SMT-3 - Some summary";
    draft.FieldValues["summary"] = "t";
    const auto created = client.BuildCreatePayload(draft, {});
    const auto updated = client.BuildUpdatePayload(draft, {});
    REQUIRE(created.has_value());
    REQUIRE(updated.has_value());
    const nlohmann::json parent = {{"key", "SMT-3"}};
    CHECK(created.value()["parent"] == parent);
    CHECK(updated.value()["parent"] == parent);
}

// #3317: a catalog without a project lists one type per name, and its id can belong to another project.
TEST_CASE("JiraClient::CreateIssue takes the type of the issue's own project when Jira refuses the type") {
    smatchet_tests::TestEnvGuard guard;
    JiraCatalogHttpFixture fx;
    SaveLoopbackJiraConfig(fx);
    JiraClient client;
    const std::string kCreate = "/rest/api/3/issue";
    const std::string kProject = "/rest/api/3/project/SMT";
    const std::string kTypeRefused = R"({"errorMessages":[],"errors":{"issuetype":"Specify a valid issue type"}})";

    IssueDraft draft;
    draft.ProjectKey = "SMT";
    draft.IssueTypeId = "10004";
    draft.IssueTypeName = "Story";
    draft.FieldValues["summary"] = "t";
    TrackerField types;
    types.Id = "issuetype";
    TrackerFieldOption story;
    story.Id = "10004";
    story.Value = "Story";
    types.AllowedValueOptions.push_back(story);

    std::mutex sentMutex;
    std::vector<nlohmann::json> sent;
    JiraCatalogHttpFixture::ScopedRequestObserver observer(fx, [&](const httplib::Request& req) {
        if (req.method == "POST") {
            std::lock_guard<std::mutex> lock(sentMutex);
            sent.push_back(nlohmann::json::parse(req.body)["fields"]);
        }
    });
    const auto create = [&]() {
        const auto payload = client.BuildCreatePayload(draft, {types});
        REQUIRE(payload.has_value());
        return client.CreateIssue(payload.value());
    };
    // The project's own list; the create is accepted from then on.
    const auto listTypes = [&](const std::vector<nlohmann::json>& listed) {
        const nlohmann::json issueTypes(listed);
        fx.ScriptHandler(kProject, [&fx, kCreate, issueTypes](const httplib::Request&) {
            fx.ScriptRaw(kCreate, 201, R"({"key":"SMT-9"})", "application/json", "POST");
            return nlohmann::json{{"key", "SMT"}, {"issueTypes", issueTypes}};
        });
    };
    const auto type = [](const char* id, const char* name) { return nlohmann::json{{"id", id}, {"name", name}}; };
    fx.ScriptRaw(kCreate, 400, kTypeRefused, "application/json", "POST");

    SUBCASE("the type of the same name is sent instead") {
        SUBCASE("named by the draft") {}
        SUBCASE("named by the catalog only") { draft.IssueTypeName.clear(); }
        listTypes({type("10001", "Epic"), type("10008", "Story")});
        const auto created = create();
        REQUIRE(created.has_value());
        CHECK(created.value() == "SMT-9");
        REQUIRE(sent.size() == 2);
        CHECK(sent[0] ==
              nlohmann::json{{"project", {{"key", "SMT"}}}, {"issuetype", {{"id", "10004"}}}, {"summary", "t"}});
        CHECK(sent[1] ==
              nlohmann::json{{"project", {{"key", "SMT"}}}, {"issuetype", {{"id", "10008"}}}, {"summary", "t"}});
    }
    SUBCASE("an accepted type is not looked up") {
        fx.ScriptRaw(kCreate, 201, R"({"key":"SMT-9"})", "application/json", "POST");
        CHECK(create().has_value());
        CHECK(sent.size() == 1);
        CHECK(fx.RequestCount(kProject) == 0);
    }
    SUBCASE("the refusal stands") {
        SUBCASE("when the project has no such type") { listTypes({type("10001", "Epic")}); }
        SUBCASE("when the name is not unique") { listTypes({type("10008", "Story"), type("10009", "Story")}); }
        SUBCASE("when the project lists the refused id itself") {
            listTypes({type("10004", "User Story"), type("10008", "story")});
        }
        SUBCASE("when the project cannot be read") { fx.ScriptStatus(kProject, 403); }
        SUBCASE("when the project's types are unreadable") {
            listTypes({nlohmann::json{{"id", "10008"}, {"name", nullptr}}, type("10001", "Epic")});
        }
        SUBCASE("when the draft names another type than its id has") {
            draft.IssueTypeName = "Bug";
            listTypes({type("10008", "Bug")});
        }
        const auto created = create();
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(created.error().Detail.find("Specify a valid issue type") != std::string::npos);
        CHECK(sent.size() == 1);
    }
    SUBCASE("a lookup that may work later leaves the create to be repeated, since nothing was created") {
        TrackerErrorKind kind = TrackerErrorKind::Transport;
        SUBCASE("the connection is lost") { fx.ScriptCutOff(kProject, 200, R"({"issueTypes":[)"); }
        SUBCASE("the server fails") {
            fx.ScriptStatus(kProject, 503);
            kind = TrackerErrorKind::ServerError;
        }
        const auto created = create();
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == kind);
        CHECK(created.error().RequestNotSent);
        CHECK(created.error().CanRepeatQueuedWrite());
        CHECK(sent.size() == 1);
    }
    SUBCASE("a second send whose answer is lost may have created the issue") {
        fx.ScriptHandler(kProject, [&](const httplib::Request&) {
            fx.ScriptCutOff(kCreate, 201, R"({"key":)", "POST");
            return nlohmann::json{{"issueTypes", nlohmann::json::array({type("10008", "Story")})}};
        });
        const auto created = create();
        REQUIRE_FALSE(created.has_value());
        CHECK_FALSE(created.error().CanRepeatQueuedWrite());
        CHECK(sent.size() == 2);
    }
    SUBCASE("the audit trail has one result, with the type sent last") {
        fx.ScriptHandler(kProject, [&](const httplib::Request&) {
            return nlohmann::json{{"issueTypes", nlohmann::json::array({type("10008", "Story")})}};
        });
        const smatchet_tests::AuditEventWindow audit;
        CHECK_FALSE(create().has_value());
        bool read = false;
        const std::vector<nlohmann::json> failed = audit.FailedResults("issue_create", read);
        CHECK(read);
        REQUIRE(failed.size() == 1);
        const std::string event = failed[0].dump();
        CHECK(event.find("10008") != std::string::npos);
        CHECK(event.find("10004") == std::string::npos);
        CHECK(event.find("__issuetype_name") == std::string::npos);
    }
    SUBCASE("only a refusal of the type is answered with another type") {
        SUBCASE("another field") {
            fx.ScriptRaw(kCreate, 400, R"({"errors":{"summary":"too long"}})", "application/json", "POST");
        }
        SUBCASE("a server error, after which the issue may exist") {
            fx.ScriptRaw(kCreate, 500, kTypeRefused, "application/json", "POST");
        }
        listTypes({type("10008", "Story")});
        CHECK_FALSE(create().has_value());
        CHECK(fx.RequestCount(kProject) == 0);
    }
}
