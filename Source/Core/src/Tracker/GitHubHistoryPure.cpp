#include "GitHubHistoryPure.h"

#include "GitHubClientHelpers.h"
#include "GitHubIssueSearchMapping.h"
#include "JsonParseUtil.h"
#include "StringUtil.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace smatchet {
namespace github {

namespace {

constexpr std::size_t kMaxTextBytes = 1000; // each text is kept, saved and shown once per change

const char* const kUnavailable = "unavailable";

enum class Subject { Any, Issue, PullRequest };

struct TimelineEvent {
    const char* Type; // the GraphQL type
    const char* Item; // its name in the filter
    const char* Selection;
    Subject On;
    bool AboutParent;
};

const TimelineEvent kEvents[] = {
    {"ClosedEvent", "CLOSED_EVENT", "", Subject::Any, false},
    {"ReopenedEvent", "REOPENED_EVENT", "", Subject::Any, false},
    {"MergedEvent", "MERGED_EVENT", "", Subject::PullRequest, false},
    {"ConvertToDraftEvent", "CONVERT_TO_DRAFT_EVENT", "", Subject::PullRequest, false},
    {"ReadyForReviewEvent", "READY_FOR_REVIEW_EVENT", "", Subject::PullRequest, false},
    {"AssignedEvent", "ASSIGNED_EVENT", " assignee{... on Actor{login}}", Subject::Any, false},
    {"UnassignedEvent", "UNASSIGNED_EVENT", " assignee{... on Actor{login}}", Subject::Any, false},
    {"LabeledEvent", "LABELED_EVENT", " label{name}", Subject::Any, false},
    {"UnlabeledEvent", "UNLABELED_EVENT", " label{name}", Subject::Any, false},
    {"MilestonedEvent", "MILESTONED_EVENT", " milestoneTitle", Subject::Any, false},
    {"DemilestonedEvent", "DEMILESTONED_EVENT", " milestoneTitle", Subject::Any, false},
    {"RenamedTitleEvent", "RENAMED_TITLE_EVENT", " previousTitle currentTitle", Subject::Any, false},
    {"ParentIssueAddedEvent", "PARENT_ISSUE_ADDED_EVENT", " parent{number title repository{name owner{login}}}",
     Subject::Issue, true},
    {"ParentIssueRemovedEvent", "PARENT_ISSUE_REMOVED_EVENT", " parent{number title repository{name owner{login}}}",
     Subject::Issue, true},
};

std::string Bounded(const std::string& text) { return TruncateUtf8WithEllipsis(text, kMaxTextBytes); }

const nlohmann::json& Member(const nlohmann::json& object, const char* key) {
    static const nlohmann::json kNull;
    const auto it = object.is_object() ? object.find(key) : object.end();
    return object.is_object() && it != object.end() ? *it : kNull;
}

std::string OrUnavailable(const std::string& name) { return name.empty() ? kUnavailable : name; }

std::string ParentName(const nlohmann::json& parent) {
    const nlohmann::json& number = Member(parent, "number");
    const nlohmann::json& repository = Member(parent, "repository");
    if (!number.is_number_integer()) {
        return std::string();
    }
    return ParentFieldValue(JsonStringFieldOr(Member(repository, "owner"), "login") + "/" +
                                JsonStringFieldOr(repository, "name") + "#" +
                                std::to_string(number.get<std::int64_t>()),
                            JsonStringFieldOr(parent, "title"));
}

// Fills the field, the old value and the new value of `change`. False for an event that is no change of a field.
bool ReadEvent(const nlohmann::json& event, const std::string& type, TrackerFieldChange& change) {
    const auto set = [&change](const char* id, const char* label, std::string from, std::string to) {
        change.fieldId = id;
        change.fieldLabel = label;
        change.fromValue = std::move(from);
        change.toValue = std::move(to);
        return true;
    };
    if (type == "ClosedEvent") {
        return set("status", "State", "open", "closed");
    }
    if (type == "ReopenedEvent") {
        return set("status", "State", "closed", "open");
    }
    if (type == "MergedEvent") {
        return set("status", "State", "open", "merged-PR");
    }
    if (type == "ConvertToDraftEvent" || type == "ReadyForReviewEvent") {
        const bool draft = type == "ConvertToDraftEvent";
        return set("pr.draft", "Draft", draft ? "false" : "true", draft ? "true" : "false");
    }
    if (type == "AssignedEvent" || type == "UnassignedEvent") {
        const std::string sign = type == "AssignedEvent" ? "+" : "-";
        return set("assignee", "Assignees", std::string(),
                   sign + OrUnavailable(JsonStringFieldOr(Member(event, "assignee"), "login")));
    }
    if (type == "LabeledEvent" || type == "UnlabeledEvent") {
        const std::string sign = type == "LabeledEvent" ? "+" : "-";
        return set("labels", "Labels", std::string(),
                   sign + OrUnavailable(JsonStringFieldOr(Member(event, "label"), "name")));
    }
    if (type == "MilestonedEvent") {
        return set("milestone", "Milestone", std::string(), OrUnavailable(JsonStringFieldOr(event, "milestoneTitle")));
    }
    if (type == "DemilestonedEvent") {
        return set("milestone", "Milestone", OrUnavailable(JsonStringFieldOr(event, "milestoneTitle")), std::string());
    }
    if (type == "RenamedTitleEvent") {
        return set("summary", "Title", JsonStringFieldOr(event, "previousTitle"),
                   JsonStringFieldOr(event, "currentTitle"));
    }
    if (type == "ParentIssueAddedEvent") {
        return set("parent", "Parent", std::string(), OrUnavailable(ParentName(Member(event, "parent"))));
    }
    if (type == "ParentIssueRemovedEvent") {
        return set("parent", "Parent", OrUnavailable(ParentName(Member(event, "parent"))), std::string());
    }
    return false;
}

} // namespace

std::string GitHubTimelineSelection(bool pullRequest, bool withParent) {
    std::string items;
    std::string fragments;
    for (const TimelineEvent& event : kEvents) {
        const Subject other = pullRequest ? Subject::Issue : Subject::PullRequest;
        if (event.On == other || (event.AboutParent && !withParent)) {
            continue;
        }
        items += (items.empty() ? "" : ",") + std::string(event.Item);
        fragments += std::string(" ... on ") + event.Type + "{createdAt actor{login}" + event.Selection + "}";
    }
    return "timelineItems(last:" + std::to_string(kMaxGitHubHistoryEntries) + ",itemTypes:[" + items +
           "]){nodes{__typename" + fragments + "}}";
}

std::vector<TrackerFieldChange> FieldChangesFromGitHubTimeline(const nlohmann::json& issue,
                                                               const std::string& issueKey) {
    std::vector<TrackerFieldChange> changes;
    const nlohmann::json& events = Member(Member(issue, "timelineItems"), "nodes");
    if (!events.is_array()) {
        return changes;
    }
    const std::size_t count = (std::min)(events.size(), kMaxGitHubHistoryEntries);
    bool merged = false;
    for (std::size_t i = 0; i < count; ++i) {
        const nlohmann::json& event = events[i];
        const std::string type = JsonStringFieldOr(event, "__typename");
        TrackerFieldChange change;
        // Merging a pull request also closes it, which GitHub lists as an event of its own.
        if ((merged && type == "ClosedEvent") || !ReadEvent(event, type, change)) {
            continue;
        }
        merged = merged || type == "MergedEvent";
        change.issueKey = issueKey;
        change.fromValue = Bounded(change.fromValue);
        change.toValue = Bounded(change.toValue);
        change.author = Bounded(JsonStringFieldOr(Member(event, "actor"), "login"));
        change.changedAt = Bounded(JsonStringFieldOr(event, "createdAt"));
        changes.push_back(std::move(change));
    }
    return changes;
}

} // namespace github
} // namespace smatchet
