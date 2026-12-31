#!/usr/bin/env bash
# run-selftests-parallel.sh — `test-all.sh --ci`, several suites at a time.
#
# NOT named test-*.sh ON PURPOSE: test-all.sh enrols that glob, and this script runs
# the whole of test-all.sh.
#
# Only the scheduling is new. Every suite still runs as `test-all.sh --filter <suite> --ci`,
# so the skip lists, the environment of a layer suite and the pass / fail rules stay in
# test-all.sh. A suite runs exactly once, and all of them run even after a failure.
#
# Isolation: each worker has its own copy of the checkout (.git and the agent-layer/ mount
# included) and its own TMPDIR, because suites write into the tree they run in, take git
# locks and scan the working tree. $HOME is shared: a suite that changes the global git
# config must point HOME at a sandbox, as it already must for the suites after it.
#
# Usage:  bash scripts/dev/run-selftests-parallel.sh [--jobs N]     (default: CPU count)
#
# Exit codes: 0 — every suite passed or was skipped by test-all.sh; 1 — a suite failed,
# gave no result or did not run exactly once, or no test passed at all; 2 — usage error or
# no suites found.

set -euo pipefail

cd "$(dirname "$0")/../.."

JOBS=""
while [ "$#" -gt 0 ]; do
    case "$1" in
        --jobs) JOBS="${2:-missing}"; shift "$(( $# > 1 ? 2 : 1 ))" ;;
        --jobs=*) JOBS="${1#--jobs=}"; JOBS="${JOBS:-missing}"; shift ;;
        *) echo "run-selftests-parallel: unknown argument '$1'" >&2; exit 2 ;;
    esac
done
[ -n "$JOBS" ] || JOBS="$(nproc 2>/dev/null || echo 2)"
if ! [[ "$JOBS" =~ ^[1-9][0-9]?$ ]]; then
    echo "run-selftests-parallel: --jobs needs a number from 1 to 99" >&2
    exit 2
fi

HOST_ROOT="$(pwd -P)"

# The same roots and glob as test-all.sh (its TEST_ROOTS), with the layer as a path under the
# checkout. tests/bats/run_selftests_parallel.bats fails when the two lists differ.
LAYER="${AGENT_LAYER_ROOT:-}"
if [ -z "$LAYER" ]; then
    if [ -d agent-layer/agents/scripts ]; then LAYER=agent-layer; else LAYER=.; fi
fi
if ! LAYER_ABS="$(cd "$LAYER" 2>/dev/null && pwd -P)"; then
    echo "run-selftests-parallel: agent layer '$LAYER' not found" >&2
    exit 2
fi
case "$LAYER_ABS" in
    "$HOST_ROOT") LAYER_PREFIX="" ;;
    "$HOST_ROOT"/*) LAYER_PREFIX="${LAYER_ABS#"$HOST_ROOT"/}/" ;;
    *) echo "run-selftests-parallel: the agent layer must be inside the checkout" >&2; exit 2 ;;
esac
ROOTS=()
for root in scripts/dev "${LAYER_PREFIX}agents/scripts/core" "${LAYER_PREFIX}agents/scripts/project"; do
    [ -d "$root" ] && ROOTS+=("$root")
done
if [ "${#ROOTS[@]}" -eq 0 ]; then
    echo "run-selftests-parallel: no test roots found" >&2
    exit 2
fi
mapfile -t SUITES < <(find "${ROOTS[@]}" -maxdepth 1 -type f -name 'test-*.sh' ! -name 'test-all.sh' | sort)
if [ "${#SUITES[@]}" -eq 0 ]; then
    echo "run-selftests-parallel: no suites found" >&2
    exit 2
fi
# A suite with the line "# selftests: first" starts before the others: it is long and runs its own parts side by
# side, so near the end of the run it would keep one worker busy while the rest have nothing left. Order only: every
# suite stays in the list.
FIRST=()
REST=()
for suite in "${SUITES[@]}"; do
    if grep -qE '^# selftests: first[[:space:]]*$' "$suite"; then FIRST+=("$suite"); else REST+=("$suite"); fi
done
SUITES=(${FIRST[@]+"${FIRST[@]}"} ${REST[@]+"${REST[@]}"})
[ "$JOBS" -le "${#SUITES[@]}" ] || JOBS="${#SUITES[@]}"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/selftests.XXXXXX")"
WORK="$(cd "$WORK" && pwd -P)"
PIDS=()
# shellcheck disable=SC2329  # called by the EXIT trap
cleanup() {
    local pid
    # The whole process group: the worker, its running suite and what that started. A command
    # with a group of its own (`timeout`, `setsid`) is not reached and ends by itself.
    for pid in ${PIDS[@]+"${PIDS[@]}"}; do
        kill -KILL -- "-$pid" 2>/dev/null || true
    done
    rm -rf "${WORK:?}" 2>/dev/null || true
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

mkdir "$WORK/results"
: > "$WORK/claim.lock"
: > "$WORK/print.lock"
echo 0 > "$WORK/next"

# claim — print the index of the next suite nobody has taken; fail when none is left.
claim() {
    (
        flock 9 || exit 1    # the suite then has no result, which is red
        i="$(cat "$WORK/next")"
        [ "$i" -lt "${#SUITES[@]}" ] || exit 1
        echo "$((i + 1))" > "$WORK/next"
        echo "$i"
    ) 9> "$WORK/claim.lock"
}

# worker <n> — copy the checkout, then run suites until none is left.
worker() {
    local tree="$WORK/w$1/${HOST_ROOT##*/}" tmp="$WORK/w$1/tmp" i suite out rc started
    mkdir -p "$WORK/w$1" "$tmp"
    cp -a "$HOST_ROOT" "$tree"
    while i="$(claim)"; do
        suite="${SUITES[$i]}"
        out="$WORK/results/$i.out"
        rc=0
        started=$SECONDS
        # Named before it runs, so a cancelled job shows which suite was hanging.
        (
            flock 9
            echo "[worker $1] $suite: start"
        ) 9> "$WORK/print.lock"
        (
            cd "$tree"
            # Both roots absolute and inside this worker's copy: a relative one would follow a
            # suite's own `cd`, and one inherited from the caller would lead back to the original.
            exec env TMPDIR="$tmp" PROJECT_ROOT="$tree" AGENT_LAYER_ROOT="$tree${LAYER_PREFIX:+/${LAYER_PREFIX%/}}" \
                bash scripts/dev/test-all.sh --filter "$suite" --ci
        ) > "$out" 2>&1 < /dev/null || rc=$?
        # Whole outputs, one at a time, as each suite ends.
        (
            flock 9
            cat "$out"
            echo "[worker $1] $suite: exit $rc after $((SECONDS - started)) s"
        ) 9> "$WORK/print.lock"
        printf '%s %s\n' "$rc" "$((SECONDS - started))" > "$WORK/results/$i.rc"
    done
}

echo "run-selftests-parallel: ${#SUITES[@]} suites, $JOBS at a time"
set -m    # each worker leads its own process group, which cleanup stops as a whole
for ((n = 1; n <= JOBS; n++)); do
    worker "$n" &
    PIDS+=("$!")
done
set +m
WORKER_FAILED=0
for pid in "${PIDS[@]}"; do
    wait "$pid" || WORKER_FAILED=1
done

# The verdict fails closed: a suite counts only with an exit status AND the one-suite
# aggregate line that test-all.sh prints at its end.
PASSED=0
FAILED=0
BAD=()
TIMES=()
for i in "${!SUITES[@]}"; do
    suite="${SUITES[$i]}"
    if [ ! -s "$WORK/results/$i.rc" ]; then
        BAD+=("$suite (no result)")
        continue
    fi
    read -r rc secs < "$WORK/results/$i.rc"
    TIMES+=("$secs $suite")
    line="$(grep -aE '^AGGREGATE  Passed: [0-9]+  Failed: [0-9]+  Scripts: [0-9]+$' "$WORK/results/$i.out" | tail -n 1 || true)"
    if [[ "$line" =~ ^AGGREGATE\ \ Passed:\ ([0-9]+)\ \ Failed:\ ([0-9]+)\ \ Scripts:\ ([0-9]+)$ ]]; then
        PASSED=$((PASSED + BASH_REMATCH[1]))
        FAILED=$((FAILED + BASH_REMATCH[2]))
        [ "${BASH_REMATCH[3]}" -eq 1 ] || BAD+=("$suite (ran ${BASH_REMATCH[3]} suites instead of one)")
    else
        BAD+=("$suite (no aggregate line)")
    fi
    [ "$rc" -eq 0 ] || BAD+=("$suite (exit=$rc)")
done

echo
echo "Slowest suites (seconds):"
printf '%s\n' ${TIMES[@]+"${TIMES[@]}"} | sort -rn | sed -n '1,10p'
echo
echo "============================================================"
echo "ALL SUITES  Passed: $PASSED  Failed: $FAILED  Scripts: ${#SUITES[@]}  Jobs: $JOBS  Seconds: $SECONDS"
echo "============================================================"
if [ "${#BAD[@]}" -gt 0 ]; then
    echo
    echo "Failed scripts:"
    printf '  - %s\n' "${BAD[@]}"
fi
if [ "$WORKER_FAILED" -ne 0 ]; then
    echo "run-selftests-parallel: a worker ended abnormally" >&2
fi
if [ "$PASSED" -eq 0 ]; then
    echo "run-selftests-parallel: no test passed, so nothing was checked" >&2
    exit 1
fi
if [ "${#BAD[@]}" -gt 0 ] || [ "$FAILED" -gt 0 ] || [ "$WORKER_FAILED" -ne 0 ]; then
    exit 1
fi
exit 0
