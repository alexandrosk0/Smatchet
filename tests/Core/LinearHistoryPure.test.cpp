// How a Linear issue's history becomes the field changes that explain why the issue left a view.

#include "LinearHistoryPure.h"

#include "Sync/LeftViewReasonPure.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using smatchet::linear::FieldChangesFromLinearIssue;

namespace {

std::vector<TrackerFieldChange> ChangesOf(const std::string& entries) {
    nlohmann::json issue = nlohmann::json::object();
    issue["identifier"] = "ENG-1";
    issue["history"]["nodes"] = nlohmann::json::parse(entries);
    return FieldChangesFromLinearIssue(issue);
}

} // namespace

TEST_CASE("Linear history: one entry with several changes") {
    const std::vector<TrackerFieldChange> changes = ChangesOf(R"([{
        "createdAt": "2026-01-02T03:00:00.000Z", "updatedAt": "2026-01-02T03:05:00.000Z",
        "actor": {"name": "Ada Lovelace", "displayName": "ada"},
        "fromStateId": "s1", "toStateId": "s2", "fromState": {"name": "Todo"}, "toState": {"name": "Done"},
        "fromAssigneeId": "u1", "toAssigneeId": null, "fromAssignee": {"name": "Bo"}, "toAssignee": null,
        "fromPriority": 0, "toPriority": 1.0}])");
    REQUIRE(changes.size() == 3);
    CHECK(changes[0].issueKey == "ENG-1");
    CHECK(changes[0].fieldId == "status");
    CHECK(changes[0].fromValue == "Todo");
    CHECK(changes[0].toValue == "Done");
    CHECK(changes[0].author == "ada");
    CHECK(changes[0].changedAt == "2026-01-02T03:05:00.000Z"); // the entry's last edit
    CHECK(changes[1].fieldId == "assignee");
    CHECK(changes[1].fromValue == "Bo");
    CHECK(changes[1].toValue.empty());
    CHECK(changes[2].fromValue == "No priority");
    CHECK(changes[2].toValue == "Urgent");
}

TEST_CASE("Linear history: every other field") {
    const std::vector<TrackerFieldChange> changes = ChangesOf(R"([{
        "createdAt": "2026-01-02T03:00:00.000Z", "botActor": {"name": "Importer"},
        "toProjectId": "p", "toProject": {"name": "Apollo"},
        "fromCycleId": "c", "fromCycle": {"number": 7, "name": null},
        "toParentId": "i", "toParent": {"identifier": "ENG-9"},
        "fromTeamId": "a", "toTeamId": "b", "fromTeam": {"key": "OPS"}, "toTeam": {"key": "ENG"},
        "fromEstimate": 3.0, "toEstimate": 0.5, "toDueDate": "2026-02-01",
        "fromTitle": "Old", "toTitle": "New",
        "addedLabels": [{"name": "ui"}], "removedLabels": [{"name": "bug"}],
        "archived": true, "trashed": false}])");
    std::vector<std::string> seen;
    for (const TrackerFieldChange& change : changes) {
        CHECK(change.author == "Importer");
        CHECK(change.changedAt == "2026-01-02T03:00:00.000Z");
        seen.push_back(change.fieldId + ":" + change.fromValue + ">" + change.toValue);
    }
    CHECK(seen == std::vector<std::string>{"project:>Apollo", "cycle:Cycle 7>", "parent:>ENG-9", "team:OPS>ENG",
                                           "estimate:3>0.5", "dueDate:>2026-02-01", "summary:Old>New",
                                           "labels:>+ui, -bug", "archived:>yes", "trashed:>no"});
}

TEST_CASE("Linear history: a person or status that is gone does not read as a cleared field") {
    const std::vector<TrackerFieldChange> changes =
        ChangesOf(R"([{"fromAssigneeId": "u1", "toAssigneeId": "u2", "fromAssignee": {"name": "Bo"}}])");
    REQUIRE(changes.size() == 1);
    CHECK(changes[0].toValue == "unavailable");
}

TEST_CASE("Linear history: a change between two records that are gone is still a change") {
    const std::vector<TrackerFieldChange> changes = ChangesOf(R"([{"fromStateId": "s1", "toStateId": "s2"}])");
    REQUIRE(changes.size() == 1);
    CHECK(changes[0].fieldId == "status");
}

TEST_CASE("Linear history: entries without a change, and anything malformed, give nothing") {
    CHECK(ChangesOf(R"([{"updatedDescription": true}, {}, null, 7, "x"])").empty());
    CHECK(ChangesOf(R"([{"fromStateId": 1, "toState": [], "toPriority": "1", "toEstimate": {}, "addedLabels": "ui",
                         "removedLabels": [null, {}], "archived": "yes", "toTitle": 5}])")
              .empty());
    CHECK(ChangesOf("{}").empty());
    CHECK(FieldChangesFromLinearIssue(nlohmann::json()).empty());
    nlohmann::json noKey = nlohmann::json::object();
    noKey["history"]["nodes"][0]["toTitle"] = "New";
    CHECK(FieldChangesFromLinearIssue(noKey).empty());
}

TEST_CASE("Linear history: the reason names the field the view's query filters by") {
    const std::vector<TrackerFieldChange> changes = ChangesOf(R"([{
        "createdAt": "2026-01-02T03:00:00.000Z", "actor": {"name": "Ada"}, "fromTitle": "Old", "toTitle": "New",
        "fromStateId": "s1", "toStateId": "s2", "fromState": {"name": "Todo"}, "toState": {"name": "Done"}}])");
    const smatchet::LeftViewReason reason = smatchet::BuildLeftViewReason(changes, "status = \"Todo\"", {});
    CHECK(reason.text == "Status: Todo -> Done");
    CHECK(reason.author == "Ada");
}

TEST_CASE("Linear history: an oversized answer is cut") {
    nlohmann::json issue = nlohmann::json::object();
    issue["identifier"] = "ENG-1";
    nlohmann::json entry = nlohmann::json::object();
    entry["createdAt"] = std::string(5000, '1');
    entry["actor"]["name"] = std::string(5000, 'a');
    entry["fromTitle"] = std::string(5000, 'f');
    entry["toTitle"] = std::string(5000, 't');
    for (int i = 0; i < 60; ++i) {
        issue["history"]["nodes"].push_back(entry);
    }
    const std::vector<TrackerFieldChange> changes = FieldChangesFromLinearIssue(issue);
    REQUIRE(changes.size() == smatchet::linear::kMaxLinearHistoryEntries);
    CHECK(changes[0].changedAt.size() < 1100);
    CHECK(changes[0].author.size() < 1100);
    CHECK(changes[0].fromValue.size() < 1100);
    CHECK(changes[0].toValue.size() < 1100);

    issue["identifier"] = std::string(5000, 'E');
    CHECK(FieldChangesFromLinearIssue(issue)[0].issueKey.size() < 1100);
}

TEST_CASE("Linear history: what one person did") {
    nlohmann::json issue = nlohmann::json::object();
    issue["identifier"] = "ENG-1";
    issue["history"]["nodes"] = nlohmann::json::parse(R"([
        {"actorId": "u1", "createdAt": "2026-01-05T00:00:00.000Z",
         "addedLabels": [{"name": "ui"}], "archived": true, "toDueDate": "2026-02-01"},
        {"actorId": "u2", "createdAt": "2026-01-05T00:00:00.000Z", "toTitle": "x"},
        {"actorId": null, "createdAt": "2026-01-05T00:00:00.000Z", "toTitle": "x"},
        null])");
    const auto activity = smatchet::linear::ActivityFromLinearIssue(issue, "u1", "", "");
    REQUIRE(activity.size() == 3);
    CHECK(activity[0].Details == "(none) -> 2026-02-01");
    CHECK(activity[1].Details == "+ui");
    CHECK(activity[2].Details == "yes");
    CHECK(activity[0].IssueUrl.empty());
    CHECK(smatchet::linear::ActivityFromLinearIssue(issue, "", "", "").empty());

    const auto addressOf = [&issue](const std::string& url) {
        issue["url"] = url;
        return smatchet::linear::ActivityFromLinearIssue(issue, "u1", "", "")[0].IssueUrl;
    };
    issue["title"] = std::string(5000, 't');
    CHECK(smatchet::linear::ActivityFromLinearIssue(issue, "u1", "", "")[0].Summary.size() < 1100);

    const std::string own = "https://linear.app/acme/issue/ENG-1/title";
    CHECK(addressOf(own) == own);
    CHECK(addressOf("https://evil.example/login").empty());
    CHECK(addressOf("https://linear.app.evil.example/").empty());
    CHECK(addressOf("http://linear.app/acme").empty());
    CHECK(addressOf(own + std::string(1000, 'x')).empty()); // never cut: that is another address
    CHECK(smatchet::linear::ActivityFromLinearIssue(nlohmann::json(), "u1", "", "").empty());

    while (issue["history"]["nodes"].size() < 40) {
        issue["history"]["nodes"].push_back(issue["history"]["nodes"][0]);
    }
    CHECK(smatchet::linear::ActivityFromLinearIssue(issue, "u1", "", "").size() == 3 * 22); // 25 entries are read
}
