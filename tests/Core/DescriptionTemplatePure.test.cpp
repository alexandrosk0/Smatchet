// Bucket-A doctest for description templates (Ui/DescriptionTemplatePure.h): which templates a project is offered and
// the replace-or-append rule. Plan: input-ux-w3-description-templates, slice S3.

#include <doctest/doctest.h>

#include "Ui/DescriptionTemplatePure.h"

#include <string>
#include <vector>

namespace {
struct Tpl {
    std::string Title;
    std::string ProjectKey;
};
namespace dt = smatchet::ui::description_template;
} // namespace

TEST_CASE("TemplatesForProject: unscoped templates everywhere, scoped ones first and only for their project") {
    const std::vector<Tpl> all = {{"Any A", ""}, {"Web bug", "WEB"}, {"Any B", ""}, {"Api task", "API"}};
    SUBCASE("matching project: its scoped template first, then the unscoped ones in order") {
        const auto got = dt::TemplatesForProject(all, "web");
        REQUIRE(got.size() == 3);
        CHECK(got[0] == 1);
        CHECK(got[1] == 0);
        CHECK(got[2] == 2);
    }
    SUBCASE("other project: unscoped only") {
        const auto got = dt::TemplatesForProject(all, "OPS");
        REQUIRE(got.size() == 2);
        CHECK(got[0] == 0);
        CHECK(got[1] == 2);
    }
    SUBCASE("no project picked yet: unscoped only") { CHECK(dt::TemplatesForProject(all, "").size() == 2); }
    SUBCASE("empty list") { CHECK(dt::TemplatesForProject(std::vector<Tpl>{}, "WEB").empty()); }
}

TEST_CASE("ApplyTemplate: replace on empty, replace an unedited template, append otherwise, refuse what won't fit") {
    std::string out = "untouched";
    SUBCASE("empty box -> replaced") {
        CHECK(dt::ApplyTemplate("", "", "## Goal", 64, out) == dt::ApplyOutcome::Replaced);
        CHECK(out == "## Goal");
    }
    SUBCASE("only blank lines in the box -> replaced, not appended after them") {
        CHECK(dt::ApplyTemplate("\n\n  \n", "", "## Goal", 64, out) == dt::ApplyOutcome::Replaced);
        CHECK(out == "## Goal");
    }
    SUBCASE("box still holds the last applied template -> replaced") {
        CHECK(dt::ApplyTemplate("## Goal", "## Goal", "## Steps", 64, out) == dt::ApplyOutcome::Replaced);
        CHECK(out == "## Steps");
    }
    SUBCASE("typed text -> appended after one blank line") {
        CHECK(dt::ApplyTemplate("my notes\n\n", "", "## Goal", 64, out) == dt::ApplyOutcome::Appended);
        CHECK(out == "my notes\n\n## Goal");
    }
    SUBCASE("an edited template counts as typed text") {
        CHECK(dt::ApplyTemplate("## Goal\nfix it", "## Goal", "## Steps", 64, out) == dt::ApplyOutcome::Appended);
        CHECK(out == "## Goal\nfix it\n\n## Steps");
    }
    SUBCASE("would not fit -> refused, nothing written") {
        CHECK(dt::ApplyTemplate("abc", "", "0123456789", 15, out) == dt::ApplyOutcome::TooLong);
        CHECK(out == "untouched");
        // Exactly fits: "abc\n\n0123456789" is 15 bytes + NUL.
        CHECK(dt::ApplyTemplate("abc", "", "0123456789", 16, out) == dt::ApplyOutcome::Appended);
    }
}
