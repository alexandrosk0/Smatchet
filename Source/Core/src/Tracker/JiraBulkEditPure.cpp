#include "Tracker/JiraBulkEditPure.h"

#include "StringUtil.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <utility>

namespace smatchet {
namespace jira {

namespace {

const nlohmann::json* Member(const nlohmann::json& object, const char* key) {
    if (!object.is_object()) {
        return nullptr;
    }
    const auto it = object.find(key);
    return it == object.end() ? nullptr : &*it;
}

// Jira writes an id as text in one place and as a number in another.
std::string IdText(const nlohmann::json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }
    if (value.is_number_unsigned()) {
        return std::to_string(value.get<unsigned long long>());
    }
    if (value.is_number_integer()) {
        return std::to_string(value.get<long long>());
    }
    return std::string();
}

std::string MemberText(const nlohmann::json& object, const char* key) {
    const nlohmann::json* const value = Member(object, key);
    return value == nullptr ? std::string() : IdText(*value);
}

// 18 digits always fit in the int64 that Jira documents.
bool IsNumericId(const std::string& id) {
    return !id.empty() && id.size() <= 18 &&
           std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

// The numeric ids of `[{"id": ...}, ...]`. False when the list is empty or an entry has none.
bool ReadNumericIds(const nlohmann::json& list, std::vector<std::string>& outIds) {
    if (!list.is_array() || list.empty()) {
        return false;
    }
    for (const nlohmann::json& entry : list) {
        const std::string id = MemberText(entry, "id");
        if (!IsNumericId(id)) {
            return false;
        }
        outIds.push_back(id);
    }
    return true;
}

nlohmann::json OneOf(const char* group, nlohmann::json item) {
    nlohmann::json input = nlohmann::json::object();
    input[group] = nlohmann::json::array();
    input[group].push_back(std::move(item));
    return input;
}

nlohmann::json LabelsInput(const std::string& fieldId, const nlohmann::json& value) {
    if (!value.is_array() || value.empty()) {
        return nullptr;
    }
    nlohmann::json labels = nlohmann::json::array();
    for (const nlohmann::json& label : value) {
        if (!label.is_string() || label.get_ref<const std::string&>().empty()) {
            return nullptr;
        }
        nlohmann::json one = nlohmann::json::object();
        one["name"] = label;
        labels.push_back(std::move(one));
    }
    nlohmann::json item = nlohmann::json::object();
    item["fieldId"] = fieldId;
    item["bulkEditMultiSelectFieldOption"] = "REPLACE";
    item["labels"] = std::move(labels);
    return OneOf("labelsFields", std::move(item));
}

nlohmann::json AssigneeInput(const std::string& fieldId, const nlohmann::json& value) {
    const std::string account = MemberText(value, "accountId");
    if (account.empty()) {
        return nullptr;
    }
    nlohmann::json item = nlohmann::json::object();
    item["fieldId"] = fieldId;
    item["user"]["accountId"] = account;
    return OneOf("singleSelectClearableUserPickerFields", std::move(item));
}

// Options and components are written with integer ids, versions and priorities with text ids.
nlohmann::json IdList(const std::vector<std::string>& ids, const char* key, bool asInteger) {
    nlohmann::json list = nlohmann::json::array();
    for (const std::string& id : ids) {
        nlohmann::json one = nlohmann::json::object();
        if (asInteger) {
            one[key] = std::stoll(id);
        } else {
            one[key] = id;
        }
        list.push_back(std::move(one));
    }
    return list;
}

nlohmann::json ListInput(const TrackerField& field, const nlohmann::json& value) {
    std::vector<std::string> ids;
    if (!ReadNumericIds(value, ids)) {
        return nullptr;
    }
    nlohmann::json item = nlohmann::json::object();
    item["fieldId"] = field.Id;
    if (field.ItemsType == "option") {
        item["options"] = IdList(ids, "optionId", true);
        return OneOf("multipleSelectFields", std::move(item));
    }
    item["bulkEditMultiSelectFieldOption"] = "REPLACE";
    if (field.ItemsType == "version") {
        item["versions"] = IdList(ids, "versionId", false);
        return OneOf("multipleVersionPickerFields", std::move(item));
    }
    if (field.Id != "components") {
        return nullptr;
    }
    item["components"] = IdList(ids, "componentId", true);
    nlohmann::json input = nlohmann::json::object();
    input["multiselectComponents"] = std::move(item);
    return input;
}

nlohmann::json SingleIdInput(const TrackerField& field, const nlohmann::json& value) {
    const std::string id = MemberText(value, "id");
    if (!IsNumericId(id)) {
        return nullptr;
    }
    nlohmann::json input = nlohmann::json::object();
    if (field.Id == "priority") {
        input["priority"]["priorityId"] = id;
        return input;
    }
    nlohmann::json item = nlohmann::json::object();
    item["fieldId"] = field.Id;
    if (field.Type == "option") {
        item["option"]["optionId"] = std::stoll(id);
        return OneOf("singleSelectFields", std::move(item));
    }
    if (field.Type == "version") {
        item["version"]["versionId"] = id;
        return OneOf("singleVersionPickerFields", std::move(item));
    }
    return nullptr;
}

// What identifies a value: a label's text, else a user's account id, else the id.
std::string ValueIdentity(const nlohmann::json& value) {
    if (!value.is_object()) {
        return IdText(value);
    }
    const std::string account = MemberText(value, "accountId");
    return account.empty() ? MemberText(value, "id") : account;
}

std::set<std::string> ValueIdentities(const nlohmann::json& value) {
    std::set<std::string> identities;
    if (value.is_array()) {
        for (const nlohmann::json& one : value) {
            identities.insert(ValueIdentity(one));
        }
    } else if (!value.is_null()) {
        identities.insert(ValueIdentity(value));
    }
    return identities;
}

std::string JoinReasons(const nlohmann::json& reasons) {
    constexpr std::size_t kMaxBytes = 300;
    if (reasons.is_string()) {
        return TruncateUtf8WithEllipsis(reasons.get<std::string>(), kMaxBytes);
    }
    std::string joined;
    if (reasons.is_array()) {
        for (const nlohmann::json& reason : reasons) {
            if (reason.is_string()) {
                joined += (joined.empty() ? "" : "; ") + reason.get<std::string>();
            }
        }
    }
    return TruncateUtf8WithEllipsis(joined, kMaxBytes); // half a character would make a later dump() throw
}

} // namespace

nlohmann::json BuildBulkFieldInput(const TrackerField& field, const nlohmann::json& payload) {
    const nlohmann::json* const value = Member(payload, field.Id.c_str());
    if (value == nullptr || value->is_null() || field.Family == TrackerFieldFamily::CascadingSelect) {
        return nullptr;
    }
    if (field.Id == "labels" || field.Family == TrackerFieldFamily::Labels) {
        return LabelsInput(field.Id, *value);
    }
    if (field.Id == "assignee") {
        return AssigneeInput(field.Id, *value);
    }
    return field.IsArray ? ListInput(field, *value) : SingleIdInput(field, *value);
}

nlohmann::json BuildBulkEditBody(const std::string& fieldId, const nlohmann::json& fieldInput,
                                 const std::vector<std::string>& issueIds) {
    nlohmann::json body = nlohmann::json::object();
    body["selectedIssueIdsOrKeys"] = issueIds;
    body["selectedActions"] = nlohmann::json::array();
    body["selectedActions"].push_back(fieldId);
    body["editedFieldsInput"] = fieldInput;
    body["sendBulkNotification"] = true; // single saves notify the watchers too
    return body;
}

nlohmann::json BuildBulkFetchBody(const std::vector<std::string>& idsOrKeys, const std::string& fieldId) {
    nlohmann::json body = nlohmann::json::object();
    body["issueIdsOrKeys"] = idsOrKeys;
    body["fields"] = nlohmann::json::array();
    body["fields"].push_back(fieldId);
    return body;
}

std::unordered_map<std::string, std::string> MapIssueKeysToIds(const nlohmann::json& answer) {
    std::unordered_map<std::string, std::string> ids;
    const nlohmann::json* const issues = Member(answer, "issues");
    if (issues == nullptr || !issues->is_array()) {
        return ids;
    }
    for (const nlohmann::json& issue : *issues) {
        const std::string id = MemberText(issue, "id");
        const std::string key = MemberText(issue, "key");
        if (!id.empty() && !key.empty()) {
            ids[key] = id;
            ids[id] = id;
        }
    }
    return ids;
}

std::string ReadIssueId(const nlohmann::json& issue) { return MemberText(issue, "id"); }

BulkValueMatch CompareIssueValue(const nlohmann::json& issue, const std::string& fieldId,
                                 const nlohmann::json& payload) {
    const nlohmann::json* const fields = Member(issue, "fields");
    const nlohmann::json* const held = fields == nullptr ? nullptr : Member(*fields, fieldId.c_str());
    const nlohmann::json* const wanted = Member(payload, fieldId.c_str());
    if (held == nullptr || wanted == nullptr) {
        return BulkValueMatch::Unreadable;
    }
    return ValueIdentities(*held) == ValueIdentities(*wanted) ? BulkValueMatch::Holds : BulkValueMatch::Differs;
}

std::string ParseBulkTaskId(const nlohmann::json& answer) {
    constexpr std::size_t kMaxLength = 64;
    const std::string id = MemberText(answer, "taskId");
    const bool usable = id.size() <= kMaxLength && std::all_of(id.begin(), id.end(), [](unsigned char c) {
                            return std::isalnum(c) != 0 || c == '-' || c == '_';
                        });
    return usable ? id : std::string();
}

BulkTaskProgress ParseBulkTaskProgress(const nlohmann::json& answer) {
    BulkTaskProgress progress;
    constexpr std::size_t kMaxStatusBytes = 64; // it is only compared and logged
    progress.Status = TruncateUtf8WithEllipsis(MemberText(answer, "status"), kMaxStatusBytes);
    progress.Ended = progress.Status == "COMPLETE" || progress.Status == "FAILED" || progress.Status == "CANCELLED" ||
                     progress.Status == "DEAD";
    const nlohmann::json* const percent = Member(answer, "progressPercent");
    if (percent != nullptr && percent->is_number_integer()) {
        progress.Percent = percent->get<long long>();
    }
    const nlohmann::json* const processed = Member(answer, "processedAccessibleIssues");
    if (processed != nullptr && processed->is_array()) {
        for (const nlohmann::json& id : *processed) {
            progress.ProcessedIds.insert(IdText(id));
        }
    }
    const nlohmann::json* const failed = Member(answer, "failedAccessibleIssues");
    if (failed != nullptr && failed->is_object()) {
        for (auto it = failed->begin(); it != failed->end(); ++it) {
            progress.FailedReasons[it.key()] = JoinReasons(it.value());
        }
    }
    return progress;
}

} // namespace jira
} // namespace smatchet
