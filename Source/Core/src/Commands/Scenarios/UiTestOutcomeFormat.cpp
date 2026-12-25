// UiTestOutcomeFormat — pure, engine-free implementation of the bucket-E
// ui_test.run outcome text. See header for rationale (ImGui-free => testable +
// no header pollution). The ImGui-dependent extraction lives in
// UiTestScenario.cpp; this TU only formats already-extracted POD rows.

#include "Commands/Scenarios/UiTestOutcomeFormat.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace smatchet {
namespace cmd {

UiTestSkip ClassifyUiTestSkip(const char* logText) {
    const char* skip = (logText != nullptr) ? std::strstr(logText, "SKIP: ") : nullptr;
    if (skip == nullptr) {
        return UiTestSkip::None;
    }
    // Only the reason on the SKIP line itself counts, not text later in the log.
    const char* const end = std::strchr(skip, '\n');
    const char* const reason = std::strstr(skip, "headless software GL");
    return (reason != nullptr && (end == nullptr || reason < end)) ? UiTestSkip::SoftwareGl : UiTestSkip::Unmet;
}

void UiTestSkipCounts::Add(UiTestSkip skip) {
    if (skip == UiTestSkip::SoftwareGl) {
        ++softwareGl;
    } else if (skip == UiTestSkip::Unmet) {
        ++unmet;
    }
}

bool IsHollowUiTestRun(int tested, int passed, const UiTestSkipCounts& skips) {
    return tested > 0 && passed == tested && skips.unmet > 0 && skips.Total() >= passed;
}

std::string FormatUiTestOutcome(int tested, int passed, const std::string& filter, bool queued,
                                const std::vector<UiTestOutcomeRow>& failures, int skipped) {
    std::string out;
    out.reserve(256);

    char line[512];
    const char* filterText = filter.empty() ? "(all)" : filter.c_str();
    const int failed = (std::max)(0, tested - passed);

    std::snprintf(line, sizeof(line), "[ui_test] run complete: filter='%s' tested=%d passed=%d failed=%d%s\n",
                  filterText, tested, passed, failed, queued ? "" : " (no tests queued/registered)");
    out += line;

    for (const UiTestOutcomeRow& row : failures) {
        std::snprintf(line, sizeof(line), "[ui_test] KO: %s/%s\n", row.category.c_str(), row.name.c_str());
        out += line;
        if (!row.errorLog.empty()) {
            out += row.errorLog;
            out += '\n';
        }
    }

    if (failures.empty() && tested > passed) {
        // Defensive: counts say a failure happened but no Error-status test row
        // was extracted (e.g. queued-but-undrained). Surface it rather than
        // leave the log silent. Mirrors the engine-walk branch in the scenario.
        out += "[ui_test] failure reported by counts but no Error-status test found\n";
    }

    if (skipped > 0) {
        std::snprintf(line, sizeof(line), "[ui_test] skipped: %d of %d%s\n", skipped, tested,
                      skipped <= passed ? " (counted as passed)" : "");
        out += line;
    }

    std::snprintf(line, sizeof(line), "[ui_test] Tests Result: %s (%d/%d passed)\n",
                  (tested == passed) ? "OK" : "Errors", passed, tested);
    out += line;

    return out;
}

} // namespace cmd
} // namespace smatchet
