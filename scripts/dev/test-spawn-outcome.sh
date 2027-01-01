#!/usr/bin/env bash
# test-spawn-outcome.sh — how a `cmd ... --spawn` run ends, asked of the real app.
#
#   clean:  a run whose app shuts down normally exits 0 and prints its result.
#   crash:  a run whose app exits with code 77 after its result was written is
#           reported as `child-died` with that code, and prints no ok:true result.
#   refuse: an app that no longer accepts the CLI's token, so not its app.quit either, is
#           stopped, not left running, after a run that worked and after one that timed out,
#           unless SMATCHET_SPAWN_KEEP_REFUSING_APP=1 asks to leave the latter alone.
#   cancel: `scenario.cancel` in the middle of a UI test leaves the app running, and
#           the app prints the partial result with the name of the test it stopped.
#   attach: `--spawn` says so when it uses that running app instead of launching one.
#   silent: `--spawn` launches its own app when a program holds the port and never answers (#3546).
#   token:  the run works on a platform profile with a saved MCP token, which the CLI does not read.
#   late:   an app that is not ready in time is stopped, not left running.
#   who:    the saved token goes only to an app tied to this profile (test-cmd-operator-token.sh).
#
# The UI-test cases are SpawnOutcome/* in tests/ui/spawn_warmup_deterministic_gate.test.cpp;
# they skip unless SMATCHET_UITEST_SPAWN_OUTCOME names them, as it does here.
#
# Exit codes: 0 — all of them hold; 1 — one does not; 2 — binary missing.
# Env: SMATCHET_EXE, SMATCHET_TEST_PORT (six ports from here), UI_TEST_TIMEOUT (per command, default 120 s).
# The cancel and attach cases start the app on a port of their own. One that is taken is replaced by another, so
# SMATCHET_TEST_PORT names only the first port they try; without it, that one is random too.

set -euo pipefail

# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-ui-test-msvc/Smatchet.exe}"
PORT="${SMATCHET_TEST_PORT:-58881}"
RUN_TIMEOUT="${UI_TEST_TIMEOUT:-120}"
checks_ok=0
checks_bad=0
APP_PID=""
KEPT_PID=""
SILENT_PID=""

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi
ui_test_require_fresh_exe "$EXE" || exit 2
ui_test_isolate_home --seed --shadow-platform-dirs

# The app this script starts itself: ends with the script, whatever happens.
stop_app() {
    [ -n "$APP_PID" ] || return 0
    kill "$APP_PID" 2>/dev/null || true
    wait "$APP_PID" 2>/dev/null || true
    APP_PID=""
}
# The app a --spawn run was told to leave alone. Its id is a Windows one there, which bash's kill does not know.
stop_kept_app() {
    [ -n "$KEPT_PID" ] || return 0
    if command -v taskkill >/dev/null 2>&1; then
        MSYS_NO_PATHCONV=1 taskkill /F /PID "$KEPT_PID" >/dev/null 2>&1 || true
    else
        kill "$KEPT_PID" 2>/dev/null || true
    fi
    KEPT_PID=""
}
stop_silent() {
    [ -n "$SILENT_PID" ] || return 0
    kill "$SILENT_PID" 2>/dev/null || true
    wait "$SILENT_PID" 2>/dev/null || true
    SILENT_PID=""
}
finish() {
    local rc=$?
    stop_silent
    stop_app
    stop_kept_app
    # A pinned profile is the caller's and stays.
    [ -n "${SMATCHET_UI_TEST_HOME:-}" ] || rm -rf "$UI_TEST_HOME" 2>/dev/null || true
    exit "$rc"
}
trap finish EXIT

check() { # <name> <0 or 1: did it hold>
    if [ "$2" -eq 0 ]; then
        echo "PASS: $1"
        checks_ok=$((checks_ok + 1))
    else
        echo "FAIL: $1" >&2
        tail -n 20 <<<"$UI_TEST_OUTPUT" >&2
        checks_bad=$((checks_bad + 1))
    fi
}
says() { grep -qE -- "$1" <<<"$UI_TEST_OUTPUT"; }

echo "[test-spawn-outcome] clean ..."
ui_test_capture "$RUN_TIMEOUT" "$EXE" cmd ui_test.run --name=Teardown_TurnsItemHookOff --spawn --yes --mcp-port="$PORT"
ok=1
if [ "$UI_TEST_RC" -eq 0 ] && says '"ok":true' && says '"passed":1'; then ok=0; fi
check "a clean run exits 0 with its result (exit $UI_TEST_RC)" "$ok"

echo "[test-spawn-outcome] crash after the result ..."
SMATCHET_UITEST_SPAWN_OUTCOME=crash-at-exit ui_test_capture "$RUN_TIMEOUT" \
    "$EXE" cmd ui_test.run --name=CrashAtExit --spawn --yes --mcp-port="$((PORT + 1))"
ok=1
if [ "$UI_TEST_RC" -eq 4 ] && says '"code":"child-died"' && says '"childExitCode":77' && ! says '"ok":true'; then ok=0; fi
check "a crash after the result fails the run (exit $UI_TEST_RC)" "$ok"

echo "[test-spawn-outcome] an app that refuses to quit ..."
check_refuser_gone() { # <name>, after a --spawn run: nothing may answer on the port it used
    local used
    used="$(sed -n 's/.*launching ephemeral instance on port \([0-9]*\).*/\1/p' <<<"$UI_TEST_OUTPUT")"
    ui_test_capture "$RUN_TIMEOUT" "$EXE" cmd app.version --yes --mcp-port="${used:-$((PORT + 5))}"
    ok=1
    if [ -n "$used" ] && [ "$UI_TEST_RC" -eq 6 ]; then ok=0; fi # 6: not connected
    check "$1 (exit $UI_TEST_RC)" "$ok"
}
SMATCHET_UITEST_SPAWN_OUTCOME=change-mcp-token ui_test_capture "$RUN_TIMEOUT" \
    "$EXE" cmd ui_test.run --name=ChangesTheMcpToken --spawn --yes --mcp-port="$((PORT + 5))"
ok=1
if [ "$UI_TEST_RC" -eq 0 ] && says '"ok":true' && says '"passed":1' && says 'app.quit was refused \(HTTP 401\)'; then ok=0; fi
check "a run whose app refuses app.quit keeps its result and says so (exit $UI_TEST_RC)" "$ok"
check_refuser_gone "the app that refused is gone"

SMATCHET_UITEST_SPAWN_OUTCOME=change-mcp-token-and-run-on ui_test_capture "$RUN_TIMEOUT" \
    "$EXE" cmd ui_test.run --name=RunsOnWithAChangedMcpToken --timeout=6000 --spawn --yes --mcp-port="$((PORT + 5))"
ok=1
if [ "$UI_TEST_RC" -eq 8 ] && says 'app.quit was refused \(HTTP 401\)' && ! says '"ok":true'; then ok=0; fi
check "a run that times out says that its app refused app.quit (exit $UI_TEST_RC)" "$ok"
check_refuser_gone "the app that refused after a timeout is gone"

# The switch of scripts/ci/ui-monkey-soak.sh, which wants a dump of such an app before it ends it.
SMATCHET_SPAWN_KEEP_REFUSING_APP=1 SMATCHET_UITEST_SPAWN_OUTCOME=change-mcp-token-and-run-on \
    ui_test_capture "$RUN_TIMEOUT" \
    "$EXE" cmd ui_test.run --name=RunsOnWithAChangedMcpToken --timeout=6000 --spawn --yes --mcp-port="$((PORT + 5))"
KEPT_PID="$(sed -n 's/.*is left running (pid \([1-9][0-9]*\)).*/\1/p' <<<"$UI_TEST_OUTPUT")"
kept_port="$(sed -n 's/.*launching ephemeral instance on port \([0-9]*\).*/\1/p' <<<"$UI_TEST_OUTPUT")"
ok=1
if [ "$UI_TEST_RC" -eq 8 ] && [ -n "$KEPT_PID" ] && ! says 'app.quit was refused'; then ok=0; fi
check "a run that times out leaves such an app alone when told to (exit $UI_TEST_RC)" "$ok"
if [ -n "$KEPT_PID" ]; then
    ui_test_capture "$RUN_TIMEOUT" "$EXE" cmd app.version --yes --mcp-port="$kept_port"
    ok=1
    if [ "$UI_TEST_RC" -ne 6 ]; then ok=0; fi # it refuses this call too, but it answers
    check "the app that was left alone still runs (exit $UI_TEST_RC)" "$ok"
    stop_kept_app
fi

echo "[test-spawn-outcome] cancel in the middle of a test ..."
app_log="$UI_TEST_HOME/app.out"
app_sink="$UI_TEST_HOME/app.log" # the app's own log: its errors go here, not to its output
ask() { ui_test_capture "$RUN_TIMEOUT" "$EXE" cmd "$@" --yes --mcp-port="$port"; }
port_in_use=0
port_answer_rc=6
port_taken() { [ "$port_in_use" -eq 1 ] || grep -q 'bind_to_port failed' "$app_sink" 2>/dev/null; }
app_state() {
    if [ -z "$APP_PID" ]; then
        echo "not started, the port question got exit $port_answer_rc instead of \"not connected\""
    elif kill -0 "$APP_PID" 2>/dev/null; then
        echo "still running"
    else
        echo "gone"
    fi
}
# Starts the app on $port and waits for its answer. 0: it answers; 1: it does not, or the port belongs to another program.
start_app() {
    rm -f "$app_sink" "$app_log"
    # Asked before the start: on Windows a second Smatchet can bind the same port without an error, and the first one
    # goes on answering. Exit 6 is "not connected".
    port_in_use=0
    ask app.version
    if [ "$UI_TEST_RC" -ne 6 ]; then
        port_in_use=1
        port_answer_rc="$UI_TEST_RC"
        printf '%s\n' "$UI_TEST_OUTPUT" >"$app_log" # what answered, for the report
        return 1
    fi
    # This app is not a --spawn child, so no per-spawn token is handed to it.
    SMATCHET_DEBUG_LOG="$app_sink" SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK=false SMATCHET_UITEST_SPAWN_OUTCOME=cancel \
        "$EXE" --ephemeral --mcp-port "$port" >"$app_log" 2>&1 </dev/null &
    APP_PID=$!
    for _ in $(seq 1 60); do
        ask app.version
        if port_taken || ! kill -0 "$APP_PID" 2>/dev/null; then return 1; fi
        if says '"ok":true'; then return 0; fi
        sleep 0.5
    done
    return 1
}
# Below Windows' range for automatic ports (49152 and up), where any program's connection can hold a port.
random_port() { echo "$((40000 + RANDOM % 9000))"; }
if [ "${SMATCHET_TEST_PORT:-0}" = 0 ]; then port="$(random_port)"; else port="$((PORT + 2))"; fi
app_up=1
for attempt in 1 2 3 4 5; do
    if start_app; then app_up=0 && break; fi
    # The last app is kept, so the report below can say how it is.
    if ! port_taken || [ "$attempt" -eq 5 ]; then break; fi
    echo "[test-spawn-outcome] port $port is taken, trying another"
    stop_app
    port="$(random_port)"
done
if [ "$app_up" -ne 0 ]; then
    # check prints the last 20 lines of this.
    UI_TEST_OUTPUT="The app is $(app_state). Errors in its log:
$(grep 'level=error' "$app_sink" 2>/dev/null | tail -n 5 || true)
Its log ends with:
$(tail -n 6 "$app_sink" 2>/dev/null || true)
Its output ends with:
$(tail -n 4 "$app_log" 2>/dev/null || true)"
    check "the app answers on port $port" 1
    stop_app
else
    ask ui_test.run --name=RunsUntilCancelled
    sleep 3 # long enough for the test to be running, not only queued
    ask scenario.cancel
    ok=1
    if says '"wasCancelled":true'; then ok=0; fi
    check "the run was still going when it was cancelled" "$ok"
    ask app.version
    ok=1
    if says '"ok":true' && kill -0 "$APP_PID" 2>/dev/null; then ok=0; fi
    check "the app survives the cancel" "$ok"
    UI_TEST_OUTPUT="$(cat "$app_log")"
    ok=1
    if says 'CANCELLED' && says 'SpawnOutcome/RunsUntilCancelled'; then ok=0; fi
    check "the partial result names the test it stopped" "$ok"
    ask app.version --spawn
    ok=1
    if says '"ok":true' && says 'using it instead of launching one'; then ok=0; fi
    check "--spawn says that it used the running app" "$ok"
    stop_app
fi

echo "[test-spawn-outcome] a port that another program holds ..."
silent_port_file="$UI_TEST_HOME/silent-port.txt"
"${PYTHON:-python}" -c '
import os, socket, time
held = socket.socket()
held.bind(("127.0.0.1", 0))
held.listen(8)
print(held.getsockname()[1], os.getpid(), flush=True)
time.sleep(600)' >"$silent_port_file" &
SILENT_PID=$!
for _ in $(seq 1 50); do
    [ ! -s "$silent_port_file" ] || break
    sleep 0.2
done
silent_port="" silent_id=""
read -r silent_port silent_id < <(tr -d '\r' <"$silent_port_file") || true
UI_TEST_OUTPUT="no stand-in program listens" UI_TEST_RC=2
if [ -n "$silent_port" ]; then
    ui_test_capture "$RUN_TIMEOUT" "$EXE" cmd app.version --spawn --yes --timeout=20000 --mcp-port="$silent_port"
fi
ok=1
if [ "$UI_TEST_RC" -eq 0 ] && says '"ok":true' && says "holds 127.0.0.1:$silent_port but gives no HTTP answer" \
    && says '^\[spawn\] launching ephemeral instance'; then ok=0; fi
check "--spawn launches its own app when the port does not answer (exit $UI_TEST_RC)" "$ok"
# The same program, recorded as this profile's running app: that one may only be busy, and must not get a rival.
UI_TEST_OUTPUT="no stand-in program listens" UI_TEST_RC=2
if [ -n "$silent_port" ]; then
    printf '{"pid":%s,"port":%s}' "$silent_id" "$silent_port" >"$UI_TEST_HOME/instance.json"
    ui_test_capture "$RUN_TIMEOUT" env -u SMATCHET_MCP_PORT "$EXE" cmd app.version --spawn --yes --timeout=2000
    rm -f "$UI_TEST_HOME/instance.json"
fi
ok=1
if [ "$UI_TEST_RC" -eq 8 ] && says "No answer from Smatchet at 127.0.0.1:$silent_port" && ! says 'launching'; then ok=0; fi
check "--spawn waits for the app that the profile records as running (exit $UI_TEST_RC)" "$ok"
stop_silent

echo "[test-spawn-outcome] saved token in the platform profile ..."
# --shadow-platform-dirs put the platform's profile under $UI_TEST_HOME too, in Smatchet/.
mkdir -p "$UI_TEST_HOME/Smatchet"
printf '%s\n' '{"whisper_setup_completed": true, "mcp_auth_token": "spawn-outcome-saved-token", "mcp_require_token_on_loopback": true}' \
    >"$UI_TEST_HOME/Smatchet/smatchet_config.json"
ui_test_capture "$RUN_TIMEOUT" env -u SMATCHET_USER_DATA -u SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK \
    "$EXE" cmd app.version --spawn --yes --mcp-port="$((PORT + 3))"
ok=1
if [ "$UI_TEST_RC" -eq 0 ] && says '"ok":true'; then ok=0; fi
check "--spawn works with a saved token (exit $UI_TEST_RC)" "$ok"

echo "[test-spawn-outcome] an app that is not ready in time ..."
SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK=false SMATCHET_SPAWN_READY_MS=1 ui_test_capture "$RUN_TIMEOUT" \
    "$EXE" cmd app.version --spawn --yes --mcp-port="$((PORT + 4))"
port="$(sed -n 's/.*launching ephemeral instance on port \([0-9]*\).*/\1/p' <<<"$UI_TEST_OUTPUT")"
ok=1
if [ "$UI_TEST_RC" -eq 8 ] && [ -n "$port" ]; then ok=0; fi
check "it is reported as a timeout (exit $UI_TEST_RC)" "$ok"
if [ -n "$port" ]; then
    ok=0
    for _ in $(seq 1 16); do # well past the time the app needs to start answering
        ask app.version
        # It would refuse this call, which has no per-spawn token: any answer but "not connected" is a live app.
        if [ "$UI_TEST_RC" -ne 6 ]; then ok=1 && break; fi
        sleep 0.5
    done
    check "the app that was given up on is gone" "$ok"
fi

echo "[test-spawn-outcome] who receives the saved token ..."
ui_test_capture "$((RUN_TIMEOUT * 2))" env SMATCHET_EXE="$EXE" bash "$(dirname "$0")/test-cmd-operator-token.sh"
echo "$UI_TEST_OUTPUT"
check "the saved token goes only where it may (exit $UI_TEST_RC)" "$UI_TEST_RC"

PASSED="$checks_ok"
FAILED="$checks_bad"
echo "Passed: $PASSED  Failed: $FAILED"
ui_test_require_counts "$PASSED" "$FAILED" || exit 1
[ "$FAILED" -eq 0 ]
