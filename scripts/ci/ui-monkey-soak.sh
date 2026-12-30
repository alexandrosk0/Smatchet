#!/usr/bin/env bash
# ui-monkey-soak.sh — run the random-input UI monkey for one or more walks and judge it.
#
# Used by .github/workflows/ui-monkey-nightly.yml (one walk nightly, several for a release
# soak; sizes from scripts/publish/release-gate.json through soak-profile.py) and by the UI
# sanitizer jobs of sanitizer-nightly.yml. Each walk is one `ui_test.run --name=UiMonkey
# --spawn` in a fresh profile with its own seed, bounded by `timeout`.
#
# A walk passes only when the command envelope says ok, exactly the tests that ran passed, AND
# the walk logged its completion line with a step count above zero. The last condition is what
# an exit code cannot give: the test returns without a failure when the app never booted or the
# UI never settled, and such a walk sent no input at all.
#
# Finding kinds:
#   harness     the command completed but matched no test (filter, registration, env), or an
#               instance that was already running answered instead of this build
#   incomplete  the test ran and passed but the walk did not: no completion line, or 0 steps
#   quit        the instance ended with exit code 0 before the result was written: the walk
#               made the app quit (or the app has an exit path that is not a crash)
#   hung        the walk passed, the app was asked to quit or stopped and was still running (or could not
#               be shown to have exited) after the wait. A minidump of it is taken before it
#               is killed (see capture_hang_dump); a walk that also failed keeps its own kind
#   crash       everything else that is not clean: a failed test, an error or timeout
#               envelope, a hard-killed or hung parent, a sanitizer report anywhere in the
#               output (whatever the counts say). An app still running after a walk that timed
#               out leaves a minidump too
# The first finding ends the script.
#
# Usage: bash scripts/ci/ui-monkey-soak.sh --exe <path/to/Smatchet.exe>
# Env:
#   UI_MONKEY_WALKS      how many walks                                       (default 1)
#   UI_MONKEY_STEPS      step cap per walk, 1..999999; the walk also stops at
#                        its own 240 s budget (tests/ui/ui_monkey.test.cpp)    (default 2500)
#   UI_MONKEY_SEED       fixed seed to replay; only with UI_MONKEY_WALKS=1    (optional)
#   UI_MONKEY_SEED_BASE  number the walks' seeds are derived from             (default: from
#                        GITHUB_RUN_ID and GITHUB_RUN_ATTEMPT, else the clock)
#   UI_MONKEY_WALK_SECS  hard bound on one walk's parent process              (default 600)
#   UI_MONKEY_EXIT_SECS  how long the app may take to exit after the walk     (default 120)
#   UI_MONKEY_DUMP_DIR   where a minidump of an app still running is kept     (default
#                        ui-monkey-dumps beside the log)
#   UI_MONKEY_DUMP_SECS  how long writing that dump may take, per process      (default 45)
#   UI_MONKEY_CDB        the debugger that prints the dump's stacks           (default: cdb.exe on
#                        PATH, else the one of the Windows SDK)
#   UI_MONKEY_PYTHON     the Python that runs write-minidump.py                (default python)
#   UI_MONKEY_LOG        combined log                                         (default ui-monkey.log)
#   GITHUB_OUTPUT        when set, receives the outputs below
# Outputs: finding (0|1), kind (none|harness|incomplete|quit|hung|crash), seed (the failing walk's seed,
#          else the last one), seeds (every seed run, comma-separated), walks (walks that
#          passed), steps (steps those walks completed), held_quits (app-quit requests the
#          walks held back: input the monkey reached but did not let happen), refused_quits (walks
#          whose app refused the CLI's quit request and was stopped by it), tested, rc.
#          With GITHUB_STEP_SUMMARY set, one line with the same counts goes to the job summary,
#          so a jump in held quits is visible without opening the log.
# Exit: 0 every walk passed · 1 a finding · 2 bad usage

set -uo pipefail

usage() { echo "ui-monkey-soak: $1" >&2; exit 2; }

EXE=""
while [ $# -gt 0 ]; do
    case "$1" in
        --exe)
            [ $# -ge 2 ] || usage "--exe needs a value"
            EXE="$2"
            shift 2
            ;;
        *) usage "unknown argument: $1" ;;
    esac
done
[ -n "$EXE" ] || usage "usage: ui-monkey-soak.sh --exe <path/to/Smatchet.exe>"
[ -f "$EXE" ] || usage "$EXE not found"
EXE="$(cd "$(dirname "$EXE")" && pwd)/$(basename "$EXE")"

WALKS="${UI_MONKEY_WALKS:-1}"
STEPS="${UI_MONKEY_STEPS:-2500}"
SEED="${UI_MONKEY_SEED:-}"
WALK_SECS="${UI_MONKEY_WALK_SECS:-600}"
LOG="${UI_MONKEY_LOG:-ui-monkey.log}"
EXIT_SECS="${UI_MONKEY_EXIT_SECS:-120}"
DUMP_SECS="${UI_MONKEY_DUMP_SECS:-45}"
DUMP_PYTHON="${UI_MONKEY_PYTHON:-python}"
# The parent's wait for the spawned child: longer than the walk's 240 s budget plus boot,
# shorter than WALK_SECS, so a slow walk ends as a timeout envelope and not as a kill.
SPAWN_TIMEOUT_MS=420000

[[ "$WALKS" =~ ^[1-9][0-9]{0,3}$ ]] || usage "UI_MONKEY_WALKS must be 1..9999, got '$WALKS'"
# The test ignores a step count of a million or more and silently walks its default instead.
[[ "$STEPS" =~ ^[1-9][0-9]{0,5}$ ]] || usage "UI_MONKEY_STEPS must be 1..999999, got '$STEPS'"
[[ "$EXIT_SECS" =~ ^[1-9][0-9]{0,3}$ ]] || usage "UI_MONKEY_EXIT_SECS must be 1..9999, got '$EXIT_SECS'"
[[ "$DUMP_SECS" =~ ^[1-9][0-9]{0,2}$ ]] || usage "UI_MONKEY_DUMP_SECS must be 1..999, got '$DUMP_SECS'"
[[ "$WALK_SECS" =~ ^[1-9][0-9]{1,5}$ ]] || usage "UI_MONKEY_WALK_SECS must be a whole number of seconds, got '$WALK_SECS'"
[ "$((WALK_SECS * 1000))" -gt "$SPAWN_TIMEOUT_MS" ] || usage "UI_MONKEY_WALK_SECS must exceed $((SPAWN_TIMEOUT_MS / 1000))"
if [ -n "$SEED" ]; then
    [[ "$SEED" =~ ^[1-9][0-9]{0,9}$ ]] && [ "$SEED" -le 4294967295 ] || usage "UI_MONKEY_SEED must be 1..4294967295, got '$SEED'"
    [ "$WALKS" -eq 1 ] || usage "UI_MONKEY_SEED replays one walk; it cannot be combined with UI_MONKEY_WALKS=$WALKS"
fi
BASE="${UI_MONKEY_SEED_BASE:-}"
if [ -z "$BASE" ]; then
    if [[ "${GITHUB_RUN_ID:-}" =~ ^[0-9]{1,15}$ ]]; then
        attempt="${GITHUB_RUN_ATTEMPT:-1}"
        [[ "$attempt" =~ ^[0-9]{1,4}$ ]] || attempt=1
        BASE="$((GITHUB_RUN_ID * 31 + attempt))"
    else
        BASE="$(date +%s)"
    fi
fi
[[ "$BASE" =~ ^[0-9]{1,18}$ ]] || usage "UI_MONKEY_SEED_BASE must be an unsigned number, got '$BASE'"

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=scripts/publish/lib/own-processes.sh
. "$SCRIPT_DIR/../publish/lib/own-processes.sh"
# An endpoint inherited from the caller's shell would point the CLI at their instance.
unset SMATCHET_MCP_HOST SMATCHET_MCP_PORT

to_native() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi; }

# last_number <regex with one number> <file>: the last number matched, or the empty string.
last_number() { grep -aoE "$1" "$2" | grep -oE '[0-9]+' | tail -1; }

: > "$LOG" || usage "cannot write $LOG"
DUMP_DIR="${UI_MONKEY_DUMP_DIR:-$(dirname "$LOG")/ui-monkey-dumps}"
dump_note=""
dump_file=""
NO_LIST_NOTE="no dump: the processes started from this exe could not be listed"

# print_stacks <dump>: every thread's stack, named from the PDB beside the exe, into the log, so the
# diagnosis does not need the dump's download. Needs cdb.exe (Windows SDK); says so when it is missing.
# Changes no verdict. No symbol server: only the build's own folder is searched.
print_stacks() {
    local exe_dir cdb="${UI_MONKEY_CDB:-}" sdk="/c/Program Files (x86)/Windows Kits/10/Debuggers/x64/cdb.exe"
    if [ -z "$cdb" ]; then
        cdb="$(command -v cdb.exe || true)"
        [ -n "$cdb" ] || [ ! -f "$sdk" ] || cdb="$sdk"
    fi
    if [ -z "$cdb" ]; then
        echo "ui-monkey-soak: no stacks: cdb.exe (Windows SDK debugger) is not on this machine; the dump itself is kept."
        return 0
    fi
    exe_dir="$(cygpath -w "$(dirname "$EXE")")"
    # -i: the dump holds no unwind data, so the stacks need the system DLLs it was taken with.
    echo "===== stacks of the app that did not exit ====="
    env -u _NT_SYMBOL_PATH -u _NT_ALT_SYMBOL_PATH MSYS_NO_PATHCONV=1 timeout -k 5 120 "$cdb" \
        -z "$(cygpath -w "$1")" -y "$exe_dir" -i "$exe_dir;C:\Windows\System32" -c '~*kc 40; q' 2>&1 < /dev/null \
        | awk 'NR <= 900 { print substr($0, 1, 240) }' \
        || echo "ui-monkey-soak: cdb did not finish; the dump itself is kept."
    return 0
}

# capture_hang_dump <process ids, space separated>
# The app outlived its quit wait and is about to be killed. Take a minidump of it first, from
# outside (write-minidump.py: every thread's stack and the module list, no heap). The app's
# own debug.dump_self cannot be used here: a --spawn instance accepts only the one-time token
# its parent CLI held, and shutdown stops the command server first. Whatever happens here is
# logged and changes no verdict. Output goes to the caller's stdout; sets dump_file (the first
# dump written) and dump_note (one line: what was or was not captured).
capture_hang_dump() {
    local id target err rc triage
    if ! command -v cygpath >/dev/null 2>&1 || ! command -v "$DUMP_PYTHON" >/dev/null 2>&1; then
        dump_note="no dump: taking one needs Windows (cygpath and $DUMP_PYTHON)"
        return 0
    fi
    if ! mkdir -p "$DUMP_DIR"; then
        dump_note="no dump: cannot create $DUMP_DIR"
        return 0
    fi
    err="$(mktemp)" || { dump_note="no dump: mktemp failed"; return 0; }
    dump_note=""
    for id in $1; do
        [[ "$id" =~ ^[0-9]+$ ]] || continue
        target="$DUMP_DIR/smatchet-hang-$id.dmp"
        rc=0
        MSYS_NO_PATHCONV=1 timeout -k 5 "$DUMP_SECS" "$DUMP_PYTHON" \
            "$(cygpath -w "$SCRIPT_DIR/write-minidump.py")" --pid "$id" --out "$(cygpath -w "$target")" \
            > "$err" 2>&1 < /dev/null || rc=$?
        if [ "$rc" -eq 0 ] && [ -s "$target" ]; then
            [ -n "$dump_file" ] || dump_file="$target"
            dump_note="${dump_note:+$dump_note; }minidump of pid $id: $target (every thread's stack; open it with the PDB of this build)"
        else
            rm -f "$target"
            dump_note="${dump_note:+$dump_note; }no dump of pid $id (exit $rc: $(tr -d '\r' < "$err" | tr '\n' ' ' | cut -c1-300))"
        fi
    done
    rm -f "$err"
    [ -n "$dump_note" ] || dump_note="no dump: no process id to dump"
    triage="$SCRIPT_DIR/../../agent-layer/agents/scripts/core/dump-triage.sh"
    if [ -n "$dump_file" ] && [ -f "$triage" ]; then
        echo "===== dump triage (no symbols) ====="
        # awk reads to the end of its input, so the triage is never cut off by a closed pipe.
        timeout -k 5 60 bash "$triage" "$dump_file" 2>&1 | awk 'NR <= 80 { print substr($0, 1, 300) }' \
            || echo "ui-monkey-soak: dump triage did not finish; the dump itself is kept."
    fi
    [ -z "$dump_file" ] || print_stacks "$dump_file"
    return 0
}
walk_out="$(mktemp)" || { echo "ui-monkey-soak: mktemp failed" >&2; exit 2; }
dump_out="$(mktemp)" || { echo "ui-monkey-soak: mktemp failed" >&2; exit 2; }
homes=()
cleanup() {
    rm -f "$walk_out" "$dump_out"
    local home
    for home in "${homes[@]:-}"; do
        [ -z "$home" ] || rm -rf "$home"
    done
}
trap cleanup EXIT

finding=0
kind=none
passed_walks=0
total_steps=0
held_quits=0
refused_quits=0
seeds=""
seed=""
tested=0
rc=0
walk=0
while [ "$walk" -lt "$WALKS" ]; do
    walk=$((walk + 1))
    # 2654435761 is the 32-bit golden-ratio multiplier: consecutive walks get far-apart seeds.
    # A seed of 0 would read as "unset" in a replay, so it is mapped to 1.
    if [ -n "$SEED" ]; then seed="$SEED"; else seed="$(( (BASE + walk * 2654435761) % 4294967296 ))"; fi
    [ "$seed" -ne 0 ] || seed=1
    seeds="${seeds:+$seeds,}$seed"
    home="$(mktemp -d)" || { echo "ui-monkey-soak: mktemp -d failed" >&2; exit 2; }
    homes+=("$home")
    home_native="$(to_native "$home")"
    echo "ui-monkey-soak: walk $walk of $WALKS seed=$seed steps<=$STEPS: ui_test.run --name=UiMonkey --frames=8000 --timeout=$SPAWN_TIMEOUT_MS --spawn --yes"
    # Output goes to a file, never a `$( )` capture or a pipe: the --spawn grandchild inherits
    # the parent's stdout, and a reader would wait for it past the `timeout` below.
    rc=0
    before="$(pids_started_from "$EXE")"
    # KEEP_REFUSING_APP: a walk that times out may leave an app that hangs and refuses app.quit too (the monkey
    # changed the MCP token). The CLI would stop it, and its stacks with it; it is dumped and ended below instead,
    # where that can be done: without the process list nothing below would end it, so the CLI still does.
    keep_refusing=0
    if command -v cygpath >/dev/null 2>&1 && [ "$before" != "unknown" ]; then keep_refusing=1; fi
    SMATCHET_UI_MONKEY=1 SMATCHET_UI_MONKEY_SEED="$seed" SMATCHET_UI_MONKEY_STEPS="$STEPS" \
    SMATCHET_USER_DATA="$home_native" SMATCHET_DB_PATH="$home_native/Smatchet_LocalCache.sqlite" \
    SMATCHET_DEBUG_LOG="$home_native/ui-monkey-app.log" SMATCHET_SPAWN_KEEP_REFUSING_APP="$keep_refusing" \
        timeout -k 30 "$WALK_SECS" "$EXE" cmd ui_test.run --name='UiMonkey' \
        --frames=8000 --timeout="$SPAWN_TIMEOUT_MS" --spawn --yes > "$walk_out" 2>&1 < /dev/null || rc=$?
    # `timeout` has returned, so the parent is gone; what this walk started from this exe and
    # is still running is its orphaned --spawn child. End that and nothing else (never by image
    # name: the person running this may have their own Smatchet open). The next walk must not
    # find it listening either: --spawn would talk to it instead of starting its own.
    #
    # First let it finish by itself. The CLI stops waiting 10 s after it asked the app to
    # quit and still answers ok; an app that is slow to exit may be writing a sanitizer
    # report, and killing it now would delete the evidence. One that never exits is a finding.
    exit_hung=0
    # An app that refused the request was ended by the CLI, so its own way out was not checked: the walk
    # is counted (refused_quits), and one that is still there is a finding like any other.
    if grep -a -q '\[spawn\] WARN: app.quit was refused' "$walk_out"; then
        refused_quits=$((refused_quits + 1))
        echo "ui-monkey-soak: the app refused app.quit in walk $walk and was stopped; how it exits by itself was not checked."
    fi
    if grep -a -q -E 'still shutting down after|\[spawn\] WARN: (app.quit was refused|could not stop the ephemeral instance)' "$walk_out"; then
        listed=0
        left="$(wait_started_from_gone "$EXE" "$before" "$EXIT_SECS")" || listed=$?
        if [ "$listed" -eq 1 ]; then
            echo "ui-monkey-soak: the app (pid $left) had not exited $EXIT_SECS s after the walk."
            exit_hung=1
            # Into its own file, shown after the verdict: the verdict is read from the
            # walk's output, and nothing the capture prints may be mistaken for it.
            capture_hang_dump "$left" > "$dump_out" 2>&1
            echo "ui-monkey-soak: $dump_note" >> "$dump_out"
        elif [ "$listed" -ne 0 ]; then
            echo "ui-monkey-soak: the app was still shutting down and its processes could not be listed; treated as not exited."
            exit_hung=1
            dump_note="$NO_LIST_NOTE"
        fi
    fi
    # A walk the CLI gave up on (its --timeout, or the hard kill above): the instance may still
    # be running with a UI thread that never came back, and its stacks are the diagnosis. The
    # verdict is already a finding; this only keeps the evidence before the kill below.
    if [ "$exit_hung" -eq 0 ] && { [ "$rc" -eq 124 ] || [ "$rc" -eq 137 ] || grep -a -q '"code":"timeout"' "$walk_out"; }; then
        listed=0
        left="$(wait_started_from_gone "$EXE" "$before" 0)" || listed=$?
        if [ "$listed" -eq 1 ]; then
            echo "ui-monkey-soak: the walk timed out and the app (pid $left) is still running." > "$dump_out"
            capture_hang_dump "$left" >> "$dump_out" 2>&1
            echo "ui-monkey-soak: $dump_note" >> "$dump_out"
        elif [ "$listed" -ne 0 ]; then
            dump_note="$NO_LIST_NOTE"
            echo "ui-monkey-soak: the walk timed out; $dump_note" > "$dump_out"
        fi
    fi
    kill_started_from "$EXE" "$before"
    childlog="$(grep -a 'child stdout/stderr' "$walk_out" | tail -1 | sed 's/.*child stdout\/stderr[^A-Za-z/]*//' | tr -d '\r')"
    if [ -n "$childlog" ] && [ -f "$childlog" ]; then
        { echo "===== ui-monkey spawned-child log (walk $walk) ====="; cat "$childlog"; } >> "$walk_out"
    fi
    # How far the app got when it was asked to quit (#3479), and what the renderer said about its waits for
    # the GPU; the app log goes with the profile.
    if [ -f "$home/ui-monkey-app.log" ]; then
        { echo "===== quit and renderer lines of the app log (walk $walk) ====="
          grep -a -E 'Standalone( DX12)?: |Standalone DX12 |MCP: auth denied|MCP server (started|stopped)' "$home/ui-monkey-app.log" | tail -n 40 | cut -c1-300 || true; } >> "$walk_out"
    fi
    tee -a "$LOG" < "$walk_out"

    tested="$(last_number '"tested"[ :]+[0-9]+' "$walk_out")"; tested="${tested:-0}"
    passed="$(last_number '"passed"[ :]+[0-9]+' "$walk_out")"; passed="${passed:-0}"
    failed="$(last_number '"failed"[ :]+[0-9]+' "$walk_out")"; failed="${failed:-0}"
    # The envelope's `ok` tells a clean zero-match (ok true, tested 0) from a hung or crashed
    # test (ok false, no counts; the CLI still exits 0). No envelope at all reads as not ok.
    okflag="$(grep -aoE '"ok"[ :]+(true|false)' "$walk_out" | grep -oE '(true|false)' | tail -1)"
    # Only the completion line counts: the test logs it after a walk that ended on its time
    # budget too, and not at all once the engine has stopped the test.
    done_steps="$(last_number 'ui-monkey: completed [0-9]+ steps' "$walk_out")"
    walk_held="$(last_number 'ui-monkey: [0-9]+ app-quit request' "$walk_out")"
    held_quits=$((held_quits + ${walk_held:-0}))
    echo "ui-monkey-soak: walk $walk tested=$tested passed=$passed failed=$failed ok=${okflag:-none} rc=$rc steps=${done_steps:-none}"

    if grep -a -E -q "$(sanitizer_report_pattern)" "$walk_out"; then
        echo "ui-monkey-soak: a sanitizer report is in the walk's output; that is a finding whatever the counts say."
        finding=1; kind=crash
    elif [ "$okflag" = "true" ] && [ "$rc" -eq 0 ] && ! spawned_own_instance "$walk_out"; then
        echo "ui-monkey-soak: the CLI did not start its own instance: a Smatchet that was already running answered, and its result is not this build's."
        finding=1; kind=harness
    elif [ "$tested" = "0" ] && [ "$okflag" = "true" ] && [ "$rc" -eq 0 ]; then
        finding=1; kind=harness
    elif [ "$okflag" != "true" ] || [ "$rc" -ne 0 ] || [ "$tested" = "0" ] || [ "$failed" != "0" ] || [ "$passed" != "$tested" ]; then
        finding=1; kind=crash
        # The instance ended with exit code 0 before the result was written: it quit, it did
        # not crash. Still a finding (the walk has no verdict), under its own name.
        if grep -a -q '"code":"child-died"' "$walk_out" && grep -a -q '"childExitCode":0[,}]' "$walk_out"; then
            echo "ui-monkey-soak: the app quit during the walk (exit code 0, no result written)."
            kind=quit
        fi
    elif [ -z "$done_steps" ] || [ "$done_steps" -eq 0 ]; then
        finding=1; kind=incomplete
    elif [ "$exit_hung" -eq 1 ]; then
        # Last on purpose: `hung` names a walk that really passed and then left an app that
        # did not exit. A failed or unfinished walk keeps its own kind.
        finding=1; kind=hung
    fi
    [ ! -s "$dump_out" ] || tee -a "$LOG" < "$dump_out"
    [ "$finding" -eq 0 ] || break
    passed_walks=$((passed_walks + 1))
    total_steps=$((total_steps + done_steps))
    rm -rf "$home"
done

echo "ui-monkey-soak: walks passed=$passed_walks of $WALKS steps=$total_steps held_quits=$held_quits refused_quits=$refused_quits finding=$finding kind=$kind seed=$seed"
if [ -n "${GITHUB_STEP_SUMMARY:-}" ] && [ -n "$dump_note" ]; then
    echo "UI monkey, app still running after the walk: $dump_note" >> "$GITHUB_STEP_SUMMARY" || echo "ui-monkey-soak: cannot write the job summary" >&2
fi
if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
    echo "UI monkey: $passed_walks of $WALKS walk(s) passed, $total_steps steps, $held_quits app-quit request(s) held, $refused_quits app(s) refused to quit and were stopped, finding=$finding (kind=$kind), seeds $seeds" \
        >> "$GITHUB_STEP_SUMMARY" || echo "ui-monkey-soak: cannot write the job summary" >&2
fi
if [ -n "${GITHUB_OUTPUT:-}" ]; then
    {
        echo "finding=$finding"
        echo "kind=$kind"
        echo "seed=$seed"
        echo "seeds=$seeds"
        echo "walks=$passed_walks"
        echo "steps=$total_steps"
        echo "held_quits=$held_quits"
        echo "refused_quits=$refused_quits"
        echo "dump=$dump_file"
        echo "dump_note=$dump_note"
        echo "tested=$tested"
        echo "rc=$rc"
    } >> "$GITHUB_OUTPUT" || { echo "ui-monkey-soak: cannot write GITHUB_OUTPUT" >&2; exit 1; }
fi
[ "$finding" -eq 0 ] || exit 1
exit 0
