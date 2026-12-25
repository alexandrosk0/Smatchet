// Every field a tracker lets the user edit can wait in the offline queue (Quality Pillar 6).
//
// The field catalog and the editable set come from the real clients, answered by a loopback HTTP server, because a
// catalog field that forgets its Family is exactly what a hand-built TrackerField hides: such a field keeps
// TrackerFieldFamily::Unknown and its offline edits are refused. Each editable field is then queued through the
// real pipeline, and the queued row must hold a value the offline conflict dialog can show and a conflict base.
//
// A field that cannot be queued today is listed by name with its reason. The list must match exactly, so the test
// also fails when a gap is closed and its entry stays behind.

#include "../support/FakeEditMetaDeps.h"
#include "../support/FakeFieldEditDeps.h"
#include "../support/JiraCatalogHttpFixture.h"
#include "../support/OfflineQueueTestEnv.h"

#include "Config/ConfigManager.h"
#include "EditMetaCacheService.h"
#include "FieldEditPipelineService.h"
#include "GitHubClient.h"
#include "IssueTransitionsCacheService.h"
#include "JiraClient.h"
#include "LinearClient.h"
#include "OfflineQueueService.h" // OfflineFieldEditMergeDetail
#include "PlaneClient.h"
#include "StringUtil.h"
#include "Tracker/TrackerFieldPayloadPure.h"
#include "Tracker/TrackerFieldSchema.h"
#include "Ui/BulkFieldEditPure.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

using smatchet_tests::FakeEditMetaDeps;
using smatchet_tests::FakeFieldEditDeps;
using smatchet_tests::OfflineQueueTestEnvGuard;

namespace {

using EditableMap = std::unordered_map<std::string, bool>;

std::string LoopbackUrl(const JiraCatalogHttpFixture& fx) { return "http://127.0.0.1:" + std::to_string(fx.Port()); }

nlohmann::json OneNode(const nlohmann::json& node) { return nlohmann::json{{"nodes", nlohmann::json::array({node})}}; }

// What the field's editor commits: an option's id, else a text its kind accepts. `outShown` is what the user picked.
std::vector<std::string> EditedValue(const TrackerField& field, std::string& outShown) {
    if (!field.AllowedValueOptions.empty()) {
        const TrackerFieldOption& option = field.AllowedValueOptions.front();
        outShown = option.Value;
        if (field.Family == TrackerFieldFamily::CascadingSelect && !option.Children.empty()) {
            const TrackerFieldOption& child = option.Children.front();
            outShown += " > " + child.Value;
            return {option.Id + '\x1f' + child.Id};
        }
        return {option.Id.empty() ? option.Value : option.Id};
    }
    if (field.Id == "timeoriginalestimate" || field.Id == "timeestimate") {
        outShown = "2d";
        return {outShown};
    }
    switch (field.Family) {
    case TrackerFieldFamily::Number:
        outShown = "3";
        break;
    case TrackerFieldFamily::Date:
        outShown = "2026-01-02";
        break;
    case TrackerFieldFamily::DateTime:
        outShown = "2026-01-02T03:04:00.000+0000";
        break;
    case TrackerFieldFamily::Sprint:
        outShown = "77";
        break;
    default:
        outShown = "mine";
        break;
    }
    return {outShown};
}

// The queued value as the offline conflict dialog shows it. A row with a rich base goes through the merge helper
// (OfflineQueueService::ResolveFieldEditThreeWayMerge). For any other row that is true of ADF and HTML text only, and
// the rest is shown in its readable form (ResolveFieldEditScalarConflict). False when the dialog cannot read it.
bool ReadAsConflictDialog(const TrackerField& field, const nlohmann::json& payload, bool richBase,
                          std::string& outMine) {
    const auto value = payload.find(field.Id);
    const auto html = payload.find(field.Id + "_html");
    const bool adf = value != payload.end() && value->is_object() && value->value("type", std::string()) == "doc";
    const auto text = value != payload.end() ? value : html;
    if (text != payload.end() && (richBase || adf || text == html)) {
        outMine = TrimCopy(OfflineFieldEditMergeDetail::MineValueToMarkdown(*text));
        return true;
    }
    return TrackerFieldPayloadPure::TryDescribeQueuedFieldValueReadable(field.Id, &field, payload, outMine);
}

// Queues an edit of `field` as the grid does and checks the row. A rich value counts as the base of a rich field.
void CheckQueuedRow(const std::shared_ptr<ITrackerBackend>& backend, const std::string& issueKey,
                    const TrackerField& field, const std::string& richBase, bool longTextEditor) {
    FakeFieldEditDeps deps;
    deps.BackendImpl = backend;
    FakeEditMetaDeps editMetaDeps;
    editMetaDeps.BackendImpl = backend;
    EditMetaCacheService editMeta(editMetaDeps);
    IssueTransitionsCacheService transitions(editMetaDeps);
    FieldEditPipelineService pipeline(deps, editMeta, transitions);

    std::string shown;
    FieldEditCommitRequest req;
    req.IssueId = issueKey;
    req.Field = field;
    req.Values = EditedValue(field, shown);
    if (longTextEditor) {
        smatchet::grid::bulk::CaptureLongTextBase(richBase, "before", req);
    } else {
        smatchet::grid::bulk::CaptureScalarBase("before", req);
    }
    const FieldEditCommitOutcome outcome = pipeline.QueueWithoutSending(req);
    CHECK_MESSAGE(outcome.Error.empty(), outcome.Error);
    REQUIRE(outcome.Kind == FieldEditCommitKind::QueuedOffline);
    REQUIRE(deps.Enqueued.size() == 1);
    const FakeFieldEditDeps::EnqueuedEdit& row = deps.Enqueued.front();
    CHECK(row.OriginalRichValue == richBase);
    CHECK(row.HasOriginalValue == richBase.empty());
    CHECK(row.OriginalValue == (richBase.empty() ? "before" : ""));

    std::string mine;
    const nlohmann::json payload = nlohmann::json::parse(row.FieldsPayloadJson);
    CAPTURE(row.FieldsPayloadJson);
    CHECK(ReadAsConflictDialog(field, payload, !richBase.empty(), mine));
    CHECK(mine == shown);
}

// Sorted and joined, so that a failed comparison prints the field ids.
std::string Ids(const std::set<std::string>& ids) {
    std::string out;
    for (const std::string& id : ids) {
        out += (out.empty() ? "" : " ") + id;
    }
    return out;
}

// Queues an edit of every field that is not read-only and that the tracker marks editable. Returns the ids the queue
// refuses to hold; `outChecked` gets every id it tried, so a case can tell that nothing was skipped.
std::string QueueEveryEditableField(const std::shared_ptr<ITrackerBackend>& backend,
                                    const std::vector<TrackerField>& catalog, const EditableMap& editable,
                                    const std::string& issueKey, std::string& outChecked) {
    std::set<std::string> refused;
    std::set<std::string> checked;
    for (const TrackerField& field : catalog) {
        const auto canEdit = editable.find(ToLowerAsciiCopy(field.Id)); // as EditMetaCacheService looks it up
        if (field.ReadOnly || canEdit == editable.end() || !canEdit->second) {
            continue;
        }
        CAPTURE(field.Id);
        checked.insert(field.Id);
        if (!FieldEditPipelineService::FieldEditSupportsOfflineQueue(field)) {
            refused.insert(field.Id);
            continue;
        }
        CheckQueuedRow(backend, issueKey, field, std::string(), false);
        if (field.Id == "description") { // the field that comes with a rich value, on Jira and Plane
            CheckQueuedRow(backend, issueKey, field, "<p>before</p>", true);
        }
        if (field.Family == TrackerFieldFamily::Text) {
            CheckQueuedRow(backend, issueKey, field, std::string(), true); // a tracker without rich text
        }
    }
    outChecked = Ids(checked);
    return Ids(refused);
}

} // namespace

TEST_CASE("Linear: every editable field can wait in the offline queue") {
    OfflineQueueTestEnvGuard env;
    JiraCatalogHttpFixture fx;
    const nlohmann::json team = {{"id", "team-uuid"},
                                 {"states", OneNode({{"id", "s1"}, {"name", "Todo"}, {"type", "unstarted"}})},
                                 {"labels", OneNode({{"id", "l1"}, {"name", "bug"}})},
                                 {"members", OneNode({{"id", "u1"}, {"name", "alice"}, {"displayName", "Alice"}})},
                                 {"projects", OneNode({{"id", "p1"}, {"name", "Launch"}})}};
    fx.ScriptJson("/graphql", nlohmann::json{{"data", {{"team", team}}}}, "POST");
    TrackerConfig cfg;
    cfg.LinearBaseUrl = LoopbackUrl(fx) + "/graphql";
    cfg.LinearApiKey = "fixture-key";
    cfg.LinearTeamId = "team-uuid";
    const auto client = std::make_shared<LinearClient>(cfg.LinearBaseUrl, cfg.LinearApiKey);
    const auto catalog = client->FetchFieldCatalog(cfg, "ENG");
    REQUIRE(catalog.has_value());
    const auto editable = client->FetchIssueEditMeta(cfg, "ENG-1");
    REQUIRE(editable.has_value());

    std::string checked;
    CHECK(QueueEveryEditableField(client, catalog.value().Fields, editable.value(), "ENG-1", checked) == "");
    CHECK(checked == "assignee description labels priority project status summary");
}

TEST_CASE("Plane: every editable field can wait in the offline queue") {
    OfflineQueueTestEnvGuard env;
    JiraCatalogHttpFixture fx;
    const std::string uuid = "11111111-aaaa-bbbb-cccc-000000000001";
    const std::string projects = "/api/v1/workspaces/ws/projects/";
    const std::string project = projects + uuid;
    fx.ScriptJson(projects, nlohmann::json{{"results", {{{"id", uuid}, {"identifier", "SMT"}, {"name", "Smatchet"}}}}});
    fx.ScriptJson(project + "/states/", nlohmann::json{{"results", {{{"id", "state-1"}, {"name", "Backlog"}}}}});
    fx.ScriptJson(project + "/cycles/", nlohmann::json{{"results", {{{"id", "cycle-1"}, {"name", "Week 1"}}}}});
    fx.ScriptJson(project + "/labels/", nlohmann::json{{"results", {{{"id", "label-1"}, {"name", "bug"}}}}});
    fx.ScriptJson(project + "/members/", nlohmann::json::array({{{"id", "u1"}, {"display_name", "Alice"}}}));
    TrackerConfig cfg;
    cfg.TrackerType = "Plane";
    cfg.PlaneUrl = LoopbackUrl(fx);
    cfg.PlaneWorkspaceSlug = "ws";
    cfg.PlaneApiKey = "fixture-key";
    const auto client = std::make_shared<PlaneClient>();
    const auto catalog = client->FetchFieldCatalog(cfg, uuid);
    REQUIRE(catalog.has_value());
    const auto editable = client->FetchIssueEditMeta(cfg, "SMT-1");
    REQUIRE(editable.has_value());

    std::string checked;
    CHECK(QueueEveryEditableField(client, catalog.value().Fields, editable.value(), "SMT-1", checked) == "");
    CHECK(checked == "assignee description labels priority sprint status summary");
}

TEST_CASE("GitHub: every editable field can wait in the offline queue, except the known gap") {
    OfflineQueueTestEnvGuard env;
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/repos/o/r/assignees", nlohmann::json::array({{{"login", "alice"}}}));
    fx.ScriptJson("/graphql", nlohmann::json::parse(R"({"data": {"user": null, "organization": {"projectV2": {
        "id": "PVT_1", "title": "Roadmap", "fields": {"nodes": [
          {"id": "F1", "name": "Notes", "dataType": "TEXT"},
          {"id": "F2", "name": "Size", "dataType": "NUMBER"},
          {"id": "F3", "name": "Due", "dataType": "DATE"},
          {"id": "F4", "name": "Priority", "dataType": "SINGLE_SELECT", "options": [{"id": "o1", "name": "High"}]}
        ]}}}}})"),
                  "POST");
    TrackerConfig cfg;
    cfg.TrackerType = "github";
    cfg.GitHubBaseUrl = LoopbackUrl(fx);
    cfg.GitHubPat = "fixture-pat";
    cfg.GitHubOwner = "o";
    cfg.GitHubRepo = "r";
    cfg.GitHubProjectNumber = 5;
    const auto client = std::make_shared<GitHubClient>(cfg.GitHubBaseUrl, cfg.GitHubPat);
    const auto catalog = client->FetchFieldCatalog(cfg, "o/r");
    REQUIRE(catalog.has_value());
    REQUIRE(catalog.value().Warning.empty());
    const auto editable = client->FetchIssueEditMeta(cfg, "o/r#7");
    REQUIRE(editable.has_value());

    // #3299: the catalog gives GitHub's built-in fields no Family. Empty this list when that is fixed.
    const std::string knownGap = "description labels milestone status summary";
    std::string checked;
    CHECK(QueueEveryEditableField(client, catalog.value().Fields, editable.value(), "o/r#7", checked) == knownGap);
    CHECK(checked == "assignee description labels milestone pv2.due pv2.notes pv2.priority pv2.size status summary");
}

// Jira names the editable fields per issue, so this issue has one field of every kind that the queue takes.
TEST_CASE("Jira: every editable field can wait in the offline queue") {
    OfflineQueueTestEnvGuard env;
    JiraCatalogHttpFixture fx;
    const auto field = [](const char* id, const char* name, const nlohmann::json& schema) {
        return nlohmann::json{{"id", id}, {"name", name}, {"schema", schema}};
    };
    const std::string custom = "com.atlassian.jira.plugin.system.customfieldtypes:";
    const nlohmann::json fields = nlohmann::json::array({
        field("summary", "Summary", {{"type", "string"}, {"system", "summary"}}),
        field("description", "Description", {{"type", "string"}, {"system", "description"}}),
        field("priority", "Priority", {{"type", "priority"}, {"system", "priority"}}),
        field("status", "Status", {{"type", "status"}, {"system", "status"}}),
        field("assignee", "Assignee", {{"type", "user"}, {"system", "assignee"}}),
        field("labels", "Labels", {{"type", "array"}, {"items", "string"}, {"system", "labels"}}),
        field("components", "Components", {{"type", "array"}, {"items", "component"}, {"system", "components"}}),
        field("fixVersions", "Fix versions", {{"type", "array"}, {"items", "version"}, {"system", "fixVersions"}}),
        field("duedate", "Due date", {{"type", "date"}, {"system", "duedate"}}),
        field("customfield_1", "Points", {{"type", "number"}, {"custom", custom + "float"}, {"customId", 1}}),
        field("customfield_2", "Team", {{"type", "option"}, {"custom", custom + "select"}, {"customId", 2}}),
        field("customfield_3", "Teams",
              {{"type", "array"}, {"items", "option"}, {"custom", custom + "multiselect"}, {"customId", 3}}),
        field("customfield_4", "Reviewers",
              {{"type", "array"}, {"items", "user"}, {"custom", custom + "multiuserpicker"}, {"customId", 4}}),
        field("customfield_5", "Meeting", {{"type", "datetime"}, {"custom", custom + "datetime"}, {"customId", 5}}),
        field("customfield_6", "Place",
              {{"type", "option-with-child"}, {"custom", custom + "cascadingselect"}, {"customId", 6}}),
        field("customfield_7", "Sprint",
              {{"type", "array"},
               {"items", "json"},
               {"custom", "com.pyxis.greenhopper.jira:gh-sprint"},
               {"customId", 7}}),
        field("timeoriginalestimate", "Original estimate", {{"type", "number"}, {"system", "timeoriginalestimate"}}),
        field("timeestimate", "Remaining estimate", {{"type", "number"}, {"system", "timeestimate"}}),
    });
    fx.ScriptJson("/rest/api/3/field", fields);
    fx.ScriptJson("/rest/api/3/priority", nlohmann::json::array({{{"id", "1"}, {"name", "High"}}}));
    fx.ScriptJson("/rest/api/3/status", nlohmann::json::array({{{"id", "10000"}, {"name", "To Do"}}}));
    fx.ScriptHandler("/rest/api/3/users/search", [](const httplib::Request& req) {
        return req.get_param_value("startAt") == "0"
                   ? nlohmann::json::array({{{"accountId", "a1"}, {"displayName", "Alice"}, {"active", true}}})
                   : nlohmann::json::array();
    });
    const auto allowed = [](const char* id, const char* key, const char* name) {
        return nlohmann::json{{"allowedValues", nlohmann::json::array({{{"id", id}, {key, name}}})}};
    };
    nlohmann::json place = allowed("50001", "value", "Greece");
    place["allowedValues"][0]["children"] = nlohmann::json::array({{{"id", "50002"}, {"value", "Athens"}}});
    const nlohmann::json meta = {{"customfield_6", place},
                                 {"components", allowed("30001", "name", "Audio")},
                                 {"fixVersions", allowed("40001", "name", "1.0")},
                                 {"customfield_2", allowed("20001", "value", "Red")},
                                 {"customfield_3", allowed("20002", "value", "Blue")}};
    const nlohmann::json task = {{"id", "10002"}, {"name", "Task"}, {"subtask", false}, {"fields", meta}};
    const nlohmann::json project = {{"key", "BLU"}, {"issuetypes", nlohmann::json::array({task})}};
    fx.ScriptJson("/rest/api/3/issue/createmeta", nlohmann::json{{"projects", nlohmann::json::array({project})}});
    nlohmann::json editFields = nlohmann::json::object();
    for (const nlohmann::json& f : fields) {
        editFields[f["id"].get<std::string>()] = {{"operations", nlohmann::json::array({"set"})}};
    }
    fx.ScriptJson("/rest/api/3/issue/BLU-1/editmeta", nlohmann::json{{"fields", editFields}});
    const TrackerConfig cfg = fx.Config();
    const auto client = std::make_shared<JiraClient>();
    const auto catalog = client->FetchFieldCatalog(cfg, "BLU");
    REQUIRE(catalog.has_value());
    const auto editable = client->FetchIssueEditMeta(cfg, "BLU-1");
    REQUIRE(editable.has_value());

    std::string checked;
    CHECK(QueueEveryEditableField(client, catalog.value().Fields, editable.value(), "BLU-1", checked) == "");
    CHECK(checked == "assignee components customfield_1 customfield_2 customfield_3 customfield_4 customfield_5 "
                     "customfield_6 customfield_7 description duedate fixVersions labels priority status summary "
                     "timeestimate timeoriginalestimate");
}
