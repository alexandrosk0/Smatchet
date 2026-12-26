#include <doctest/doctest.h>

#include "Ui/UserActivityPayload.h"

#include <string>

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
