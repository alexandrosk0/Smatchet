#!/usr/bin/env bash
# test-ui-lua-run-limits.sh — bucket-E driver for how the host loads and limits Lua (group LuaRunLimits):
# the console, MCP snippets and script runs, automation jobs, and replayed setup scripts; and for the Scripting
# window and the callbacks of scripts (group LuaScripting). The case for the
# tickets left after a job's limit needs the fixture's loaded tickets, so it skips in the `--all` lane.
# Invokes `ui_test.run` against an ephemeral spawn, parses the JSON envelope, and
# reports Passed / Failed.
#
# Exit codes:
#   0 — every test passed
#   1 — at least one test failed
#   2 — binary or fixture missing, OR build had SMATCHET_BUILD_UI_TESTS=OFF

set -euo pipefail

# Shared bucket-E preamble (exe staleness guard, throwaway profile, wedge-proof capture).
# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-ui-test-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"
TEST_PORT="${SMATCHET_TEST_PORT:-58875}"
FILTER="${UI_TEST_FILTER:-LuaRunLimits,LuaScripting}"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi

ui_test_require_fresh_exe "$EXE" || exit 2

# Throwaway seeded profile (scripts/dev/lib/ui-test-driver.sh): the run never
# reads or writes the developer's real config / imgui.ini, and no first-run
# banner or update modal sits over the widgets under test.
ui_test_isolate_home --seed

# LuaScripting/StartupActionIsACommand needs an action that the setup script registers while the app starts. The line is
# added for this run only; the profile is new, so the app trusts the scripts it finds.
export UI_TEST_STARTUP_ACTION="ui-test-startup-action"
HOOKS="$(dirname "$EXE")/Scripts/SmatchetHooks.lua"
HOOKS_BACKUP="$UI_TEST_HOME/SmatchetHooks.lua.before"
restore_hooks() {
    if [ -f "$HOOKS_BACKUP" ]; then
        cp -p "$HOOKS_BACKUP" "$HOOKS" && rm -f "$HOOKS_BACKUP"
    fi
    return 0
}
if [ -f "$HOOKS" ]; then
    HOME_TRAP="$(trap -p EXIT)" # the profile's own cleanup, which must still run, after the restore
    HOME_TRAP="${HOME_TRAP#trap -- \'}"
    HOME_TRAP="${HOME_TRAP%\' EXIT}"
    # shellcheck disable=SC2064 # expanded now on purpose
    trap "rc=\$?; set +e; restore_hooks; (exit \$rc); $HOME_TRAP" EXIT # that cleanup exits with the status it finds
    # A run that was killed left its line behind; the copy to restore is without it.
    grep -vF "\"$UI_TEST_STARTUP_ACTION\"" "$HOOKS" >"$HOOKS_BACKUP" || true
    cp -p "$HOOKS_BACKUP" "$HOOKS"
    # There is no window to draw in yet, so imgui.text must fail there; the action has another name when it does not.
    printf '\nui.register_global_action(pcall(imgui.text, "x") and "drew-at-startup" or "%s", "ui_test_startup_callback")\n' \
        "$UI_TEST_STARTUP_ACTION" >>"$HOOKS"
fi

echo "[test-ui-lua-run-limits] launching ephemeral Smatchet (port $TEST_PORT)..."
# ui_test_capture (lib/ui-test-driver.sh): output goes to a FILE under `timeout -k5`, so a --spawn
# child that outlives the CLI cannot hold a `$(...)` pipe open forever (infra
# 2026-12-11-bucket-e-timeout-520-does-not-bound-spawn-child). A killed run prints no envelope and
# fails below like any other. Override the bound via UI_TEST_TIMEOUT.
RUN_TIMEOUT="${UI_TEST_TIMEOUT:-240}"
# Two cases each run a job to its 500 million instruction limit, too long for the CLI's default of 40 s.
CLI_TIMEOUT_MS="${UI_TEST_CLI_TIMEOUT_MS:-180000}"
FIXTURE="${SMATCHET_TEST_JIRA_BACKEND_FIXTURE:-tests/fixtures/jira_backend/basic-grid.json}"
if [ ! -f "$FIXTURE" ]; then
    echo "FAIL: fixture $FIXTURE not found (the per-ticket case would skip)" >&2
    exit 2
fi
SMATCHET_TEST_JIRA_BACKEND_FIXTURE="$FIXTURE" ui_test_capture "$RUN_TIMEOUT" "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes \
    --mcp-port="$TEST_PORT" --timeout="$CLI_TIMEOUT_MS"
RAW_OUTPUT="$UI_TEST_OUTPUT"
restore_hooks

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
