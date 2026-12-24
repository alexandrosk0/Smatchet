#include <doctest/doctest.h>

#include "TrackerFieldCatalogPure.h"

#include "TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

using nlohmann::json;
using TrackerFieldCatalogPure::ComponentJsonIdToString;
using TrackerFieldCatalogPure::ExtractComponentOption;
using TrackerFieldCatalogPure::MergeComponentIntoCatalog;
using TrackerFieldCatalogPure::ResolveComponentJsonBean;
using TrackerFieldCatalogPure::SortComponentCatalog;

namespace {

TrackerField MakeComponentsField() {
    TrackerField f;
    f.Id = "components";
    f.Name = "Components";
    f.Type = "array";
    f.IsArray = true;
    f.ItemsType = "component";
    return f;
}

const TrackerFieldOption* FindOption(const std::vector<TrackerFieldOption>& opts, const std::string& id) {
    auto it = std::find_if(opts.begin(), opts.end(), [&](const TrackerFieldOption& o) { return o.Id == id; });
    return it == opts.end() ? nullptr : &(*it);
}

} // namespace

TEST_CASE("ComponentJsonIdToString accepts string / signed / unsigned ints; rejects others") {
    SUBCASE("string passthrough") {
        CHECK(ComponentJsonIdToString(json("10001")) == "10001");
        CHECK(ComponentJsonIdToString(json("abc")) == "abc");
        CHECK(ComponentJsonIdToString(json("")) == "");
    }
    SUBCASE("signed integer to decimal") {
        CHECK(ComponentJsonIdToString(json(0)) == "0");
        CHECK(ComponentJsonIdToString(json(42)) == "42");
        CHECK(ComponentJsonIdToString(json(-7)) == "-7");
    }
    SUBCASE("unsigned integer to decimal") { CHECK(ComponentJsonIdToString(json(123456789u)) == "123456789"); }
    SUBCASE("non-id types degrade to empty string — no UB / no throw") {
        CHECK(ComponentJsonIdToString(json(nullptr)) == "");
        CHECK(ComponentJsonIdToString(json(true)) == "");
        CHECK(ComponentJsonIdToString(json(3.14)) == "");
        CHECK(ComponentJsonIdToString(json::array()) == "");
        CHECK(ComponentJsonIdToString(json::object()) == "");
    }
}

TEST_CASE("ResolveComponentJsonBean unwraps componentBean / flat / null shapes") {
    SUBCASE("flat object returns &node") {
        json flat = {{"id", "10"}, {"name", "Engine"}};
        const json* p = ResolveComponentJsonBean(flat);
        REQUIRE(p != nullptr);
        CHECK(p == &flat);
    }
    SUBCASE("wrapped object returns the inner bean") {
        json wrapped = {{"componentBean", {{"id", "20"}, {"name", "Render"}}}};
        const json* p = ResolveComponentJsonBean(wrapped);
        REQUIRE(p != nullptr);
        CHECK(p != &wrapped);
        CHECK((*p)["id"] == "20");
        CHECK((*p)["name"] == "Render");
    }
    SUBCASE("componentBean must be an object to unwrap") {
        json wrappedNonObj = {{"componentBean", "stringy"}, {"id", "30"}, {"name", "Audio"}};
        const json* p = ResolveComponentJsonBean(wrappedNonObj);
        REQUIRE(p != nullptr);
        CHECK(p == &wrappedNonObj); // fallback to flat
    }
    SUBCASE("non-object inputs return nullptr — never UB") {
        CHECK(ResolveComponentJsonBean(json(nullptr)) == nullptr);
        CHECK(ResolveComponentJsonBean(json::array()) == nullptr);
        CHECK(ResolveComponentJsonBean(json("scalar")) == nullptr);
        CHECK(ResolveComponentJsonBean(json(42)) == nullptr);
    }
}

TEST_CASE("ExtractComponentOption parses required fields and skips malformed input") {
    SUBCASE("flat object with id+name succeeds and copies description+self into payload") {
        json node = {{"id", "10100"},
                     {"name", "Core"},
                     {"description", "Core systems"},
                     {"self", "https://example.atlassian.net/rest/api/3/component/10100"}};
        TrackerComponent c;
        TrackerFieldOption o;
        REQUIRE(ExtractComponentOption(node, c, o));
        CHECK(c.Id == "10100");
        CHECK(c.Name == "Core");
        CHECK(o.Id == "10100");
        CHECK(o.Value == "Core");
        CHECK(o.SecondaryValue == "Core systems");
        json payload = json::parse(o.PayloadJson, nullptr, false);
        REQUIRE_FALSE(payload.is_discarded());
        CHECK(payload["id"] == "10100");
        CHECK(payload["name"] == "Core");
        CHECK(payload["description"] == "Core systems");
        CHECK(payload["self"] == "https://example.atlassian.net/rest/api/3/component/10100");
    }
    SUBCASE("componentBean wrapping is unwrapped transparently") {
        json node = {{"componentBean", {{"id", 42}, {"name", "Wrapped"}}}};
        TrackerComponent c;
        TrackerFieldOption o;
        REQUIRE(ExtractComponentOption(node, c, o));
        CHECK(c.Id == "42");
        CHECK(c.Name == "Wrapped");
        CHECK(o.PayloadJson.find("\"id\":\"42\"") != std::string::npos);
    }
    SUBCASE("missing id rejects without mutating outputs") {
        json node = {{"name", "NoId"}};
        TrackerComponent c;
        TrackerFieldOption o;
        c.Id = "preserved-c";
        o.Id = "preserved-o";
        CHECK_FALSE(ExtractComponentOption(node, c, o));
        CHECK(c.Id == "preserved-c");
        CHECK(o.Id == "preserved-o");
    }
    SUBCASE("missing name rejects") {
        json node = {{"id", "1"}};
        TrackerComponent c;
        TrackerFieldOption o;
        CHECK_FALSE(ExtractComponentOption(node, c, o));
    }
    SUBCASE("non-string name rejects (even if id is valid)") {
        json node = {{"id", "1"}, {"name", 42}};
        TrackerComponent c;
        TrackerFieldOption o;
        CHECK_FALSE(ExtractComponentOption(node, c, o));
    }
    SUBCASE("empty id rejects") {
        json node = {{"id", ""}, {"name", "Has-Name"}};
        TrackerComponent c;
        TrackerFieldOption o;
        CHECK_FALSE(ExtractComponentOption(node, c, o));
    }
    SUBCASE("empty name rejects") {
        json node = {{"id", "1"}, {"name", ""}};
        TrackerComponent c;
        TrackerFieldOption o;
        CHECK_FALSE(ExtractComponentOption(node, c, o));
    }
    SUBCASE("non-object input rejects without UB") {
        TrackerComponent c;
        TrackerFieldOption o;
        CHECK_FALSE(ExtractComponentOption(json(nullptr), c, o));
        CHECK_FALSE(ExtractComponentOption(json::array(), c, o));
        CHECK_FALSE(ExtractComponentOption(json("scalar"), c, o));
    }
}

TEST_CASE("MergeComponentIntoCatalog dedupes, fills missing names, and routes options to the components field") {
    std::vector<TrackerField> fields;
    std::vector<TrackerComponent> components;
    fields.push_back(MakeComponentsField());

    TrackerComponent c1;
    c1.Id = "10";
    c1.Name = "Render";
    TrackerFieldOption o1;
    o1.Id = "10";
    o1.Value = "Render";

    SUBCASE("first merge appends new component + option") {
        MergeComponentIntoCatalog(fields, components, c1, o1);
        REQUIRE(components.size() == 1);
        CHECK(components[0].Id == "10");
        CHECK(components[0].Name == "Render");
        REQUIRE(fields[0].AllowedValueOptions.size() == 1);
        CHECK(fields[0].AllowedValueOptions[0].Id == "10");
    }

    SUBCASE("idempotent on same id — no duplicate component or option") {
        MergeComponentIntoCatalog(fields, components, c1, o1);
        MergeComponentIntoCatalog(fields, components, c1, o1);
        CHECK(components.size() == 1);
        CHECK(fields[0].AllowedValueOptions.size() == 1);
    }

    SUBCASE("existing component with blank name gets backfilled") {
        TrackerComponent placeholder;
        placeholder.Id = "10";
        placeholder.Name = "";
        components.push_back(placeholder);
        MergeComponentIntoCatalog(fields, components, c1, o1);
        REQUIRE(components.size() == 1);
        CHECK(components[0].Name == "Render");
    }

    SUBCASE("absent components field is tolerated — no crash, only catalog grows") {
        std::vector<TrackerField> emptyFields;
        MergeComponentIntoCatalog(emptyFields, components, c1, o1);
        CHECK(components.size() == 1);
        CHECK(emptyFields.empty());
    }

    SUBCASE("distinct ids accumulate") {
        TrackerComponent c2;
        c2.Id = "20";
        c2.Name = "Physics";
        TrackerFieldOption o2;
        o2.Id = "20";
        o2.Value = "Physics";
        MergeComponentIntoCatalog(fields, components, c1, o1);
        MergeComponentIntoCatalog(fields, components, c2, o2);
        CHECK(components.size() == 2);
        CHECK(fields[0].AllowedValueOptions.size() == 2);
        CHECK(FindOption(fields[0].AllowedValueOptions, "10") != nullptr);
        CHECK(FindOption(fields[0].AllowedValueOptions, "20") != nullptr);
    }
}

TEST_CASE("SortComponentCatalog sorts by lowercased name then id, syncs AllowedValues") {
    std::vector<TrackerField> fields;
    std::vector<TrackerComponent> components;
    fields.push_back(MakeComponentsField());

    auto add = [&](const std::string& id, const std::string& name) {
        TrackerComponent c;
        c.Id = id;
        c.Name = name;
        TrackerFieldOption o;
        o.Id = id;
        o.Value = name;
        MergeComponentIntoCatalog(fields, components, c, o);
    };

    SUBCASE("alphabetical, case-insensitive") {
        add("3", "zeta");
        add("1", "Alpha");
        add("2", "beta");
        SortComponentCatalog(fields, components);
        REQUIRE(components.size() == 3);
        CHECK(components[0].Name == "Alpha");
        CHECK(components[1].Name == "beta");
        CHECK(components[2].Name == "zeta");
        REQUIRE(fields[0].AllowedValueOptions.size() == 3);
        CHECK(fields[0].AllowedValueOptions[0].Value == "Alpha");
        CHECK(fields[0].AllowedValueOptions[2].Value == "zeta");
        // AllowedValues array tracks options after refresh.
        REQUIRE(fields[0].AllowedValues.size() == 3);
        CHECK(fields[0].AllowedValues[0] == "Alpha");
    }

    SUBCASE("collision on lowercased name breaks by Id ascending") {
        add("20", "Alpha");
        add("10", "alpha"); // same lowercase; smaller id first
        SortComponentCatalog(fields, components);
        REQUIRE(components.size() == 2);
        CHECK(components[0].Id == "10");
        CHECK(components[1].Id == "20");
    }

    SUBCASE("empty inputs do not crash and produce empty outputs") {
        std::vector<TrackerField> emptyFields;
        std::vector<TrackerComponent> emptyComps;
        SortComponentCatalog(emptyFields, emptyComps);
        CHECK(emptyFields.empty());
        CHECK(emptyComps.empty());
    }

    SUBCASE("absent components field — components still sorted") {
        std::vector<TrackerField> noCompFields;
        add("3", "gamma");
        add("1", "alpha");
        SortComponentCatalog(noCompFields, components);
        REQUIRE(components.size() == 2);
        CHECK(components[0].Name == "alpha");
        CHECK(components[1].Name == "gamma");
    }
}

TEST_CASE("ExtractComponentOption → Merge → Sort end-to-end mimics catalog assembly") {
    std::vector<TrackerField> fields;
    std::vector<TrackerComponent> components;
    fields.push_back(MakeComponentsField());

    const json input = json::array({
        {{"id", 30}, {"name", "Render"}, {"description", "rendering pipeline"}},
        {{"componentBean", {{"id", "10"}, {"name", "Audio"}}}},
        {{"id", "20"}, {"name", "physics"}},
        {{"id", "10"}, {"name", "Audio"}}, // duplicate — should dedupe
        {{"name", "no-id"}},               // malformed — skipped
    });

    int merged = 0;
    for (const auto& node : input) {
        TrackerComponent c;
        TrackerFieldOption o;
        if (ExtractComponentOption(node, c, o)) {
            MergeComponentIntoCatalog(fields, components, c, o);
            ++merged;
        }
    }
    CHECK(merged == 4);            // 5 input nodes; 1 malformed
    CHECK(components.size() == 3); // 4 merged; 1 was a duplicate

    SortComponentCatalog(fields, components);
    REQUIRE(components.size() == 3);
    CHECK(components[0].Name == "Audio");
    CHECK(components[1].Name == "physics");
    CHECK(components[2].Name == "Render");
    REQUIRE(fields[0].AllowedValueOptions.size() == 3);
    CHECK(fields[0].AllowedValueOptions[0].Id == "10");
    CHECK(fields[0].AllowedValueOptions[1].Id == "20");
    CHECK(fields[0].AllowedValueOptions[2].Id == "30");
}

TEST_CASE("BuildDedupedIssueTypeOptions: name collision keeps project-scoped over global template") {
    // Fixture mirrors the real /rest/api/3/issuetype shape that broke BLOOP Story create:
    // two "Story" rows — global id=10008 (no scope) AND project-scoped id=10004
    // (scope.project.id=10000). The project's editmeta only accepts the scoped id;
    // the dedup MUST drop the global template when names collide.
    nlohmann::json input = nlohmann::json::array({
        {{"id", "10003"}, {"name", "Task"}, {"scope", {{"project", {{"id", "10000"}}}}}},
        {{"id", "10008"}, {"name", "Story"}}, // global template — collides; must lose
        {{"id", "10004"}, {"name", "Story"}, {"scope", {{"project", {{"id", "10000"}}}}}},
        {{"id", "10007"}, {"name", "Bug"}, {"scope", {{"project", {{"id", "10000"}}}}}},
    });

    std::vector<std::string> allowedValues;
    std::vector<TrackerFieldOption> options;
    TrackerFieldCatalogPure::BuildDedupedIssueTypeOptions(input, allowedValues, options);

    REQUIRE(options.size() == 3);
    REQUIRE(allowedValues.size() == 3);
    CHECK(options[0].Id == "10003"); // Task
    CHECK(options[1].Id == "10004"); // Story — project-scoped wins over 10008
    CHECK(options[1].Value == "Story");
    CHECK(options[2].Id == "10007"); // Bug
}

TEST_CASE("BuildDedupedIssueTypeOptions: first-wins when neither entry is scoped") {
    nlohmann::json input = nlohmann::json::array({
        {{"id", "10008"}, {"name", "Story"}}, // global, comes first
        {{"id", "10009"}, {"name", "Story"}}, // also global — first kept
    });
    std::vector<std::string> allowedValues;
    std::vector<TrackerFieldOption> options;
    TrackerFieldCatalogPure::BuildDedupedIssueTypeOptions(input, allowedValues, options);
    REQUIRE(options.size() == 1);
    CHECK(options[0].Id == "10008");
}

TEST_CASE("BuildDedupedIssueTypeOptions: id-only dedup also fires") {
    nlohmann::json input = nlohmann::json::array({
        {{"id", "10003"}, {"name", "Task"}},
        {{"id", "10003"}, {"name", "Task-duplicate-id"}}, // same id — skipped
    });
    std::vector<std::string> allowedValues;
    std::vector<TrackerFieldOption> options;
    TrackerFieldCatalogPure::BuildDedupedIssueTypeOptions(input, allowedValues, options);
    REQUIRE(options.size() == 1);
    CHECK(options[0].Value == "Task");
}

TEST_CASE("BuildDedupedIssueTypeOptions: skips entries missing id or name") {
    nlohmann::json input = nlohmann::json::array({
        {{"id", "10003"}, {"name", "Task"}},
        {{"id", "10009"}},        // no name
        {{"name", "Bug"}},        // no id
        nlohmann::json::object(), // empty
    });
    std::vector<std::string> allowedValues;
    std::vector<TrackerFieldOption> options;
    TrackerFieldCatalogPure::BuildDedupedIssueTypeOptions(input, allowedValues, options);
    REQUIRE(options.size() == 1);
    CHECK(options[0].Id == "10003");
}

TEST_CASE("BuildDedupedIssueTypeOptions: non-array input clears outputs") {
    nlohmann::json input = nlohmann::json::object();
    std::vector<std::string> allowedValues = {"stale"};
    std::vector<TrackerFieldOption> options;
    options.push_back(TrackerFieldOption{});
    TrackerFieldCatalogPure::BuildDedupedIssueTypeOptions(input, allowedValues, options);
    CHECK(allowedValues.empty());
    CHECK(options.empty());
}

// ---------------------------------------------------------------------------
// ParseFieldDefinition — per-field schema → TrackerField mapping (Phase 1 core)
// ---------------------------------------------------------------------------

TEST_CASE("ParseFieldDefinition: rejects nodes missing string id/name") {
    std::vector<std::string> sprintIds;
    TrackerField out;
    CHECK_FALSE(TrackerFieldCatalogPure::ParseFieldDefinition(json::object(), out, sprintIds));
    CHECK_FALSE(TrackerFieldCatalogPure::ParseFieldDefinition(json{{"id", "summary"}}, out, sprintIds));
    CHECK_FALSE(TrackerFieldCatalogPure::ParseFieldDefinition(json{{"id", 5}, {"name", "X"}}, out, sprintIds));
    CHECK(sprintIds.empty());
}

TEST_CASE("ParseFieldDefinition: scalar string field maps id/name/type/readonly") {
    std::vector<std::string> sprintIds;
    TrackerField out;
    json field = {{"id", "summary"},
                  {"name", "Summary"},
                  {"isLocked", true},
                  {"schema", {{"type", "string"}, {"system", "summary"}}}};
    REQUIRE(TrackerFieldCatalogPure::ParseFieldDefinition(field, out, sprintIds));
    CHECK(out.Id == "summary");
    CHECK(out.Name == "Summary");
    CHECK(out.Type == "string");
    CHECK(out.ReadOnly == true);
    CHECK(out.SchemaSystem == "summary");
    CHECK(out.IsArray == false);
    CHECK(out.IsUserType == false);
    CHECK(out.IsCustom == false);
    CHECK_FALSE(out.RawFieldDefinitionJson.empty());
}

TEST_CASE("ParseFieldDefinition: array schema with object items resolves ItemsType + IsArray") {
    std::vector<std::string> sprintIds;
    TrackerField out;
    json field = {
        {"id", "labels"}, {"name", "Labels"}, {"schema", {{"type", "array"}, {"items", {{"type", "string"}}}}}};
    REQUIRE(TrackerFieldCatalogPure::ParseFieldDefinition(field, out, sprintIds));
    CHECK(out.IsArray == true);
    CHECK(out.ItemsType == "string");
    CHECK(out.IsUserType == false);
}

TEST_CASE("ParseFieldDefinition: user + array-of-user set IsUserType") {
    std::vector<std::string> sprintIds;
    TrackerField user;
    REQUIRE(TrackerFieldCatalogPure::ParseFieldDefinition(
        json{{"id", "assignee"}, {"name", "Assignee"}, {"schema", {{"type", "user"}}}}, user, sprintIds));
    CHECK(user.IsUserType == true);

    TrackerField arrUser;
    REQUIRE(TrackerFieldCatalogPure::ParseFieldDefinition(
        json{{"id", "watchers"}, {"name", "Watchers"}, {"schema", {{"type", "array"}, {"items", "user"}}}}, arrUser,
        sprintIds));
    CHECK(arrUser.IsUserType == true);
    CHECK(arrUser.ItemsType == "user");
}

TEST_CASE("ParseFieldDefinition: custom field + gh-sprint schema is collected into sprintFieldIds") {
    std::vector<std::string> sprintIds;
    TrackerField out;
    json field = {{"id", "customfield_10020"},
                  {"name", "Sprint"},
                  {"schema", {{"type", "array"}, {"custom", "com.pyxis.greenhopper.jira:gh-sprint"}}}};
    REQUIRE(TrackerFieldCatalogPure::ParseFieldDefinition(field, out, sprintIds));
    CHECK(out.IsCustom == true);
    CHECK(out.SchemaCustom == "com.pyxis.greenhopper.jira:gh-sprint");
    REQUIRE(sprintIds.size() == 1);
    CHECK(sprintIds[0] == "customfield_10020");
}

// ---------------------------------------------------------------------------
// BuildSimpleCatalogOptions — priority / status flat catalog mapping
// ---------------------------------------------------------------------------

TEST_CASE("BuildSimpleCatalogOptions: dedupes by id, coerces int ids, keeps PayloadJson") {
    json arr = json::array({
        {{"id", 1}, {"name", "High"}},
        {{"id", "1"}, {"name", "High dup"}}, // same coerced id → skipped
        {{"id", 2}, {"name", "Low"}},
        {{"name", "NoId"}}, // missing id → skipped
        {{"id", 3}},        // missing name → skipped
    });
    TrackerField field;
    field.Id = "priority";
    field.AllowedValues = {"stale"};
    TrackerFieldCatalogPure::BuildSimpleCatalogOptions(arr, field);
    REQUIRE(field.AllowedValueOptions.size() == 2);
    CHECK(field.AllowedValues == std::vector<std::string>{"High", "Low"});
    CHECK(field.AllowedValueOptions[0].Id == "1");
    CHECK(field.AllowedValueOptions[0].Value == "High");
    CHECK_FALSE(field.AllowedValueOptions[0].PayloadJson.empty());
}

TEST_CASE("BuildSimpleCatalogOptions: status lists a name once, keeping the first spelling and every id") {
    json arr = json::array({
        {{"id", "3"}, {"name", "In Progress"}},
        {{"id", "1"}, {"name", "To Do"}},
        {{"id", "10023"}, {"name", "In Progress"}}, // same name, another workflow's id
        {{"id", "10100"}, {"name", "IN PROGRESS"}}, // case only
    });
    TrackerField field;
    field.Id = "status";
    TrackerFieldCatalogPure::BuildSimpleCatalogOptions(arr, field);
    REQUIRE(field.AllowedValueOptions.size() == 2);
    CHECK(field.AllowedValues == std::vector<std::string>{"In Progress", "To Do"});
    CHECK(field.AllowedValueOptions[0].Id == "3");
    CHECK(field.AllowedValueOptions[0].Value == "In Progress");
    CHECK(field.AllowedValueOptions[0].MergedIds == std::vector<std::string>{"10023", "10100"});
    CHECK(field.AllowedValueOptions[1].MergedIds.empty());
    CHECK(field.Family == TrackerFieldFamily::Status);
}

TEST_CASE("BuildSimpleCatalogOptions: a non-status field keeps same-name options apart") {
    json arr = json::array({
        {{"id", "1"}, {"name", "High"}},
        {{"id", "2"}, {"name", "High"}},
        {{"id", "3"}, {"name", "HIGH"}},
    });
    TrackerField field;
    field.Id = "priority";
    TrackerFieldCatalogPure::BuildSimpleCatalogOptions(arr, field);
    REQUIRE(field.AllowedValueOptions.size() == 3);
    CHECK(field.AllowedValues == std::vector<std::string>{"High", "High", "HIGH"});
    CHECK(field.AllowedValueOptions[0].MergedIds.empty());
}

TEST_CASE("ApplyCreateMetaToCatalog: a createmeta status of a known name joins the existing row") {
    TrackerField status;
    status.Id = "status";
    TrackerFieldCatalogPure::BuildSimpleCatalogOptions(json::array({{{"id", "3"}, {"name", "In Progress"}}}), status);
    std::vector<TrackerField> fields;
    fields.push_back(status);
    const std::unordered_map<std::string, std::size_t> index{{"status", 0}};
    const json meta = {
        {"projects",
         json::array(
             {{{"key", "P"},
               {"issuetypes",
                json::array(
                    {{{"id", "1"},
                      {"name", "Task"},
                      {"fields",
                       {{"status",
                         {{"allowedValues", json::array({{{"id", "10023"}, {"name", "in progress"}}})}}}}}}})}}})}};
    std::vector<TrackerComponent> components;
    std::vector<TrackerIssueTypeCreateMeta> issueTypeMeta;
    std::set<std::string> issueTypes;
    TrackerFieldCatalogPure::ApplyCreateMetaToCatalog(meta, "P", index, fields, components, issueTypeMeta, issueTypes);
    REQUIRE(fields[0].AllowedValueOptions.size() == 1);
    CHECK(fields[0].AllowedValueOptions[0].Id == "3");
    CHECK(fields[0].AllowedValueOptions[0].MergedIds == std::vector<std::string>{"10023"});
    CHECK(fields[0].AllowedValues == std::vector<std::string>{"In Progress"});
}

TEST_CASE("BuildSimpleCatalogOptions: non-array input is a no-op (no clear)") {
    TrackerField field;
    field.AllowedValues = {"keep"};
    field.AllowedValueOptions.push_back(TrackerFieldOption{});
    TrackerFieldCatalogPure::BuildSimpleCatalogOptions(json::object(), field);
    CHECK(field.AllowedValues == std::vector<std::string>{"keep"});
    CHECK(field.AllowedValueOptions.size() == 1);
}

// ---------------------------------------------------------------------------
// ApplyCreateMetaToCatalog — createmeta projects/issuetypes enrichment
// ---------------------------------------------------------------------------

TEST_CASE("ApplyCreateMetaToCatalog: collects issue types, required ids, components, allowedValues") {
    std::vector<TrackerField> fields;
    TrackerField components;
    components.Id = "components";
    fields.push_back(components);
    TrackerField customSelect;
    customSelect.Id = "customfield_1";
    fields.push_back(customSelect);

    std::unordered_map<std::string, std::size_t> indexById;
    indexById["components"] = 0;
    indexById["customfield_1"] = 1;

    std::vector<TrackerComponent> outComponents;
    std::vector<TrackerIssueTypeCreateMeta> outMeta;
    std::set<std::string> uniqueIssueTypes;

    json meta = {
        {"projects",
         json::array({{
             {"key", "ABC"},
             {"issuetypes",
              json::array({{
                  {"id", 10001},
                  {"name", "Story"},
                  {"subtask", false},
                  {"fields",
                   {
                       {"summary", {{"required", true}}},
                       {"components", {{"allowedValues", json::array({{{"id", "c1"}, {"name", "Backend"}}})}}},
                       {"customfield_1", {{"allowedValues", json::array({{{"id", "o1"}, {"value", "Opt1"}}})}}},
                   }},
              }})},
         }})}};

    TrackerFieldCatalogPure::ApplyCreateMetaToCatalog(meta, "ABC", indexById, fields, outComponents, outMeta,
                                                      uniqueIssueTypes);

    CHECK(uniqueIssueTypes.count("Story") == 1);
    REQUIRE(outMeta.size() == 1);
    CHECK(outMeta[0].ProjectKey == "ABC");
    CHECK(outMeta[0].IssueTypeId == "10001");
    CHECK(outMeta[0].RequiredFieldIds.count("summary") == 1);
    REQUIRE(outComponents.size() == 1);
    CHECK(outComponents[0].Id == "c1");
    CHECK(outComponents[0].Name == "Backend");
    CHECK_FALSE(fields[1].AllowedValueOptions.empty());
}

TEST_CASE("ApplyCreateMetaToCatalog: merges duplicate issue types (required ids unioned)") {
    std::vector<TrackerField> fields;
    std::unordered_map<std::string, std::size_t> indexById;
    std::vector<TrackerComponent> outComponents;
    std::vector<TrackerIssueTypeCreateMeta> outMeta;
    std::set<std::string> uniqueIssueTypes;

    json meta = {
        {"projects", json::array({{
                         {"key", "ABC"},
                         {"issuetypes", json::array({
                                            {{"id", 5}, {"name", "Bug"}, {"fields", {{"a", {{"required", true}}}}}},
                                            {{"id", 5}, {"name", "Bug"}, {"fields", {{"b", {{"required", true}}}}}},
                                        })},
                     }})}};

    TrackerFieldCatalogPure::ApplyCreateMetaToCatalog(meta, "ABC", indexById, fields, outComponents, outMeta,
                                                      uniqueIssueTypes);
    REQUIRE(outMeta.size() == 1);
    CHECK(outMeta[0].RequiredFieldIds.count("a") == 1);
    CHECK(outMeta[0].RequiredFieldIds.count("b") == 1);
}

TEST_CASE("ApplyCreateMetaToCatalog: no projects array is a no-op") {
    std::vector<TrackerField> fields;
    std::unordered_map<std::string, std::size_t> indexById;
    std::vector<TrackerComponent> outComponents;
    std::vector<TrackerIssueTypeCreateMeta> outMeta;
    std::set<std::string> uniqueIssueTypes;
    TrackerFieldCatalogPure::ApplyCreateMetaToCatalog(json::object(), "ABC", indexById, fields, outComponents, outMeta,
                                                      uniqueIssueTypes);
    CHECK(outMeta.empty());
    CHECK(uniqueIssueTypes.empty());
}

// ---------------------------------------------------------------------------
// BuildIssueTypeOptionsFromProjectJson — /project/{key} issueTypes
// ---------------------------------------------------------------------------

TEST_CASE("BuildIssueTypeOptionsFromProjectJson: sorts by Value, coerces ids") {
    json project = {{"issueTypes", json::array({
                                       {{"id", 3}, {"name", "Task"}},
                                       {{"id", "1"}, {"name", "Bug"}},
                                       {{"id", 2}}, // no name → skipped
                                   })}};
    std::vector<TrackerFieldOption> opts;
    REQUIRE(TrackerFieldCatalogPure::BuildIssueTypeOptionsFromProjectJson(project, opts));
    REQUIRE(opts.size() == 2);
    CHECK(opts[0].Value == "Bug");
    CHECK(opts[0].Id == "1");
    CHECK(opts[1].Value == "Task");
    CHECK(opts[1].Id == "3");
}

TEST_CASE("BuildIssueTypeOptionsFromProjectJson: returns false when no usable entries") {
    std::vector<TrackerFieldOption> opts;
    CHECK_FALSE(TrackerFieldCatalogPure::BuildIssueTypeOptionsFromProjectJson(json::object(), opts));
    CHECK(opts.empty());
    json empty = {{"issueTypes", json::array()}};
    CHECK_FALSE(TrackerFieldCatalogPure::BuildIssueTypeOptionsFromProjectJson(empty, opts));
}

TEST_CASE("CreateIssueTypeRef: a type scoped to some project of the site-wide list goes by name (#3317)") {
    // Team-managed project T (id 20000) owns Story 10004, team-managed U owns Story 10044; company-managed C uses the
    // global Story 10008. Nothing in the site-wide list says which of them a draft for C may use.
    const json site = json::array({
        {{"id", "10004"}, {"name", "Story"}, {"scope", {{"project", {{"id", "20000"}}}}}},
        {{"id", "10044"}, {"name", "Story"}, {"scope", {{"project", {{"id", "30000"}}}}}},
        {{"id", "10008"}, {"name", "Story"}},
        {{"id", "10001"}, {"name", "Epic"}},
    });
    TrackerField field;
    field.Id = "issuetype";
    TrackerFieldCatalogPure::BuildDedupedIssueTypeOptions(site, field.AllowedValues, field.AllowedValueOptions);
    const std::vector<TrackerField> catalog = {field};
    CHECK(TrackerFieldCatalogPure::CreateIssueTypeRef("10004", "Story", catalog) == json{{"name", "Story"}});
    CHECK(TrackerFieldCatalogPure::CreateIssueTypeRef("10004", "", catalog) == json{{"name", "Story"}});
    CHECK(TrackerFieldCatalogPure::CreateIssueTypeRef("10001", "Epic", catalog) == json{{"id", "10001"}});
    CHECK(TrackerFieldCatalogPure::CreateIssueTypeRef("77", "Custom", catalog) == json{{"id", "77"}});
    CHECK(TrackerFieldCatalogPure::CreateIssueTypeRef("", "Story", {}) == json{{"name", "Story"}});
    CHECK(TrackerFieldCatalogPure::CreateIssueTypeRef("", "", catalog).is_null());

    // The project's own list: its ids are the right ones, scoped or not.
    const json project = {
        {"issueTypes",
         json::array({{{"id", "10004"}, {"name", "Story"}, {"scope", {{"project", {{"id", "20000"}}}}}}})}};
    REQUIRE(TrackerFieldCatalogPure::BuildIssueTypeOptionsFromProjectJson(project, field.AllowedValueOptions));
    CHECK(TrackerFieldCatalogPure::CreateIssueTypeRef("10004", "Story", {field}) == json{{"id", "10004"}});
}

// ---------------------------------------------------------------------------
// Sprint board / sprint option extraction (Jira Agile)
// ---------------------------------------------------------------------------

TEST_CASE("ExtractSprintBoardIdsFromPage: dedupes positive ids, reports isLast") {
    std::set<int> seen;
    std::vector<int> ids;
    json page = {{"values", json::array({
                                {{"id", 7}},
                                {{"id", 7}},
                                {{"id", -1}},
                                {{"id", 9}},
                            })},
                 {"isLast", false}};
    CHECK_FALSE(TrackerFieldCatalogPure::ExtractSprintBoardIdsFromPage(page, seen, ids));
    REQUIRE(ids.size() == 2);
    CHECK(ids[0] == 7);
    CHECK(ids[1] == 9);

    json lastPage = {{"values", json::array({{{"id", 9}}})}, {"isLast", true}};
    CHECK(TrackerFieldCatalogPure::ExtractSprintBoardIdsFromPage(lastPage, seen, ids));
    CHECK(ids.size() == 2); // 9 already seen
}

TEST_CASE("ExtractSprintBoardIdsFromPage: unusable shape signals stop") {
    std::set<int> seen;
    std::vector<int> ids;
    CHECK(TrackerFieldCatalogPure::ExtractSprintBoardIdsFromPage(json::object(), seen, ids));
    CHECK(ids.empty());
}

TEST_CASE("CollectSprintOptionsFromPage: string + numeric ids, dedupe, PayloadJson") {
    std::set<std::string> seen;
    std::vector<TrackerFieldOption> opts;
    json page = {{"values", json::array({
                                {{"id", "100"}, {"name", "Sprint 1"}},
                                {{"id", 100}, {"name", "Sprint 1 dup"}}, // coerced dup → skipped
                                {{"id", 101}, {"name", "Sprint 2"}},
                                {{"id", 102}}, // no name → skipped
                            })}};
    TrackerFieldCatalogPure::CollectSprintOptionsFromPage(page, seen, opts);
    REQUIRE(opts.size() == 2);
    CHECK(opts[0].Id == "100");
    CHECK(opts[0].Value == "Sprint 1");
    CHECK_FALSE(opts[0].PayloadJson.empty());
    CHECK(opts[1].Id == "101");
}
