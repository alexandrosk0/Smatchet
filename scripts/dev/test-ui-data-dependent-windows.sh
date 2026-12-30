#!/usr/bin/env bash
# test-ui-data-dependent-windows.sh — bucket-E driver for the data-dependent
# UI window render-smoke tests (plan #12, batches 1 + 2 — all 8 windows).
# Exercises: Views Dashboard, Bulk Export, Plan Doc Viewer, Performance Window,
# Annotate Analysis (batch 1) + Attachment Preview, New Issue Draft row, Offline
# Queue panel (batch 2) — 8 tests in the DataDependentWindowsSmoke category.
#
# The New Issue Draft row test is FIXTURE-COUPLED (the grid table short-circuits
# without loaded tickets), so this driver injects the deterministic Jira fixture
# via SMATCHET_TEST_JIRA_BACKEND_FIXTURE when present — mirroring
# test-ui-funcsize-grid-render.sh. If the fixture file is absent the draft-row
# test SKIPS gracefully (logged, not failed); the other 7 still run.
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
TEST_PORT="${SMATCHET_TEST_PORT:-58735}"
# Filter: substring-match against "DataDependentWindowsSmoke" — picks up all
# 8 tests registered in data_dependent_windows_smoke.test.cpp.
# imgui_te_engine filter language: substring (not glob); comma-separated OR.
FILTER="${UI_TEST_FILTER:-DataDependentWindowsSmoke}"
FIXTURE_DIR="${SMATCHET_FIXTURE_DIR:-tests/fixtures/jira_backend}"
FIXTURE="${SMATCHET_TEST_JIRA_BACKEND_FIXTURE:-$FIXTURE_DIR/basic-grid.json}"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found." >&2
    echo "Build: cmake --preset ninja-test-msvc -DFETCHCONTENT_BASE_DIR=C:/Development/Smatchet/.fetchcontent-src" >&2
    echo "       cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi

ui_test_require_fresh_exe "$EXE" || exit 2

# Isolated user-data dir so this run never writes to the developer's real profile
# (the Offline Queue test enqueues + deletes a synthetic SQLite create row).
ui_test_isolate_home

# A live local cache, so the Offline Queue test draws the panel with a row in it; without one it skips.
export SMATCHET_UITEST_WITH_LOCAL_CACHE=1

echo "[test-ui-data-dependent-windows] launching ephemeral Smatchet (port $TEST_PORT)..."
# ui_test_capture (lib/ui-test-driver.sh): output goes to a FILE under `timeout -k5`, so a --spawn
# child that outlives the CLI cannot hold a `$(...)` pipe open forever (infra
# 2026-12-11-bucket-e-timeout-520-does-not-bound-spawn-child). A killed run prints no envelope and
# fails below like any other. Override the bound via UI_TEST_TIMEOUT.
# Wall-clock budget of the --spawn run. Without --timeout the CLI derives 40 s from the frame count, which this
# group outgrows under llvmpipe on CI. The outer bound adds 180 s for the spawn's ready / dispatch / quit steps.
SPAWN_TIMEOUT_MS="${UI_TEST_SPAWN_TIMEOUT_MS:-240000}"
RUN_TIMEOUT="${UI_TEST_TIMEOUT:-$((SPAWN_TIMEOUT_MS / 1000 + 180))}"
if [ -f "$FIXTURE" ]; then
    echo "  fixture: $FIXTURE (New Issue Draft row test enabled)"
    SMATCHET_TEST_JIRA_BACKEND_FIXTURE="$FIXTURE" ui_test_capture "$RUN_TIMEOUT" \
        "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes --timeout="$SPAWN_TIMEOUT_MS" \
        --mcp-port="$TEST_PORT"
else
    echo "  fixture: NONE at $FIXTURE — New Issue Draft row test will SKIP"
    ui_test_capture "$RUN_TIMEOUT" "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes --timeout="$SPAWN_TIMEOUT_MS" \
        --mcp-port="$TEST_PORT"
fi
RAW_OUTPUT="$UI_TEST_OUTPUT"

echo "$RAW_OUTPUT" | tail -40

JSON_LINE="$(echo "$RAW_OUTPUT" | grep -oE '\{.*\}' | tail -1 || true)"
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
