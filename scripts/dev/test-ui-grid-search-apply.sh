#!/usr/bin/env bash
# test-ui-grid-search-apply.sh — bucket-E driver for the grid header search
# box's Enter-apply path: typing + Enter in the focused pane's "##GridFilter"
# input routes to the right per-pane side effect per Jql|TicketKey|TitleSearch,
# in tests/ui/grid_search_apply.test.cpp. (Successor of the omnibar driver: the
# side-bar omnibox and its omnibar_search_apply.test.cpp TU are gone, so the old
# "Omnibar" filter matched zero tests.) It also runs the filter chips under the box
# (GridFacetChips, tests/ui/grid_facet_chips.test.cpp).
#
# Mirrors test-ui-grid-pane-windows.sh: injects the deterministic Jira fixture via
# SMATCHET_TEST_JIRA_BACKEND_FIXTURE so the focused pane renders real tickets
# (SMAT-1/SMAT-2); without it every group SKIPs.
#
# Exit codes:
#   0 — every test passed
#   1 — at least one test failed
#   2 — binary missing OR build had SMATCHET_BUILD_UI_TESTS=OFF OR fixture missing

set -euo pipefail

# Shared bucket-E preamble (exe staleness guard, throwaway profile, wedge-proof capture).
# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-ui-test-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"
TEST_PORT="${SMATCHET_TEST_PORT:-58772}"
# imgui_test_engine filter: the GridSearch group (tests/ui/grid_search_apply.test.cpp) and the GridFacetChips group
# (tests/ui/grid_facet_chips.test.cpp), which has no driver of its own and skips without this fixture. So do the
# ViewsQueryTab (tests/ui/views_editor_header.test.cpp), FuncSizeGrid (tests/ui/funcsize_grid_render.test.cpp) and
# GridParentHierarchy (tests/ui/grid_parent_hierarchy.test.cpp) groups. The last one's deep-chain case needs another
# fixture and has a CI step of its own. MobileDesktopLayout (tests/ui/mobile_desktop_layout_roundtrip.test.cpp) needs
# the docked windows of a fresh start, which are gone by its turn in the `--all` lane.
FILTER="${UI_TEST_FILTER:-GridSearch,GridFacetChips,ViewsQueryTab,FuncSizeGrid,GridParentHierarchy,MobileDesktopLayout}"
FIXTURE_DIR="${SMATCHET_FIXTURE_DIR:-tests/fixtures/jira_backend}"
FIXTURE="${SMATCHET_TEST_JIRA_BACKEND_FIXTURE:-$FIXTURE_DIR/basic-grid.json}"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi

ui_test_require_fresh_exe "$EXE" || exit 2

if [ ! -f "$FIXTURE" ]; then
    echo "FAIL: fixture not found: $FIXTURE" >&2
    exit 2
fi

# Isolated user-data dir so this run never writes to the developer's real profile,
# pre-seeded: a fresh profile shows the first-launch Whisper setup banner
# (##WhisperSetupBanner), which floats OVER the chrome and can swallow the test's
# clicks. The seed marks setup completed, keeping the run isolated AND banner-free.
ui_test_isolate_home --seed

echo "[test-ui-grid-search-apply] launching ephemeral Smatchet (port $TEST_PORT)..."
echo "  fixture: $FIXTURE"

# ui_test_capture (lib/ui-test-driver.sh): output goes to a FILE under `timeout -k5`, so a --spawn
# child that outlives the CLI cannot hold a `$(...)` pipe open forever (infra
# 2026-12-11-bucket-e-timeout-520-does-not-bound-spawn-child). A killed run prints no envelope and
# fails below like any other. Override the bound via UI_TEST_TIMEOUT.
# --timeout: without it the CLI allows all groups 40 s together (600 frames), which slow software GL can outgrow.
SPAWN_TIMEOUT_MS="${UI_TEST_SPAWN_TIMEOUT_MS:-180000}"
RUN_TIMEOUT="${UI_TEST_TIMEOUT:-$((SPAWN_TIMEOUT_MS / 1000 + 180))}"
SMATCHET_TEST_JIRA_BACKEND_FIXTURE="$FIXTURE" ui_test_capture "$RUN_TIMEOUT" \
    "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes --timeout="$SPAWN_TIMEOUT_MS" \
    --mcp-port="$TEST_PORT"
RAW_OUTPUT="$UI_TEST_OUTPUT"

echo "$RAW_OUTPUT" | tail -40

# Extract the JSON envelope (the `cmd` runner emits `{...}` as the last line).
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
