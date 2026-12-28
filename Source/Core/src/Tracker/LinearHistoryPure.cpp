#include "LinearHistoryPure.h"

#include "ActivityFeedFinish.h"
#include "LinearIssueMappingPure.h"
#include "StringUtil.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace linear {

namespace {

constexpr std::size_t kMaxTextBytes = 1000; // each text is kept, saved and shown once per change

std::string Bounded(const std::string& text) { return TruncateUtf8WithEllipsis(text, kMaxTextBytes); }

const nlohmann::json& Member(const nlohmann::json& object, const std::string& key) {
    static const nlohmann::json kNull;
    if (!object.is_object()) {
        return kNull;
    }
    const auto it = object.find(key);
    return it == object.end() ? kNull : *it;
}

std::string Text(const nlohmann::json& value) { return value.is_string() ? value.get<std::string>() : std::string(); }

// The issue's own address, which is copied into every entry and may be opened in the browser. Empty when it is too long
// or leads elsewhere.
std::string IssueAddress(const nlohmann::json& issue) {
    const std::string site = "https://linear.app/";
    const auto url = issue.find("url");
    if (url == issue.end() || !url->is_string()) {
        return std::string();
    }
    const std::string& address = url->get_ref<const std::string&>();
    return address.size() <= kMaxTextBytes && address.compare(0, site.size(), site) == 0 ? address : std::string();
}

// A record's name as the grid shows it.
std::string RecordName(const nlohmann::json& record, const char* nameKey) {
    const std::string key = nameKey;
    if (key == "person") {
        return LinearPersonName(record);
    }
    return key == "cycle" ? LinearCycleName(record) : Text(Member(record, key));
}

// One side of a change to a record. The id is there even when the record itself is not.
std::string SideOf(const nlohmann::json& entry, const std::string& side, const char* nameKey) {
    std::string name = RecordName(Member(entry, side), nameKey);
    return name.empty() && !Text(Member(entry, side + "Id")).empty() ? "unavailable" : name;
}

// A number as the grid shows it; "3" and not "3.0".
std::string NumberText(const nlohmann::json& value) {
    if (!value.is_number()) {
        return std::string();
    }
    const double number = value.get<double>();
    const bool whole = number > -1e9 && number < 1e9 && number == static_cast<double>(static_cast<long long>(number));
    return whole ? std::to_string(static_cast<long long>(number)) : value.dump();
}

std::string PriorityText(const nlohmann::json& value) {
    const std::string number = NumberText(value);
    return number.size() == 1 ? LinearPriorityName(number[0] - '0') : std::string();
}

// "+ui, -bug": Linear records which labels were added and removed, not the whole set.
std::string LabelChange(const nlohmann::json& entry) {
    std::string out;
    const auto append = [&out](const nlohmann::json& labels, char sign) {
        if (!labels.is_array()) {
            return;
        }
        for (const nlohmann::json& label : labels) {
            const std::string name = Text(Member(label, "name"));
            if (!name.empty()) {
                out += (out.empty() ? "" : ", ") + std::string(1, sign) + name;
            }
        }
    };
    append(Member(entry, "addedLabels"), '+');
    append(Member(entry, "removedLabels"), '-');
    return out;
}

std::string YesNo(const nlohmann::json& value) {
    return value.is_boolean() ? (value.get<bool>() ? "yes" : "no") : std::string();
}

struct RecordField {
    const char* Id;    // the grid's field id
    const char* Label; // for a field the grid has no name for
    const char* Name;  // "State" for fromState and toState
    const char* NameKey;
};

const RecordField kRecordFields[] = {
    {"status", "Status", "State", "name"},        {"assignee", "Assignee", "Assignee", "person"},
    {"project", "Project", "Project", "name"},    {"cycle", "Cycle", "Cycle", "cycle"},
    {"parent", "Parent", "Parent", "identifier"}, {"team", "Team", "Team", "key"},
};

} // namespace

std::vector<TrackerFieldChange> FieldChangesFromLinearIssue(const nlohmann::json& issue) {
    std::vector<TrackerFieldChange> changes;
    const std::string issueKey = Bounded(Text(Member(issue, "identifier")));
    const nlohmann::json& entries = Member(Member(issue, "history"), "nodes");
    if (issueKey.empty() || !entries.is_array()) {
        return changes;
    }
    const std::size_t count = (std::min)(entries.size(), kMaxLinearHistoryEntries);
    for (std::size_t i = 0; i < count; ++i) {
        const nlohmann::json& entry = entries[i];
        // Linear adds later edits to a recent entry, so the entry is as new as its last edit.
        std::string changedAt = Text(Member(entry, "updatedAt"));
        if (changedAt.empty()) {
            changedAt = Text(Member(entry, "createdAt"));
        }
        std::string author = LinearPersonName(Member(entry, "actor"));
        if (author.empty()) {
            author = Text(Member(Member(entry, "botActor"), "name"));
        }
        const auto add = [&](const char* fieldId, const char* label, const std::string& from, const std::string& to) {
            TrackerFieldChange change;
            change.issueKey = issueKey;
            change.fieldId = fieldId;
            change.fieldLabel = label;
            change.fromValue = Bounded(from);
            change.toValue = Bounded(to);
            change.author = Bounded(author);
            change.changedAt = Bounded(changedAt);
            changes.push_back(std::move(change));
        };
        // Neither side set, or both the same: the entry is not about this field.
        const auto addIfChanged = [&add](const char* fieldId, const char* label, const std::string& from,
                                         const std::string& to) {
            if (from != to) {
                add(fieldId, label, from, to);
            }
        };
        for (const RecordField& field : kRecordFields) {
            const std::string from = std::string("from") + field.Name;
            const std::string to = std::string("to") + field.Name;
            const std::string fromName = SideOf(entry, from, field.NameKey);
            const std::string toName = SideOf(entry, to, field.NameKey);
            // Two records that are gone have one name, but two ids.
            if (fromName != toName || Text(Member(entry, from + "Id")) != Text(Member(entry, to + "Id"))) {
                add(field.Id, field.Label, fromName, toName);
            }
        }
        addIfChanged("priority", "Priority", PriorityText(Member(entry, "fromPriority")),
                     PriorityText(Member(entry, "toPriority")));
        addIfChanged("estimate", "Estimate", NumberText(Member(entry, "fromEstimate")),
                     NumberText(Member(entry, "toEstimate")));
        addIfChanged("dueDate", "Due date", Text(Member(entry, "fromDueDate")), Text(Member(entry, "toDueDate")));
        addIfChanged("summary", "Title", Text(Member(entry, "fromTitle")), Text(Member(entry, "toTitle")));
        addIfChanged("labels", "Labels", std::string(), LabelChange(entry));
        addIfChanged("archived", "Archived", std::string(), YesNo(Member(entry, "archived")));
        addIfChanged("trashed", "In the trash", std::string(), YesNo(Member(entry, "trashed")));
    }
    return changes;
}

std::vector<TrackerActivityEntry> ActivityFromLinearIssue(const nlohmann::json& issue, const std::string& accountId,
                                                          const std::string& dayFrom, const std::string& dayTo) {
    std::vector<TrackerActivityEntry> activity;
    const nlohmann::json& entries = Member(Member(issue, "history"), "nodes");
    if (accountId.empty() || !entries.is_array()) {
        return activity;
    }
    nlohmann::json byPerson = nlohmann::json::object();
    byPerson["identifier"] = Member(issue, "identifier");
    nlohmann::json& kept = byPerson["history"]["nodes"];
    kept = nlohmann::json::array();
    const std::size_t count = (std::min)(entries.size(), kMaxLinearHistoryEntries);
    for (std::size_t i = 0; i < count; ++i) {
        if (Text(Member(entries[i], "actorId")) == accountId) {
            kept.push_back(entries[i]);
        }
    }
    const std::string address = IssueAddress(issue);
    const std::string title = Bounded(Text(Member(issue, "title")));
    for (TrackerFieldChange& change : FieldChangesFromLinearIssue(byPerson)) {
        if (!activityfeed::TimestampInWindow(change.changedAt, dayFrom, dayTo)) {
            continue;
        }
        TrackerActivityEntry entry;
        entry.Timestamp = std::move(change.changedAt);
        entry.IssueKey = std::move(change.issueKey);
        entry.IssueUrl = address;
        entry.Summary = title;
        entry.ActionLabel = std::move(change.fieldLabel);
        // What Linear records without an earlier value says all of it in the later one: "+ui, -bug", "yes".
        const bool oneSided = change.fieldId == "labels" || change.fieldId == "archived" || change.fieldId == "trashed";
        const auto side = [](const std::string& value) { return value.empty() ? std::string("(none)") : value; };
        entry.Details = oneSided ? change.toValue : side(change.fromValue) + " -> " + side(change.toValue);
        activity.push_back(std::move(entry));
    }
    return activity;
}

} // namespace linear
} // namespace smatchet
