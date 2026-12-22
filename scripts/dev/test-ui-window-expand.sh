#!/usr/bin/env bash
# test-ui-window-expand.sh — bucket-E driver for the per-window Expand /
# Minimize control (window-expand-button.md). Invokes the WindowExpand tests
# against an ephemeral spawn, parses the JSON envelope, reports Passed / Failed.
#
# The tests boot the real app, open secondary windows (Log / Backend Audit),
# expand them over the viewport work area, minimize them back into the dock
# node they left, hand the fullscreen slot between two windows, click both faces
# of the real control (checking the docked one is glued to the tab bar's right
# edge), and check the closed-while-expanded self-heal plus the main grid pane's
# expand-grows-a-title-bar path. That geometry coverage is what keeps this UI
# feature out of the visual-validation user-pause. See tests/ui/window_expand.test.cpp.
#
# No backend fixture required — every window under test renders with zero
# tracker state.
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
TEST_PORT="${SMATCHET_TEST_PORT:-58816}"
# imgui_test_engine's filter is substring-match (NOT a glob); "WindowExpand" is
# the test category, so this drives every case in one run.
FILTER="${UI_TEST_FILTER:-WindowExpand}"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi

ui_test_require_fresh_exe "$EXE" || exit 2

# Boot against a THROWAWAY user-data dir so the dock layout is the app's built-in
# default every run. Without this the app resolves %LOCALAPPDATA%\Smatchet and
# loads whatever imgui.ini the developer's own session last wrote — windows the
# test never opened end up floating over the dock tab bar, and ItemClick on the
# docked toggle cannot hover it ("Failed to move window ...! While trying to make
# space to click at ..."). That is machine state, not a product defect, and it
# made this suite pass or fail depending on whose desktop it ran on.
# --shadow-platform-dirs also points the vars ConfigManager::GetPlatformSharedUserDataDirectory
# reads (ConfigManager_PathUtils.cpp: LOCALAPPDATA/APPDATA on Windows,
# XDG_CONFIG_HOME elsewhere) at the throwaway dir. Unseeded: the layout under
# test is the fresh-profile default. SMATCHET_UI_TEST_HOME pins the dir instead
# of minting one and keeps it on exit (see scripts/dev/lib/ui-test-driver.sh).
ui_test_isolate_home --shadow-platform-dirs

echo "[test-ui-window-expand] launching ephemeral Smatchet (port $TEST_PORT)..."
ui_test_capture_or_fail "${UI_TEST_TIMEOUT:-240}" "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes \
    --mcp-port="$TEST_PORT" || exit 1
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
