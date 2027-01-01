// Request builders and answer readers of Jira Cloud's bulk edit (docs/plans/bulk-edit-one-request.md). The shapes are
// the ones in Atlassian's OpenAPI document: option and component ids are integers, version and priority ids are text.

#include "JiraBulkTaskMemory.h"
#include "Tracker/JiraBulkEditPure.h"
#include "TrackerFieldPayload.h"
#include "TrackerFieldSchema.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <string>
#include <vector>

using namespace smatchet::jira;

namespace {

TrackerField Field(const std::string& id, const std::string& type, const std::string& itemsType = std::string()) {
    TrackerField field;
    field.Id = id;
    field.Type = type;
    field.ItemsType = itemsType;
    field.IsArray = type == "array";
    return field;
}

void AddOption(TrackerField& field, const std::string& id, const std::string& name) {
    TrackerFieldOption option;
    option.Id = id;
    option.Value = name;
    option.PayloadJson = nlohmann::json{{"id", id}, {"name", name}}.dump();
    field.AllowedValueOptions.push_back(option);
    field.Family = field.IsArray ? TrackerFieldFamily::SelectMulti : TrackerFieldFamily::SelectSingle; // as the catalog
}

std::string Repeated(const std::string& text, int count) {
    std::string out;
    for (int i = 0; i < count; ++i) {
        out += text;
    }
    return out;
}

// The payload a single save would send, then the bulk form of it.
nlohmann::json InputFor(const TrackerField& field, const std::vector<std::string>& values) {
    nlohmann::json value;
    std::string error;
    REQUIRE(TrackerFieldPayload::BuildValue(field, values, value, error));
    nlohmann::json payload = nlohmann::json::object();
    payload[field.Id] = value;
    return BuildBulkFieldInput(field, payload);
}

nlohmann::json Json(const char* text) { return nlohmann::json::parse(text); }

} // namespace

TEST_CASE("Jira bulk edit: every offered field kind has the shape that Jira documents") {
    SUBCASE("labels replace the whole set") {
        CHECK(InputFor(Field("labels", "array", "string"), {"red", "blue"}) == Json(R"({"labelsFields":[{
            "fieldId":"labels","bulkEditMultiSelectFieldOption":"REPLACE","labels":[{"name":"red"},{"name":"blue"}]}]})"));
    }
    SUBCASE("priority: text id, one object") {
        TrackerField field = Field("priority", "priority");
        AddOption(field, "2", "High");
        CHECK(InputFor(field, {"High"}) == Json(R"({"priority":{"priorityId":"2"}})"));
    }
    SUBCASE("assignee") {
        TrackerField field = Field("assignee", "user");
        field.IsUserType = true;
        CHECK(InputFor(field, {"acc-1"}) == Json(R"({"singleSelectClearableUserPickerFields":[{
            "fieldId":"assignee","user":{"accountId":"acc-1"}}]})"));
    }
    SUBCASE("components: integer ids, one object") {
        TrackerField field = Field("components", "array", "component");
        AddOption(field, "10033", "Engine");
        CHECK(InputFor(field, {"Engine"}) == Json(R"({"multiselectComponents":{
            "fieldId":"components","bulkEditMultiSelectFieldOption":"REPLACE","components":[{"componentId":10033}]}})"));
    }
    SUBCASE("versions: text ids") {
        TrackerField field = Field("fixVersions", "array", "version");
        AddOption(field, "10100", "1.0");
        CHECK(InputFor(field, {"10100"}) == Json(R"({"multipleVersionPickerFields":[{
            "fieldId":"fixVersions","bulkEditMultiSelectFieldOption":"REPLACE","versions":[{"versionId":"10100"}]}]})"));
    }
    SUBCASE("one version") {
        TrackerField field = Field("customfield_3", "version");
        AddOption(field, "10100", "1.0");
        CHECK(InputFor(field, {"10100"}) == Json(R"({"singleVersionPickerFields":[{
            "fieldId":"customfield_3","version":{"versionId":"10100"}}]})"));
    }
    SUBCASE("a select field: integer id") {
        TrackerField field = Field("customfield_1", "option");
        AddOption(field, "501", "Yes");
        CHECK(InputFor(field, {"501"}) == Json(R"({"singleSelectFields":[{
            "fieldId":"customfield_1","option":{"optionId":501}}]})"));
    }
    SUBCASE("a multi-select field: integer ids") {
        TrackerField field = Field("customfield_2", "array", "option");
        AddOption(field, "501", "Yes");
        AddOption(field, "502", "No");
        CHECK(InputFor(field, {"501", "502"}) == Json(R"({"multipleSelectFields":[{
            "fieldId":"customfield_2","options":[{"optionId":501},{"optionId":502}]}]})"));
    }
}

TEST_CASE("Jira bulk edit: a field or value without a bulk form is not offered") {
    CHECK(InputFor(Field("summary", "string"), {"text"}).is_null());
    CHECK(InputFor(Field("duedate", "date"), {"2026-12-26"}).is_null());
    CHECK(InputFor(Field("customfield_9", "number"), {"5"}).is_null());
    CHECK(InputFor(Field("labels", "array", "string"), {}).is_null()); // a cleared value
    CHECK(BuildBulkFieldInput(Field("status", "status"), Json(R"({"status":{"id":"3","name":"Done"}})")).is_null());

    // The catalog does not know the component, so the payload names it instead of giving its id.
    CHECK(InputFor(Field("components", "array", "component"), {"Engine"}).is_null());
    CHECK(InputFor(Field("priority", "priority"), {"High"}).is_null());
    // One name among ids spoils the whole value.
    CHECK(BuildBulkFieldInput(Field("components", "array", "component"),
                              Json(R"({"components":[{"id":"1"},{"name":"Engine"}]})"))
              .is_null());

    TrackerField cascading = Field("customfield_4", "option");
    cascading.Family = TrackerFieldFamily::CascadingSelect;
    CHECK(BuildBulkFieldInput(cascading, Json(R"({"customfield_4":{"id":"1","child":{"id":"2"}}})")).is_null());

    // Shapes that no payload builder makes must not crash either.
    for (const char* payload : {"null", "[]", "{}", R"({"priority":null})", R"({"priority":[1]})",
                                R"({"priority":{"id":"99999999999999999999999"}})", R"({"priority":{"id":{}}})"}) {
        CAPTURE(payload);
        CHECK(BuildBulkFieldInput(Field("priority", "priority"), Json(payload)).is_null());
    }
}

TEST_CASE("Jira bulk edit: the request bodies") {
    const nlohmann::json input = Json(R"({"priority":{"priorityId":"2"}})");
    CHECK(BuildBulkEditBody("priority", input, {"10001", "10002"}) == Json(R"({
        "selectedIssueIdsOrKeys":["10001","10002"],"selectedActions":["priority"],
        "editedFieldsInput":{"priority":{"priorityId":"2"}},"sendBulkNotification":true})"));
    CHECK(BuildBulkFetchBody({"SMT-1"}, "priority") == Json(R"({"issueIdsOrKeys":["SMT-1"],"fields":["priority"]})"));
}

TEST_CASE("Jira bulk edit: the answers") {
    SUBCASE("keys and ids both lead to the id") {
        const auto ids = MapIssueKeysToIds(Json(R"({"issues":[{"id":"10001","key":"SMT-1"},{"id":"10002"},7]})"));
        CHECK(ids.size() == 2);
        CHECK(ids.at("SMT-1") == "10001");
        CHECK(ids.at("10001") == "10001");
        CHECK(MapIssueKeysToIds(Json("[]")).empty());
    }
    SUBCASE("a finished task") {
        const BulkTaskProgress progress = ParseBulkTaskProgress(Json(R"({"taskId":"7","status":"COMPLETE",
            "progressPercent":100,"processedAccessibleIssues":[10001,10002],
            "failedAccessibleIssues":{"10003":["No permission","Archived"]}})"));
        CHECK(progress.Ended);
        CHECK(progress.ProcessedIds.count("10002") == 1);
        CHECK(progress.FailedReasons.at("10003") == "No permission; Archived");
    }
    SUBCASE("a long reason is cut between two characters") {
        const std::string longText = "x" + Repeated("\xC3\xA9", 200); // 401 bytes of two-byte characters
        for (const nlohmann::json& reason : {nlohmann::json(longText), nlohmann::json::array({longText})}) {
            nlohmann::json answer = {{"status", "COMPLETE"}};
            answer["failedAccessibleIssues"]["10003"] = reason;
            const std::string shown = ParseBulkTaskProgress(answer).FailedReasons.at("10003");
            CHECK(shown.size() <= 303);
            CHECK_NOTHROW(nlohmann::json(shown).dump());
        }
    }
    SUBCASE("which states end a task") {
        for (const char* ended : {"COMPLETE", "FAILED", "CANCELLED", "DEAD"}) {
            CHECK(ParseBulkTaskProgress(nlohmann::json{{"status", ended}}).Ended);
        }
        for (const char* running : {"ENQUEUED", "RUNNING", "CANCEL_REQUESTED", "SOMETHING_NEW", ""}) {
            CHECK_FALSE(ParseBulkTaskProgress(nlohmann::json{{"status", running}}).Ended);
        }
        CHECK_FALSE(ParseBulkTaskProgress(Json("[1,2]")).Ended);
    }
    SUBCASE("the task id is text or a number") {
        CHECK(ParseBulkTaskId(Json(R"({"taskId":"10641"})")) == "10641");
        CHECK(ParseBulkTaskId(Json(R"({"taskId":10641})")) == "10641");
        CHECK(ParseBulkTaskId(Json("{}")).empty());
        CHECK(ParseBulkTaskId(Json(R"({"taskId":"3f2504e0-4f89_a"})")) == "3f2504e0-4f89_a");
        CHECK(ParseBulkTaskId({{"taskId", std::string(64, '7')}}).size() == 64);
    }
    SUBCASE("a task id that cannot be one is none: it becomes part of a URL and of the log") {
        for (const std::string& id :
             {std::string(65, '7'), std::string("77 78"), std::string(".."), std::string("77/../1"),
              std::string("77?a=b"), std::string("77\n78"), std::string("\xC3\xA9")}) {
            CHECK(ParseBulkTaskId({{"taskId", id}}).empty());
        }
    }
    SUBCASE("a long status is cut") {
        const auto progress = ParseBulkTaskProgress({{"status", std::string(5000, 'x')}});
        CHECK(progress.Status.size() == 67); // 64 bytes and "..."
        CHECK_FALSE(progress.Ended);
    }
}

TEST_CASE("Jira bulk edit: a value read back is compared by id, and lists as sets") {
    const auto compare = [](const char* fields, const char* payload, const char* fieldId) {
        nlohmann::json issue = nlohmann::json::object();
        issue["fields"] = Json(fields);
        return CompareIssueValue(issue, fieldId, Json(payload));
    };
    const char* const labels = R"({"labels":["red","blue"]})";
    CHECK(compare(R"({"labels":["blue","red"]})", labels, "labels") == BulkValueMatch::Holds);
    CHECK(compare(R"({"labels":["blue"]})", labels, "labels") == BulkValueMatch::Differs);
    CHECK(compare(R"({"labels":[]})", labels, "labels") == BulkValueMatch::Differs);

    const char* const alice = R"({"assignee":{"accountId":"alice"}})";
    CHECK(compare(R"({"assignee":{"accountId":"alice","displayName":"A"}})", alice, "assignee") ==
          BulkValueMatch::Holds);
    CHECK(compare(R"({"assignee":null})", alice, "assignee") == BulkValueMatch::Differs);
    CHECK(compare("{}", alice, "assignee") == BulkValueMatch::Unreadable);

    CHECK(compare(R"({"components":[{"id":"2","name":"B"},{"id":"1","name":"A"}]})",
                  R"({"components":[{"id":"1"},{"id":"2"}]})", "components") == BulkValueMatch::Holds);
    CHECK(CompareIssueValue(Json("[]"), "labels", Json(labels)) == BulkValueMatch::Unreadable);
}

TEST_CASE("Jira bulk edit: an unfinished task holds only its own site, field and issues, and not forever") {
    typedef JiraBulkTaskMemory::Clock Clock;
    JiraBulkTaskMemory memory;
    const Clock::time_point start = Clock::now();
    memory.Remember("site", "7", "assignee", {"10001", "SMT-1"}, start);

    CHECK(memory.TasksFor("site", "assignee", "SMT-1", start) == std::vector<std::string>{"7"});
    CHECK(memory.TasksFor("site", "assignee", "10001", start) == std::vector<std::string>{"7"});
    CHECK(memory.TasksFor("site", "assignee", "SMT-2", start).empty());
    CHECK(memory.TasksFor("site", "labels", "SMT-1", start).empty());
    CHECK(memory.TasksFor("other", "assignee", "SMT-1", start).empty());
    CHECK(memory.TasksFor("site", "assignee", "smt-1", start).size() == 1); // a command passes a key on as typed

    SUBCASE("a later bulk edit waits for the earlier one, and not the other way round") {
        memory.Remember("site", "8", "assignee", {"10001", "10002"}, start);
        CHECK(memory.TasksBefore("site", "assignee", "10001", "7", start).empty());
        CHECK(memory.TasksBefore("site", "assignee", "10001", "8", start) == std::vector<std::string>{"7"});
        CHECK(memory.TasksFor("site", "assignee", "10001", start) == std::vector<std::string>{"7", "8"});
    }
    SUBCASE("a new name, other issues and an earlier end keep its place") {
        memory.Remember("site", "8", "assignee", {"10001"}, start);
        memory.Replace("site", "7", "9", {"10001"}, start + std::chrono::minutes(3));
        CHECK(memory.TasksBefore("site", "assignee", "10001", "8", start) == std::vector<std::string>{"9"});
        CHECK(memory.TasksFor("site", "assignee", "SMT-1", start).empty());
        CHECK(memory.TasksBefore("site", "assignee", "10001", "8", start + std::chrono::minutes(3)).empty());
    }
    SUBCASE("its status is not asked for again at once") {
        CHECK_FALSE(memory.WasJustRunning("site", "7", start));
        memory.NoteStillRunning("site", "7", start);
        CHECK(memory.WasJustRunning("site", "7", start));
        CHECK_FALSE(memory.WasJustRunning("site", "8", start));
        CHECK_FALSE(memory.WasJustRunning("site", "7", start + JiraBulkTaskMemory::AskAgainAfter()));
    }
    SUBCASE("forgotten when it ended") {
        memory.Forget("other", "7");
        CHECK(memory.Size() == 1);
        memory.Forget("site", "7");
        CHECK(memory.Size() == 0);
    }
    SUBCASE("dropped when it is too old") {
        const Clock::time_point late = start + JiraBulkTaskMemory::MaxAge();
        CHECK(memory.TasksFor("site", "assignee", "SMT-1", late - std::chrono::seconds(1)).size() == 1);
        CHECK(memory.TasksFor("site", "assignee", "SMT-1", late).empty());
        CHECK(memory.Size() == 0);
    }
}
