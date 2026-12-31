// BulkImportStatusPure — the Bulk Import Status column rules (pure). Quality Pillar 6: a row the tracker
// could not be reached for is saved to the offline queue ("queued offline #<id>"); such a row is done and
// must never be sent again by a re-run, or the issue would be created twice.

#include "Ui/BulkImportStatusPure.h"

#include <doctest/doctest.h>

#include <string>

using namespace smatchet::ui::bulkimport;

TEST_CASE("BulkImportStatusPure: waiting rows are not terminal; every outcome is") {
    CHECK_FALSE(IsStatusTerminal(""));
    CHECK_FALSE(IsStatusTerminal(kQueuedStatus));
    CHECK_FALSE(IsStatusTerminal(kWaitingForCacheStatus));
    CHECK_FALSE(IsStatusTerminal(kSubmittingStatus));
    CHECK(IsStatusTerminal("ok PROJ-1"));
    CHECK(IsStatusTerminal("skipped (no changes)"));
    CHECK(IsStatusTerminal(QueuedOfflineStatus(12)));
    CHECK(IsStatusTerminal("Network/unreachable: timed out — retry when Jira is reachable."));
    CHECK(IsStatusTerminal("stopped"));
}

TEST_CASE("BulkImportStatusPure: a re-run resends only failed, stopped and never-run rows") {
    CHECK(QueuedOfflineStatus(12) == "queued offline #12");
    CHECK(QueuedOfflineStatus(12, "It waits.") == "queued offline #12. It waits.");
    CHECK(IsStatusHandedOff(QueuedOfflineStatus(12, "It waits.")));
    CHECK(IsStatusHandedOff("ok PROJ-1"));
    CHECK(IsStatusHandedOff("ok PROJ-1 (1 attachment(s) not uploaded: a.png: HTTP 413)"));
    CHECK(IsStatusHandedOff("skipped (no changes)"));
    CHECK(IsStatusHandedOff(QueuedOfflineStatus(12)));
    CHECK_FALSE(IsStatusHandedOff(kQueuedStatus)); // waiting to be sent, not the offline queue
    CHECK_FALSE(IsStatusHandedOff("stopped"));
    CHECK_FALSE(IsStatusHandedOff("parse error: missing summary"));
    CHECK_FALSE(IsStatusHandedOff("Network/unreachable: timed out — retry when Jira is reachable."));
    CHECK_FALSE(IsStatusHandedOff(""));
}

TEST_CASE("BulkImportStatusPure: a done row names the field its issue is without") {
    IssueCreateResult result;
    result.Ok = true;
    result.IssueKey = "PROJ-1";
    CHECK(DoneStatus(result) == "ok PROJ-1");

    FieldStepFailure status;
    status.FieldName = "Status";
    status.ShownValue = "Done";
    status.Error = TrackerErrorInvalidRequest("no such transition");
    result.FieldFailures.push_back(status);
    CHECK(DoneStatus(result) == "ok PROJ-1 (1 field(s) not set: Status (Done): no such transition)");
    CHECK(IsStatusHandedOff(DoneStatus(result)));
}

TEST_CASE("BulkImportStatusPure: reparse preserves offline handoffs and retries changed drafts") {
    const std::vector<std::string> previousDrafts = {"draft A", "draft B", "draft C"};
    const std::vector<std::string> previousStatuses = {QueuedOfflineStatus(12), "ok PROJ-1", "network failure"};
    SetAsideHandoffs setAside;
    const auto statuses = PreserveHandedOffStatuses(previousDrafts, previousStatuses, {},
                                                    {"draft C", "draft B", "draft A", "changed draft A"}, setAside);
    CHECK(setAside.empty());
    REQUIRE(statuses.size() == 4);
    CHECK(statuses[0].empty());
    CHECK(statuses[1] == "ok PROJ-1");
    CHECK(statuses[2] == QueuedOfflineStatus(12));
    CHECK(IsStatusHandedOff(statuses[2])); // the next Run must skip this create
    CHECK(statuses[3].empty());
}

TEST_CASE("BulkImportStatusPure: a create with an unknown outcome is never resent by a re-run") {
    const std::string unknown = UnknownOutcomeStatus("Operation timed out");
    CHECK(IsStatusTerminal(unknown));
    CHECK(IsStatusHandedOff(unknown));
    // Kept across an unchanged reparse; an edited row is a new draft and is sent normally.
    SetAsideHandoffs setAside;
    const auto statuses =
        PreserveHandedOffStatuses({"draft A"}, {unknown}, {}, {"draft A", "draft A edited"}, setAside);
    REQUIRE(statuses.size() == 2);
    CHECK(statuses[0] == unknown);
    CHECK(statuses[1].empty());
}

TEST_CASE("BulkImportStatusPure: reparse consumes each completed identical draft only once") {
    SetAsideHandoffs setAside;
    const auto statuses = PreserveHandedOffStatuses({"same", "same"}, {QueuedOfflineStatus(12), "failed"}, {},
                                                    {"same", "same", "same"}, setAside);
    REQUIRE(statuses.size() == 3);
    CHECK(statuses[0] == QueuedOfflineStatus(12));
    CHECK(statuses[1].empty());
    CHECK(statuses[2].empty());
}

TEST_CASE("BulkImportStatusPure: a created row stays created after a parse that did not show it") {
    SetAsideHandoffs setAside;
    const std::vector<std::string> text = {"draft A", "draft A", "draft B"};
    // The wrong format gives no rows; another text gives other rows.
    CHECK(PreserveHandedOffStatuses(text, {"ok PROJ-1", "ok PROJ-2", "stopped"}, {}, {}, setAside).empty());
    const auto other = PreserveHandedOffStatuses({}, {}, {}, {"draft C"}, setAside);
    CHECK(other == std::vector<std::string>{""});
    // The first text again: both created rows keep their keys, the stopped one can run, an extra copy is new.
    const auto back =
        PreserveHandedOffStatuses({"draft C"}, other, {}, {"draft A", "draft A", "draft B", "draft A"}, setAside);
    CHECK(back == std::vector<std::string>{"ok PROJ-1", "ok PROJ-2", "", ""});
    CHECK(setAside.empty());
}

TEST_CASE("BulkImportStatusPure: an update is sent again when its text comes back after another one") {
    SetAsideHandoffs setAside;
    // The same text again: the update stays done.
    const auto same = PreserveHandedOffStatuses({"set 1"}, {"ok PROJ-1"}, {"set 1"}, {"set 1"}, setAside);
    CHECK(same == std::vector<std::string>{"ok PROJ-1"});
    // Another value for the same issue, then the first text to put the old value back: it must be sent.
    CHECK(PreserveHandedOffStatuses({"set 1"}, same, {"set 1"}, {"set 2"}, setAside) == std::vector<std::string>{""});
    CHECK(PreserveHandedOffStatuses({"set 2"}, {"ok PROJ-1"}, {"set 2"}, {"set 1"}, setAside) ==
          std::vector<std::string>{""});
    CHECK(setAside.empty());
}
