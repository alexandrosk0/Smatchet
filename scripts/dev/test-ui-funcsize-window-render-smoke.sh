#!/usr/bin/env bash
# test-ui-funcsize-window-render-smoke.sh — Phase-0 pilot driver for the
# full-function-size-compliance program. Invokes the FuncSizeWindowRender
# bucket-E tests against an ephemeral spawn, parses the JSON envelope, and
# reports Passed / Failed.
#
# These tests boot the real app, open each target top-level window so its REAL
# draw function ticks every frame, and assert the window renders (Begin/End +
# PushID/PopID balanced — the ImGui Test Engine traps any imbalance) with an
# expected toolbar widget present. This is the structural coverage that lets
# the Phase-5 window-draw decompositions ship hands-off (no visual-validation
# user-pause). See tests/ui/funcsize_window_render_smoke.test.cpp.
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
TEST_PORT="${SMATCHET_TEST_PORT:-58765}"
# imgui_test_engine's filter is substring-match (NOT a glob). "FuncSize" is the
# common prefix of both Phase-0 test categories — "FuncSizeWindowRender" (the
# single-flag top-level windows: Log / Audit / Preferences / MCP Server / Bug
# Report) and "FuncSizePreferencesTabs" (the per-tab body cycle) — so a single
# substring run drives every Phase-0 green-class structural test.
# "LuaConsole" adds the script editor's suggestion popup cases, which live in the same test file.
FILTER="${UI_TEST_FILTER:-FuncSize,LuaConsole}"
# Wall-clock budget of the --spawn run. Without --timeout the CLI derives about 40 s from the frame count, and this suite
# comes close to that on a busy machine.
SPAWN_TIMEOUT_MS="${UI_TEST_SPAWN_TIMEOUT_MS:-120000}"
# Hard limit around the whole launch: the --timeout budget plus time to start and to quit.
RUN_TIMEOUT="${UI_TEST_TIMEOUT:-$((SPAWN_TIMEOUT_MS / 1000 + 180))}"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi

ui_test_require_fresh_exe "$EXE" || exit 2

# Throwaway seeded profile (scripts/dev/lib/ui-test-driver.sh): the run never
# reads or writes the developer's real config / imgui.ini, and no first-run
# banner or update modal sits over the widgets under test.
ui_test_isolate_home --seed

echo "[test-ui-funcsize-window-render-smoke] launching ephemeral Smatchet (port $TEST_PORT)..."
ui_test_capture_or_fail "$RUN_TIMEOUT" "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes \
    --timeout="$SPAWN_TIMEOUT_MS" --mcp-port="$TEST_PORT" || exit 1
RAW_OUTPUT="$UI_TEST_OUTPUT"

echo "$RAW_OUTPUT" | tail -40

# Find the JSON envelope (the `cmd` runner prints `{...}` to stdout last).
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
