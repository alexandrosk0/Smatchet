#include <doctest/doctest.h>

#include "Ui/DurationSuggestionsPure.h"

#include <string>
#include <vector>

using smatchet::durationlist::Matches;
using smatchet::durationlist::MoveHighlight;
using smatchet::durationlist::VisibleRows;

namespace {
const std::vector<std::string> kAll = {"15m", "1h", "1h 30m", "2h", "1d", "1h"};
using Rows = std::vector<std::string>;
} // namespace

TEST_CASE("Matches: the start of the suggestion, blanks and case ignored") {
    CHECK(Matches("1h 30m", "1h", ""));
    CHECK(Matches("1h 30m", "1H3", ""));
    CHECK(Matches("1h 30m", "", ""));
    CHECK_FALSE(Matches("1h 30m", "30", ""));
}

TEST_CASE("Matches: another spelling of the same time") {
    CHECK(Matches("1h 30m", "90m", "1h 30m"));
    CHECK_FALSE(Matches("2h", "90m", "1h 30m"));
}

TEST_CASE("VisibleRows: all rows once until something is typed, then the ones that fit") {
    CHECK(VisibleRows(kAll, "3h", "3h", /*filter=*/false) == Rows{"15m", "1h", "1h 30m", "2h", "1d"});
    CHECK(VisibleRows(kAll, "1", "1m", true) == Rows{"15m", "1h", "1h 30m", "1d"});
    CHECK(VisibleRows(kAll, "1h", "1h", true) == Rows{"1h", "1h 30m"});
    CHECK(VisibleRows(kAll, "7w", "7w", true).empty());
}

TEST_CASE("VisibleRows: a list that only repeats the field is empty") {
    CHECK(VisibleRows(kAll, "2h", "2h", true).empty());
    CHECK(VisibleRows(kAll, "120m", "2h", true) == Rows{"2h"}); // the other spelling is still worth offering
}

TEST_CASE("MoveHighlight: from the field into the list and back, stopping at the last row") {
    CHECK(MoveHighlight(-1, 3, 1) == 0);
    CHECK(MoveHighlight(0, 3, -1) == -1);
    CHECK(MoveHighlight(-1, 3, -1) == -1);
    CHECK(MoveHighlight(2, 3, 1) == 2);
}
