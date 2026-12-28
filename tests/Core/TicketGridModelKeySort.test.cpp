#include <doctest/doctest.h>

#include "StringUtil.h"

// CompareFieldValuesForSort dispatches "key"/"issuekey" to
// CompareIssueKeyNatural (inline in StringUtil.h). We test the comparator
// directly — linking TicketGridModel.cpp would pull heavy transitive deps.

TEST_CASE("CompareIssueKeyNatural — natural order for issue keys") {
    SUBCASE("same project, numeric order") {
        CHECK(CompareIssueKeyNatural("PROJ-2", "PROJ-10"));
        CHECK_FALSE(CompareIssueKeyNatural("PROJ-10", "PROJ-2"));
        CHECK_FALSE(CompareIssueKeyNatural("PROJ-10", "PROJ-10"));
    }

    SUBCASE("three-digit vs two-digit") {
        CHECK(CompareIssueKeyNatural("PROJ-10", "PROJ-100"));
        CHECK_FALSE(CompareIssueKeyNatural("PROJ-100", "PROJ-10"));
    }

    SUBCASE("different projects sort by project prefix") {
        CHECK(CompareIssueKeyNatural("AAA-1", "BBB-1"));
        CHECK_FALSE(CompareIssueKeyNatural("BBB-1", "AAA-1"));
    }

    SUBCASE("GitHub ids sort by issue number (#3161)") {
        CHECK(CompareIssueKeyNatural("my-org/my-repo#2", "my-org/my-repo#9"));
        CHECK(CompareIssueKeyNatural("my-org/my-repo#9", "my-org/my-repo#10"));
        CHECK_FALSE(CompareIssueKeyNatural("my-org/my-repo#10", "my-org/my-repo#9"));
        CHECK(CompareIssueKeyNatural("#2", "#10"));
        CHECK(CompareIssueKeyNatural("o/a#10", "o/b#2"));
        CHECK(CompareIssueKeyNatural("o/r#", "o/r#x")); // no number: plain text order
    }

    SUBCASE("same project same number") { CHECK_FALSE(CompareIssueKeyNatural("PROJ-42", "PROJ-42")); }
}
