#!/usr/bin/env bash
# test-ui-jira-link-gesture.sh — bucket-E driver for the link gesture: Jira links (tests/ui/jira_link_gesture.test.cpp,
# work item docs/work/closed/02-jira-link-drop-paste-view.md) and GitHub, Linear and Plane links
# (tests/ui/tracker_link_gesture.test.cpp). Runs `ui_test.run --name=JiraLinkGesture,TrackerLinkGesture` against an
# ephemeral spawn once per fixture, because a fixture is read at boot and each case skips under any fixture but its own:
#   link-gesture-basic.json        paste, drop, consent, caps, messages, the other trackers (most cases)
#   link-gesture-auth-reject.json  the first fetch is rejected for authentication (the "point to the API key" dialog)
#   link-gesture-hold.json         a grid edit held in flight while a gesture would switch the Jira site
#
# Sentinel scan: the cases configure the first Jira site with the e-mail link-gesture-sentinel@example.invalid and
# the token SENTINEL-TOKEN-7f3a (in the live configuration; this driver has no place to seed credentials). Each run
# writes the session log to its own file (SMATCHET_DEBUG_LOG) at debug level; after the runs the driver greps every
# session log, every other *.log under the throwaway profile, the CLI output and the per-test log for both strings
# and for the base64 of "e-mail:token" (the form a Basic Authorization header carries), and fails on any hit. A run
# whose session log is missing, or holds no line of the gesture itself, fails too: a scan of nothing proves nothing.
#
# Exit codes:
#   0 — every run passed and no sentinel was found
#   1 — a test failed, a run produced no parsable result, or a sentinel was found
#   2 — binary or fixture missing OR build had SMATCHET_BUILD_UI_TESTS=OFF

set -euo pipefail

# Shared bucket-E preamble (exe staleness guard, throwaway profile, wedge-proof capture).
# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"
# shellcheck source=scripts/publish/lib/own-processes.sh
. "$(dirname "$0")/../publish/lib/own-processes.sh"

EXE="${SMATCHET_EXE:-build/ninja-ui-test-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"
TEST_PORT="${SMATCHET_TEST_PORT:-58830}"
FILTER="${UI_TEST_FILTER:-JiraLinkGesture,TrackerLinkGesture}"
FIXTURE_DIR="${SMATCHET_FIXTURE_DIR:-tests/fixtures/jira_backend}"
# This lane owns its fixtures: the CI loop exports basic-grid.json for the other drivers.
FIXTURES=(link-gesture-basic link-gesture-auth-reject link-gesture-hold)
# Wall-clock budget of one --spawn run. Under llvmpipe a case of this group costs a few seconds; the basic fixture
# runs about 50 of them, the other two run one each (the rest skip at once).
SPAWN_TIMEOUT_MS="${UI_TEST_SPAWN_TIMEOUT_MS:-300000}"
RUN_TIMEOUT="${UI_TEST_TIMEOUT:-$((SPAWN_TIMEOUT_MS / 1000 + 180))}"
OUTLOG="${SMATCHET_UI_TEST_OUTLOG:-}"
SENTINEL_EMAIL="link-gesture-sentinel@example.invalid"
SENTINEL_TOKEN="SENTINEL-TOKEN-7f3a"
# base64("e-mail:token"), computed by the interpreter the driver already needs.
SENTINEL_BASIC="$("$PY" -c 'import base64,sys; print(base64.b64encode(sys.argv[1].encode()).decode())' \
    "$SENTINEL_EMAIL:$SENTINEL_TOKEN" 2>/dev/null || true)"
if [ -z "$SENTINEL_BASIC" ]; then
    echo "FAIL: could not compute the base64 sentinel (python missing?)" >&2
    exit 2
fi
# A line only the UI child writes when a gesture runs; the cmd parent also opens the session log.
GESTURE_LOG_MARKER="link gesture:"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi

for name in "${FIXTURES[@]}"; do
    if [ ! -f "$FIXTURE_DIR/$name.json" ]; then
        echo "FAIL: fixture not found: $FIXTURE_DIR/$name.json" >&2
        exit 2
    fi
done

ui_test_require_fresh_exe "$EXE" || exit 2

# A loopback token requirement from the caller's shell would turn the CLI's own calls into 401s.
unset SMATCHET_MCP_REQUIRE_TOKEN_ON_LOOPBACK

# Seeded profile: not read-only (the held-edit case writes), no Whisper banner over the grid.
ui_test_isolate_home --seed

# Native Windows path for the fixture directory (the spawn child must not miss it).
FIXTURE_ABS_DIR="$(cd "$FIXTURE_DIR" && pwd -W 2>/dev/null || pwd)"

field() {
    # field <json> <key> — extract data.<key>, default "?".
    echo "$1" | "$PY" -c "import sys,json; d=json.load(sys.stdin); print(d.get('data',{}).get('$2','?'))" 2>/dev/null || echo "?"
}

RUN_OUTPUTS=()
SESSION_LOGS=()

# run_fixture <index> <fixture-name> — one ui_test.run on that fixture; returns 0 when every case passed.
run_fixture() {
    local index="$1" name="$2" port json_line log_file outlog_rel=""
    local outlog_arg=()
    port=$((TEST_PORT + index))
    log_file="$UI_TEST_HOME/session-$name.log"
    SESSION_LOGS+=("$log_file")
    if [ -n "$OUTLOG" ]; then
        # ui_test.run confines --outLog to a bare name under <userData>/ui-tests/.
        outlog_rel="link-gesture-$name.txt"
        outlog_arg=(--outLog="$outlog_rel")
    fi
    echo "[test-ui-jira-link-gesture] $name: launching ephemeral Smatchet (port $port)..."
    SMATCHET_TEST_JIRA_BACKEND_FIXTURE="$FIXTURE_ABS_DIR/$name.json" SMATCHET_DEBUG_LOG="$log_file" \
        SMATCHET_LOG_LEVEL=debug \
        ui_test_capture "$RUN_TIMEOUT" \
        "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes --timeout="$SPAWN_TIMEOUT_MS" \
        "${outlog_arg[@]}" --mcp-port="$port"
    RUN_OUTPUTS+=("$UI_TEST_OUTPUT")
    echo "$UI_TEST_OUTPUT" | tail -12
    if [ -n "$outlog_rel" ] && [ -f "$UI_TEST_HOME/ui-tests/$outlog_rel" ]; then
        mkdir -p "$(dirname "$OUTLOG")"
        cat "$UI_TEST_HOME/ui-tests/$outlog_rel" >> "$OUTLOG"
    fi
    if ui_test_timed_out; then
        echo "FAIL: $name: ui_test.run was killed at the ${RUN_TIMEOUT}s bound (hung spawn)." >&2
        return 1
    fi
    json_line="$(echo "$UI_TEST_OUTPUT" | grep -oE '\{.*\}' | tail -1 || true)"
    if [ -z "$json_line" ]; then
        echo "FAIL: $name: could not extract the JSON envelope from ui_test.run output" >&2
        return 1
    fi
    PASSED="$(field "$json_line" passed)"
    FAILED="$(field "$json_line" failed)"
    LOG="$(field "$json_line" log)"
    echo "  $name: passed=$PASSED failed=$FAILED log=$LOG"
    if [ "$LOG" = "build had SMATCHET_BUILD_UI_TESTS=OFF" ]; then
        echo "FAIL: build had SMATCHET_BUILD_UI_TESTS=OFF — rebuild with ninja-ui-test-msvc." >&2
        return 2
    fi
    ui_test_require_counts "$PASSED" "$FAILED" || return 1
    # Zero-run floor: a filter that matched nothing would otherwise pass.
    if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ]; then
        echo "FAIL: $name: the test run produced ZERO results (vanished / unparsed)." >&2
        return 1
    fi
    [ "$FAILED" -eq 0 ]
}

# has_sentinel <file> — 0 when the file holds a sentinel in the clear or as the Basic header's base64.
has_sentinel() {
    grep -qF -e "$SENTINEL_EMAIL" -e "$SENTINEL_TOKEN" -e "$SENTINEL_BASIC" "$1"
}

# scan_sentinels — 0 when no sentinel appears in any session log, other profile log, CLI output or per-test log.
scan_sentinels() {
    local hits=0 file text
    for file in "${SESSION_LOGS[@]}"; do
        if [ ! -s "$file" ]; then
            echo "FAIL: session log missing or empty: $file (SMATCHET_DEBUG_LOG did not reach the app)" >&2
            hits=1
            continue
        fi
        # With the default filter every fixture run pastes at least once.
        if [ -z "${UI_TEST_FILTER:-}" ] && ! grep -qF "$GESTURE_LOG_MARKER" "$file"; then
            echo "FAIL: session log $(basename "$file") holds no line of the gesture: the UI child did not write it" >&2
            hits=1
        fi
        if has_sentinel "$file"; then
            echo "FAIL: a sentinel credential was written to the session log $(basename "$file")" >&2
            hits=1
        fi
    done
    while IFS= read -r file; do
        if has_sentinel "$file"; then
            echo "FAIL: a sentinel credential was written to $file" >&2
            hits=1
        fi
    done < <(find "$UI_TEST_HOME" -type f -name '*.log' 2>/dev/null)
    for text in "${RUN_OUTPUTS[@]}"; do
        if grep -qF -e "$SENTINEL_EMAIL" -e "$SENTINEL_TOKEN" -e "$SENTINEL_BASIC" <<<"$text"; then
            echo "FAIL: a sentinel credential was printed by ui_test.run" >&2
            hits=1
        fi
    done
    if [ -n "$OUTLOG" ] && [ -f "$OUTLOG" ] && has_sentinel "$OUTLOG"; then
        echo "FAIL: a sentinel credential was written to the per-test log" >&2
        hits=1
    fi
    return "$hits"
}

# The apps that already run from this file. They are not this driver's to end.
RUNNING_BEFORE="$(pids_started_from "$EXE")"

rc=0
index=0
for name in "${FIXTURES[@]}"; do
    run_rc=0
    run_fixture "$index" "$name" || run_rc=$?
    # The --spawn parent can return on its own deadline while its child still runs; end it before the next run.
    left_rc=0
    left="$(wait_started_from_gone "$EXE" "$RUNNING_BEFORE" 10)" || left_rc=$?
    if [ "$left_rc" -eq 1 ]; then
        echo "::warning::$name: this run's app was still running after 10 s (process: $left); ending it."
        kill_started_from "$EXE" "$RUNNING_BEFORE"
    elif [ "$left_rc" -ne 0 ]; then
        echo "::warning::$name: the running processes could not be listed, so a leftover app was not looked for."
    fi
    if [ "$run_rc" -eq 2 ]; then
        echo "Passed: 0  Failed: 0"
        exit 2
    fi
    if [ "$run_rc" -ne 0 ]; then
        rc=1
    fi
    index=$((index + 1))
done

if ! scan_sentinels; then
    rc=1
fi

if [ "$rc" -ne 0 ]; then
    if [ -n "$OUTLOG" ] && [ -f "$OUTLOG" ]; then
        echo
        echo "===== ui_test per-test verbose log ($OUTLOG) ====="
        cat "$OUTLOG"
        echo "===== end per-test verbose log ====="
    fi
    echo "Passed: 0  Failed: 1"
    exit 1
fi
echo "Passed: ${#FIXTURES[@]} run(s)  Failed: 0 — no sentinel credential in any session log"
exit 0
