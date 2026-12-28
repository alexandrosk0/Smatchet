// ui_test_skip.h — what a bucket-E test asks before it logs "SKIP: <reason>" and returns. CI fails when a test skips in
// every lane (scripts/ci/ui-test-coverage.py), so a skip is for a condition some other lane meets.
#pragma once

#if defined(SMATCHET_BUILD_UI_TESTS)

#include <cstdlib>

// True when the deterministic Jira fixture backend is configured for this run
// (SMATCHET_TEST_JIRA_BACKEND_FIXTURE). Tests that need its tickets skip-with-log without it.
inline bool SmatchetUiTestHasJiraFixture() {
    const char* v = std::getenv("SMATCHET_TEST_JIRA_BACKEND_FIXTURE");
    return v != nullptr && v[0] != '\0';
}

#endif // SMATCHET_BUILD_UI_TESTS
