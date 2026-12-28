// Plane's activity list as the field changes that explain why an issue left a view.

#include "PlaneHistoryPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using smatchet::plane::FieldChangesFromPlaneActivities;
using smatchet::plane::UserDisplayLookup;

namespace {

nlohmann::json Activity(const std::string& field, const std::string& from, const std::string& to) {
    nlohmann::json activity = nlohmann::json::object();
    activity["field"] = field;
    activity["old_value"] = from;
    activity["new_value"] = to;
    activity["actor"] = "user-1";
    activity["created_at"] = "2026-12-27T10:00:00Z";
    return activity;
}

std::vector<TrackerFieldChange> Read(const nlohmann::json& activities) {
    return FieldChangesFromPlaneActivities(activities, "SMT-1", {UserDisplayLookup{"user-1", "Ada"}});
}

} // namespace

TEST_CASE("Plane history: each kind of change under the grid's field") {
    struct Expected {
        const char* Field;
        const char* From;
        const char* To;
        const char* Id;
        const char* Label;
        const char* ShownFrom;
        const char* ShownTo;
    };
    const Expected rows[] = {
        {"state", "Todo", "Done", "status", "State", "Todo", "Done"},
        {"assignees", "", "Bob", "assignee", "Assignee", "", "+Bob"},
        {"assignees", "Bob", "", "assignee", "Assignee", "", "-Bob"},
        {"labels", "", "ui", "labels", "Labels", "", "+ui"},
        {"cycles", "One", "Two", "sprint", "Cycle", "One", "Two"},
        {"priority", "none", "high", "priority", "Priority", "none", "high"},
        {"parent", "SMT-3", "", "parent", "Parent", "SMT-3", ""},
        {"name", "Old", "New", "summary", "Name", "Old", "New"},
        {"description", "<p>a</p>", "<p>b</p>", "description", "Description", "", ""},
        {"target_date", "", "2026-12-31", "", "target date", "", "2026-12-31"},
    };
    for (const Expected& row : rows) {
        CAPTURE(row.Field);
        const std::vector<TrackerFieldChange> changes =
            Read(nlohmann::json::array({Activity(row.Field, row.From, row.To)}));
        REQUIRE(changes.size() == 1);
        CHECK(changes[0].issueKey == "SMT-1");
        CHECK(changes[0].fieldId == row.Id);
        CHECK(changes[0].fieldLabel == row.Label);
        CHECK(changes[0].fromValue == row.ShownFrom);
        CHECK(changes[0].toValue == row.ShownTo);
        CHECK(changes[0].author == "Ada");
        CHECK(changes[0].changedAt == "2026-12-27T10:00:00Z");
    }
}

TEST_CASE("Plane history: the author") {
    nlohmann::json activity = Activity("state", "a", "b");
    activity["actor"] = "user-9";
    CHECK(Read(nlohmann::json::array({activity}))[0].author.empty()); // an id is no name
    nlohmann::json person = nlohmann::json::object();
    person["display_name"] = "Eve";
    activity["actor"] = person;
    CHECK(Read(nlohmann::json::array({activity}))[0].author == "Eve");
    activity.erase("actor");
    CHECK(Read(nlohmann::json::array({activity}))[0].author.empty());
}

TEST_CASE("Plane history: untrusted answers are bounded") {
    CHECK(Read(nlohmann::json()).empty());
    CHECK(Read(nlohmann::json::object()).empty());
    nlohmann::json created = Activity("", "", "");
    created["field"] = nullptr;
    CHECK(Read(nlohmann::json::array({created, "text", 7})).empty());

    nlohmann::json many = nlohmann::json::array();
    for (int i = 0; i < 40; ++i) {
        many.push_back(Activity(std::string(5000, 'f'), std::string(5000, 'x'), "y"));
    }
    const std::vector<TrackerFieldChange> changes = Read(many);
    REQUIRE(changes.size() == smatchet::plane::kMaxPlaneHistoryEntries);
    CHECK(changes[0].fromValue.size() <= 1003);
    CHECK(changes[0].fieldLabel.size() <= 1003);
}
