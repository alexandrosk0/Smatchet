// Monoliths Phase A of decompose-top-20-monoliths — pure-logic
// Plane field-catalog mapping helpers extracted from PlaneFieldCatalog.cpp. No cpr,
// no Logger, no PlaneClient instance state. See PlaneFieldCatalogPure.h for contract.

#include "PlaneFieldCatalogPure.h"

#include "PlaneIssueMappingPure.h" // PlanePersonLabel, LooksLikePlaneUuid
#include "PlaneJsonFieldPure.h"
#include "StringUtil.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace plane {

namespace {

using smatchet::plane_pure::JsonFieldToString;

// Sub-extraction: classify a Plane property_type into the TrackerField type/family/flag tuple.
// Pulled out of MapPlanePropertyToField so neither helper exceeds the 30-branch strict-zone cap.
// OPTION nested-option parsing stays in the caller (it needs the whole `prop` node).
void ClassifyPlanePropertyType(const std::string& pt, TrackerField& out) {
    if (pt == "NUMBER" || pt == "INTEGER" || pt == "DECIMAL" || pt == "FLOAT") {
        out.Type = "number";
        out.Family = TrackerFieldFamily::Number;
    } else if (pt == "DATE") {
        out.Type = "date";
        out.Family = TrackerFieldFamily::Date;
    } else if (pt == "DATETIME" || pt == "TIMESTAMP") {
        out.Type = "datetime";
        out.Family = TrackerFieldFamily::DateTime;
    } else if (pt == "OPTION" || pt == "DROPDOWN" || pt == "SELECT") {
        out.Type = "option";
        out.Family = TrackerFieldFamily::SelectSingle;
    } else if (pt == "MULTI_SELECT" || pt == "MULTISELECT") {
        out.Type = "array";
        out.IsArray = true;
        out.Family = TrackerFieldFamily::SelectMulti;
    } else if (pt == "MEMBER" || pt == "USER") {
        out.Type = "user";
        out.Family = TrackerFieldFamily::UserSingle;
        out.IsUserType = true;
    } else if (pt == "MULTI_MEMBER" || pt == "MULTI_USER" || pt == "USERS") {
        out.Type = "array";
        out.IsArray = true;
        out.Family = TrackerFieldFamily::UserMulti;
        out.IsUserType = true;
    } else if (pt == "BOOLEAN" || pt == "CHECKBOX") {
        out.Type = "boolean";
        out.Family = TrackerFieldFamily::Text;
    } else {
        // URL / LINK / RICH_TEXT / HTML / TEXT / empty / unknown — all collapse to the
        // string+Text default. Kept as a single branch so cppcheck doesn't flag duplicate
        // bodies; if any of these grow special handling in the future, split them back out.
        out.Type = "string";
        out.Family = TrackerFieldFamily::Text;
    }
}

// Sub-extraction: parse the OPTION/DROPDOWN/SELECT nested `options` array into AllowedValueOptions.
void AppendPlanePropertyOptions(const nlohmann::json& prop, TrackerField& out) {
    if (!prop.contains("options") || !prop["options"].is_array()) {
        return;
    }
    for (const auto& opt : prop["options"]) {
        if (!opt.is_object()) {
            continue;
        }
        TrackerFieldOption o;
        o.Id = JsonFieldToString(opt, "id");
        o.Value = JsonFieldToString(opt, "value");
        if (o.Value.empty()) {
            o.Value = JsonFieldToString(opt, "name");
        }
        if (!o.Id.empty() || !o.Value.empty()) {
            out.AllowedValueOptions.push_back(std::move(o));
        }
    }
}

} // namespace

bool MapPlanePropertyToField(const nlohmann::json& prop, TrackerField& out) {
    const std::string id = JsonFieldToString(prop, "id");
    if (id.empty()) {
        return false;
    }
    out.Id = id;
    out.Name = JsonFieldToString(prop, "display_name");
    if (out.Name.empty()) {
        out.Name = JsonFieldToString(prop, "name");
    }
    if (out.Name.empty()) {
        out.Name = out.Id;
    }
    const std::string pt = ToUpperAsciiCopy(JsonFieldToString(prop, "property_type"));
    out.IsCustom = true;
    out.ReadOnly = true; // custom values have their own endpoint, which Smatchet does not write yet
    if (prop.contains("is_required") && prop["is_required"].is_boolean()) {
        out.IsRequired = prop["is_required"].get<bool>();
    }

    ClassifyPlanePropertyType(pt, out);
    if (out.Type == "option") {
        AppendPlanePropertyOptions(prop, out);
    }

    try {
        out.RawFieldDefinitionJson = prop.dump();
    } catch (
        ...) { // catch-all-ok: prop.dump() can throw on invalid UTF-8 in untrusted Plane JSON; clear raw on failure
        out.RawFieldDefinitionJson.clear();
    }
    return true;
}

TrackerField MakeCoreField(const char* id, const char* name, const char* type, TrackerFieldFamily family,
                           bool readOnly) {
    TrackerField field;
    field.Id = id;
    field.Name = name;
    field.Type = type;
    field.Family = family;
    field.ReadOnly = readOnly;
    field.IsUserType = (family == TrackerFieldFamily::UserSingle || family == TrackerFieldFamily::UserMulti);
    return field;
}

TrackerField MakeAssigneeField() {
    return MakeCoreField("assignee", "Assignee", "user", TrackerFieldFamily::UserMulti, false);
}

TrackerField MakePriorityField() {
    TrackerField field = MakeCoreField("priority", "Priority", "option", TrackerFieldFamily::SelectSingle, false);
    const std::vector<std::string>& priorities = PlanePriorities();
    field.AllowedValueOptions.reserve(priorities.size());
    for (const std::string& priority : priorities) {
        TrackerFieldOption option;
        option.Id = priority;
        option.Value = priority; // rows store the same spelling
        field.AllowedValueOptions.push_back(std::move(option));
    }
    return field;
}

void UpgradeSavedPlaneField(TrackerField& field) {
    if (field.IsCustom) {
        field.ReadOnly = true; // as MapPlanePropertyToField says it
        return;
    }
    if (field.Id == "assignee" && field.Family == TrackerFieldFamily::UserSingle) {
        TrackerField current = MakeAssigneeField();
        current.AllowedValueOptions = std::move(field.AllowedValueOptions);
        for (TrackerFieldOption& person : current.AllowedValueOptions) {
            person.Value = PlanePersonLabel(person.Value); // as rows spell the name
        }
        field = std::move(current);
    } else if (field.Id == "priority" && field.Family == TrackerFieldFamily::Text) {
        field = MakePriorityField();
    }
}

std::string AppendPlaneRowOption(const nlohmann::json& row, const char* idKey, const char* nameKey,
                                 TrackerField& field) {
    const std::string id = JsonFieldToString(row, idKey);
    if (id.empty()) {
        return std::string();
    }
    const std::string name = JsonFieldToString(row, nameKey);
    TrackerFieldOption opt;
    opt.Id = id;
    opt.Value = name.empty() ? id : name;
    field.AllowedValueOptions.push_back(std::move(opt));
    return id;
}

namespace {

// The object of a member row that holds the person's own fields.
const nlohmann::json& PersonInRow(const nlohmann::json& row) {
    for (const char* const key : {"member", "user"}) {
        const auto nested = row.find(key);
        if (nested != row.end() && nested->is_object()) {
            return *nested;
        }
    }
    return row;
}

std::string FullName(const nlohmann::json& person) {
    const std::string first = JsonFieldToString(person, "first_name");
    const std::string last = JsonFieldToString(person, "last_name");
    return first + (first.empty() || last.empty() ? "" : " ") + last;
}

} // namespace

bool PlaneMemberFromRow(const nlohmann::json& row, TrackerUser& out) {
    if (!row.is_object()) {
        return false;
    }
    const nlohmann::json& person = PersonInRow(row);
    TrackerUser user;
    const auto bareId = row.find("member");
    if (&person == &row && bareId != row.end() && bareId->is_string()) { // the row's own `id` is the membership's
        user.AccountId = bareId->get<std::string>();
    }
    for (const nlohmann::json* const holder : {&person, &row}) {
        if (user.AccountId.empty()) {
            user.AccountId = JsonFieldToString(*holder, "id");
        }
    }
    if (user.AccountId.empty()) {
        return false;
    }
    user.EmailAddress = JsonFieldToString(person, "email");
    for (std::string name : {JsonFieldToString(person, "display_name"), JsonFieldToString(row, "display_name"),
                             FullName(person), user.EmailAddress, user.AccountId}) {
        if (!TrimCopy(name).empty()) {
            user.DisplayName = PlanePersonLabel(name);
            break;
        }
    }
    out = std::move(user);
    return true;
}

std::vector<TrackerUser> FindPlaneMembers(const nlohmann::json& rows, const std::string& query) {
    std::vector<TrackerUser> found;
    const std::string wanted = ToLowerAsciiCopy(TrimCopy(query));
    if (wanted.empty()) {
        return found;
    }
    const auto holds = [&wanted](const std::string& text) {
        return ToLowerAsciiCopy(text).find(wanted) != std::string::npos;
    };
    for (const nlohmann::json& row : rows) {
        TrackerUser user;
        if (!PlaneMemberFromRow(row, user) || !LooksLikePlaneUuid(user.AccountId)) {
            continue;
        }
        const nlohmann::json& person = PersonInRow(row);
        std::string name = JsonFieldToString(person, "display_name");
        if (TrimCopy(name).empty()) {
            name = JsonFieldToString(row, "display_name");
        }
        if (holds(name) || holds(PlanePersonLabel(name)) || holds(FullName(person)) ||
            ToLowerAsciiCopy(user.EmailAddress).compare(0, wanted.size(), wanted) == 0) {
            found.push_back(std::move(user));
        }
    }
    return found;
}

} // namespace plane
} // namespace smatchet
