#!/usr/bin/env bash
# test-ui-offline-first.sh — bucket-E driver for the Quality Pillar 6 (offline-first) UI tests.
# Thin wrapper over test-ui-jira-deterministic-backend.sh: same exe, isolated user data and JSON
# parsing, with the offline-first fixture and the OfflineFirst test group. Exit codes are the wrapped
# driver's (0 pass, 1 fail, 2 binary missing / UI tests not built).
# ui-test-home: opt-out — launches no exe itself; the jira driver runs the shared preamble and isolates the profile UNSEEDED (OfflineFirst asserts fresh-profile defaults).
set -euo pipefail
export UI_TEST_FILTER="${UI_TEST_FILTER:-OfflineFirst}"
export SMATCHET_TEST_JIRA_BACKEND_FIXTURE="${SMATCHET_OFFLINE_FIRST_FIXTURE:-tests/fixtures/jira_backend/offline-first.json}"
# The wrapped driver passes no --timeout, so --spawn would default to 40 s for a 600-frame run. The group's 45 tests
# need 38-41 s under software GL in CI (launch included), and run 51271302031 ran out of time on both attempts after
# the last test had passed. 120 s is ~3x that and stays inside the wrapped driver's 240 s outer bound.
export SMATCHET_SPAWN_TIMEOUT_MS="${SMATCHET_SPAWN_TIMEOUT_MS:-120000}"
DRIVER="$(dirname "$0")/test-ui-jira-deterministic-backend.sh"
if [ "$UI_TEST_FILTER" != "OfflineFirst" ] || [ -n "${SMATCHET_OFFLINE_FIRST_FIXTURE:-}" ]; then
    exec bash "$DRIVER"
fi
bash "$DRIVER"
# A pane with no issues draws its error state in place of the grid, which the fixture above never shows: the new-issue
# case runs once more on a tracker without issues.
export UI_TEST_FILTER="NewIssue_UnderTheErrorBannerIsQueued"
export SMATCHET_TEST_JIRA_BACKEND_FIXTURE="tests/fixtures/jira_backend/offline-first-empty.json"
exec bash "$DRIVER"
