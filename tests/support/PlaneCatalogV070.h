#pragma once

// The field list of a Plane project as Smatchet 0.7.0 wrote it to smatchet_field_catalog_cache.json. The shape follows
// that tag's FieldToJson, OptionToJson and SaveFieldCatalogSnapshot (FieldCatalogCache.cpp), the fields those of its
// PlaneClient::FetchFieldCatalog. The numbers are written out, so a later change of the enum cannot hide in here.

#include <nlohmann/json.hpp>

#include <string>
#include <utility>

namespace smatchet_tests {
namespace v070 {

// TrackerFieldFamily as 0.7.0 numbered it.
constexpr int kText = 1;
constexpr int kNumber = 2;
constexpr int kDateTime = 4;
constexpr int kLabels = 5;
constexpr int kUserSingle = 6;
constexpr int kSprint = 13;
constexpr int kStatus = 14;

inline nlohmann::json Option(const std::string& id, const std::string& value) {
    return nlohmann::json{{"id", id},           {"value", value},    {"secondary", ""},
                          {"payload_json", ""}, {"disabled", false}, {"children", nlohmann::json::array()}};
}

inline nlohmann::json Field(const std::string& id, const std::string& name, const std::string& type, int family,
                            bool readOnly, nlohmann::json options = nlohmann::json::array()) {
    nlohmann::json field = nlohmann::json::object();
    field["id"] = id;
    field["name"] = name;
    field["type"] = type;
    field["schema_system"] = "";
    field["schema_custom"] = "";
    field["read_only"] = readOnly;
    field["is_array"] = false;
    field["items_type"] = "";
    field["is_user_type"] = family == kUserSingle;
    field["is_custom"] = false;
    field["family"] = family;
    field["allowed_values"] = nlohmann::json::array();
    field["allowed_value_options"] = std::move(options);
    field["raw_field_definition_json"] = "";
    return field;
}

/// The built-in fields, in the order 0.7.0 saved them. The last of the three people has a comma in the name, which
/// 0.7.0 kept.
inline nlohmann::json PlaneFields() {
    nlohmann::json fields = nlohmann::json::array();
    fields.push_back(Field("summary", "Name", "string", kText, false));
    fields.push_back(Field("description", "Description", "string", kText, false));
    fields.push_back(Field("priority", "Priority", "string", kText, false));
    fields.push_back(
        Field("status", "State", "string", kStatus, false, nlohmann::json::array({Option("s1", "Backlog")})));
    fields.push_back(
        Field("assignee", "Assignee", "user", kUserSingle, false,
              nlohmann::json::array({Option("u1", "Ann Lee"), Option("u2", "Bo Ito"), Option("u3", "Doe, Jane")})));
    fields.push_back(
        Field("sprint", "Cycle", "string", kSprint, false, nlohmann::json::array({Option("c1", "Week 1")})));
    fields.push_back(Field("labels", "Labels", "array", kLabels, false, nlohmann::json::array({Option("l1", "bug")})));
    fields.push_back(Field("created", "Created", "datetime", kDateTime, true));
    fields.push_back(Field("updated", "Updated", "datetime", kDateTime, true));
    fields.push_back(Field("comments", "Comments", "number", kNumber, true));
    return fields;
}

/// The whole cache file with `fields` saved under `cacheKey`.
inline std::string CacheFile(const std::string& cacheKey, const std::string& backend, const std::string& endpoint,
                             const nlohmann::json& fields) {
    nlohmann::json entry = nlohmann::json::object();
    entry["cacheKey"] = cacheKey;
    entry["projectKey"] = "";
    entry["backend"] = backend;
    entry["endpoint"] = endpoint;
    entry["lastUsedUnix"] = 1780000000;
    nlohmann::json blob = nlohmann::json::object();
    blob["fields"] = fields;
    blob["components"] = nlohmann::json::array();
    blob["issue_type_meta"] = nlohmann::json::array();
    nlohmann::json root = nlohmann::json::object();
    root["schema_version"] = 3;
    root["entries"] = nlohmann::json::array({entry});
    root[cacheKey] = blob;
    return root.dump();
}

} // namespace v070
} // namespace smatchet_tests
