#!/usr/bin/env bash
# test-ui-tracker-first-run-setup.sh — bucket-E driver for the Preferences
# Tracker tab's first-run setup surface (docs/plans/
# dev-onboarding-first-run-quickstart.md, slice 2). Invokes `ui_test.run`
# against an ephemeral spawn, parses the JSON envelope, and reports
# Passed / Failed.
#
# Covers tests/ui/tracker_first_run_setup.test.cpp:
#   - ExplainerBranchesRenderInBothStates — ticks the real Tracker tab body in
#     both TrackerSetupPure::NeedsSetup branches so an ImGui style-stack
#     imbalance in DrawTrackerFirstRunExplainer trips the in-frame IM_ASSERT.
#   - VerifiedPinClearsOnWindowClose — closing Preferences must drop the pinned
#     verified-credential fingerprint.
#   - TestConnectionClickKeepsDisabledStackBalanced — clicking the real "Test
#     connection" button must not unbalance the ImGui disabled stack (crash
#     regression: EndDisabled() re-read the in-flight flag the click had just set).
#
# Exit codes:
#   0 — every test passed
#   1 — at least one test failed
#   2 — binary missing OR build had SMATCHET_BUILD_UI_TESTS=OFF

set -euo pipefail

# Shared bucket-E preamble (exe staleness guard, throwaway profile, wedge-proof capture).
# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-ui-test-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"
TEST_PORT="${SMATCHET_TEST_PORT:-58815}"
# imgui_test_engine's filter is substring-match with optional ^ / $ / comma —
# NOT a glob. Two categories: "TrackerFirstRun" (the Preferences first-run
# surface) and "TextField" (the shared text field: tests/ui/text_field.test.cpp, and the
# Email row in the file above), so the default filter lists both.
FILTER="${UI_TEST_FILTER:-TrackerFirstRun,TextField}"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc" >&2
    exit 2
fi

ui_test_require_fresh_exe "$EXE" || exit 2

# Isolated, UNSEEDED user-data dir: these cases assert first-run (fresh-profile)
# defaults, so the developer's real profile must never leak in.
ui_test_isolate_home

echo "[test-ui-tracker-first-run-setup] launching ephemeral Smatchet (port $TEST_PORT)..."
ui_test_capture_or_fail "${UI_TEST_TIMEOUT:-240}" "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes \
    --mcp-port="$TEST_PORT" || exit 1
RAW_OUTPUT="$UI_TEST_OUTPUT"

echo "$RAW_OUTPUT" | tail -40

# Grab the ui_test.run envelope by its command marker (the JSON object is emitted on its own line),
# rather than greedily matching any '{...}' span which can straddle unrelated braces in the log.
JSON_LINE="$(echo "$RAW_OUTPUT" | grep -E '"command"[[:space:]]*:[[:space:]]*"ui_test\.run"' | tail -1 || true)"
if [ -z "$JSON_LINE" ]; then
    echo "FAIL: could not extract JSON envelope from ui_test.run output" >&2
    echo "Passed: 0  Failed: 1"
    exit 1
fi

PASSED="$(echo "$JSON_LINE" | "$PY" -c "import sys,json; d=json.load(sys.stdin); print(d.get('data',{}).get('passed','?'))" 2>/dev/null || echo "?")"
FAILED="$(echo "$JSON_LINE" | "$PY" -c "import sys,json; d=json.load(sys.stdin); print(d.get('data',{}).get('failed','?'))" 2>/dev/null || echo "?")"
LOG="$(echo "$JSON_LINE" | "$PY" -c "import sys,json; d=json.load(sys.stdin); print(d.get('data',{}).get('log','?'))" 2>/dev/null || echo "?")"

echo
echo "Result: passed=$PASSED failed=$FAILED log=$LOG"

if [ "$LOG" = "build had SMATCHET_BUILD_UI_TESTS=OFF" ]; then
    echo "FAIL: build had SMATCHET_BUILD_UI_TESTS=OFF — rebuild with ninja-ui-test-msvc." >&2
    echo "Passed: 0  Failed: 0"
    exit 2
fi

if [ "$PASSED" = "?" ] || [ "$FAILED" = "?" ]; then
    echo "Passed: 0  Failed: 1"
    exit 1
fi

# Both counts must be plain integers: a null / string / negative count would make the
# numeric compares below error out and fall through to exit 0 (fail-open).
ui_test_require_counts "$PASSED" "$FAILED" || exit 1

echo "Passed: $PASSED  Failed: $FAILED"
# Zero-run floor (fail-open shape Z): a run that produces ZERO results leaves
# PASSED=FAILED=0 and would exit green - a vanished/unparsed suite passing.
if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ]; then
    echo "$(basename "$0" .sh): FAIL - the test run produced ZERO results (vanished / unparsed)." >&2
    echo "Passed: 0  Failed: 1"
    exit 1
fi
if [ "$FAILED" != "0" ]; then
    exit 1
fi
exit 0
