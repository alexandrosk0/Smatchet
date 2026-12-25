// UiTestOutcomeFormat doctests -- the pure, engine-free formatter behind the
// bucket-E ui_test.run --spawn child-log diagnostic dump. The ImGui-dependent
// extraction lives in UiTestScenario.cpp; this rig exercises only the pure text
// shaping (Source/Core/include/Commands/Scenarios/UiTestOutcomeFormat.h).

#include "Commands/Scenarios/UiTestOutcomeFormat.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet::cmd::ClassifyUiTestSkip;
using smatchet::cmd::FormatUiTestOutcome;
using smatchet::cmd::IsHollowUiTestRun;
using smatchet::cmd::UiTestOutcomeRow;
using smatchet::cmd::UiTestSkip;
using smatchet::cmd::UiTestSkipCounts;

namespace {
bool Contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}
} // namespace

TEST_CASE("FormatUiTestOutcome -- all-pass run (tested==passed, no failures)") {
    const std::string out = FormatUiTestOutcome(2, 2, "Views", true, {});
    CHECK(Contains(out, "[ui_test] run complete: filter='Views' tested=2 passed=2 failed=0"));
    CHECK(Contains(out, "[ui_test] Tests Result: OK (2/2 passed)"));
    // No KO lines and no defensive "failure reported by counts" note on a clean run.
    CHECK_FALSE(Contains(out, "[ui_test] KO:"));
    CHECK_FALSE(Contains(out, "no Error-status test found"));
}

TEST_CASE("FormatUiTestOutcome -- a single failure emits KO line + log excerpt + Errors result") {
    std::vector<UiTestOutcomeRow> failures;
    UiTestOutcomeRow row;
    row.category = "Views";
    row.name = "Foo";
    row.errorLog = "assert failed: item not found at SomeWindow/btn";
    failures.push_back(row);

    const std::string out = FormatUiTestOutcome(1, 0, "Views", true, failures);
    CHECK(Contains(out, "[ui_test] run complete: filter='Views' tested=1 passed=0 failed=1"));
    CHECK(Contains(out, "[ui_test] KO: Views/Foo"));
    CHECK(Contains(out, "assert failed: item not found at SomeWindow/btn"));
    CHECK(Contains(out, "[ui_test] Tests Result: Errors (0/1 passed)"));
}

TEST_CASE("FormatUiTestOutcome -- empty filter renders as (all)") {
    const std::string out = FormatUiTestOutcome(0, 0, "", true, {});
    CHECK(Contains(out, "filter='(all)'"));
}

TEST_CASE("FormatUiTestOutcome -- not-queued run carries the no-tests-queued suffix") {
    const std::string out = FormatUiTestOutcome(0, 0, "Bar", false, {});
    CHECK(Contains(out, "filter='Bar' tested=0 passed=0 failed=0 (no tests queued/registered)"));
    CHECK(Contains(out, "[ui_test] Tests Result: OK (0/0 passed)"));
}

TEST_CASE("FormatUiTestOutcome -- counts say failure but no rows -> defensive note") {
    // tested>passed with empty failures: surface the inconsistency rather than
    // emit a silent log (mirrors the engine-walk branch in the scenario).
    const std::string out = FormatUiTestOutcome(3, 1, "X", true, {});
    CHECK(Contains(out, "failed=2"));
    CHECK(Contains(out, "[ui_test] failure reported by counts but no Error-status test found"));
    CHECK(Contains(out, "[ui_test] Tests Result: Errors (1/3 passed)"));
}

TEST_CASE("ClassifyUiTestSkip -- a SKIP line is a skip, by reason") {
    CHECK(ClassifyUiTestSkip(nullptr) == UiTestSkip::None);
    CHECK(ClassifyUiTestSkip("") == UiTestSkip::None);
    CHECK(ClassifyUiTestSkip("[00012] -- clicked Save\n") == UiTestSkip::None);
    CHECK(ClassifyUiTestSkip("[00012] -- SKIP: SMATCHET_TEST_JIRA_BACKEND_FIXTURE not set\n") == UiTestSkip::Unmet);
    CHECK(ClassifyUiTestSkip("[00012] -- SKIP: render/timing-dependent under headless software GL (see "
                             "ui_test_skip.h)\n") == UiTestSkip::SoftwareGl);
    // The carve-out text on a later line does not excuse an earlier unmet skip.
    CHECK(ClassifyUiTestSkip("[1] SKIP: app not booted\n[2] note: headless software GL\n") == UiTestSkip::Unmet);
}

TEST_CASE("IsHollowUiTestRun -- only a run whose every pass was a skip is hollow") {
    UiTestSkipCounts skips;
    CHECK_FALSE(IsHollowUiTestRun(0, 0, skips));
    CHECK_FALSE(IsHollowUiTestRun(3, 3, skips));

    skips.Add(UiTestSkip::Unmet);
    skips.Add(UiTestSkip::None);
    CHECK(skips.Total() == 1);
    CHECK_FALSE(IsHollowUiTestRun(2, 2, skips)); // one case ran
    CHECK(IsHollowUiTestRun(1, 1, skips));
    CHECK_FALSE(IsHollowUiTestRun(2, 1, skips)); // already red

    skips.Add(UiTestSkip::SoftwareGl);
    CHECK(IsHollowUiTestRun(2, 2, skips)); // mixed, but nothing ran

    UiTestSkipCounts carveOut;
    carveOut.Add(UiTestSkip::SoftwareGl);
    CHECK_FALSE(IsHollowUiTestRun(1, 1, carveOut)); // expected under software GL
}

TEST_CASE("FormatUiTestOutcome -- skipped cases are named next to the pass count") {
    CHECK(Contains(FormatUiTestOutcome(5, 5, "X", true, {}, 2), "[ui_test] skipped: 2 of 5 (counted as passed)"));
    // A run failed for being hollow does not call its skips passed.
    CHECK(Contains(FormatUiTestOutcome(2, 0, "X", true, {}, 2), "[ui_test] skipped: 2 of 2\n"));
    CHECK_FALSE(Contains(FormatUiTestOutcome(5, 5, "X", true, {}, 0), "skipped"));
}
