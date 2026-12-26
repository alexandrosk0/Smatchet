#ifndef SMATCHET_TESTS_CONTRACT_SNAPSHOT_DOCTEST_H
#define SMATCHET_TESTS_CONTRACT_SNAPSHOT_DOCTEST_H

// The doctest side of ContractSnapshot.h: turns an Outcome into a check. Kept apart so the helper itself stays
// free of the test framework.

#include <doctest/doctest.h>

#include "ContractSnapshot.h"

#include <string>

#ifndef SMATCHET_TESTS_REPO_ROOT
#error "contract snapshot tests need SMATCHET_TESTS_REPO_ROOT (set by the test target in CMake)"
#endif

namespace smatchet_tests {
namespace contract {

/// Compares `actual` with the checked-in snapshot and fails the running test case on any difference. A rewrite
/// asked for through the update switch is reported as a message, so the run shows which files it touched.
inline void CheckAgainstCheckedInSnapshot(const Surface& surface, const Entries& actual) {
    const Outcome outcome = CheckSnapshot(std::string(SMATCHET_TESTS_REPO_ROOT), surface, actual);
    if (!outcome.Ok) {
        FAIL_CHECK(outcome.Message);
    } else if (outcome.Updated) {
        MESSAGE(outcome.Message);
    }
}

} // namespace contract
} // namespace smatchet_tests

#endif // SMATCHET_TESTS_CONTRACT_SNAPSHOT_DOCTEST_H
