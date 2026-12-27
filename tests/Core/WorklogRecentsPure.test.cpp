#include <doctest/doctest.h>

#include "Ui/WorklogRecentsPure.h"

#include <string>

using smatchet::worklog::DescriptionWithRecent;
using smatchet::worklog::RecentChipText;

TEST_CASE("RecentChipText: one line, cut with an ellipsis") {
    CHECK(RecentChipText("Fixed the build", 40) == "Fixed the build");
    CHECK(RecentChipText("Fixed\r\n\tthe  build", 40) == "Fixed the build");
    CHECK(RecentChipText(std::string(100, 'a'), 40) == std::string(40, 'a') + "...");
}

TEST_CASE("DescriptionWithRecent: a pick never loses typed text") {
    CHECK(DescriptionWithRecent("", "Review") == "Review");
    CHECK(DescriptionWithRecent(" \n", "Review") == "Review");
    CHECK(DescriptionWithRecent("Wrote tests", "Review") == "Wrote tests\nReview");
    CHECK(DescriptionWithRecent("Wrote tests\n", "Review") == "Wrote tests\nReview");
}
