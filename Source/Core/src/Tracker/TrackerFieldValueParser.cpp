#include "TrackerFieldValueParser.h"
#include "TrackerFieldValueParser_detail.h"

#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

// nlohmann::value("k", std::string()) throws type_error.302 if "k" exists but is not a string.
std::string JsonGetStringIfString(const nlohmann::json& j, const char* key) {
    const auto it = j.find(key);
    if (it == j.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

std::string JsonValueToCompactString(const nlohmann::json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_number_integer()) {
        return std::to_string(value.get<long long>());
    }
    if (value.is_number_unsigned()) {
        return std::to_string(value.get<unsigned long long>());
    }
    if (value.is_number_float()) {
        std::ostringstream oss;
        oss << std::setprecision(std::numeric_limits<double>::digits10 + 1) << value.get<double>();
        return TrimTrailingZeros(oss.str());
    }
    if (value.is_boolean()) {
        return value.get<bool>() ? "true" : "false";
    }
    return {};
}

std::string JsonIdToString(const nlohmann::json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_number_integer()) {
        return std::to_string(value.get<long long>());
    }
    if (value.is_number_unsigned()) {
        return std::to_string(value.get<unsigned long long>());
    }
    return {};
}

std::string TrimTrailingZeros(const std::string& number) {
    if (number.find('.') == std::string::npos) {
        return number;
    }
    if (number.find('e') != std::string::npos || number.find('E') != std::string::npos) {
        return number;
    }

    std::string out = number;
    while (!out.empty() && out.back() == '0') {
        out.pop_back();
    }
    if (!out.empty() && out.back() == '.') {
        out.pop_back();
    }
    return out.empty() ? std::string("0") : out;
}

void SortTrackerUsersForDisplay(std::vector<TrackerUser>& users) {
    std::sort(users.begin(), users.end(), [](const TrackerUser& a, const TrackerUser& b) {
        const std::string& lhs = a.DisplayName.empty() ? a.AccountId : a.DisplayName;
        const std::string& rhs = b.DisplayName.empty() ? b.AccountId : b.DisplayName;
        return std::lexicographical_compare(
            lhs.begin(), lhs.end(), rhs.begin(), rhs.end(),
            [](unsigned char ca, unsigned char cb) { return std::tolower(ca) < std::tolower(cb); });
    });
}

void AppendTrackerUsersFromJsonArray(const nlohmann::json& arr, std::vector<TrackerUser>& outUsers) {
    if (!arr.is_array()) {
        return;
    }
    for (const auto& node : arr) {
        if (!node.is_object()) {
            continue;
        }
        TrackerUser u;
        u.AccountId = node.value("accountId", std::string());
        u.DisplayName = node.value("displayName", std::string());
        u.EmailAddress = node.value("emailAddress", std::string());
        u.Active = node.value("active", true);
        if (!u.AccountId.empty() || !u.DisplayName.empty()) {
            outUsers.push_back(std::move(u));
        }
    }
}

namespace {

// One object-shape probe of NormalizeTrackerObjectValue. `handled` is set only when the probe owns the
// value; a probe that returns empty with handled == false falls through to the next entry.
typedef std::string (*ObjectProbeFn)(const nlohmann::json& value, bool& handled);

struct ObjectProbe {
    const char* name;
    ObjectProbeFn fn;
};

// Resolve the "parent issue" shape ({key, fields:{summary}}). Sets `handled`
// when this object owns a "key" string (even if both parts are empty, the
// original returned nothing and fell through — so handled stays false then).
std::string NormalizeParentRefObject(const nlohmann::json& value, bool& handled) {
    handled = false;
    if (!(value.contains("key") && value["key"].is_string())) {
        return std::string();
    }
    std::string parentKey = value["key"].get<std::string>();
    std::string parentSummary;
    if (value.contains("fields") && value["fields"].is_object()) {
        parentSummary = JsonGetStringIfString(value["fields"], "summary");
    }
    if (!parentKey.empty() && !parentSummary.empty()) {
        handled = true;
        return parentKey + " - " + parentSummary;
    }
    if (!parentKey.empty()) {
        handled = true;
        return parentKey;
    }
    if (!parentSummary.empty()) {
        handled = true;
        return parentSummary;
    }
    return std::string();
}

// A Jira user ref: the display name when present, else the account id.
std::string NormalizeAccountObject(const nlohmann::json& value, bool& handled) {
    handled = false;
    if (!(value.contains("accountId") && value["accountId"].is_string())) {
        return std::string();
    }
    handled = true;
    std::string displayName;
    if (value.contains("displayName") && value["displayName"].is_string()) {
        displayName = value["displayName"].get<std::string>();
    }
    return displayName.empty() ? value["accountId"].get<std::string>() : displayName;
}

std::string NormalizeDisplayNameObject(const nlohmann::json& value, bool& handled) {
    handled = false;
    if (value.contains("displayName") && value["displayName"].is_string()) {
        const std::string dn = value["displayName"].get<std::string>();
        if (!dn.empty()) {
            handled = true;
            return dn;
        }
    }
    return std::string();
}

// A cascading-select value: "parent > child".
std::string NormalizeCascadingValueObject(const nlohmann::json& value, bool& handled) {
    handled = false;
    if (value.contains("value") && value["value"].is_string() && value.contains("child") &&
        value["child"].is_object()) {
        const std::string parentValue = value["value"].get<std::string>();
        const std::string childValue = BuildTrackerOptionDisplayValue(value["child"]);
        if (!parentValue.empty() && !childValue.empty()) {
            handled = true;
            return parentValue + " > " + childValue;
        }
    }
    return std::string();
}

std::string NormalizeValueObject(const nlohmann::json& value, bool& handled) {
    handled = false;
    if (value.contains("value") && value["value"].is_string()) {
        const std::string vv = value["value"].get<std::string>();
        if (!vv.empty()) {
            handled = true;
            return vv;
        }
    }
    return std::string();
}

std::string NormalizeNameObject(const nlohmann::json& value, bool& handled) {
    handled = false;
    if (value.contains("name") && value["name"].is_string()) {
        const std::string nm = value["name"].get<std::string>();
        if (!nm.empty()) {
            handled = true;
            return nm;
        }
    }
    return std::string();
}

// Resolve an "id" field to its string form. Sets `handled` only when a non-empty
// string id or a numeric id is produced (matches the original fall-through).
std::string NormalizeIdObject(const nlohmann::json& value, bool& handled) {
    handled = false;
    if (!value.contains("id")) {
        return std::string();
    }
    if (value["id"].is_string()) {
        const std::string sid = value["id"].get<std::string>();
        if (!sid.empty()) {
            handled = true;
            return sid;
        }
    } else if (value["id"].is_number_integer()) {
        handled = true;
        return std::to_string(value["id"].get<long long>());
    } else if (value["id"].is_number_unsigned()) {
        handled = true;
        return std::to_string(value["id"].get<unsigned long long>());
    }
    return std::string();
}

// Ordered, first-match-wins. The order is behaviour-significant (a ref with both `key` and `name` must
// resolve as a parent ref; a user with `accountId` before a bare `displayName`; ...).
const ObjectProbe kObjectProbes[] = {
    {"parentRef", &NormalizeParentRefObject},
    {"account", &NormalizeAccountObject},
    {"displayName", &NormalizeDisplayNameObject},
    {"cascading", &NormalizeCascadingValueObject},
    {"value", &NormalizeValueObject},
    {"name", &NormalizeNameObject},
    {"id", &NormalizeIdObject},
};

// Dispatch the object-shaped variants of a tracker field value.
std::string NormalizeTrackerObjectValue(const nlohmann::json& value) {
    if (value.contains("comments") && value["comments"].is_array()) {
        return ParseComments(value["comments"]);
    }
    const auto typeIt = value.find("type");
    const bool isDoc = typeIt != value.end() && typeIt->is_string() && typeIt->get_ref<const std::string&>() == "doc";
    if (isDoc && value.contains("content") && value["content"].is_array()) {
        std::ostringstream out;
        ExtractAdfTextToStream(value, out);
        return TrimCopy(out.str());
    }

    for (const ObjectProbe& probe : kObjectProbes) {
        bool handled = false;
        std::string text = probe.fn(value, handled);
        if (handled) {
            return text;
        }
    }

    if (JsonLooksLikeJiraTimetracking(value)) {
        return FormatTrackerTimetrackingDisplay(value);
    }
    return SafeJsonDump(value);
}

} // namespace

// Depth-bounded recursion. Field values are tracker-HTTP-sourced; with the upstream
// bounded parse the DOM is already <=256 deep, but this guard keeps the walker safe
// even if a value arrives from a not-yet-migrated parse path (defense-in-depth,
// matches json_safe::kDefaultMaxDepth). On cap we drop the deep subtree (return
// empty) rather than recurse — Pillar 3 graceful degradation.
static std::string NormalizeTrackerFieldValueDepth(const nlohmann::json& value, int depth);

std::string NormalizeTrackerFieldValue(const nlohmann::json& value) {
    return NormalizeTrackerFieldValueDepth(value, 0);
}

static std::string NormalizeTrackerFieldValueDepth(const nlohmann::json& value, int depth) {
    if (depth > 256) {
        return std::string(); // depth cap reached — stop recursing
    }
    if (value.is_null()) {
        return std::string();
    }
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_number_integer()) {
        return std::to_string(value.get<long long>());
    }
    if (value.is_number_unsigned()) {
        return std::to_string(value.get<unsigned long long>());
    }
    if (value.is_number_float()) {
        std::ostringstream oss;
        oss << std::setprecision(std::numeric_limits<double>::digits10 + 1) << value.get<double>();
        return TrimTrailingZeros(oss.str());
    }
    if (value.is_boolean()) {
        return value.get<bool>() ? "true" : "false";
    }
    if (value.is_object()) {
        return NormalizeTrackerObjectValue(value);
    }
    if (value.is_array()) {
        std::vector<std::string> parts;
        for (const auto& item : value) {
            const std::string normalized = NormalizeTrackerFieldValueDepth(item, depth + 1);
            if (!normalized.empty()) {
                parts.push_back(normalized);
            }
        }
        return JoinStrings(parts, ", ");
    }
    return SafeJsonDump(value);
}
