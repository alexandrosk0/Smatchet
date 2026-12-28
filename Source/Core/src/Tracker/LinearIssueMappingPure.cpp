#include "LinearIssueMappingPure.h"

#include "LinearClientHelpers.h" // ParseLinearIssueKey
#include "StringUtil.h"
#include "TrackerLabelsPure.h"

#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace linear {

namespace {

// Null/missing-safe string read: returns "" unless obj[key] is a string.
std::string JStr(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) {
        return std::string();
    }
    nlohmann::json::const_iterator it = obj.find(key);
    if (it == obj.end() || !it->is_string()) {
        return std::string();
    }
    return it->get<std::string>();
}

// Pointer to obj[key] when it is an object, else nullptr.
const nlohmann::json* JObj(const nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) {
        return nullptr;
    }
    nlohmann::json::const_iterator it = obj.find(key);
    if (it == obj.end() || !it->is_object()) {
        return nullptr;
    }
    return &(*it);
}

// Comma-join `labels.nodes[].name` (blank names skipped).
std::string JoinLabelNames(const nlohmann::json& node) {
    const nlohmann::json* labels = JObj(node, "labels");
    if (labels == nullptr) {
        return std::string();
    }
    nlohmann::json::const_iterator nodesIt = labels->find("nodes");
    if (nodesIt == labels->end() || !nodesIt->is_array()) {
        return std::string();
    }
    std::vector<std::string> names;
    for (nlohmann::json::const_iterator l = nodesIt->begin(); l != nodesIt->end(); ++l) {
        names.push_back(JStr(*l, "name"));
    }
    // In the order the label editor writes them: a queued edit is compared with the row as text.
    return JoinStrings(TrackerLabelsPure::SortAndUniqueLabels(std::move(names)), ", ");
}

// Priority display: prefer `priorityLabel`, else map the 0-4 integer scale.
std::string PriorityLabel(const nlohmann::json& node) {
    const std::string label = JStr(node, "priorityLabel");
    if (!label.empty()) {
        return label;
    }
    nlohmann::json::const_iterator it = node.find("priority");
    if (it != node.end() && it->is_number_integer()) {
        return LinearPriorityName(it->get<int>());
    }
    return std::string();
}

} // namespace

std::string LinearPriorityName(int priority) {
    static const char* const kNames[] = {"No priority", "Urgent", "High", "Medium", "Low"};
    return priority >= 0 && priority <= 4 ? kNames[priority] : std::string();
}

std::string LinearPersonName(const nlohmann::json& person) {
    const std::string display = JStr(person, "displayName");
    return display.empty() ? JStr(person, "name") : display;
}

std::string LinearCycleName(const nlohmann::json& cycle) {
    const std::string name = JStr(cycle, "name");
    if (!name.empty() || !cycle.is_object()) {
        return name;
    }
    const nlohmann::json::const_iterator number = cycle.find("number");
    return number != cycle.end() && number->is_number_integer() ? "Cycle " + std::to_string(number->get<long long>())
                                                                : std::string();
}

CachedTicket MapLinearIssueNodeToCachedTicket(const nlohmann::json& node) {
    CachedTicket ticket;
    if (!node.is_object()) {
        return ticket;
    }

    ticket.id = JStr(node, "identifier");

    ticket.fieldValues["summary"] = JStr(node, "title");
    ticket.fieldValues["description"] = JStr(node, "description");

    const nlohmann::json* state = JObj(node, "state");
    ticket.fieldValues["status"] = (state != nullptr) ? JStr(*state, "name") : std::string();

    ticket.fieldValues["assignee"] = LinearPersonName(node.value("assignee", nlohmann::json()));
    ticket.fieldValues["author"] = LinearPersonName(node.value("creator", nlohmann::json()));
    ticket.fieldValues["labels"] = JoinLabelNames(node);

    ticket.fieldValues["created"] = JStr(node, "createdAt");
    ticket.fieldValues["updated"] = JStr(node, "updatedAt");

    ticket.fieldValues["priority"] = PriorityLabel(node);

    const nlohmann::json* project = JObj(node, "project");
    ticket.fieldValues["project"] = (project != nullptr) ? JStr(*project, "name") : std::string();

    const nlohmann::json* team = JObj(node, "team");
    ticket.fieldValues["team"] = (team != nullptr) ? JStr(*team, "key") : std::string();

    ticket.fieldValues["cycle"] = LinearCycleName(node.value("cycle", nlohmann::json()));

    // "KEY - Summary", the form ParentHierarchyPure reads.
    const nlohmann::json* parent = JObj(node, "parent");
    std::string parentKey = parent != nullptr ? JStr(*parent, "identifier") : std::string();
    ParsedLinearIssueKey parsedKey;
    if (!ParseLinearIssueKey(parentKey, parsedKey)) {
        parentKey.clear(); // one bad key would fail the lookup of all parents
    }
    const std::string parentTitle = parent != nullptr ? JStr(*parent, "title") : std::string();
    ticket.fieldValues["parent"] =
        parentKey.empty() || parentTitle.empty() ? parentKey : parentKey + " - " + parentTitle;

    // Persist the issue URL for browse links (empty when the API didn't return one).
    ticket.fieldValues["url"] = JStr(node, "url");

    return ticket;
}

std::vector<CachedTicket> MapLinearIssueNodesToTickets(const nlohmann::json& nodes) {
    std::vector<CachedTicket> tickets;
    if (!nodes.is_array()) {
        return tickets;
    }
    tickets.reserve(nodes.size());
    for (nlohmann::json::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (!it->is_object()) {
            continue;
        }
        tickets.push_back(MapLinearIssueNodeToCachedTicket(*it));
    }
    return tickets;
}

} // namespace linear
} // namespace smatchet
