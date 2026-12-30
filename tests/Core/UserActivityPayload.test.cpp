#include <doctest/doctest.h>

#include "Ui/UserActivityPayload.h"

#include <string>
#include <vector>

using smatchet::ui::AdoptUserActivity;
using smatchet::ui::UserActivityPayload;

namespace {

UserActivityPayload Payload(const std::string& issueKey, const std::string& error, int gen) {
    UserActivityPayload p;
    if (!issueKey.empty()) {
        TrackerActivityEntry entry;
        entry.IssueKey = issueKey;
        p.Entries.push_back(entry);
    }
    p.Error = error;
    p.Gen = gen;
    return p;
}

} // namespace

TEST_CASE("User activity — a finished load replaces what the window shows") {
    UserActivityPayload shown = Payload("OLD-1", "", 3);
    CHECK(AdoptUserActivity(shown, Payload("NEW-1", "", 3), 3));
    REQUIRE(shown.Entries.size() == 1);
    CHECK(shown.Entries[0].IssueKey == "NEW-1");
    // No activity is an answer too.
    CHECK(AdoptUserActivity(shown, Payload("", "", 3), 3));
    CHECK(shown.Entries.empty());
}

TEST_CASE("User activity — a failed reload keeps the entries and shows the error") {
    UserActivityPayload shown = Payload("OLD-1", "", 3);
    CHECK(AdoptUserActivity(shown, Payload("", "no connection", 3), 3));
    REQUIRE(shown.Entries.size() == 1);
    CHECK(shown.Entries[0].IssueKey == "OLD-1");
    CHECK(shown.Error == "no connection");
}

TEST_CASE("User activity — a cancelled load and one for an earlier user change nothing") {
    UserActivityPayload shown = Payload("OLD-1", "", 3);
    UserActivityPayload cancelled = Payload("", "cancelled", 3);
    cancelled.Cancelled = true;
    CHECK_FALSE(AdoptUserActivity(shown, cancelled, 3));
    CHECK_FALSE(AdoptUserActivity(shown, Payload("NEW-1", "", 2), 3));
    REQUIRE(shown.Entries.size() == 1);
    CHECK(shown.Entries[0].IssueKey == "OLD-1");
    CHECK(shown.Error.empty());
}

TEST_CASE("User activity — the day filter keeps the days from the cutoff on, and entries without a day") {
    std::vector<TrackerActivityEntry> entries(4);
    entries[0].Timestamp = "2026-01-03T00:00:00Z";
    entries[1].Timestamp = "2026-01-02T00:00:00Z";
    entries[2].Timestamp = "2026-01-01T23:59:59Z";
    std::vector<int> shown = {7}; // of the last frame
    smatchet::ui::ActivityEntriesSince(entries, "2026-01-02", shown);
    CHECK(shown == std::vector<int>{0, 1, 3});
    smatchet::ui::ActivityEntriesSince({}, "2026-01-02", shown);
    CHECK(shown.empty());
}

TEST_CASE("User activity — a row is one line of bounded length, and knows when it leaves something out") {
    using smatchet::ui::ActivityRowCutsText;
    using smatchet::ui::ActivityRowText;
    CHECK(ActivityRowText("status  ", "Todo -> Done") == "status  Todo -> Done");
    CHECK_FALSE(ActivityRowCutsText("Todo -> Done"));
    CHECK(ActivityRowText("description: ", "a\r\nb\nc") == "description: a  b c");
    CHECK(ActivityRowCutsText("a\nb"));
    const std::string atLimit(smatchet::ui::kMaxActivityRowTextBytes, 'x');
    CHECK(ActivityRowText("", atLimit) == atLimit);
    CHECK_FALSE(ActivityRowCutsText(atLimit));
    CHECK(ActivityRowText("", atLimit + "y") == atLimit + "...");
    CHECK(ActivityRowCutsText(atLimit + "y"));
}
