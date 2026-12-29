#!/usr/bin/env bash
# test-ui-window-relaunch.sh — what the app writes to imgui.ini at exit, checked by
# launching it again on the same profile.
#
# Launch 1 docks Log in the central node (not its default bottom panel), expands it
# over the work area and quits with it expanded. Only the exit may write imgui.ini in
# that launch, so the file is what the app persisted at shutdown. Launch 2 reads it
# and checks that Log is back in the node it came from. The two cases are
# RelaunchLayout/* in tests/ui/window_expand.test.cpp; in a run without this driver
# they skip.
#
# Launch 3 names no step, so both cases skip and nothing is tested. The run must
# come back failed (SMATCHET_UITEST_FAIL_HOLLOW_RUN): every driver relies on that,
# and this is the one place the real app is asked for it.
#
# Exit codes:
#   0 — launches 1 and 2 passed, and launch 3 was failed for testing nothing
#   1 — a launch gave another result, or the app did not write the layout at exit
#   2 — binary missing
#
# Env: SMATCHET_EXE, SMATCHET_TEST_PORT, UI_TEST_TIMEOUT (per launch, default 240 s),
#      UI_TEST_INI_WAIT_SECS (how long the exit may take to write imgui.ini, default 30).

set -euo pipefail

# Shared bucket-E preamble (exe staleness guard, throwaway profile, wedge-proof capture).
# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-ui-test-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"
TEST_PORT="${SMATCHET_TEST_PORT:-58874}"
FILTER="${UI_TEST_FILTER:-Relaunch}"
RUN_TIMEOUT="${UI_TEST_TIMEOUT:-240}"
INI_WAIT_SECS="${UI_TEST_INI_WAIT_SECS:-30}"
CENTRAL_NODE='DockId=0x00000002' # SmatchetDockNodeIds::kCentralNode

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi
ui_test_require_fresh_exe "$EXE" || exit 2
ui_test_isolate_home --seed --shadow-platform-dirs

fail() {
    echo "FAIL: $*" >&2
    echo "Passed: 0  Failed: 1"
    exit 1
}

# launch <step> <filter> <port> <passed> <failed> — one run on the shared profile, with exactly these counts.
launch() {
    local step="$1" filter="$2" port="$3" want_passed="$4" want_failed="$5" line passed failed
    echo "[test-ui-window-relaunch] launch '$step' (port $port)..."
    SMATCHET_UITEST_RELAUNCH_STEP="$step" ui_test_capture "$RUN_TIMEOUT" \
        "$EXE" cmd ui_test.run --name="$filter" --spawn --yes --mcp-port="$port"
    echo "$UI_TEST_OUTPUT" | tail -40
    if ui_test_timed_out; then fail "launch '$step' ran past ${RUN_TIMEOUT}s"; fi
    line="$(grep -oE '\{.*\}' <<<"$UI_TEST_OUTPUT" | tail -1 || true)"
    [ -n "$line" ] || fail "launch '$step' printed no result envelope"
    passed="$("$PY" -c "import sys,json; print(json.load(sys.stdin).get('data',{}).get('passed','?'))" <<<"$line" 2>/dev/null || echo "?")"
    failed="$("$PY" -c "import sys,json; print(json.load(sys.stdin).get('data',{}).get('failed','?'))" <<<"$line" 2>/dev/null || echo "?")"
    ui_test_require_counts "$passed" "$failed" || exit 1
    if [ "$passed" -ne "$want_passed" ] || [ "$failed" -ne "$want_failed" ]; then
        fail "launch '$step': passed=$passed failed=$failed, wanted passed=$want_passed failed=$want_failed"
    fi
}

# The [Window][Log] block of the profile's imgui.ini. CR goes first: with CRLF line ends no line is empty.
log_settings() { { tr -d '\r' <"$UI_TEST_HOME/imgui.ini" | sed -n '/^\[Window\]\[Log\]/,/^$/p'; } 2>/dev/null || true; }

launch quit "${FILTER}Quit" "$TEST_PORT" 1 0

# The app writes the file as it goes down. The CLI waits for that, but only for 10 s.
for _ in $(seq 1 "$((INI_WAIT_SECS * 2))"); do
    if grep -q "^$CENTRAL_NODE" <<<"$(log_settings)"; then break; fi
    sleep 0.5
done
if ! grep -q "^$CENTRAL_NODE" <<<"$(log_settings)"; then
    echo "[test-ui-window-relaunch] imgui.ini after the exit says:" >&2
    log_settings >&2
    fail "the app did not save Log's own dock node ($CENTRAL_NODE) at exit"
fi

launch relaunch "${FILTER}Boot" "$((TEST_PORT + 1))" 1 0
launch none "$FILTER" "$((TEST_PORT + 2))" 0 2

echo "Passed: 3  Failed: 0"
exit 0
