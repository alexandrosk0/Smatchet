#!/usr/bin/env bats
# tests/bats/run_selftests_parallel.bats
# ----------------------------------------------------------------------------
# Pins scripts/dev/run-selftests-parallel.sh, which the required CI check
# "Agentic self-tests (bats)" runs instead of `test-all.sh --ci`: same suites, same
# verdict, nothing dropped, and a failure in any of them reds the check.
#
# Each case builds a small checkout with stub suites and the real test-all.sh.
#
# selftest: asserts-failure — the failure cases assert exit 1 and the named suite.
# Requires: bash, git, flock, ps, bats.
# ----------------------------------------------------------------------------

setup() {
    command -v flock >/dev/null 2>&1 || skip "flock not on PATH"
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    TREE="$BATS_TEST_TMPDIR/Host Repo"
    DEV="$TREE/scripts/dev"
    CORE="$TREE/agent-layer/agents/scripts/core"
    PROJECT="$TREE/agent-layer/agents/scripts/project"
    mkdir -p "$DEV" "$CORE" "$PROJECT" "$TREE/Source" "$BATS_TEST_TMPDIR/tmp"
    cp "$REPO_ROOT/scripts/dev/run-selftests-parallel.sh" "$REPO_ROOT/scripts/dev/test-all.sh" "$DEV/"
    git -C "$TREE" init -q
    unset PROJECT_ROOT SMATCHET_PROJECT_ROOT_OVERRIDE SMATCHET_TESTALL_CI
    export AGENT_LAYER_ROOT=agent-layer TMPDIR="$BATS_TEST_TMPDIR/tmp"
    _suite "$DEV/test-one.sh" 'echo "Passed: 2  Failed: 0"'
    _suite "$CORE/test-two-bats.sh" 'echo "Passed: 3  Failed: 0"'
    _suite "$PROJECT/test-three.sh" 'echo "Passed: 4  Failed: 0"'
}

# _suite <path> <body>
_suite() {
    printf '#!/usr/bin/env bash\n%s\n' "$2" > "$1"
}

_parallel() {
    run bash "$DEV/run-selftests-parallel.sh" "$@"
    echo "$output"
}

# The suite headings test-all.sh prints, sorted.
_headings() {
    grep -E '^# .*test-[a-z-]+\.sh$' <<<"$1" | sort
}

@test "runs the suites test-all.sh --ci runs, each once, with the same totals" {
    _suite "$DEV/test-docs.sh" 'echo "must not run"; exit 1'   # on the CI skip list of test-all.sh
    _suite "$DEV/test-needs-exe.sh" 'exit 2'                   # a missing binary is a skip in CI
    serial="$(cd "$TREE" && bash scripts/dev/test-all.sh --ci)"
    _parallel --jobs 3
    [ "$status" -eq 0 ]
    [ "$(_headings "$output")" = "$(_headings "$serial")" ]
    [ "$(_headings "$output" | wc -l)" -eq 5 ]
    grep -q '^AGGREGATE  Passed: 9  Failed: 0  Scripts: 5$' <<<"$serial"
    grep -q '^ALL SUITES  Passed: 9  Failed: 0  Scripts: 5  Jobs: 3 ' <<<"$output"
    [ "$(grep -c 'must not run' <<<"$output")" -eq 0 ]
}

@test "suites that split themselves start first, the others keep their order" {
    _suite "$DEV/test-zzz-split.sh" 'SHARDS=4
echo "Passed: 1  Failed: 0"'
    _parallel --jobs 1
    [ "$status" -eq 0 ]
    started="$(sed -n 's/^\[worker 1\] \(.*\): start$/\1/p' <<<"$output" | xargs -n 1 basename | tr '\n' ' ')"
    [ "$started" = "test-zzz-split.sh test-two-bats.sh test-three.sh test-one.sh " ]
    # The two long suites of the real tree are recognised.
    for real in test-release-upgrade-matrix-bats.sh test-release-differential-bats.sh; do
        grep -q '^SHARDS=' "$REPO_ROOT/scripts/dev/$real"
    done
}

@test "a suite with a failed assertion reds the run, is named, and does not stop the others" {
    _suite "$CORE/test-aaa-bad.sh" 'echo "not ok 1 stub"; echo "Passed: 1  Failed: 1"; exit 1'
    _parallel --jobs=1
    [ "$status" -eq 1 ]
    grep -q '^not ok 1 stub$' <<<"$output"
    grep -q '^  - agent-layer/agents/scripts/core/test-aaa-bad.sh (exit=1)$' <<<"$output"
    grep -q '^ALL SUITES  Passed: 10  Failed: 1  Scripts: 4 ' <<<"$output"
}

@test "a suite that takes its runner down with it reds the run" {
    # $PPID is the subshell capturing the output, its parent the test-all.sh that started it:
    # no aggregate line, no normal exit.
    _suite "$DEV/test-killer.sh" 'kill -KILL "$(ps -o ppid= -p "$PPID" | tr -d " ")"'
    _parallel --jobs 2
    [ "$status" -eq 1 ]
    grep -q '^  - scripts/dev/test-killer.sh (no aggregate line)$' <<<"$output"
    grep -q '^ALL SUITES  Passed: 9  Failed: 0  Scripts: 4 ' <<<"$output"
}

@test "a worker that dies reds the run and its suites are reported without a result" {
    # suite -> subshell capturing the output -> test-all.sh -> worker
    _suite "$CORE/test-aaa-killer.sh" 'p=$$; for _ in 1 2 3; do p="$(ps -o ppid= -p "$p" | tr -d " ")"; done; kill -KILL "$p"; sleep 30'
    _parallel --jobs 1
    [ "$status" -eq 1 ]
    grep -q 'a worker ended abnormally' <<<"$output"
    grep -q '^  - agent-layer/agents/scripts/core/test-aaa-killer.sh (no result)$' <<<"$output"
    grep -q '^  - scripts/dev/test-one.sh (no result)$' <<<"$output"
}

@test "a suite that is not run exactly once reds the run" {
    printf 'echo "AGGREGATE  Passed: 1  Failed: 0  Scripts: 2"\n' > "$DEV/test-all.sh"
    _parallel --jobs 1
    [ "$status" -eq 1 ]
    [ "$(grep -c '(ran 2 suites instead of one)$' <<<"$output")" -eq 3 ]
}

@test "a cancelled run has named the hanging suite, stopped it and removed its copies" {
    export HUNG="$BATS_TEST_TMPDIR/hung"
    _suite "$DEV/test-hang.sh" 'echo "$$" > "$HUNG.tmp"; mv "$HUNG.tmp" "$HUNG"; sleep 60; echo "Passed: 1  Failed: 0"'
    bash "$DEV/run-selftests-parallel.sh" --jobs 4 > "$BATS_TEST_TMPDIR/log" 2>&1 3>&- &
    runner=$!
    for _ in $(seq 200); do [ -s "$HUNG" ] && break; sleep 0.1; done
    [ -s "$HUNG" ]
    kill -TERM "$runner"
    rc=0
    wait "$runner" || rc=$?
    [ "$rc" -eq 143 ]
    grep -q 'scripts/dev/test-hang.sh: start$' "$BATS_TEST_TMPDIR/log"
    for _ in $(seq 50); do kill -0 "$(cat "$HUNG")" 2>/dev/null || break; sleep 0.1; done
    run kill -0 "$(cat "$HUNG")"
    [ "$status" -ne 0 ]
    [ -z "$(ls -A "$TMPDIR")" ]
}

@test "the runner looks for suites where test-all.sh does" {
    # The two lists are separate because test-all.sh is mirrored from the agent layer. If this
    # fails, bring run-selftests-parallel.sh in line with test-all.sh, then update the text here.
    all="$REPO_ROOT/scripts/dev/test-all.sh"
    par="$REPO_ROOT/scripts/dev/run-selftests-parallel.sh"
    glob="-maxdepth 1 -type f -name 'test-*.sh' ! -name 'test-all.sh' | sort)"
    [ "$(grep -E 'TEST_ROOTS(\+)?=' "$all")" = 'TEST_ROOTS=(scripts/dev "${_ta_layer_prefix}agents/scripts/core" "${_ta_layer_prefix}agents/scripts/project")' ]
    [ "$(grep -E '^for root in ' "$par")" = 'for root in scripts/dev "${LAYER_PREFIX}agents/scripts/core" "${LAYER_PREFIX}agents/scripts/project"; do' ]
    [ "$(grep -E '(^|[^_])TESTS\+?=\(|TESTS < ' "$all" | head -n 1)" = "mapfile -t TESTS < <(find \"\${SEARCH_ROOTS[@]}\" $glob" ]
    [ "$(grep -E 'SUITES < ' "$par")" = "mapfile -t SUITES < <(find \"\${ROOTS[@]}\" $glob" ]
    # Nothing but --filter may change the list after it is built.
    [ "$(grep -cE '(^|[^_A-Z])TESTS(\+)?=' "$all")" -eq 1 ]
}

@test "suites run at the same time, each in its own checkout and TMPDIR" {
    # Each of the two waits until the other has started, so one after the other cannot pass.
    export MEET="$BATS_TEST_TMPDIR/meet"
    mkdir "$MEET"
    for me in left right; do
        _suite "$DEV/test-meet-$me.sh" "touch \"\$MEET/$me\"; pwd > \"\$MEET/$me.pwd\"; echo \"\$TMPDIR\" > \"\$MEET/$me.tmp\"
echo x > written-by-suite
for _ in \$(seq 100); do [ -e \"\$MEET/left\" ] && [ -e \"\$MEET/right\" ] && { echo 'Passed: 1  Failed: 0'; exit 0; }; sleep 0.1; done
echo 'Passed: 0  Failed: 1'; exit 1"
    done
    _parallel --jobs 5
    [ "$status" -eq 0 ]
    [ "$(cat "$MEET/left.pwd")" != "$(cat "$MEET/right.pwd")" ]
    [ "$(cat "$MEET/left.tmp")" != "$(cat "$MEET/right.tmp")" ]
    [ "$(basename "$(cat "$MEET/left.pwd")")" = "Host Repo" ]
    # The caller's checkout stays as it was, and the copies are gone.
    [ ! -e "$TREE/written-by-suite" ]
    [ -z "$(ls -A "$TMPDIR")" ]
}

@test "a layer suite gets its worker's copy as project and layer root" {
    _suite "$CORE/test-roots-bats.sh" 'echo "layer=$AGENT_LAYER_ROOT"; echo "project=$PROJECT_ROOT"; echo "tree=$PWD"; echo "Passed: 1  Failed: 0"'
    _suite "$PROJECT/test-roots-gate.sh" 'echo "gate-project=$PROJECT_ROOT"; echo "gate-tree=$PWD"; echo "Passed: 1  Failed: 0"'
    _parallel --jobs 2
    [ "$status" -eq 0 ]
    tree="$(sed -n 's/^tree=//p' <<<"$output")"
    [ "$tree" != "$TREE" ]
    grep -qxF "layer=$tree/agent-layer" <<<"$output"
    grep -qxF "project=$tree/agent-layer" <<<"$output"
    [ "$(sed -n 's/^gate-project=//p' <<<"$output")" = "$(sed -n 's/^gate-tree=//p' <<<"$output")" ]
}

@test "a run in which no test passed is red" {
    rm "$DEV/test-one.sh" "$CORE/test-two-bats.sh" "$PROJECT/test-three.sh"
    _suite "$DEV/test-needs-exe.sh" 'exit 2'
    _parallel
    [ "$status" -eq 1 ]
    grep -q 'no test passed, so nothing was checked' <<<"$output"
}

@test "usage errors and a checkout without suites exit 2" {
    for args in "--jobs 0" "--jobs=x" "--jobs=" "--jobs" "--ci"; do
        # shellcheck disable=SC2086  # the words are separate arguments
        _parallel $args
        [ "$status" -eq 2 ]
    done
    rm "$DEV/test-one.sh" "$CORE/test-two-bats.sh" "$PROJECT/test-three.sh"
    _parallel
    [ "$status" -eq 2 ]
}

@test "the required CI job runs the parallel runner and masks nothing" {
    wf="$REPO_ROOT/.github/workflows/agentic-selftests.yml"
    [ "$(grep -cE '^ +run: bash scripts/dev/run-selftests-parallel\.sh$' "$wf")" -eq 1 ]
    [ "$(grep -cE '^    name: Agentic self-tests \(bats\)$' "$wf")" -eq 1 ]
    [ "$(grep -cE 'continue-on-error|^ +(- )?if:' "$wf")" -eq 0 ]
    [ "$(grep -cE '^    timeout-minutes: 40$' "$wf")" -eq 1 ]
}
