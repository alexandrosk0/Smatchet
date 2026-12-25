#ifndef SMATCHET_COMMANDS_SCENARIOS_UITESTOUTCOMEFORMAT_H
#define SMATCHET_COMMANDS_SCENARIOS_UITESTOUTCOMEFORMAT_H

// UiTestOutcomeFormat — PURE, engine-free formatter for the bucket-E ui_test.run
// outcome text the scenario emits to the --spawn child stdout (captured by the
// spawn-log) for diagnosability. This header is deliberately ImGui-FREE: it names no ImGui types (no
// imgui.h / imgui_te_engine.h pollution), so it is trivially linkable from the
// doctest rig (tests/Core/UiTestOutcomeFormat.test.cpp). The ImGui-dependent
// EXTRACTION (walking ImGuiTestEngine_GetTestList / Output.Status /
// ExtractLinesForVerboseLevels) stays in UiTestScenario.cpp, which builds a
// vector<UiTestOutcomeRow> and calls FormatUiTestOutcome(...) to produce the
// emitted string with a single CLI-stdout write.

#include <string>
#include <vector>

namespace smatchet {
namespace cmd {

// One failing ui_test, already extracted from the engine into POD form.
struct UiTestOutcomeRow {
    std::string category;
    std::string name;
    std::string errorLog;
};

// How a case that ended without a failure got there. A bucket-E case that cannot run logs
// "SKIP: <reason>" and returns; the engine counts that as passed.
enum class UiTestSkip {
    None,       // no SKIP line: the case ran
    SoftwareGl, // the headless software-GL carve-out (tests/ui/ui_test_skip.h): expected in CI
    Unmet       // any other reason: a fixture, variable or capability the run did not provide
};

// Classify one case from its log text (nullptr reads as empty).
UiTestSkip ClassifyUiTestSkip(const char* logText);

struct UiTestSkipCounts {
    int softwareGl = 0;
    int unmet = 0;

    void Add(UiTestSkip skip);
    int Total() const { return softwareGl + unmet; }
};

// True when every passed case skipped and at least one skip was not the software-GL carve-out:
// the run is green without having touched the product.
bool IsHollowUiTestRun(int tested, int passed, const UiTestSkipCounts& skips);

// Build the multi-line outcome text emitted to the spawn-redirected child stdout:
//   [ui_test] run complete: filter='<filter>' tested=<n> passed=<n> failed=<n>[ (no tests queued/registered)]
//   [ui_test] KO: <cat>/<name>            (one per failure)
//   <errorLog excerpt>                    (when non-empty, per failure)
//   [ui_test] failure reported by counts but no Error-status test found
//                                          (defensive: tested>passed but no rows)
//   [ui_test] skipped: <n> of <tested> (counted as passed)   (when skipped > 0; no note on a hollow run)
//   [ui_test] Tests Result: OK|Errors (<passed>/<tested> passed)
// `filter` empty -> rendered as '(all)'. `queued` false -> the run-complete line
// gets the " (no tests queued/registered)" suffix. The trailing newline is
// included so the caller emits the whole block with one write.
std::string FormatUiTestOutcome(int tested, int passed, const std::string& filter, bool queued,
                                const std::vector<UiTestOutcomeRow>& failures, int skipped = 0);

} // namespace cmd
} // namespace smatchet

#endif // SMATCHET_COMMANDS_SCENARIOS_UITESTOUTCOMEFORMAT_H
