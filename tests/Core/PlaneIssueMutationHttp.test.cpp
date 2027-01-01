// TEST_COVERAGE_GAP_MAP.md Tier 2 (coverage-gap-tier2-backend-shell-fixtures.md Slice 3) —
// fixture coverage for the `PlaneIssueMutation.cpp` write shell (the audit's data-loss
// class: field PATCH, issue POST, comment POST). A real `PlaneClient` is driven at an
// in-process httplib loopback over real cpr HTTP. The cfg-less paths (UpdateIssueFields /
// CreateIssue / FetchIssueComments) resolve from on-disk ConfigManager, so those cases
// run under TestEnvGuard with the loopback config saved to the guard's private dir.
// They pin the bodies and routes Plane documents.

#include "AuditEventWindow.h"
#include "HttpRequestCapture.h"
#include "IssueDraft.h"
#include "JiraCatalogHttpFixture.h"
#include "Persistence/FieldEditAuditSource.h"
#include "PlaneClient.h"
#include "Sync/RefusalIsolatingFetchPure.h"
#include "TestEnvGuard.h"
#include "TicketFieldEditorLongTextPure.h"
#include "TrackerLabelsPure.h"

#include "DefaultTrackerBackendFactory.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using smatchet_tests::HttpRequestCapture;

namespace {

constexpr const char* kProjectUuid = "11111111-aaaa-bbbb-cccc-000000000001";
constexpr const char* kIssueUuid = "22222222-aaaa-bbbb-cccc-000000000002";

const std::string kProjectsPath = "/api/v1/workspaces/ws/projects/";
const std::string kItemsPath = std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid + "/work-items/";
const std::string kItemPath = kItemsPath + kIssueUuid + "/";
const std::string kCommentsPath = kItemsPath + kIssueUuid + "/comments/";

// An issue of another project than the active view's, reached by its visible key.
constexpr const char* kOtherProjectUuid = "33333333-aaaa-bbbb-cccc-000000000003";
constexpr const char* kOtherIssueUuid = "44444444-aaaa-bbbb-cccc-000000000004";
const std::string kByKeyPath = "/api/v1/workspaces/ws/work-items/OPS-7/";
const std::string kOtherItemPath =
    std::string("/api/v1/workspaces/ws/projects/") + kOtherProjectUuid + "/work-items/" + kOtherIssueUuid + "/";
constexpr const char* kCycleUuid = "55555555-aaaa-bbbb-cccc-000000000005";
constexpr const char* kAnnUuid = "66666666-aaaa-bbbb-cccc-000000000006";
constexpr const char* kBobUuid = "77777777-aaaa-bbbb-cccc-000000000007";
const std::string kCycleIssuesPath =
    std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid + "/cycles/c1/cycle-issues/";

nlohmann::json OtherItem() {
    return nlohmann::json{{"id", kOtherIssueUuid}, {"sequence_id", 7}, {"project", kOtherProjectUuid}};
}

// Records the bodies sent to one route and answers with an object.
void CaptureBodies(JiraCatalogHttpFixture& fx, HttpRequestCapture& capture, const std::string& path,
                   const std::string& method) {
    fx.ScriptHandler(
        path,
        [&capture](const httplib::Request& req) {
            capture.Push(req.body);
            return nlohmann::json{{"id", "x"}};
        },
        method);
}

// The one body `capture` holds; fails the test when there is not exactly one.
nlohmann::json OnlyBody(HttpRequestCapture& capture) {
    const std::vector<std::string> bodies = capture.Snapshot();
    REQUIRE(bodies.size() == 1);
    return nlohmann::json::parse(bodies.front());
}

TrackerConfig LoopbackPlaneConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg;
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = "http://127.0.0.1:" + std::to_string(fx.Port());
    cfg.PlaneWorkspaceSlug = "ws";
    cfg.PlaneApiKey = "fixture-key";
    cfg.JqlQuery = std::string(R"({"project_id":")") + kProjectUuid + "\"}";
    return cfg;
}

// The cfg-less mutation paths read ConfigManager::Load() per request — persist the
// loopback config into the TestEnvGuard-redirected dir so they resolve to the fixture.
void SaveLoopbackPlaneConfig(const JiraCatalogHttpFixture& fx) {
    TrackerConfig cfg = ConfigManager::Load();
    const TrackerConfig loopback = LoopbackPlaneConfig(fx);
    cfg.TrackerType = loopback.TrackerType;
    cfg.PlaneUrl = loopback.PlaneUrl;
    cfg.PlaneWorkspaceSlug = loopback.PlaneWorkspaceSlug;
    cfg.PlaneApiKey = loopback.PlaneApiKey;
    cfg.JqlQuery = loopback.JqlQuery;
    ConfigManager::Save(cfg);
}

void ScriptProjectResolve(JiraCatalogHttpFixture& fx) {
    fx.ScriptJson(kProjectsPath,
                  nlohmann::json{{"results", {{{"id", kProjectUuid}, {"identifier", "SMT"}, {"name", "Smatchet"}}}}});
}

const std::string kWorkspacePath = "/api/v1/workspaces/ws/";
const std::string kOtherItemsPath = kWorkspacePath + "projects/" + kOtherProjectUuid + "/work-items/";

// Two projects in one workspace; the view on screen (LoopbackPlaneConfig) shows SMT.
void ScriptTwoProjects(JiraCatalogHttpFixture& fx) {
    fx.ScriptJson(kProjectsPath,
                  nlohmann::json{{"results",
                                  {{{"id", kProjectUuid}, {"identifier", "SMT"}, {"name", "Smatchet"}},
                                   {{"id", kOtherProjectUuid}, {"identifier", "WEB"}, {"name", "Website"}}}}});
}

void ScriptItemByKey(JiraCatalogHttpFixture& fx, const std::string& key, const char* project, const char* uuid) {
    fx.ScriptJson(kWorkspacePath + "work-items/" + key + "/",
                  nlohmann::json{{"id", uuid}, {"project", project}, {"sequence_id", key.substr(key.rfind('-') + 1)}});
}

// Records the JSON bodies sent to `path`.
void Record(JiraCatalogHttpFixture& fx, const std::string& path, const std::string& method, HttpRequestCapture& capture,
            const nlohmann::json& reply) {
    fx.ScriptHandler(
        path,
        [&capture, reply](const httplib::Request& req) {
            capture.Push(req.body);
            return reply;
        },
        method);
}

TrackerField OptionField(const char* id, TrackerFieldFamily family,
                         const std::vector<std::pair<std::string, std::string>>& options) {
    TrackerField field;
    field.Id = id;
    field.Name = id;
    field.Family = family;
    for (const auto& option : options) {
        TrackerFieldOption o;
        o.Id = option.first;
        o.Value = option.second;
        field.AllowedValueOptions.push_back(std::move(o));
    }
    return field;
}

} // namespace

TEST_CASE("Plane writes go to the issue's own project, not the one on screen (#2928)") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptTwoProjects(fx);
    PlaneClient client;
    HttpRequestCapture capture;

    SUBCASE("a create goes to the draft's project") {
        Record(fx, kOtherItemsPath, "POST", capture, nlohmann::json{{"id", kOtherIssueUuid}, {"sequence_id", 4}});
        IssueDraft draft;
        draft.ProjectKey = "WEB";
        draft.FieldValues["summary"] = "for the website";
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        const auto created = client.CreateIssue(payload.value());
        REQUIRE(created.has_value());
        CHECK(created.value() == "WEB-4");
        CHECK(fx.RequestCount(kItemsPath) == 0);
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK_FALSE(nlohmann::json::parse(bodies[0]).contains("project"));
    }
    SUBCASE("a create without a project is refused, not sent to the project on screen") {
        const auto created = client.CreateIssue(nlohmann::json{{"name", "homeless"}});
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(created.error().RequestNotSent);
        CHECK(fx.RequestCount(kItemsPath) == 0);
    }
    SUBCASE("an edit and a comment ask Plane for a key this run has not seen") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        const std::string itemPath = kOtherItemsPath + kOtherIssueUuid + "/";
        Record(fx, itemPath, "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        Record(fx, itemPath + "comments/", "POST", capture, nlohmann::json{{"id", "c1"}});
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"name", "renamed"}}).IsOk());
        CHECK(client.AddIssueCommentPlain(LoopbackPlaneConfig(fx), "WEB-4", "hello").IsOk());
        CHECK(capture.Snapshot().size() == 2);
        CHECK(fx.RequestCount(kWorkspacePath + "work-items/WEB-4/") == 1); // asked once, then remembered
    }
    SUBCASE("a lookup that cannot reach Plane stays retryable, and nothing was sent") {
        fx.ScriptStatus(kWorkspacePath + "work-items/WEB-4/", 503);
        const TrackerError err = client.UpdateIssueFields("WEB-4", nlohmann::json{{"name", "renamed"}});
        CHECK(err.IsRetryable());
        CHECK(err.RequestNotSent);
    }
    SUBCASE("a parent key is sent as its UUID") {
        ScriptItemByKey(fx, "WEB-1", kOtherProjectUuid, kIssueUuid);
        Record(fx, kOtherItemsPath, "POST", capture, nlohmann::json{{"id", kOtherIssueUuid}, {"sequence_id", 5}});
        IssueDraft draft;
        draft.ProjectKey = "WEB";
        draft.ParentKey = "WEB-1";
        draft.FieldValues["summary"] = "child";
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        REQUIRE(client.CreateIssue(payload.value()).has_value());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]).value("parent", "") == kIssueUuid);
    }
}

TEST_CASE("Plane names are looked up in the project a write goes to, not the one on screen (#2928)") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptTwoProjects(fx);
    // Both projects have a "Todo" state, a "ui" label and somebody called Ann, each under ids of its own.
    constexpr const char* kState[] = {"aaaaaaaa-0000-0000-0000-000000000001", "aaaaaaaa-0000-0000-0000-000000000002"};
    constexpr const char* kLabel[] = {"bbbbbbbb-0000-0000-0000-000000000001", "bbbbbbbb-0000-0000-0000-000000000002"};
    constexpr const char* kPerson[] = {kAnnUuid, kBobUuid};
    const std::string projects[] = {kProjectsPath + kProjectUuid, kProjectsPath + kOtherProjectUuid};
    for (int i = 0; i < 2; ++i) {
        fx.ScriptJson(projects[i] + "/states/", nlohmann::json{{"results", {{{"id", kState[i]}, {"name", "Todo"}}}}});
        fx.ScriptJson(projects[i] + "/labels/", nlohmann::json{{"results", {{{"id", kLabel[i]}, {"name", "ui"}}}}});
        fx.ScriptJson(projects[i] + "/members/",
                      nlohmann::json::array({nlohmann::json{{"id", kPerson[i]}, {"display_name", "Ann"}}}));
    }
    PlaneClient client;
    REQUIRE(client.FetchFieldCatalog(LoopbackPlaneConfig(fx), "SMT").has_value()); // the project on screen
    HttpRequestCapture capture;
    Record(fx, kOtherItemsPath, "POST", capture, nlohmann::json{{"id", kOtherIssueUuid}, {"sequence_id", 4}});
    IssueDraft draft;
    draft.ProjectKey = "WEB";
    draft.IssueTypeId = kCycleUuid;
    draft.FieldValues = {{"summary", "new"}, {"assignee", "Ann"}, {"labels", "ui"}, {"status", "Todo"}};
    const auto payload = client.BuildCreatePayload(draft, {});
    REQUIRE(payload.has_value());

    SUBCASE("a create") {
        REQUIRE(client.CreateIssue(payload.value()).has_value());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"name", "new"},
                                                                 {"state", kState[1]},
                                                                 {"assignees", {kPerson[1]}},
                                                                 {"labels", {kLabel[1]}},
                                                                 {"type_id", kCycleUuid}});
    }
    SUBCASE("a name nobody has there is refused, and nothing is sent") {
        nlohmann::json unknown = payload.value();
        unknown["assignee"] = nlohmann::json::array({"Zed"});
        const auto created = client.CreateIssue(unknown);
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(created.error().RequestNotSent);
        CHECK(created.error().Detail.find("Zed") == std::string::npos); // messages name nobody
        CHECK(capture.Snapshot().empty());
    }
    SUBCASE("a state or label picked from the list on screen is the one of that name in the issue's project (#3586)") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        Record(fx, kOtherItemsPath + kOtherIssueUuid + "/", "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        const TrackerField status = OptionField("status", TrackerFieldFamily::Status, {{kState[0], "Todo"}});
        const TrackerField labels = OptionField("labels", TrackerFieldFamily::Labels, {{kLabel[0], "ui"}});
        const auto state = client.BuildFieldPayload(status, {kState[0]});
        const auto label = client.BuildFieldPayload(labels, {"ui"});
        REQUIRE(state.has_value());
        REQUIRE(label.has_value());
        CHECK(client.UpdateIssueFields("WEB-4", state.value()).IsOk());
        CHECK(client.UpdateIssueFields("WEB-4", label.value()).IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 2);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"state", kState[1]}});
        CHECK(nlohmann::json::parse(bodies[1]) == nlohmann::json{{"labels", {kLabel[1]}}});
    }
    SUBCASE("a person picked from the list on screen is never another one of the same name") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        const std::string itemPath = kOtherItemsPath + kOtherIssueUuid + "/";
        Record(fx, itemPath, "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        const TrackerError err = client.UpdateIssueFields("WEB-4", nlohmann::json{{"assignee", kPerson[0]}});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.RequestNotSent);
        CHECK(fx.RequestCount(itemPath) == 0);
    }
    SUBCASE("a label the issue's project does not have is refused, so the item keeps its labels") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        const std::string itemPath = kOtherItemsPath + kOtherIssueUuid + "/";
        Record(fx, itemPath, "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results", {{{"id", kLabel[1]}, {"name", "api"}}}}});
        const TrackerError err = client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kLabel[0]}}});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.RequestNotSent);
        CHECK(err.Detail.find("'ui'") != std::string::npos); // the name, not the id
        const TrackerError unknown = client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kCycleUuid}}});
        CHECK(unknown.Kind == TrackerErrorKind::InvalidRequest);
        fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results", nlohmann::json::array()}}); // none at all
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kLabel[0]}}}).RequestNotSent);
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kCycleUuid}}}).RequestNotSent);
        fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results", {{{"id", kLabel[1]}, {"name", "api"}}}}});
        CHECK(fx.RequestCount(itemPath) == 0);
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kLabel[1]}}}).IsOk());
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", nlohmann::json::array()}}).IsOk());
        CHECK(fx.RequestCount(itemPath) == 2);
        // An answer that is not a list proves nothing about the label, so the edit is not sent unchecked.
        fx.ScriptRaw(projects[1] + "/labels/", 200, "<html>Sign in</html>", "text/html");
        const TrackerError unread = client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kLabel[1]}}});
        CHECK(unread.Kind == TrackerErrorKind::Parse);
        CHECK(unread.RequestNotSent);
        fx.ScriptRaw(projects[1] + "/labels/", 403, "{}", "application/json"); // not readable for this account
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kLabel[0]}}}).RequestNotSent);
        CHECK(fx.RequestCount(itemPath) == 2);
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kLabel[1]}}}).IsOk());
        CHECK(fx.RequestCount(itemPath) == 3);
    }
    SUBCASE("a label name is matched as a whole, also with a comma in it") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        const std::string itemPath = kOtherItemsPath + kOtherIssueUuid + "/";
        Record(fx, itemPath, "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        const auto send = [&](const char* pickedName, const nlohmann::json& otherLabels) {
            CAPTURE(pickedName);
            fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results", otherLabels}});
            const TrackerField labels = OptionField("labels", TrackerFieldFamily::Labels, {{kLabel[0], pickedName}});
            REQUIRE(client.BuildFieldPayload(labels, {kLabel[0]}).has_value());
            return client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kLabel[0]}}});
        };
        const nlohmann::json ui{{"id", kLabel[1]}, {"name", "ui"}};
        const nlohmann::json ux{{"id", kCycleUuid}, {"name", "ux"}};
        const nlohmann::json unnamed{{"id", "cccccccc-0000-0000-0000-000000000001"}, {"name", ""}};
        const nlohmann::json both{{"id", kCycleUuid}, {"name", "ui, ux"}};
        for (const char* name : {"ui, ux", "ui,", ",", "", kLabel[1]}) {
            const TrackerError err = send(name, nlohmann::json::array({ui, ux, unnamed}));
            CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
            CHECK(err.RequestNotSent);
        }
        CHECK(
            send("ui", nlohmann::json::array({ui, {{"id", kCycleUuid}, {"name", "ui"}}})).RequestNotSent); // which one?
        CHECK(fx.RequestCount(itemPath) == 0);
        fx.ScriptJson(itemPath, nlohmann::json{{"id", kOtherIssueUuid}, {"labels", nlohmann::json::array()}});
        CHECK(send("ui, ux", nlohmann::json::array({ui, both})).IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"labels", {kCycleUuid}}});
    }
    SUBCASE("a view that was synced after the issue's field list was loaded brings states of another project") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        Record(fx, kOtherItemsPath + kOtherIssueUuid + "/", "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        const TrackerConfig cfg = ConfigManager::Load(); // its view is of SMT
        PlaneClient fresh;
        REQUIRE(fresh.FetchFieldCatalog(cfg, "WEB").has_value());
        (void)fresh.FetchIssuesStreamed([](std::vector<CachedTicket>&&) {}, nullptr, &cfg, nullptr);
        CHECK(fresh.UpdateIssueFields("WEB-4", nlohmann::json{{"state", kState[0]}}).IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == nlohmann::json{{"state", kState[1]}});
    }
    SUBCASE("a label edit keeps the labels that only the issue's project has") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        const std::string itemPath = kOtherItemsPath + kOtherIssueUuid + "/";
        Record(fx, itemPath, "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        const nlohmann::json ui{{"id", kLabel[1]}, {"name", "ui"}};
        const nlohmann::json own{{"id", kCycleUuid}, {"name", "web, only"}};
        const nlohmann::json web{{"id", "cccccccc-0000-0000-0000-000000000001"}, {"name", "web"}};
        const nlohmann::json only{{"id", "cccccccc-0000-0000-0000-000000000002"}, {"name", "only"}};
        // The cell's text, split at its commas: what the item has, and the picked "ui" of the list on screen.
        const std::vector<std::string> cell = {"web", "only", "ui"};
        const TrackerField labels = OptionField("labels", TrackerFieldFamily::Labels, {{kLabel[0], "ui"}});
        fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results", {ui, own}}});
        // While every loaded row is of the project on screen, a name that is not in its list is a mistake.
        CHECK_FALSE(client.BuildFieldPayload(labels, cell).has_value());
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"name", "x"}}).IsOk()); // now a row of WEB is known
        const auto kept = client.BuildFieldPayload(labels, cell);
        REQUIRE(kept.has_value());
        CHECK(client.UpdateIssueFields("WEB-4", kept.value()).IsOk());
        const nlohmann::json sent = nlohmann::json::parse(capture.Snapshot().back());
        REQUIRE(sent.value("labels", nlohmann::json::array()).size() == 2);
        CHECK(std::count(sent["labels"].begin(), sent["labels"].end(), kCycleUuid) == 1);
        CHECK(std::count(sent["labels"].begin(), sent["labels"].end(), kLabel[1]) == 1);
        CHECK(fx.RequestCount(itemPath) == 2);

        // Two labels of one name, and one without a name: each id stays.
        const nlohmann::json twin{{"id", "cccccccc-0000-0000-0000-000000000003"}, {"name", "ui"}};
        const nlohmann::json unnamed{{"id", "cccccccc-0000-0000-0000-000000000004"}, {"name", ""}};
        fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results", {ui, own, twin, unnamed}}});
        const nlohmann::json ids = {ui["id"], twin["id"], unnamed["id"], own["id"]};
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", ids}}).IsOk());
        CHECK(nlohmann::json::parse(capture.Snapshot().back()) == nlohmann::json{{"labels", ids}});

        fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results", {ui, own}}});
        const auto typo = client.BuildFieldPayload(labels, {"ui", "uu"});
        REQUIRE(typo.has_value());
        const TrackerError refused = client.UpdateIssueFields("WEB-4", typo.value());
        CHECK(refused.RequestNotSent);
        CHECK(refused.Detail.find("'uu'") != std::string::npos);

        // "web, only" or "web" and "only"? The ids of the list on screen say the second, the item can hold the first.
        fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results", {ui, own, web, only}}});
        CHECK(client.UpdateIssueFields("WEB-4", kept.value()).RequestNotSent);
        const char* const kSmtWeb = "dddddddd-0000-0000-0000-000000000001";
        const char* const kSmtOnly = "dddddddd-0000-0000-0000-000000000002";
        const TrackerField both =
            OptionField("labels", TrackerFieldFamily::Labels, {{kSmtWeb, "web"}, {kSmtOnly, "only"}});
        fx.ScriptJson(projects[0] + "/labels/", nlohmann::json{{"results",
                                                                {{{"id", kLabel[0]}, {"name", "ui"}},
                                                                 {{"id", kSmtWeb}, {"name", "web"}},
                                                                 {{"id", kSmtOnly}, {"name", "only"}}}}});
        REQUIRE(client.FetchFieldCatalog(LoopbackPlaneConfig(fx), "SMT").has_value());
        const auto unclear = client.BuildFieldPayload(both, {"web", "only"});
        REQUIRE(unclear.has_value());
        CHECK(client.UpdateIssueFields("WEB-4", unclear.value()).RequestNotSent);
        CHECK(fx.RequestCount(itemPath) == 3);
    }
    SUBCASE("a label with a comma is not swapped for the label one of its parts names") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        const std::string itemPath = kOtherItemsPath + kOtherIssueUuid + "/";
        Record(fx, itemPath, "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        const char* const kWebOnly = "cccccccc-0000-0000-0000-000000000001";
        fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results",
                                                                {{{"id", kCycleUuid}, {"name", "web, only"}},
                                                                 {{"id", kWebOnly}, {"name", "web"}},
                                                                 {{"id", kLabel[1]}, {"name", "ui"}}}}});
        bool picked = false; // whether the list on screen has a label "web" too
        SUBCASE("sent by name") {}
        SUBCASE("sent by the id of another project") {
            picked = true;
            fx.ScriptJson(projects[0] + "/labels/",
                          nlohmann::json{{"results", nlohmann::json::array(
                                                         {nlohmann::json{{"id", kLabel[0]}, {"name", "web"}}})}});
            REQUIRE(client.FetchFieldCatalog(LoopbackPlaneConfig(fx), "SMT").has_value());
        }
        const nlohmann::json edit{
            {"labels", nlohmann::json::array({picked ? kLabel[0] : "web"})}}; // "only" was unticked
        const auto holds = [&](const nlohmann::json& labels) {
            fx.ScriptJson(itemPath, nlohmann::json{{"id", kOtherIssueUuid}, {"labels", labels}});
        };
        holds(nlohmann::json::array({kCycleUuid}));
        const TrackerError cut = client.UpdateIssueFields("WEB-4", edit);
        CHECK(cut.RequestNotSent);
        CHECK(cut.Detail.find("web, only") != std::string::npos);
        holds(nlohmann::json::array({nlohmann::json{{"id", kCycleUuid}, {"name", "web, only"}}}));
        CHECK(client.UpdateIssueFields("WEB-4", edit).RequestNotSent);
        fx.ScriptJson(itemPath, nlohmann::json{{"id", kOtherIssueUuid}}); // says nothing about its labels
        CHECK(client.UpdateIssueFields("WEB-4", edit).RequestNotSent);
        CHECK(capture.Snapshot().empty());

        holds(nlohmann::json::array({kWebOnly, kLabel[1]})); // here "web" is a label of its own
        CHECK(client.UpdateIssueFields("WEB-4", edit).IsOk());
        REQUIRE(capture.Snapshot().size() == 1);
        CHECK(nlohmann::json::parse(capture.Snapshot().back()) ==
              nlohmann::json{{"labels", nlohmann::json::array({kWebOnly})}});
        fx.ScriptStatus(itemPath, 503);
        const TrackerError unread = client.UpdateIssueFields("WEB-4", edit);
        CHECK(unread.RequestNotSent);
        CHECK(unread.CanRepeatQueuedWrite());
        CHECK(capture.Snapshot().size() == 1);
    }
    SUBCASE("a label that left the issue's own project is not sent from an older list") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        const std::string itemPath = kOtherItemsPath + kOtherIssueUuid + "/";
        Record(fx, itemPath, "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        const TrackerConfig cfg = LoopbackPlaneConfig(fx);
        REQUIRE(client.FetchFieldCatalog(cfg, "WEB").has_value());
        fx.ScriptJson(projects[1] + "/labels/", nlohmann::json{{"results", {{{"id", kCycleUuid}, {"name", "api"}}}}});
        REQUIRE(client.FetchFieldCatalog(cfg, "WEB").has_value());
        CHECK(client.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kLabel[1]}}}).RequestNotSent);
        CHECK(fx.RequestCount(itemPath) == 0);
    }
    SUBCASE("a create with a state of the view's project waits for its name, or has it from the picked option") {
        PlaneClient fresh;
        draft.FieldValues = {{"summary", "new"}, {"status", kState[0]}};
        const auto create = [&](const std::vector<TrackerField>& catalog) {
            const auto body = fresh.BuildCreatePayload(draft, catalog);
            REQUIRE(body.has_value());
            return fresh.CreateIssue(body.value());
        };
        {
            const smatchet_tests::AuditEventWindow audit; // the queue asks again on every pass, so no entries
            const auto early = create({});
            REQUIRE_FALSE(early.has_value());
            CHECK(early.error().WaitsForSetup);
            CHECK(early.error().RequestNotSent);
            bool read = false;
            CHECK(audit.FailedResults("issue_create", read).empty());
            CHECK(read);
        }
        CHECK(capture.Snapshot().empty());
        REQUIRE(create({OptionField("status", TrackerFieldFamily::Status, {{kState[0], "Todo"}})}).has_value());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]).value("state", "") == kState[1]);
    }
    SUBCASE("an edit queued before a restart waits until the names are known") {
        ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);
        const std::string itemPath = kOtherItemsPath + kOtherIssueUuid + "/";
        Record(fx, itemPath, "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        const nlohmann::json queued[] = {{{"state", kState[0]}}, {{"labels", {kLabel[0]}}}};
        PlaneClient fresh;
        for (const nlohmann::json& edit : queued) {
            CAPTURE(edit.dump());
            const TrackerError early = fresh.UpdateIssueFields("WEB-4", edit);
            CHECK(early.WaitsForSetup); // the queue keeps the row and spends no attempt
            CHECK(early.RequestNotSent);
        }
        CHECK(fx.RequestCount(itemPath) == 0);
        CHECK(fresh.UpdateIssueFields("WEB-4", nlohmann::json{{"state", kState[1]}}).IsOk()); // its own needs no name
        CHECK(fx.RequestCount(itemPath) == 1);
        REQUIRE(fresh.FetchFieldCatalog(LoopbackPlaneConfig(fx), "SMT").has_value());
        // The names stay known after the lists of the issue's own project took their place.
        REQUIRE(fresh.FetchFieldCatalog(LoopbackPlaneConfig(fx), "WEB").has_value());
        for (const nlohmann::json& edit : queued) {
            CHECK(fresh.UpdateIssueFields("WEB-4", edit).IsOk());
        }
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 3);
        CHECK(nlohmann::json::parse(bodies[1]) == nlohmann::json{{"state", kState[1]}});
        CHECK(nlohmann::json::parse(bodies[2]) == nlohmann::json{{"labels", {kLabel[1]}}});
        // An id nobody can name is refused for good, although the lists on screen are the issue's own.
        const TrackerError unknown = fresh.UpdateIssueFields("WEB-4", nlohmann::json{{"labels", {kCycleUuid}}});
        CHECK(unknown.RequestNotSent);
        CHECK_FALSE(unknown.WaitsForSetup);
        // While a saved field list stands in for a fetched one, the picked option brings the name.
        PlaneClient served;
        const TrackerField status = OptionField("status", TrackerFieldFamily::Status, {{kState[0], "Todo"}});
        const auto picked = served.BuildFieldPayload(status, {kState[0]});
        REQUIRE(picked.has_value());
        CHECK(served.UpdateIssueFields("WEB-4", picked.value()).IsOk());
        CHECK(nlohmann::json::parse(capture.Snapshot().back()) == nlohmann::json{{"state", kState[1]}});
    }
    SUBCASE("a list that cannot be read keeps the create queued") {
        fx.ScriptStatus(projects[1] + "/labels/", 503);
        const auto created = client.CreateIssue(payload.value());
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().IsRetryable());
        CHECK(created.error().RequestNotSent);
        CHECK(capture.Snapshot().empty());
    }
    SUBCASE("a shutdown before the create sends nothing") {
        client.SetMutationCancelToken(std::make_shared<std::atomic<bool>>(true));
        const auto created = client.CreateIssue(nlohmann::json{{"project", "WEB"}, {"name", "x"}});
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().ProvablyNotApplied());
        CHECK(capture.Snapshot().empty());
    }
}

// Every label edit of an issue whose project is not the one on screen is sent as the user meant it, or refused.
TEST_CASE("Plane label edits across projects never change another label") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    std::vector<std::string> names; // the labels of the issue's project
    SUBCASE("a label of each part") { names = {"a", "b", "a, b", "ui"}; }
    SUBCASE("a label in a label") { names = {"a", "a, b", "a, b, c", "ui"}; }
    SUBCASE("labels that overlap") { names = {"a, b", "B, c", "ui"}; }
    const std::vector<std::string> pool = {"a", "b", "c", "a, b", "ui"}; // what the project on screen can have
    const auto idOf = [](char project, std::size_t i) {
        return std::string(8, project) + "-0000-0000-0000-00000000000" + std::to_string(i);
    };
    const auto listOf = [](const std::vector<std::pair<std::string, std::string>>& options) {
        nlohmann::json results = nlohmann::json::array();
        for (const auto& option : options) {
            results.push_back(nlohmann::json{{"id", option.first}, {"name", option.second}});
        }
        return nlohmann::json{{"results", results}};
    };
    ScriptTwoProjects(fx);
    const std::string projects[] = {kProjectsPath + kProjectUuid, kProjectsPath + kOtherProjectUuid};
    std::vector<std::pair<std::string, std::string>> own;
    for (std::size_t i = 0; i < names.size(); ++i) {
        own.emplace_back(idOf('b', i), names[i]);
    }
    fx.ScriptJson(projects[1] + "/labels/", listOf(own));
    const std::string itemPath = kOtherItemsPath + kOtherIssueUuid + "/";
    ScriptItemByKey(fx, "WEB-4", kOtherProjectUuid, kOtherIssueUuid);

    std::size_t sent = 0;
    std::size_t refused = 0;
    for (std::size_t screen = 0; screen < (std::size_t{1} << pool.size()); ++screen) {
        std::vector<std::pair<std::string, std::string>> shown;
        for (std::size_t i = 0; i < pool.size(); ++i) {
            if ((screen >> i) & 1U) {
                shown.emplace_back(idOf('a', i), pool[i]);
            }
        }
        fx.ScriptJson(projects[0] + "/labels/", listOf(shown));
        HttpRequestCapture capture;
        Record(fx, itemPath, "PATCH", capture, nlohmann::json{{"id", kOtherIssueUuid}});
        PlaneClient client;
        REQUIRE(client.FetchFieldCatalog(LoopbackPlaneConfig(fx), "SMT").has_value());
        REQUIRE(client.UpdateIssueFields("WEB-4", nlohmann::json{{"name", "x"}}).IsOk()); // its row is known
        const TrackerField field = OptionField("labels", TrackerFieldFamily::Labels, shown);
        for (std::size_t held = 1; held < (std::size_t{1} << names.size()); ++held) {
            std::vector<std::string> holds;
            nlohmann::json heldIds = nlohmann::json::array();
            std::vector<std::string> cell;
            for (std::size_t i = 0; i < names.size(); ++i) {
                if ((held >> i) & 1U) {
                    holds.push_back(names[i]);
                    heldIds.push_back(own[i].first);
                    TrackerLabelsPure::AppendCsvLabels(cell, names[i]);
                }
            }
            cell = TrackerLabelsPure::SortAndUniqueLabels(std::move(cell));
            fx.ScriptJson(itemPath, nlohmann::json{{"id", kOtherIssueUuid}, {"labels", heldIds}});
            std::vector<std::string> rows = cell; // what can be ticked and unticked
            for (const auto& option : shown) {
                rows.push_back(option.second);
            }
            rows = TrackerLabelsPure::SortAndUniqueLabels(std::move(rows));
            for (const std::string& row : rows) {
                std::vector<std::string> edited = cell;
                std::vector<std::string> meant = holds;
                (void)TrackerLabelsPure::ApplyLabelEvent(edited, row, false);
                // Unticking a part that is no label of the issue has no meaning that could be sent.
                const bool unticked = TrackerLabelsPure::ContainsLabelCaseInsensitive(cell, row);
                const bool clear = !unticked || TrackerLabelsPure::ContainsLabelCaseInsensitive(holds, row);
                // Ticking "a, b" on an issue that has it beside "a" and "b" changes nothing: its parts hide it.
                (void)TrackerLabelsPure::ApplyLabelEvent(meant, row, !unticked);
                const std::size_t before = capture.Snapshot().size();
                const auto payload = client.BuildFieldPayload(field, edited);
                const bool accepted = payload.has_value() && client.UpdateIssueFields("WEB-4", payload.value()).IsOk();
                const std::vector<std::string> bodies = capture.Snapshot();
                REQUIRE(bodies.size() == before + (accepted ? 1U : 0U));
                if (!accepted) {
                    ++refused;
                    continue;
                }
                ++sent;
                std::vector<std::string> got;
                const nlohmann::json body = nlohmann::json::parse(bodies.back());
                for (const nlohmann::json& id : body.at("labels")) {
                    const auto label =
                        std::find_if(own.begin(), own.end(), [&id](const std::pair<std::string, std::string>& entry) {
                            return entry.first == id.get<std::string>();
                        });
                    REQUIRE(label != own.end());
                    got.push_back(label->second);
                }
                CAPTURE(screen);
                CAPTURE(nlohmann::json(holds).dump());
                CAPTURE(row);
                CAPTURE(nlohmann::json(got).dump());
                CHECK(clear);
                CHECK(TrackerLabelsPure::SortAndUniqueLabels(got) ==
                      TrackerLabelsPure::SortAndUniqueLabels(std::move(meant)));
            }
        }
    }
    CHECK(sent > 0);
    CHECK(refused > 0);
}

TEST_CASE("Plane edit of an issue listed by UUID, when the view names no project") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    TrackerConfig cfg = ConfigManager::Load();
    const std::string viewQuery = cfg.JqlQuery;
    cfg.JqlQuery.clear();
    ConfigManager::Save(cfg);
    HttpRequestCapture capture;
    Record(fx, kItemPath, "PATCH", capture, nlohmann::json{{"id", kIssueUuid}});
    PlaneClient client;
    const nlohmann::json edit = {{"name", "x"}};

    SUBCASE("several projects: it waits, also once a field list is loaded, until a view names the project") {
        ScriptTwoProjects(fx);
        const auto waits = [](const TrackerError& error) {
            return error.Kind == TrackerErrorKind::InvalidRequest && error.WaitsForSetup && error.RequestNotSent;
        };
        {
            const smatchet_tests::AuditEventWindow audit; // the queue asks again on every pass, so no entries
            CHECK(waits(client.UpdateIssueFields(kIssueUuid, edit)));
            CHECK(waits(client.AddIssueToSprint(kIssueUuid, "c1")));
            CHECK(waits(client.AddIssueCommentPlain(cfg, kIssueUuid, "text")));
            CHECK(audit.Attributions("issue_add_comment").empty());
            bool read = false;
            CHECK(audit.FailedResults("issue_update_fields", read).empty());
            CHECK(read);
            CHECK(audit.FailedResults("issue_add_to_sprint", read).empty());
            CHECK(read);
        }
        REQUIRE(client.FetchFieldCatalog(cfg, "WEB").has_value());
        CHECK(waits(client.UpdateIssueFields(kIssueUuid, edit)));
        const auto read = client.FetchIssuesForKeys(cfg, {kIssueUuid}, ViewsStore());
        REQUIRE_FALSE(read.has_value());
        CHECK(waits(read.error()));
        CHECK_FALSE(smatchet::sync::IsTrackerRefusal(read.error())); // the tracker was not asked about the issue
        CHECK(capture.Snapshot().empty());
        cfg.JqlQuery = viewQuery;
        ConfigManager::Save(cfg);
        CHECK(client.UpdateIssueFields(kIssueUuid, edit).IsOk());
        CHECK(capture.Snapshot().size() == 1);
    }
    SUBCASE("the only project of the workspace takes it") {
        ScriptProjectResolve(fx);
        CHECK(client.UpdateIssueFields(kIssueUuid, edit).IsOk());
        CHECK(capture.Snapshot().size() == 1);
    }
}

TEST_CASE("Plane create payload — lists loaded by a project's display name are known as that project's") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptTwoProjects(fx);
    const char* const labelId = "aaaaaaaa-0000-0000-0000-000000000001";
    fx.ScriptJson(kWorkspacePath + "projects/" + kOtherProjectUuid + "/labels/",
                  nlohmann::json{{"results", {{{"id", labelId}, {"name", "ui"}}}}});
    PlaneClient client;
    const auto catalog = client.FetchFieldCatalog(ConfigManager::Load(), "Website");
    REQUIRE(catalog.has_value());
    IssueDraft draft;
    draft.ProjectKey = "Website";
    draft.FieldValues["summary"] = "x";
    draft.FieldValues["labels"] = "ui";
    const auto payload = client.BuildCreatePayload(draft, catalog.value().Fields);
    REQUIRE(payload.has_value());
    CHECK(payload.value()["labels"] == nlohmann::json::array({labelId})); // a name when the lists are another project's
}

TEST_CASE("Plane create after a sync goes to the project that has the name now") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptTwoProjects(fx);
    const std::string newWebItems = kWorkspacePath + "projects/88888888-aaaa-bbbb-cccc-000000000008/work-items/";
    HttpRequestCapture first;
    HttpRequestCapture second;
    Record(fx, kOtherItemsPath, "POST", first, nlohmann::json{{"id", kOtherIssueUuid}, {"sequence_id", 4}});
    Record(fx, newWebItems, "POST", second, nlohmann::json{{"id", kIssueUuid}, {"sequence_id", 1}});
    fx.ScriptJson(kItemsPath, nlohmann::json{{"results", nlohmann::json::array()}, {"next_page_results", false}});
    PlaneClient client;
    IssueDraft draft;
    draft.ProjectKey = "WEB";
    draft.FieldValues["summary"] = "for the website";
    const auto create = [&]() {
        const auto payload = client.BuildCreatePayload(draft, {});
        return payload.has_value() && client.CreateIssue(payload.value()).has_value();
    };
    REQUIRE(create());
    CHECK(first.Snapshot().size() == 1);

    // WEB is renamed, and another project takes the identifier.
    fx.ScriptJson(
        kProjectsPath,
        nlohmann::json{
            {"results",
             {{{"id", kProjectUuid}, {"identifier", "SMT"}, {"name", "Smatchet"}},
              {{"id", kOtherProjectUuid}, {"identifier", "OLD"}, {"name", "Old website"}},
              {{"id", "88888888-aaaa-bbbb-cccc-000000000008"}, {"identifier", "WEB"}, {"name", "Website"}}}}});
    const TrackerConfig cfg = ConfigManager::Load();
    (void)client.FetchIssuesStreamed([](std::vector<CachedTicket>&&) {}, nullptr, &cfg, nullptr);
    REQUIRE(create());
    CHECK(first.Snapshot().size() == 1);
    CHECK(second.Snapshot().size() == 1);
}

TEST_CASE("Plane writes stay with the workspace their client was made for (#2922)") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptTwoProjects(fx);
    HttpRequestCapture capture;
    Record(fx, kItemPath, "PATCH", capture, nlohmann::json{{"id", kIssueUuid}});
    const std::unique_ptr<ITrackerBackend> client =
        DefaultTrackerBackendFactory().Create("Plane", ConfigManager::Load());
    REQUIRE(client->Mutations()->UpdateIssueFields(kIssueUuid, nlohmann::json{{"name", "x"}}).IsOk());

    TrackerConfig other = ConfigManager::Load();
    SUBCASE("no list loaded yet") {}
    SUBCASE("a project's lists are loaded, so a people search needs no project lookup") {
        fx.ScriptJson(kWorkspacePath + "projects/" + kProjectUuid + "/members/", nlohmann::json::array());
        REQUIRE(client->FieldCatalog()->FetchFieldCatalog(other, "SMT").has_value());
        REQUIRE(client->Collaboration()->SearchUsersByQuery(other, "jane").has_value());
    }
    other.PlaneWorkspaceSlug = "elsewhere";
    ConfigManager::Save(other); // between two rows of a replay pass
    const auto refused = [](const TrackerError& error) { return error.IsRetryable() && error.RequestNotSent; };
    CHECK(refused(client->Mutations()->UpdateIssueFields(kIssueUuid, nlohmann::json{{"name", "y"}})));
    CHECK(refused(client->Mutations()->CreateIssue(nlohmann::json{{"project", "SMT"}, {"name", "y"}}).error()));
    CHECK(refused(client->Collaboration()->AddIssueCommentPlain(other, kIssueUuid, "y")));
    CHECK(refused(client->Reader().FetchIssuesForKeys(other, {"SMT-1"}, ViewsStore()).error()));
    const auto people = client->Collaboration()->SearchUsersByQuery(other, "jane");
    REQUIRE_FALSE(people.has_value());
    CHECK(refused(people.error()));
    CHECK(capture.Snapshot().size() == 1);

    other.PlaneWorkspaceSlug = "ws";
    ConfigManager::Save(other);
    CHECK(client->Mutations()->UpdateIssueFields(kIssueUuid, nlohmann::json{{"name", "y"}}).IsOk());
}

TEST_CASE("Plane cell text is resolved while a lookup waits for the server (#2931)") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    std::promise<void> asked;
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    std::atomic<bool> first{true};
    fx.ScriptHandler(kProjectsPath, [&, released](const httplib::Request&) {
        if (first.exchange(false)) {
            asked.set_value();
        }
        released.wait_for(std::chrono::seconds(8));
        return nlohmann::json{{"results", nlohmann::json::array()}};
    });
    PlaneClient client;
    std::future<TrackerError> edit = std::async(std::launch::async, [&client]() {
        return client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"name", "x"}});
    });
    const bool started = asked.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    std::future<std::string> cell =
        std::async(std::launch::async, [&client]() { return client.ResolveDisplayValue("status", nullptr, "state"); });
    const bool drawn = cell.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    release.set_value(); // before any assertion, so a failure cannot leave a thread waiting
    CHECK(started);
    CHECK(drawn);
    CHECK(cell.get() == "state");
    CHECK_FALSE(edit.get().IsOk());
}

TEST_CASE("Plane update — PATCH wire shape, visual-key cache, and error taxonomy") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;

    SUBCASE("UUID issue id PATCHes the work-item with the payload verbatim") {
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kItemPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json{{"id", kIssueUuid}};
            },
            "PATCH");
        const nlohmann::json fields = {{"name", "renamed"}, {"priority", "urgent"}};
        const TrackerError err = client.UpdateIssueFields(kIssueUuid, fields);
        CHECK(err.IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        CHECK(nlohmann::json::parse(bodies[0]) == fields);
    }
    SUBCASE("a cycle goes through the cycle's own route, never the work-item") {
        HttpRequestCapture capture;
        CaptureBodies(fx, capture, kCycleIssuesPath, "POST");
        TrackerField sprint;
        sprint.Id = "sprint";
        SUBCASE("as a field edit") { CHECK(client.UpdateField(kIssueUuid, sprint, {"c1"}).IsOk()); }
        SUBCASE("as the sprint step") { CHECK(client.AddIssueToSprint(kIssueUuid, "c1").IsOk()); }
        CHECK(OnlyBody(capture) == nlohmann::json{{"issues", nlohmann::json::array({kIssueUuid})}});
        CHECK(fx.RequestCount(kItemPath) == 0);
    }
    SUBCASE("a cycle mixed with other fields, or no cycle, sends nothing") {
        nlohmann::json fields = {{"cycle", "c1"}, {"name", "x"}};
        SUBCASE("mixed") {}
        SUBCASE("cleared") { fields = {{"cycle", nullptr}}; }
        CHECK(client.UpdateIssueFields(kIssueUuid, fields).Kind == TrackerErrorKind::InvalidRequest);
        CHECK(fx.RequestCount(kItemPath) == 0);
        CHECK(fx.RequestCount(kCycleIssuesPath) == 0);
    }
    SUBCASE("an issue that is not loaded is looked up once, and its own project takes the write") {
        HttpRequestCapture capture;
        fx.ScriptJson(kByKeyPath, OtherItem());
        CaptureBodies(fx, capture, kOtherItemPath, "PATCH");
        CHECK(client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "a"}}).IsOk());
        CHECK(client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "b"}}).IsOk());
        CHECK(capture.Snapshot().size() == 2);
        CHECK(fx.RequestCount(kByKeyPath) == 1);
        CHECK(fx.RequestCount(kProjectsPath) == 0);
    }
    SUBCASE("a failed lookup keeps its kind and counts as not sent") {
        TrackerErrorKind expected = TrackerErrorKind::NotFound;
        std::string key = "OPS-7";
        SUBCASE("no such issue") { fx.ScriptStatus(kByKeyPath, 404); }
        SUBCASE("key refused") {
            fx.ScriptStatus(kByKeyPath, 401);
            expected = TrackerErrorKind::Auth;
        }
        SUBCASE("an answer without a project") {
            fx.ScriptJson(kByKeyPath, nlohmann::json{{"id", kOtherIssueUuid}});
            expected = TrackerErrorKind::Parse;
        }
        SUBCASE("an answer for another issue") {
            nlohmann::json other = OtherItem();
            other["sequence_id"] = 8;
            fx.ScriptJson(kByKeyPath, other);
            expected = TrackerErrorKind::Parse;
        }
        SUBCASE("a text that is no key is not looked up") {
            key = "not a key";
            expected = TrackerErrorKind::InvalidRequest;
        }
        const TrackerError err = client.UpdateIssueFields(key, nlohmann::json{{"name", "x"}});
        CHECK(err.Kind == expected);
        CHECK(err.RequestNotSent);
        CHECK(fx.RequestCount(kOtherItemPath) == 0);
    }
    SUBCASE("an assignee edit is sent as the `assignees` list") {
        HttpRequestCapture capture;
        CaptureBodies(fx, capture, kItemPath, "PATCH");
        nlohmann::json queued;
        nlohmann::json expected = nlohmann::json::array({kAnnUuid});
        SUBCASE("several people") {
            queued = std::string(kAnnUuid) + ", " + kBobUuid;
            expected = nlohmann::json::array({kAnnUuid, kBobUuid});
        }
        SUBCASE("one person, as older versions queued it") { queued = kAnnUuid; }
        SUBCASE("nobody") {
            queued = "";
            expected = nlohmann::json::array();
        }
        SUBCASE("nobody, as older versions queued it") {
            queued = nullptr;
            expected = nlohmann::json::array();
        }
        CHECK(client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"assignee", queued}}).IsOk());
        CHECK(OnlyBody(capture) == nlohmann::json{{"assignees", expected}});
    }
    SUBCASE("a parent named by key is sent by id") {
        HttpRequestCapture capture;
        fx.ScriptJson(kByKeyPath, OtherItem());
        CaptureBodies(fx, capture, kItemPath, "PATCH");
        CHECK(client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"parent", "OPS-7"}}).IsOk());
        CHECK(OnlyBody(capture) == nlohmann::json{{"parent", kOtherIssueUuid}});
    }
    SUBCASE("an update is recorded in Backend Audit, failed or not") {
        const smatchet_tests::AuditEventWindow audit;
        bool ok = false;
        SUBCASE("accepted") {
            fx.ScriptJson(kItemPath, nlohmann::json{{"id", kIssueUuid}}, "PATCH");
            ok = true;
        }
        SUBCASE("refused") { fx.ScriptStatus(kItemPath, 400, "PATCH"); }
        CHECK(client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"name", "x"}}).IsOk() == ok);
        bool read = false;
        const std::vector<nlohmann::json> failed = audit.FailedResults("issue_update_fields", read);
        CHECK(read);
        CHECK(failed.size() == (ok ? 0u : 1u));
    }
    SUBCASE("non-2xx PATCH surfaces the Plane error body and maps the status kind") {
        fx.ScriptRaw(kItemPath, 400, R"({"error":"state is not a valid field"})", "application/json", "PATCH");
        const TrackerError err = client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"state", kOtherIssueUuid}});
        CHECK(err.Kind == TrackerErrorKind::InvalidRequest);
        CHECK(err.Detail.find("Plane API error: 400") != std::string::npos);
        CHECK(err.Detail.find("state is not a valid field") != std::string::npos);
    }
}

TEST_CASE("Plane create — visual key derivation, key→UUID cache write, created-key-unknown") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;

    SUBCASE("201 with id + sequence_id returns the SMT-<seq> visual key and warms the cache") {
        fx.ScriptJson(kItemsPath, nlohmann::json{{"id", kIssueUuid}, {"sequence_id", 9}}, "POST");
        const auto created = client.CreateIssue(nlohmann::json{{"project", "SMT"}, {"name", "new item"}});
        REQUIRE(created.has_value());
        CHECK(created.value() == "SMT-9");

        // The create recorded SMT-9 → UUID, so an immediate visual-key edit resolves
        // without a grid refresh — the exact offline-replay-after-create seam.
        fx.ScriptJson(kItemPath, nlohmann::json{{"id", kIssueUuid}}, "PATCH");
        CHECK(client.UpdateIssueFields("SMT-9", nlohmann::json{{"name", "renamed"}}).IsOk());
        CHECK(fx.RequestCount(kItemPath) == 1);
    }
    SUBCASE("2xx with an unparseable body is Ok(empty) — the created-key-unknown contract") {
        fx.ScriptRaw(kItemsPath, 200, "definitely not json", "text/plain", "POST");
        const auto created = client.CreateIssue(nlohmann::json{{"project", "SMT"}, {"name", "new item"}});
        REQUIRE(created.has_value());
        CHECK(created.value().empty());
    }
    SUBCASE("non-2xx create surfaces the field-error object and maps the status kind") {
        fx.ScriptRaw(kItemsPath, 400, R"({"name":["This field may not be blank."]})", "application/json", "POST");
        const auto created = client.CreateIssue(nlohmann::json{{"project", "SMT"}, {"name", ""}});
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::InvalidRequest);
        CHECK(created.error().Detail.find("may not be blank") != std::string::npos);
    }
}

TEST_CASE("Plane BuildFieldPayload — a label's id wins over another label's name") {
    PlaneClient client; // empty cache, so the field's own options are used: no HTTP
    TrackerField labels;
    labels.Id = "labels";
    labels.AllowedValueOptions.resize(2);
    labels.AllowedValueOptions[0].Id = "l1";
    labels.AllowedValueOptions[0].Value = "l2";
    labels.AllowedValueOptions[1].Id = "l2";
    labels.AllowedValueOptions[1].Value = "Bug";
    for (const char* const value : {"l2", "Bug"}) {
        const auto built = client.BuildFieldPayload(labels, {value});
        REQUIRE(built);
        CHECK(built.value()["labels"] == nlohmann::json::array({"l2"}));
    }
}

TEST_CASE("Plane BuildFieldPayload — the body each grid edit sends") {
    // Pure on an empty cache: no HTTP, no ConfigManager.
    PlaneClient client;
    const auto build = [&client](const char* fieldId, const std::vector<std::string>& values) {
        TrackerField field;
        field.Id = fieldId;
        const auto payload = client.BuildFieldPayload(field, values);
        REQUIRE(payload.has_value());
        return payload.value();
    };

    SUBCASE("title, status and labels use Plane's own names") {
        CHECK(build("summary", {"t"}) == nlohmann::json{{"name", "t"}});
        CHECK(build("status", {"state-uuid"}) == nlohmann::json{{"state", "state-uuid"}});
        CHECK(build("labels", {"l1", "l2"}) == nlohmann::json{{"labels", nlohmann::json::array({"l1", "l2"})}});
    }
    SUBCASE("a set priority is sent as is") {
        CHECK(build("priority", {"high"}) == nlohmann::json{{"priority", "high"}});
    }
    SUBCASE("clearing the priority sends none") {
        CHECK(build("priority", {}) == nlohmann::json{{"priority", "none"}});
        CHECK(build("priority", {""}) == nlohmann::json{{"priority", "none"}});
    }
    SUBCASE("the assignees stay one text under the field's id, which the conflict dialog can show and re-use") {
        CHECK(build("assignee", {"u1", "u2"}) == nlohmann::json{{"assignee", "u1, u2"}});
        CHECK(build("assignee", {"u1, u2"}) == nlohmann::json{{"assignee", "u1, u2"}});
        CHECK(build("assignee", {}) == nlohmann::json{{"assignee", ""}});
    }
    SUBCASE("a description edited as HTML is sent as it is, Markdown is converted (#3314)") {
        const auto rawEdit = [&build](const std::string& html) {
            return build("description", TicketFieldEditorLongTextPure::ValuesToSend({html}, true));
        };
        CHECK(rawEdit("<p>a</p>") == nlohmann::json{{"description_html", "<p>a</p>"}});
        CHECK(rawEdit("\n <p>a</p>") == nlohmann::json{{"description_html", "\n <p>a</p>"}});
        CHECK(rawEdit("Note: <b>a</b>") == nlohmann::json{{"description_html", "<div>Note: <b>a</b></div>"}});
        CHECK(rawEdit("<hr>*a* &lt;") == nlohmann::json{{"description_html", "<div><hr>*a* &lt;</div>"}});
        CHECK(rawEdit("") == nlohmann::json{{"description_html", ""}});
        const auto typed = TicketFieldEditorLongTextPure::ValuesToSend({"Note: <b>*a*</b>"}, false);
        CHECK(build("description", typed) ==
              nlohmann::json{{"description_html", "<p>Note: &lt;b&gt;<em>a</em>&lt;/b&gt;</p>"}});
    }
    SUBCASE("a cycle is on its own") { CHECK(build("sprint", {"c1"}) == nlohmann::json{{"cycle", "c1"}}); }
}

TEST_CASE("Plane BuildFieldPayload — refuses what Plane would misread") {
    PlaneClient client;
    TrackerField field;
    std::vector<std::string> values;
    SUBCASE("an unknown priority") {
        field.Id = "priority";
        values = {"sky-high"};
    }
    SUBCASE("a person who is not in the member list, before the member list is loaded into the client") {
        field.Id = "assignee";
        TrackerFieldOption alice;
        alice.Id = "u1";
        alice.Value = "Alice";
        field.AllowedValueOptions.push_back(alice);
        values = {"u1", "Zed"};
    }
    SUBCASE("clearing the cycle") { field.Id = "sprint"; }
    SUBCASE("a custom field") { field.Id = "aaaaaaaa-1111-2222-3333-00000000c400"; }
    const auto payload = client.BuildFieldPayload(field, values);
    REQUIRE_FALSE(payload.has_value());
    CHECK(payload.error().Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("Plane draft payloads — Plane's own names, and only the values the draft holds") {
    PlaneClient client;
    IssueDraft draft;
    const char* const kTypeUuid = "55555555-aaaa-bbbb-cccc-000000000005";

    SUBCASE("a create") {
        draft.IssueTypeId = kTypeUuid;
        draft.ParentKey = "SMT-3";
        draft.FieldValues["summary"] = "t";
        draft.FieldValues["assignee"] = "u1, u2";
        draft.FieldValues["labels"] = "l1, l2";
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        const nlohmann::json expected = {{"name", "t"},
                                         {"type_id", kTypeUuid},
                                         {"parent", "SMT-3"},
                                         {"assignee", "u1, u2"},
                                         {"labels", nlohmann::json::array({"l1", "l2"})}};
        CHECK(payload.value() == expected);
    }
    SUBCASE("a parent copied from a row is sent as its key") {
        draft.ParentKey = "SMT-3 - Some summary";
        draft.FieldValues["summary"] = "t";
        const auto created = client.BuildCreatePayload(draft, {});
        const auto updated = client.BuildUpdatePayload(draft, {});
        REQUIRE(created.has_value());
        REQUIRE(updated.has_value());
        CHECK(created.value()["parent"] == "SMT-3");
        CHECK(updated.value()["parent"] == "SMT-3");
    }
    SUBCASE("a type Plane has no id for is left out") {
        draft.IssueTypeName = "Task";
        draft.FieldValues["summary"] = "t";
        const auto payload = client.BuildCreatePayload(draft, {});
        REQUIRE(payload.has_value());
        CHECK(payload.value() == nlohmann::json{{"name", "t"}});
    }
    SUBCASE("an update of the status touches nothing else") {
        draft.FieldValues["status"] = "state-uuid";
        draft.FieldValues["priority"] = "";
        const auto payload = client.BuildUpdatePayload(draft, {});
        REQUIRE(payload.has_value());
        CHECK(payload.value() == nlohmann::json{{"state", "state-uuid"}});
    }
}

TEST_CASE("Plane draft payloads — a custom field is refused by name, never dropped") {
    PlaneClient client;
    const char* const kCustomUuid = "aaaaaaaa-1111-2222-3333-00000000c400";
    TrackerField custom;
    custom.Id = kCustomUuid;
    custom.Name = "Story Points";
    custom.IsCustom = true;
    IssueDraft draft;
    draft.FieldValues["summary"] = "t";

    SUBCASE("filled in") {
        draft.FieldValues[kCustomUuid] = "8";
        for (const auto& payload :
             {client.BuildCreatePayload(draft, {custom}), client.BuildUpdatePayload(draft, {custom})}) {
            REQUIRE_FALSE(payload.has_value());
            CHECK(payload.error().Kind == TrackerErrorKind::InvalidRequest);
            CHECK(payload.error().Detail.find("Story Points") != std::string::npos);
        }
        CHECK_FALSE(client.BuildCreatePayload(draft, {}).has_value()); // also without the catalog
    }
    SUBCASE("left blank") {
        draft.FieldValues[kCustomUuid] = " ";
        CHECK(client.BuildCreatePayload(draft, {custom}).value() == nlohmann::json{{"name", "t"}});
    }
}

TEST_CASE("Plane create — sends the translated body, and nothing when the parent is unknown") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;
    HttpRequestCapture capture;
    CaptureBodies(fx, capture, kItemsPath, "POST");
    const nlohmann::json fields = {
        {"project", "SMT"}, {"name", "t"}, {"assignee", std::string(kAnnUuid) + ", " + kBobUuid}, {"parent", "OPS-7"}};
    const smatchet_tests::AuditEventWindow audit;

    SUBCASE("parent found") {
        fx.ScriptJson(kByKeyPath, OtherItem());
        CHECK(client.CreateIssue(fields).has_value());
        const nlohmann::json expected = {
            {"name", "t"}, {"assignees", nlohmann::json::array({kAnnUuid, kBobUuid})}, {"parent", kOtherIssueUuid}};
        CHECK(OnlyBody(capture) == expected);
    }
    SUBCASE("parent lookup fails") {
        fx.ScriptStatus(kByKeyPath, 403);
        const auto created = client.CreateIssue(fields);
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error().Kind == TrackerErrorKind::Auth);
        CHECK(created.error().RequestNotSent);
        CHECK(capture.Snapshot().empty());
        bool read = false;
        const std::vector<nlohmann::json> failed = audit.FailedResults("issue_create", read);
        CHECK(read);
        CHECK(failed.size() == 1);
    }
}

TEST_CASE("Plane lookups with the network down — retryable and not sent, so the caller can queue the write") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;
    TrackerConfig cfg = LoopbackPlaneConfig(fx);
    TrackerError err;
    // The issue / parent lookup drops the connection; everything else would answer.
    SUBCASE("update") {
        cfg.PlaneUrl = "http://127.0.0.1:9";
        ConfigManager::Save(cfg);
        err = client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "x"}});
    }
    SUBCASE("comment") {
        cfg.PlaneUrl = "http://127.0.0.1:9";
        err = client.AddIssueCommentPlain(cfg, "OPS-7", "text");
    }
    SUBCASE("create with a parent") {
        REQUIRE(client.UpdateIssueFields(kIssueUuid, nlohmann::json{{"name", "x"}}).Kind ==
                TrackerErrorKind::NotFound); // resolves the project
        cfg.PlaneUrl = "http://127.0.0.1:9";
        ConfigManager::Save(cfg);
        const auto created =
            client.CreateIssue(nlohmann::json{{"project", kProjectUuid}, {"name", "t"}, {"parent", "OPS-7"}});
        REQUIRE_FALSE(created.has_value());
        err = created.error();
    }
    CHECK(err.Kind == TrackerErrorKind::Transport);
    CHECK(err.IsRetryable());
    CHECK(err.RequestNotSent);
}

TEST_CASE("Plane lookup — a server error is retryable and not sent") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    fx.ScriptStatus(kByKeyPath, 503);
    PlaneClient client;
    const TrackerError err = client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "x"}});
    CHECK(err.IsRetryable());
    CHECK(err.RequestNotSent);
}

TEST_CASE("Plane ProbeIssueExists — only the issue's own page can say deleted") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    const TrackerConfig cfg = LoopbackPlaneConfig(fx);
    PlaneClient client;
    SUBCASE("an unknown key still exists, with no request") {
        CHECK(client.ProbeIssueExists(cfg, "OPS-7").value());
        CHECK(fx.RequestCount(kByKeyPath) == 0);
    }
    SUBCASE("a known key is asked for in its own project") {
        fx.ScriptJson(kByKeyPath, OtherItem());
        fx.ScriptJson(kOtherItemPath, OtherItem(), "PATCH");
        REQUIRE(client.UpdateIssueFields("OPS-7", nlohmann::json{{"name", "x"}}).IsOk());
        bool exists = true;
        SUBCASE("there") { fx.ScriptJson(kOtherItemPath, OtherItem()); }
        SUBCASE("deleted") {
            fx.ScriptStatus(kOtherItemPath, 404);
            exists = false;
        }
        const auto probe = client.ProbeIssueExists(cfg, "OPS-7");
        REQUIRE(probe.has_value());
        CHECK(probe.value() == exists);
    }
}

TEST_CASE("Plane AddIssueToSprint — a refusal is recorded in Backend Audit") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    fx.ScriptStatus(kCycleIssuesPath, 400, "POST");
    PlaneClient client;
    const smatchet_tests::AuditEventWindow audit;
    CHECK_FALSE(client.AddIssueToSprint(kIssueUuid, "c1").IsOk());
    bool read = false;
    const std::vector<nlohmann::json> failed = audit.FailedResults("issue_add_to_sprint", read);
    CHECK(read);
    CHECK(failed.size() == 1);
}

TEST_CASE("Plane asks for the re-read before an assignee write") { CHECK(PlaneClient().ReplacesAllAssignees()); }

TEST_CASE("Plane FetchIssueEditMeta — built-in fields only, with no request") {
    PlaneClient client;
    const auto meta = client.FetchIssueEditMeta(TrackerConfig(), "SMT-1");
    REQUIRE(meta.has_value());
    CHECK(meta.value().count("assignee") == 1);
    CHECK(meta.value().count("aaaaaaaa-1111-2222-3333-00000000c400") == 0);
}

TEST_CASE("Plane comments — post converts markdown to comment_html; fetch maps the envelope") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;
    const TrackerConfig cfg = LoopbackPlaneConfig(fx);

    SUBCASE("AddIssueCommentPlain POSTs comment_html to the work-item comments route") {
        HttpRequestCapture capture;
        fx.ScriptHandler(
            kCommentsPath,
            [&capture](const httplib::Request& req) {
                capture.Push(req.body);
                return nlohmann::json{{"id", "comment-1"}};
            },
            "POST");
        const TrackerError err = client.AddIssueCommentPlain(cfg, kIssueUuid, "some **bold** text");
        CHECK(err.IsOk());
        const std::vector<std::string> bodies = capture.Snapshot();
        REQUIRE(bodies.size() == 1);
        const nlohmann::json body = nlohmann::json::parse(bodies[0]);
        REQUIRE(body.contains("comment_html"));
        // MarkdownConvert renders to Plane's HTML subset — the text and the emphasis
        // must survive; the exact tag shape is the converter's contract, not ours.
        CHECK(body["comment_html"].get<std::string>().find("bold") != std::string::npos);
    }
    SUBCASE("a comment on an issue the grid has not loaded goes to the issue's own project") {
        fx.ScriptJson(kByKeyPath, OtherItem());
        fx.ScriptJson(kOtherItemPath + "comments/", nlohmann::json{{"id", "c"}}, "POST");
        CHECK(client.AddIssueCommentPlain(cfg, "OPS-7", "text").IsOk());
    }
    SUBCASE("a comment whose issue cannot be looked up was not sent") {
        fx.ScriptStatus(kByKeyPath, 403);
        const TrackerError err = client.AddIssueCommentPlain(cfg, "OPS-7", "text");
        CHECK(err.Kind == TrackerErrorKind::Auth);
        CHECK(err.RequestNotSent);
    }
    SUBCASE("missing config is a fail-fast Auth error with zero HTTP calls") {
        TrackerConfig blank;
        const TrackerError err = client.AddIssueCommentPlain(blank, kIssueUuid, "text");
        CHECK(err.Kind == TrackerErrorKind::Auth);
        CHECK(fx.RequestCount(kCommentsPath) == 0);
    }
    SUBCASE("FetchIssueComments unwraps the results envelope and maps rows") {
        fx.ScriptJson(kCommentsPath, nlohmann::json{{"results",
                                                     {{{"id", "c1"}, {"comment_html", "<p>first</p>"}},
                                                      {{"id", "c2"}, {"comment_html", "<p>second</p>"}}}}});
        const auto comments = client.FetchIssueComments(kIssueUuid);
        REQUIRE(comments.has_value());
        CHECK(comments.value().size() == 2);
    }
    SUBCASE("a comment without author details names the member the catalog loaded (#2969)") {
        fx.ScriptJson(kProjectsPath + kProjectUuid + "/members/",
                      nlohmann::json::array({nlohmann::json{{"id", kAnnUuid}, {"display_name", "Ann"}}}));
        REQUIRE(client.FetchFieldCatalog(cfg, "SMT").has_value());
        fx.ScriptJson(kCommentsPath, nlohmann::json::array({nlohmann::json{{"id", "c1"}, {"created_by", kAnnUuid}}}));
        const auto comments = client.FetchIssueComments(kIssueUuid);
        REQUIRE(comments.has_value());
        REQUIRE(comments.value().size() == 1);
        CHECK(comments.value().front().Author == "Ann");
    }
    SUBCASE("FetchIssueComments non-200 maps the status kind") {
        fx.ScriptStatus(kCommentsPath, 404);
        const auto comments = client.FetchIssueComments(kIssueUuid);
        REQUIRE_FALSE(comments.has_value());
        CHECK(comments.error().Kind == TrackerErrorKind::NotFound);
    }
}

// #2951: labels are edited as comma-joined text, so a label with a comma in its name arrives as its parts.
TEST_CASE("Plane BuildFieldPayload sends the id of a label with a comma in its name") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    fx.ScriptJson(std::string("/api/v1/workspaces/ws/projects/") + kProjectUuid + "/labels/",
                  nlohmann::json{{"results",
                                  {{{"id", "l-1"}, {"name", "bug, urgent"}},
                                   {{"id", "l-2"}, {"name", "new"}},
                                   {{"id", "l-3"}, {"name", "a"}},
                                   {{"id", "l-4"}, {"name", "a, b"}},
                                   {{"id", "l-5"}, {"name", "b"}}}}});
    PlaneClient client;
    REQUIRE(client.FetchFieldCatalog(LoopbackPlaneConfig(fx), "SMT").has_value());

    TrackerField labels;
    labels.Id = "labels";
    const auto built = client.BuildFieldPayload(labels, {"bug", "new", "urgent"});
    REQUIRE(built.has_value());
    CHECK(built.value() == nlohmann::json{{"labels", nlohmann::json::array({"l-2", "l-1"})}});

    // A command hands the whole text over as one value.
    const auto joined = client.BuildFieldPayload(labels, {"bug, urgent, new"});
    REQUIRE(joined.has_value());
    CHECK(joined.value() == built.value());
    const auto whole = client.BuildFieldPayload(labels, {"a, b"}); // names one label exactly
    REQUIRE(whole.has_value());
    CHECK(whole.value() == nlohmann::json{{"labels", nlohmann::json::array({"l-4"})}});

    for (const std::vector<std::string>& values : {std::vector<std::string>{"a", "b"}, {"a, b, new"}}) {
        const auto unclear = client.BuildFieldPayload(labels, values); // "a, b", or the two labels?
        REQUIRE_FALSE(unclear.has_value());
        CHECK(unclear.error().Detail.find("a, b") != std::string::npos);
    }
}

TEST_CASE("Plane audit — a comment and a create each leave a pair of rows that names who asked") {
    JiraCatalogHttpFixture fx;
    smatchet_tests::TestEnvGuard env;
    SaveLoopbackPlaneConfig(fx);
    ScriptProjectResolve(fx);
    PlaneClient client;
    const TrackerConfig cfg = LoopbackPlaneConfig(fx);
    const std::vector<std::string> sent = {"begin plane_client mcp", "result plane_client mcp"};
    const std::vector<std::string> refused = {"begin plane_client mcp", "result plane_client mcp failed"};
    const FieldEditAuditSource::ScopedOverride byMcp(FieldEditAuditSource::kMcp);
    {
        const smatchet_tests::AuditEventWindow audit;
        fx.ScriptJson(kCommentsPath, nlohmann::json{{"id", "c1"}}, "POST");
        CHECK(client.AddIssueCommentPlain(cfg, kIssueUuid, "a private remark").IsOk());
        CHECK(audit.Attributions("issue_add_comment") == sent);
        CHECK_FALSE(audit.Holds("issue_add_comment", "private remark"));
    }
    {
        const smatchet_tests::AuditEventWindow audit;
        fx.ScriptStatus(kCommentsPath, 403, "POST");
        CHECK_FALSE(client.AddIssueCommentPlain(cfg, kIssueUuid, "a private remark").IsOk());
        CHECK(audit.Attributions("issue_add_comment") == refused);
        CHECK_FALSE(audit.Holds("issue_add_comment", "private remark"));
    }
    {
        const smatchet_tests::AuditEventWindow audit; // refused before a request
        CHECK_FALSE(client.AddIssueCommentPlain(TrackerConfig(), kIssueUuid, "text").IsOk());
        CHECK(audit.Attributions("issue_add_comment") == refused);
    }
    const smatchet_tests::AuditEventWindow audit;
    fx.ScriptJson(kItemsPath, nlohmann::json{{"id", kIssueUuid}, {"sequence_id", 9}}, "POST");
    CHECK(client.CreateIssue(nlohmann::json{{"project", "SMT"}, {"name", "new item"}}).has_value());
    CHECK(audit.Attributions("issue_create") == sent);
}
