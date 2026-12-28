#!/usr/bin/env bash
# command-monkey-soak.sh — run the command-registry monkey for one or more seeds and judge it.
#
# Used by .github/workflows/monkey-nightly.yml at two sizes: the nightly (one seed, bounded by
# steps) and the release soak (several seeds, each bounded by wall clock; sizes come from
# scripts/publish/release-gate.json through soak-profile.py). Each seed runs both modes:
# `prehandler` (randomized dispatches that must be rejected before a handler runs) and
# `handlers` (allow-listed handlers against the fake Jira backend).
#
# A mode passes only when the driver exits 0 AND its output carries the summary line with a
# step count above zero (handlers: also at least one Ok) AND the line `monkey: OK (no violations)`. An exit 0 without them is
# a finding: the run proved nothing. The first finding ends the script.
#
# Env (all sizes are whole numbers above zero):
#   MONKEY_BIN                 the instrumented SmatchetMonkeyCli            (required)
#   MONKEY_FIXTURE             fixture for --mode=handlers                   (required)
#   MONKEY_SEED                fixed seed to replay; only with MONKEY_SEEDS=1 (optional)
#   MONKEY_SEEDS               how many seeds to run                          (default 1)
#   MONKEY_PREHANDLER_STEPS    step cap per seed, prehandler mode             (default 2000000)
#   MONKEY_PREHANDLER_SECONDS  wall-clock budget per seed, prehandler mode    (default 540)
#   MONKEY_HANDLERS_STEPS      step cap per seed, handlers mode               (default 200000)
#   MONKEY_HANDLERS_SECONDS    wall-clock budget per seed, handlers mode      (default 120)
#   MONKEY_LOG                 combined log                                   (default monkey.log)
#   MONKEY_HANG_SLACK          seconds past its budget before a mode is hung  (default 180)
#   GITHUB_OUTPUT              when set, receives the outputs below
#
# Outputs: exit_code, seed (the failing seed, else the last one run), seeds (seeds that passed
# both modes), prehandler_seconds / handlers_seconds (measured wall clock of the passing runs),
# prehandler_steps / handlers_steps (steps those runs reported).
# Exit: 0 every seed passed · 2 bad usage · 124 a mode hung · 90 exit 0 without a clean
#       summary · otherwise the driver's own code (2 exception, 3 unexpected Ok, 4 malformed
#       envelope, or a sanitizer abort).

set -uo pipefail

usage() { echo "command-monkey-soak: $1" >&2; exit 2; }

BIN="${MONKEY_BIN:-}"
FIXTURE="${MONKEY_FIXTURE:-}"
SEED="${MONKEY_SEED:-}"
SEEDS="${MONKEY_SEEDS:-1}"
PRE_STEPS="${MONKEY_PREHANDLER_STEPS:-2000000}"
PRE_SECS="${MONKEY_PREHANDLER_SECONDS:-540}"
HAN_STEPS="${MONKEY_HANDLERS_STEPS:-200000}"
HAN_SECS="${MONKEY_HANDLERS_SECONDS:-120}"
LOG="${MONKEY_LOG:-monkey.log}"
# Past its own budget the driver has HANG_SLACK seconds to exit before it is called hung, and
# KILL_GRACE more between TERM and KILL.
HANG_SLACK="${MONKEY_HANG_SLACK:-180}"
KILL_GRACE=30

[ -n "$BIN" ] || usage "MONKEY_BIN is not set"
[ -x "$BIN" ] || usage "$BIN is not an executable file"
[ -f "$FIXTURE" ] || usage "MONKEY_FIXTURE ($FIXTURE) is not a file"
for pair in "MONKEY_SEEDS=$SEEDS" "MONKEY_PREHANDLER_STEPS=$PRE_STEPS" "MONKEY_PREHANDLER_SECONDS=$PRE_SECS" \
            "MONKEY_HANDLERS_STEPS=$HAN_STEPS" "MONKEY_HANDLERS_SECONDS=$HAN_SECS" \
            "MONKEY_HANG_SLACK=$HANG_SLACK"; do
    [[ "${pair#*=}" =~ ^[1-9][0-9]{0,17}$ ]] || usage "${pair%%=*} must be a whole number above zero, got '${pair#*=}'"
done
if [ -n "$SEED" ]; then
    [[ "$SEED" =~ ^[0-9]{1,20}$ ]] || usage "MONKEY_SEED must be an unsigned number, got '$SEED'"
    [ "$SEEDS" -eq 1 ] || usage "MONKEY_SEED replays one sequence; it cannot be combined with MONKEY_SEEDS=$SEEDS"
fi

export ASAN_OPTIONS="${ASAN_OPTIONS:-abort_on_error=1:detect_leaks=1:print_stats=0}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}"

: > "$LOG" || usage "cannot write $LOG"
one_log="$(mktemp)" || { echo "command-monkey-soak: mktemp failed" >&2; exit 2; }
trap 'rm -f "$one_log"' EXIT

last_seed=""
last_steps=0

# run_mode <mode> <steps> <seconds> [extra driver args...]: 0 when the mode ran clean; sets
# last_seed, last_steps and mode_wall.
run_mode() {
    local mode="$1" steps="$2" secs="$3" rc=0 began="$SECONDS" summary
    shift 3
    local args=(--mode="$mode" --steps="$steps" --time-budget-ms="$((secs * 1000))" "$@")
    [ -z "$SEED" ] || args=(--seed="$SEED" "${args[@]}")
    echo "command-monkey-soak: $BIN ${args[*]}"
    : > "$one_log"
    timeout -k "$KILL_GRACE" "$((secs + HANG_SLACK))" "$BIN" "${args[@]}" > "$one_log" 2>&1 || rc=$?
    mode_wall=$((SECONDS - began))
    cat "$one_log" | tee -a "$LOG"
    # The driver prints its seed first, whatever happens next.
    last_seed="$(grep -a -m1 '^monkey seed=' "$one_log" | sed 's/^monkey seed=//')"
    if [ "$rc" -eq 124 ] || [ "$rc" -eq 137 ]; then
        echo "monkey: HANG — $mode did not end within $((secs + HANG_SLACK)) s (treated as a finding)" | tee -a "$LOG"
        return 124
    fi
    [ "$rc" -eq 0 ] || return "$rc"
    # In handlers mode a run in which no handler returned Ok exercised nothing (a broken
    # fixture makes every call an error): the summary must also count at least one.
    local tail_pattern=""
    [ "$mode" != handlers ] || tail_pattern='.* ok=[1-9][0-9]*$'
    summary="$(grep -a -c "^monkey summary: seed=[0-9]* mode=$mode stepsRun=[1-9][0-9]* $tail_pattern" "$one_log")"
    if [ "$summary" != "1" ] || ! grep -a -q '^monkey: OK (no violations)$' "$one_log"; then
        echo "monkey: NO VERDICT — $mode exited 0 without one summary line with steps above zero (and, for handlers, ok above zero) and the OK line (treated as a finding)" | tee -a "$LOG"
        return 90
    fi
    last_steps="$(grep -a "^monkey summary: seed=[0-9]* mode=$mode stepsRun=" "$one_log" | sed 's/.*stepsRun=\([0-9]*\).*/\1/')"
    return 0
}

rc=0
passed=0
pre_wall=0
han_wall=0
pre_steps=0
han_steps=0
mode_wall=0
round=0
while [ "$round" -lt "$SEEDS" ]; do
    round=$((round + 1))
    echo "command-monkey-soak: seed $round of $SEEDS"
    run_mode prehandler "$PRE_STEPS" "$PRE_SECS" || { rc=$?; break; }
    round_pre_wall="$mode_wall"; round_pre_steps="$last_steps"
    run_mode handlers "$HAN_STEPS" "$HAN_SECS" --fixture="$FIXTURE" || { rc=$?; break; }
    passed=$((passed + 1))
    pre_wall=$((pre_wall + round_pre_wall)); pre_steps=$((pre_steps + round_pre_steps))
    han_wall=$((han_wall + mode_wall)); han_steps=$((han_steps + last_steps))
done

echo "command-monkey-soak: seeds passed=$passed of $SEEDS prehandler=${pre_wall}s/${pre_steps} steps handlers=${han_wall}s/${han_steps} steps exit=$rc"
if [ -n "${GITHUB_OUTPUT:-}" ]; then
    {
        echo "exit_code=$rc"
        echo "seed=$last_seed"
        echo "seeds=$passed"
        echo "prehandler_seconds=$pre_wall"
        echo "handlers_seconds=$han_wall"
        echo "prehandler_steps=$pre_steps"
        echo "handlers_steps=$han_steps"
    } >> "$GITHUB_OUTPUT" || { echo "command-monkey-soak: cannot write GITHUB_OUTPUT" >&2; [ "$rc" -ne 0 ] || rc=2; }
fi
exit "$rc"
