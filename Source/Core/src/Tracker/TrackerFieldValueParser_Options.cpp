// Companion TU of TrackerFieldValueParser.cpp (god-file-splits convention): same public header, no API change.
// Option / id / display resolution and the field-family classifier.
#include "TrackerFieldValueParser.h"

#include "Json/BoundedJsonParse.h"
#include "StringUtil.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

std::string BuildTrackerOptionDisplayValue(const nlohmann::json& value) {
    if (value.is_null()) {
        return {};
    }
    if (value.is_primitive()) {
        return JsonValueToCompactString(value);
    }
    if (!value.is_object()) {
        return {};
    }

    if (value.contains("key") && value["key"].is_string()) {
        const std::string key = value["key"].get<std::string>();
        const std::string summary = value.contains("fields") && value["fields"].is_object()
                                        ? JsonGetStringIfString(value["fields"], "summary")
                                        : std::string();
        if (!key.empty() && !summary.empty()) {
            return key + " - " + summary;
        }
        if (!key.empty()) {
            return key;
        }
    }

    static const char* kPreferredLabelKeys[] = {"displayName", "value", "name",    "label",     "title",
                                                "summary",     "key",   "groupId", "accountId", "id"};
    for (const char* key : kPreferredLabelKeys) {
        const auto it = value.find(key);
        if (it == value.end()) {
            continue;
        }
        const std::string label = JsonValueToCompactString(*it);
        if (!label.empty()) {
            return label;
        }
    }
    return {};
}

std::string BuildTrackerOptionId(const nlohmann::json& value) {
    if (value.is_null()) {
        return {};
    }
    if (value.is_primitive()) {
        return JsonValueToCompactString(value);
    }
    if (!value.is_object()) {
        return {};
    }
    static const char* kPreferredIdKeys[] = {"id", "accountId", "groupId", "key", "value", "name"};
    for (const char* key : kPreferredIdKeys) {
        const auto it = value.find(key);
        if (it == value.end()) {
            continue;
        }
        const std::string id = JsonIdToString(*it);
        if (!id.empty()) {
            return id;
        }
    }
    return {};
}

bool IsSimpleOptionObject(const nlohmann::json& value) {
    if (!value.is_object()) {
        return false;
    }
    static const std::unordered_set<std::string> kSimpleKeys = {"id",          "value", "name",     "disabled", "self",
                                                                "description", "label", "archived", "released"};
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (kSimpleKeys.find(it.key()) == kSimpleKeys.end()) {
            return false;
        }
    }
    return true;
}

TrackerFieldOption TrackerFieldOptionFromJson(const nlohmann::json& value) {
    TrackerFieldOption option;
    option.Id = BuildTrackerOptionId(value);
    option.Value = BuildTrackerOptionDisplayValue(value);
    if (option.Value.empty()) {
        option.Value = option.Id;
    }
    if (value.is_object()) {
        option.SecondaryValue = JsonGetStringIfString(value, "description");
        if (option.SecondaryValue.empty()) {
            option.SecondaryValue = JsonGetStringIfString(value, "key");
            if (option.SecondaryValue == option.Value) {
                option.SecondaryValue.clear();
            }
        }
        const auto disabledIt = value.find("disabled");
        option.Disabled = disabledIt != value.end() && disabledIt->is_boolean() && disabledIt->get<bool>();
        const auto childrenIt = value.find("children");
        if (childrenIt != value.end() && childrenIt->is_array()) {
            for (const auto& child : *childrenIt) {
                option.Children.push_back(TrackerFieldOptionFromJson(child));
            }
        }
    }
    try {
        option.PayloadJson = value.dump();
    } catch (...) {
        option.PayloadJson.clear();
    }
    return option;
}

std::string TrackerFieldOptionKey(const TrackerFieldOption& option) {
    if (!option.Id.empty()) {
        return "id:" + ToLowerAsciiCopy(option.Id);
    }
    return "value:" + ToLowerAsciiCopy(option.Value);
}

void MergeTrackerFieldOption(std::vector<TrackerFieldOption>& target, const TrackerFieldOption& incoming) {
    const std::string incomingKey = TrackerFieldOptionKey(incoming);
    for (auto& existing : target) {
        if (TrackerFieldOptionKey(existing) != incomingKey) {
            continue;
        }
        if (existing.Value.empty()) {
            existing.Value = incoming.Value;
        }
        if (existing.SecondaryValue.empty()) {
            existing.SecondaryValue = incoming.SecondaryValue;
        }
        if (existing.PayloadJson.empty()) {
            existing.PayloadJson = incoming.PayloadJson;
        }
        existing.Disabled = existing.Disabled || incoming.Disabled;
        for (const auto& child : incoming.Children) {
            MergeTrackerFieldOption(existing.Children, child);
        }
        return;
    }
    target.push_back(incoming);
}

void RefreshTrackerAllowedValuesFromOptions(TrackerField& field) {
    field.AllowedValues.clear();
    field.AllowedValues.reserve(field.AllowedValueOptions.size());
    for (const auto& option : field.AllowedValueOptions) {
        if (!option.Value.empty()) {
            field.AllowedValues.push_back(option.Value);
        }
    }
}

TrackerFieldFamily ClassifyTrackerFieldFamily(const TrackerField& field) {
    const std::string lowerId = ToLowerAsciiCopy(field.Id);
    const std::string lowerCustom = ToLowerAsciiCopy(field.SchemaCustom);
    if (lowerId == "labels") {
        return TrackerFieldFamily::Labels;
    }
    if (lowerId == "status") {
        return TrackerFieldFamily::Status;
    }
    if (lowerId == "issuetype") {
        return TrackerFieldFamily::IssueType;
    }
    if (lowerId == "components" || ToLowerAsciiCopy(field.ItemsType) == "component") {
        return TrackerFieldFamily::SelectMulti;
    }
    if (lowerCustom.find("gh-sprint") != std::string::npos) {
        return TrackerFieldFamily::Sprint;
    }
    if (field.Type == "date") {
        return TrackerFieldFamily::Date;
    }
    if (field.Type == "datetime") {
        return TrackerFieldFamily::DateTime;
    }
    if (field.Type == "number") {
        return TrackerFieldFamily::Number;
    }
    if (field.IsUserType) {
        return field.IsArray ? TrackerFieldFamily::UserMulti : TrackerFieldFamily::UserSingle;
    }
    if (lowerCustom.find("cascadingselect") != std::string::npos) {
        return TrackerFieldFamily::CascadingSelect;
    }
    if (!field.AllowedValueOptions.empty()) {
        const bool hasChildren = std::any_of(field.AllowedValueOptions.begin(), field.AllowedValueOptions.end(),
                                             [](const TrackerFieldOption& option) { return !option.Children.empty(); });
        if (hasChildren) {
            return TrackerFieldFamily::CascadingSelect;
        }
        const bool likelyStructured = std::any_of(
            field.AllowedValueOptions.begin(), field.AllowedValueOptions.end(), [](const TrackerFieldOption& option) {
                if (option.PayloadJson.empty()) {
                    return false;
                }
                // PayloadJson is a re-parse of a tracker-option value (or a value loaded from the
                // on-disk field-catalog cache). A bare json::parse here — even the non-throwing
                // 3-arg form — builds the full DOM and stack-overflows the recursive ~json teardown
                // on a deeply-nested string (uncatchable). Route through the depth/node/byte-bounded
                // ParseBounded; on failure treat the option as not-structured (graceful, Pillar 3).
                std::string parseErr;
                nlohmann::json raw = smatchet::json_safe::ParseBounded(option.PayloadJson, parseErr);
                if (!parseErr.empty()) {
                    return false;
                }
                return raw.is_object() && !IsSimpleOptionObject(raw);
            });
        if (likelyStructured) {
            return field.IsArray ? TrackerFieldFamily::StructuredMulti : TrackerFieldFamily::StructuredSingle;
        }
        return field.IsArray ? TrackerFieldFamily::SelectMulti : TrackerFieldFamily::SelectSingle;
    }
    return TrackerFieldFamily::Text;
}
