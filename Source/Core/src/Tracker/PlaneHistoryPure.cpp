#include "PlaneHistoryPure.h"

#include "PlaneJsonFieldPure.h"

#include "StringUtil.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace smatchet {
namespace plane {

namespace {

using plane_pure::JsonFieldToString;

constexpr std::size_t kMaxTextBytes = 1000; // each text is kept, saved and shown once per change

std::string Bounded(const std::string& text) { return TruncateUtf8WithEllipsis(text, kMaxTextBytes); }

struct KnownField {
    const char* PlaneName;
    const char* Id; // the grid's field id
    const char* Label;
};

const KnownField kKnownFields[] = {
    {"state", "status", "State"},  {"assignees", "assignee", "Assignee"},         {"labels", "labels", "Labels"},
    {"cycles", "sprint", "Cycle"}, {"priority", "priority", "Priority"},          {"parent", "parent", "Parent"},
    {"name", "summary", "Name"},   {"description", "description", "Description"},
};

// Plane records each person and each label on its own: added with a new value, removed with an old one.
bool HasOneEntryPerValue(const std::string& planeName) { return planeName == "assignees" || planeName == "labels"; }

// A field the grid does not show: "target_date" -> "target date".
std::string LabelFromName(std::string name) {
    std::replace(name.begin(), name.end(), '_', ' ');
    return name;
}

std::string AuthorName(const nlohmann::json& activity, const std::vector<UserDisplayLookup>& users) {
    const auto actor = activity.find("actor");
    if (actor == activity.end()) {
        return std::string();
    }
    if (actor->is_object()) {
        return JsonFieldToString(*actor, "display_name");
    }
    const std::string id = JsonFieldToString(activity, "actor");
    const auto user =
        std::find_if(users.begin(), users.end(), [&id](const UserDisplayLookup& u) { return u.AccountId == id; });
    return user != users.end() ? user->DisplayName : std::string();
}

} // namespace

std::vector<TrackerFieldChange> FieldChangesFromPlaneActivities(const nlohmann::json& activities,
                                                                const std::string& issueKey,
                                                                const std::vector<UserDisplayLookup>& users) {
    std::vector<TrackerFieldChange> changes;
    if (!activities.is_array()) {
        return changes;
    }
    const std::size_t count = (std::min)(activities.size(), kMaxPlaneHistoryEntries);
    for (std::size_t i = 0; i < count; ++i) {
        const nlohmann::json& activity = activities[i];
        const std::string name = activity.is_object() ? JsonFieldToString(activity, "field") : std::string();
        if (name.empty()) {
            continue; // the entry of the issue's creation names no field
        }
        const KnownField* const end = std::end(kKnownFields);
        const KnownField* const known =
            std::find_if(std::begin(kKnownFields), end, [&name](const KnownField& f) { return name == f.PlaneName; });
        TrackerFieldChange change;
        change.issueKey = issueKey;
        change.fieldId = known != end ? known->Id : "";
        change.fieldLabel = known != end ? std::string(known->Label) : Bounded(LabelFromName(name));
        if (name != "description") { // the whole HTML text on both sides
            change.fromValue = Bounded(JsonFieldToString(activity, "old_value"));
            change.toValue = Bounded(JsonFieldToString(activity, "new_value"));
        }
        if (HasOneEntryPerValue(name)) {
            const bool added = !change.toValue.empty();
            change.toValue = (added ? "+" : "-") + (added ? change.toValue : change.fromValue);
            change.fromValue.clear();
        }
        change.author = Bounded(AuthorName(activity, users));
        change.changedAt = Bounded(JsonFieldToString(activity, "created_at"));
        changes.push_back(std::move(change));
    }
    return changes;
}

} // namespace plane
} // namespace smatchet
