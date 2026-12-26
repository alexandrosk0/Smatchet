#include "Tracker/LinearBatchPure.h"

#include "LinearMutationPure.h" // StringOrEmpty

#include <algorithm>
#include <map>
#include <set>

namespace smatchet {
namespace linear {

namespace {

// What to select for one IssueUpdateInput key; null for a key whose value cannot be compared.
const char* SelectionForInputKey(const std::string& key) {
    static const std::map<std::string, const char*> kSelections = {
        {"title", "title"},
        {"priority", "priority"},
        {"stateId", "state{ id }"},
        {"assigneeId", "assignee{ id }"},
        {"projectId", "project{ id }"},
        {"labelIds", "labels(first:100){ nodes{ id } }"},
    };
    const std::map<std::string, const char*>::const_iterator it = kSelections.find(key);
    return it == kSelections.end() ? nullptr : it->second;
}

const nlohmann::json* FindMember(const nlohmann::json& node, const char* key) {
    if (!node.is_object()) {
        return nullptr;
    }
    const auto it = node.find(key);
    return it == node.end() ? nullptr : &*it;
}

// `node[key]` is an object with this id, or null when `expected` is null (a cleared assignee or project).
bool ReferenceEquals(const nlohmann::json& node, const char* key, const nlohmann::json& expected) {
    const nlohmann::json* reference = FindMember(node, key);
    if (reference == nullptr) {
        return false;
    }
    if (expected.is_null()) {
        return reference->is_null();
    }
    const std::string id = StringOrEmpty(*reference, "id");
    return expected.is_string() && !id.empty() && id == expected.get_ref<const std::string&>();
}

bool LabelsEqual(const nlohmann::json& node, const nlohmann::json& expected) {
    const nlohmann::json* labels = FindMember(node, "labels");
    const nlohmann::json* nodes = labels == nullptr ? nullptr : FindMember(*labels, "nodes");
    if (nodes == nullptr || !nodes->is_array() || !expected.is_array()) {
        return false;
    }
    std::set<std::string> held;
    for (const nlohmann::json& label : *nodes) {
        held.insert(StringOrEmpty(label, "id"));
    }
    std::set<std::string> wanted;
    for (const nlohmann::json& id : expected) {
        if (!id.is_string()) {
            return false;
        }
        wanted.insert(id.get<std::string>());
    }
    return held == wanted;
}

bool NodeHoldsValue(const nlohmann::json& node, const std::string& key, const nlohmann::json& expected) {
    if (key == "stateId") {
        return ReferenceEquals(node, "state", expected);
    }
    if (key == "assigneeId") {
        return ReferenceEquals(node, "assignee", expected);
    }
    if (key == "projectId") {
        return ReferenceEquals(node, "project", expected);
    }
    if (key == "labelIds") {
        return LabelsEqual(node, expected);
    }
    if (key != "title" && key != "priority") {
        return false;
    }
    const nlohmann::json* held = FindMember(node, key.c_str());
    return held != nullptr && *held == expected;
}

} // namespace

const char* IssueBatchLookupDocument() {
    return "query($filter: IssueFilter, $first: Int){ issues(filter:$filter, first:$first){ nodes{ id identifier } } }";
}

const char* IssueBatchUpdateMutationDocument() {
    return "mutation($ids: [UUID!]!, $input: IssueUpdateInput!){ "
           "issueBatchUpdate(ids:$ids, input:$input){ success issues{ id } } }";
}

std::string IssueBatchValuesDocument(const nlohmann::json& input) {
    if (!input.is_object() || input.empty()) {
        return std::string();
    }
    std::string selection = "id";
    for (auto it = input.begin(); it != input.end(); ++it) {
        const char* const part = SelectionForInputKey(it.key());
        if (part == nullptr) {
            return std::string();
        }
        selection += " ";
        selection += part;
    }
    return "query($filter: IssueFilter, $first: Int){ issues(filter:$filter, first:$first){ nodes{ " + selection +
           " } } }";
}

nlohmann::json BuildIssueBatchLookupVariables(const std::vector<ParsedLinearIssueKey>& keys) {
    nlohmann::json anyOf = nlohmann::json::array();
    for (const ParsedLinearIssueKey& key : keys) {
        nlohmann::json one = nlohmann::json::object();
        one["number"]["eq"] = key.Number;
        one["team"]["key"]["eq"] = key.TeamKey;
        anyOf.push_back(std::move(one));
    }
    nlohmann::json variables = nlohmann::json::object();
    variables["filter"]["or"] = std::move(anyOf);
    variables["first"] = keys.size();
    return variables;
}

nlohmann::json BuildIssueBatchValuesVariables(const std::vector<std::string>& uuids) {
    nlohmann::json variables = nlohmann::json::object();
    variables["filter"]["id"]["in"] = uuids;
    variables["first"] = uuids.size();
    return variables;
}

const nlohmann::json* FindIssueNodes(const nlohmann::json& parsed) {
    const nlohmann::json* data = FindMember(parsed, "data");
    const nlohmann::json* issues = data == nullptr ? nullptr : FindMember(*data, "issues");
    const nlohmann::json* nodes = issues == nullptr ? nullptr : FindMember(*issues, "nodes");
    return nodes != nullptr && nodes->is_array() ? nodes : nullptr;
}

std::unordered_map<std::string, std::string> MapIdentifiersToUuids(const nlohmann::json& nodes) {
    std::unordered_map<std::string, std::string> uuids;
    for (const nlohmann::json& node : nodes) {
        const std::string identifier = StringOrEmpty(node, "identifier");
        const std::string uuid = StringOrEmpty(node, "id");
        if (!identifier.empty() && !uuid.empty()) {
            uuids[identifier] = uuid;
        }
    }
    return uuids;
}

bool LinearErrorFollowsMutation(const nlohmann::json& answer, const char* mutationName) {
    if (HasMutationPayload(answer, mutationName)) {
        return true;
    }
    const nlohmann::json* errors = FindMember(answer, "errors");
    if (errors == nullptr || !errors->is_array()) {
        return false;
    }
    return std::any_of(errors->begin(), errors->end(), [mutationName](const nlohmann::json& error) {
        const nlohmann::json* path = FindMember(error, "path");
        return path != nullptr && path->is_array() && path->size() > 1 && path->front() == mutationName;
    });
}

std::vector<std::string> ParseBatchUpdatedUuids(const nlohmann::json& parsed) {
    std::vector<std::string> uuids;
    const nlohmann::json* data = FindMember(parsed, "data");
    const nlohmann::json* payload = data == nullptr ? nullptr : FindMember(*data, "issueBatchUpdate");
    const nlohmann::json* issues = payload == nullptr ? nullptr : FindMember(*payload, "issues");
    if (issues == nullptr || !issues->is_array()) {
        return uuids;
    }
    for (const nlohmann::json& issue : *issues) {
        const std::string uuid = StringOrEmpty(issue, "id");
        if (!uuid.empty()) {
            uuids.push_back(uuid);
        }
    }
    return uuids;
}

bool IssueNodeHoldsInput(const nlohmann::json& node, const nlohmann::json& input) {
    if (!input.is_object() || input.empty()) {
        return false;
    }
    for (auto it = input.begin(); it != input.end(); ++it) {
        if (!NodeHoldsValue(node, it.key(), it.value())) {
            return false;
        }
    }
    return true;
}

} // namespace linear
} // namespace smatchet
