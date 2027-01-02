#!/usr/bin/env bats
# tests/bats/run_doctest_shards.bats
# ----------------------------------------------------------------------------
# Pins scripts/ci/run-doctest-shards.py, the two MSVC rig steps of
# sanitizer-nightly.yml that call it, and the one of build-and-test.yml.
#
# The defect this guards (Issue #3400, runs 51936581342 / 52097766894 /
# 52297487899): the instrumented rig ran as one process, grew past the step's
# 20-minute limit, and was stopped in the middle of its tests. A stopped step
# prints no summary, so the lane filed "HARNESS BREAK ... reached no verdict"
# three nights running and nothing in the run said that time was the cause or
# which test cases cost it. #3465 doubled the limit; the rig kept growing about
# two minutes a day towards the new one.
#
# What must hold:
#   - the runner ends every run with `doctest-shards: verdict=...`, and a rig
#     that is still running at the limit is `time-limit`, never silence;
#   - a run passes only when every case reported an end and the ranges add up;
#   - the workflow gives the runner a limit below the step's own, so the runner
#     speaks first, and files a time-limit Issue under its own title;
#   - the per-PR job does the same: as one process the rig took 45 minutes there, and
#     the job's limit cancelled a pull request in which no test had failed.
#
# The rig is a stub that prints what doctest 2.4.11 prints with --duration=true.
#
# selftest: asserts-failure — the stub modes assert each failure is reported,
# and a scratch workflow that holds the defect is refused.
#
# Requires: bash, python3 (PyYAML for the workflow cases), bats.
# ----------------------------------------------------------------------------

# Empty until set: teardown deletes it, also when setup skips.
SANDBOX=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SUT="$REPO_ROOT/scripts/ci/run-doctest-shards.py"
    NIGHTLY="$REPO_ROOT/.github/workflows/sanitizer-nightly.yml"
    PER_PR="$REPO_ROOT/.github/workflows/build-and-test.yml"
    PY="$(command -v python3 || command -v python || true)"
    [ -n "$PY" ] || { echo "python3/python is required" >&2; return 1; }
    SANDBOX="$(mktemp -d "${BATS_TMPDIR:-/tmp}/doctest-shards.XXXXXX")"
    RIG="$SANDBOX/FakeTests"
    # STUB_TOTAL cases. STUB_MODE picks what case STUB_AT does: fail, hang, die (exit
    # without a summary), asan (a report, then exit), mute (no end line), empty (stop
    # there with a summary and exit 0), quiet (no summary), grown (the summary names
    # one case more than --count did), extra (one end line too many), rmroot (delete STUB_DOOMED,
    # the folder the temp folders are made in), or nothing.
    cat > "$RIG" <<'EOF'
#!/usr/bin/env bash
set -u
total="${STUB_TOTAL:-40}"; mode="${STUB_MODE:-pass}"; at="${STUB_AT:-0}"
first=1; last="$total"; count=0
for arg in "$@"; do
    case "$arg" in
        --count) count=1 ;;
        --first=*) first="${arg#--first=}" ;;
        --last=*) last="${arg#--last=}" ;;
    esac
done
echo '[doctest] doctest version is "2.4.11"'
if [ "$count" -eq 1 ]; then
    [ "$mode" = "nocount" ] && exit 0
    echo "[doctest] unskipped test cases passing the current filters: $total"
    exit 0
fi
[ -n "${STUB_TEMP_LOG:-}" ] && echo "$TMPDIR" >> "$STUB_TEMP_LOG"
failed=0; nosummary=0
for i in $(seq "$first" "$last"); do
    if [ "$i" -eq "$at" ]; then
        case "$mode" in
            hang) sleep 60 ;;
            die) exit 3 ;;
            empty) break ;;
            quiet) nosummary=1 ;;
            grown) total=$((total + 1)) ;;
            extra) printf '0.001000 s: a case outside the range\n' ;;
            rmroot) rm -rf "${STUB_DOOMED:?}" ;;
            asan) echo "==1==ERROR: AddressSanitizer: heap-use-after-free on address 0x1"; exit 1 ;;
            mute) continue ;;
            fail)
                failed=1
                echo "==============================================================================="
                echo "stub.test.cpp($i):"
                echo "TEST CASE:  case $i"
                echo
                echo "stub.test.cpp($i): ERROR: CHECK( false ) is NOT correct!"
                echo
                ;;
            message)
                echo "==============================================================================="
                echo "stub.test.cpp($i):"
                echo "TEST CASE:  case $i"
                echo
                echo "stub.test.cpp($i): MESSAGE: kept with its header"
                echo
                echo "0.250000 s: case $i"
                continue
                ;;
        esac
    fi
    echo "==============================================================================="
    echo "stub.test.cpp($i):"
    echo "TEST SUITE: stub"
    echo "TEST CASE:  case $i"
    echo
    echo "DEEPEST SUBCASE STACK REACHED (DIFFERENT FROM THE CURRENT ONE):"
    echo "  a subcase"
    echo
    printf '0.%03d000 s: case %d\n' "$i" "$i"
done
[ "$nosummary" -eq 1 ] && exit 0
echo "==============================================================================="
echo "[doctest] test cases: $total | $((total - failed)) passed | $failed failed | 0 skipped"
exit "$failed"
EOF
    chmod +x "$RIG"
    export STUB_TOTAL=40
}

teardown() {
    [ -z "${SANDBOX:-}" ] || rm -rf "$SANDBOX"
}

# The stub rig is a bash script, which Windows cannot start as a process.
needs_posix_stub() {
    case "$(uname -s)" in
        MINGW* | MSYS* | CYGWIN*) skip "the stub rig is a script; Windows cannot spawn it as a process" ;;
    esac
}

# The last line of the output is the verdict line.
_verdict() { printf '%s\n' "$output" | tail -n 1; }

@test "every case in every range ran: verdict passed, exit 0" {
    needs_posix_stub
    run "$PY" "$SUT" "$RIG" --jobs 2 --shards 5
    [ "$status" -eq 0 ]
    [ "$(_verdict)" = "doctest-shards: verdict=passed" ]
    [[ "$output" == *"40 of 40 test cases ran in 5 shards, 2 at a time"* ]]
    [[ "$output" == *"::group::cases 1-8: passed"* ]]
    [[ "$output" == *"::group::cases 33-40: passed"* ]]
}

@test "a passed range is printed without the per-case blocks of --duration" {
    needs_posix_stub
    STUB_MODE=message STUB_AT=3 run "$PY" "$SUT" "$RIG" --jobs 1 --shards 1
    [ "$status" -eq 0 ]
    [[ "$output" != *"TEST CASE:  case 2"* ]]
    [[ "$output" != *"DEEPEST SUBCASE"* ]]
    # A case that printed something keeps its header, so the message can be placed.
    [[ "$output" == *"TEST CASE:  case 3"* ]]
    [[ "$output" == *"MESSAGE: kept with its header"* ]]
}

@test "the slowest cases are listed, slowest first" {
    needs_posix_stub
    run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 0 ]
    slowest="$(printf '%s\n' "$output" | grep -A 1 '^Slowest cases:' | tail -n 1)"
    [[ "$slowest" == *"case 40"* ]]
}

@test "each range gets a temp folder of its own" {
    needs_posix_stub
    STUB_TEMP_LOG="$SANDBOX/temps" run "$PY" "$SUT" "$RIG" --jobs 3 --shards 6
    [ "$status" -eq 0 ]
    [ "$(sort -u "$SANDBOX/temps" | wc -l)" -eq 6 ]
    # And removes it afterwards.
    while read -r dir; do [ ! -e "$dir" ]; done < "$SANDBOX/temps"
}

@test "a rig still running at the time limit: verdict time-limit, the range is named" {
    needs_posix_stub
    STUB_MODE=hang STUB_AT=12 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4 --timeout-minutes 0.03
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=time-limit" ]
    [[ "$output" == *"::error::cases 11-20: still running at the time limit, 1 of 10 cases finished (repeat with --first=11 --last=20)"* ]]
    # What the stopped range printed before the limit is not lost.
    [[ "$output" == *"0.011000 s: case 11"* ]]
}

@test "a range that had not started at the time limit is time-limit too, not a pass" {
    needs_posix_stub
    STUB_MODE=hang STUB_AT=1 run "$PY" "$SUT" "$RIG" --jobs 1 --shards 2 --timeout-minutes 0.03
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=time-limit" ]
    [[ "$output" == *"::error::cases 21-40: not started before the time limit"* ]]
}

@test "a failed test case: verdict test-failure, the range's output is printed whole" {
    needs_posix_stub
    STUB_MODE=fail STUB_AT=7 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=test-failure" ]
    [[ "$output" == *"ERROR: CHECK( false ) is NOT correct!"* ]]
    [[ "$output" == *"::error::cases 1-10: exit code 1 (repeat with --first=1 --last=10)"* ]]
}

@test "a range that dies without a summary: verdict no-verdict" {
    needs_posix_stub
    STUB_MODE=die STUB_AT=25 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
    [[ "$output" == *"::error::cases 21-30: exit code 3"* ]]
}

@test "a sanitizer report is printed whole for the caller to find" {
    needs_posix_stub
    STUB_MODE=asan STUB_AT=25 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
    [[ "$output" == *"ERROR: AddressSanitizer: heap-use-after-free"* ]]
}

@test "a range that exits 0 but reports fewer ends than cases is not a pass" {
    needs_posix_stub
    STUB_MODE=mute STUB_AT=33 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
    [[ "$output" == *"::error::cases 31-40: 9 of 10 cases reported an end"* ]]
}

@test "a range that ran none of its cases, lost its summary, or ran a case too many is not a pass" {
    needs_posix_stub
    STUB_MODE=empty STUB_AT=11 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
    [[ "$output" == *"::error::cases 11-20: 0 of 10 cases reported an end"* ]]
    STUB_MODE=quiet STUB_AT=15 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
    [[ "$output" == *"::error::cases 11-20: exit code 0 without doctest's summary"* ]]
    STUB_MODE=grown STUB_AT=15 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
    [[ "$output" == *"::error::cases 11-20: its summary names 41 test cases, --count named 40"* ]]
    STUB_MODE=extra STUB_AT=15 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
    [[ "$output" == *"::error::cases 11-20: 11 of 10 cases reported an end"* ]]
}

@test "the ranges come from the rig's own count, so a rig that grew is covered whole" {
    needs_posix_stub
    STUB_TOTAL=43 run "$PY" "$SUT" "$RIG" --jobs 2 --shards 4
    [ "$status" -eq 0 ]
    [[ "$output" == *"43 of 43 test cases ran in 4 shards"* ]]
    [[ "$output" == *"::group::cases 33-43: passed"* ]]
}

@test "no-verdict outranks time-limit, which outranks test-failure" {
    needs_posix_stub
    # Range 1 fails a test, range 2 hangs: time-limit.
    cat > "$SANDBOX/both" <<EOF
#!/usr/bin/env bash
case "\$*" in
    *--first=1\ *) STUB_MODE=fail STUB_AT=2 exec "$RIG" "\$@" ;;
    *--first=21\ *) STUB_MODE=\${SECOND:-hang} STUB_AT=22 exec "$RIG" "\$@" ;;
    *) exec "$RIG" "\$@" ;;
esac
EOF
    chmod +x "$SANDBOX/both"
    run "$PY" "$SUT" "$SANDBOX/both" --jobs 2 --shards 2 --timeout-minutes 0.03
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=time-limit" ]
    SECOND=die run "$PY" "$SUT" "$SANDBOX/both" --jobs 2 --shards 2
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
}

@test "a range that cannot be run still ends in a verdict, and the other ranges are printed" {
    needs_posix_stub
    mkdir "$SANDBOX/temproot"
    TMPDIR="$SANDBOX/temproot" STUB_DOOMED="$SANDBOX/temproot" STUB_MODE=rmroot STUB_AT=1 run "$PY" "$SUT" "$RIG" --jobs 1 --shards 4
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
    [[ "$output" == *"::group::cases 1-10: passed"* ]]
    [[ "$output" == *"::error::cases 11-20: could not be run or read: "* ]]
    [[ "$output" == *"::error::cases 31-40: could not be run or read: "* ]]
    [[ "$output" != *"Traceback"* ]]
}

@test "a rig that names no test cases, or does not start, is no-verdict and runs nothing" {
    needs_posix_stub
    STUB_MODE=nocount run "$PY" "$SUT" "$RIG"
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
    [[ "$output" == *"--count exited 0 and named no test cases"* ]]
    run "$PY" "$SUT" "$SANDBOX/missing.exe"
    [ "$status" -eq 1 ]
    [ "$(_verdict)" = "doctest-shards: verdict=no-verdict" ]
}

@test "a passed run that used most of its limit warns; the totals reach the step summary" {
    needs_posix_stub
    # One percent of one minute is 0.6 s; the stub's ranges take a second.
    cat > "$SANDBOX/slow" <<SLOW
#!/usr/bin/env bash
case "\$*" in *--count*) ;; *) sleep 1 ;; esac
exec "$RIG" "\$@"
SLOW
    chmod +x "$SANDBOX/slow"
    GITHUB_STEP_SUMMARY="$SANDBOX/summary" \
        run "$PY" "$SUT" "$SANDBOX/slow" --jobs 2 --shards 2 --timeout-minutes 1 --warn-at-percent 1
    [ "$status" -eq 0 ]
    [[ "$output" == *"::warning::slow used "*" of its 1 minutes"* ]]
    [ "$(_verdict)" = "doctest-shards: verdict=passed" ]
    grep -qF '### slow: passed' "$SANDBOX/summary"
    grep -qF '40 of 40 test cases ran in 2 shards' "$SANDBOX/summary"
    grep -qE '^ +0\.0 s  case 40$' "$SANDBOX/summary"
    # A run with room to spare does not warn.
    run "$PY" "$SUT" "$SANDBOX/slow" --jobs 2 --shards 2 --timeout-minutes 1
    [ "$status" -eq 0 ]
    [[ "$output" != *"::warning::"* ]]
}

@test "usage errors exit 2" {
    run "$PY" "$SUT" "$RIG" --jobs 0
    [ "$status" -eq 2 ]
    run "$PY" "$SUT" "$RIG" --timeout-minutes 0
    [ "$status" -eq 2 ]
    run "$PY" "$SUT" "$RIG" --warn-at-percent 101
    [ "$status" -eq 2 ]
    run "$PY" "$SUT"
    [ "$status" -eq 2 ]
}

# ---- the workflow ----------------------------------------------------------

# Prints one problem per line for a sanitizer-nightly.yml; nothing when it holds.
_lint_nightly() {
    "$PY" - "$1" <<'EOF'
import re, sys, yaml

jobs = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]
RUNNER = re.compile(r"python \S*scripts/ci/run-doctest-shards\.py tests/SmatchetTests\.exe\b[^\n]*")
# The whole line: options, both streams into tee, and nothing before it or after the log's name.
WHOLE = re.compile(r"python [\w./-]+ tests/SmatchetTests\.exe(?: --[a-z-]+ \d+)+ 2>&1 \| tee [\w./-]+")
ALONE = re.compile(r"^\s*(?:\S+=\S*\s+)*\./tests/SmatchetTests\.exe\b", re.MULTILINE)
# The MSVC jobs that run SmatchetTests, and whether the job files its Issue by verdict.
for name, by_verdict in (("sanitizer-nightly-rig", True), ("sanitizer-nightly-all-features", False)):
    job = jobs.get(name) or {}
    steps = job.get("steps") or []
    scripts = [str(s.get("run") or "") for s in steps]
    if any(ALONE.search(script) for script in scripts):
        print(f"{name}: the rig is run as one process")
    runs = [s for s, script in zip(steps, scripts) if RUNNER.search(script)]
    if len(runs) != 1:
        print(f"{name}: the rig is not run through scripts/ci/run-doctest-shards.py in exactly one step "
              f"(found {len(runs)})")
        continue
    step = runs[0]
    call = RUNNER.search(step["run"])
    # The step's script is two lines and no more: anything around the runner's line (a comment
    # sign, `!`, `set +e`, `|| true`, a later command) can hide its exit code or leave it out.
    lines = [line.strip() for line in step["run"].splitlines() if line.strip()]
    if len(lines) != 2 or lines[0] != "set -o pipefail" or not WHOLE.fullmatch(lines[1]):
        print(f"{name}: the rig step's script is not `set -o pipefail` and then "
              "`python <runner> tests/SmatchetTests.exe <options> 2>&1 | tee <log>`, and nothing else")
    limit = re.search(r"--timeout-minutes (\d+)\b", call.group(0))
    step_limit, job_limit = step.get("timeout-minutes"), job.get("timeout-minutes")
    if not limit:
        print(f"{name}: the runner is given no --timeout-minutes")
    elif not isinstance(step_limit, int) or int(limit.group(1)) >= step_limit:
        print(f"{name}: the runner's limit ({limit.group(1)}) is not below the step's ({step_limit}), "
              "so the step is stopped first and prints no verdict")
    if not isinstance(step_limit, int) or not isinstance(job_limit, int) or step_limit >= job_limit:
        print(f"{name}: the step's limit ({step_limit}) is not below the job's ({job_limit}); "
              "a cancelled job files no Issue")
    # Neither the step nor its job may be switched off or have its failure ignored.
    for what, holder in (("rig step", step), ("job", job)):
        for key in ("if", "continue-on-error"):
            if key in holder:
                print(f"{name}: the {what} has `{key}`, which can leave the rig unrun or its failure unseen")
    if not by_verdict:
        continue
    filing = [str(s.get("run") or "") for s in steps if s.get("name") == "Open or update issue on failure"]
    script = filing[0] if len(filing) == 1 else ""
    order = [script.find(token) for token in (
        "'ERROR: AddressSanitizer'",
        "'^doctest-shards: verdict=time-limit'",
        'title="Sanitizer nightly TIME LIMIT (',
        "'^doctest-shards: verdict=test-failure'",
        'title="Sanitizer nightly HARNESS BREAK (',
    )]
    if -1 in order or order != sorted(order):
        print(f"{name}: the Issue step does not tell a sanitizer report, a time limit, a test failure "
              "and no verdict apart, in that order")
EOF
}

@test "the MSVC rig jobs run the rig through the runner, with its limit below the step's" {
    "$PY" -c 'import yaml' 2>/dev/null || skip "PyYAML unavailable"
    run _lint_nightly "$NIGHTLY"
    [ "$status" -eq 0 ]
    [ -z "$output" ]
}

@test "selftest: a workflow that holds the defect is refused" {
    "$PY" -c 'import yaml' 2>/dev/null || skip "PyYAML unavailable"
    # The runner's limit raised to the step's: the step would be stopped without a verdict.
    sed -E 's/(run-doctest-shards\.py tests\/SmatchetTests\.exe .*--timeout-minutes) [0-9]+/\1 999/' \
        "$NIGHTLY" > "$SANDBOX/limit.yml"
    run _lint_nightly "$SANDBOX/limit.yml"
    [ "$status" -eq 0 ]
    [[ "$output" == *"sanitizer-nightly-rig: the runner's limit (999) is not below the step's"* ]]
    [[ "$output" == *"sanitizer-nightly-all-features: the runner's limit (999) is not below the step's"* ]]
    # The rig back to one process.
    sed -E 's/python \S*run-doctest-shards\.py (tests\/SmatchetTests\.exe)[^|]*/.\/\1 2>\&1 /' \
        "$NIGHTLY" > "$SANDBOX/single.yml"
    run _lint_nightly "$SANDBOX/single.yml"
    [[ "$output" == *"sanitizer-nightly-rig: the rig is run as one process"* ]]
    [[ "$output" == *"sanitizer-nightly-rig: the rig is not run through scripts/ci/run-doctest-shards.py"* ]]
    # The runner's exit code thrown away.
    sed -E 's/(tee \.\.\/\.\.\/rig-msvc-asan\.log)$/\1 || true/' "$NIGHTLY" > "$SANDBOX/masked.yml"
    run _lint_nightly "$SANDBOX/masked.yml"
    [[ "$output" == *"sanitizer-nightly-rig: the rig step's script is not"* ]]
    [[ "$output" != *"sanitizer-nightly-all-features"* ]]
    # The same without a space, the line commented out, negated, or run with errors ignored.
    local edit
    for edit in 's/(tee \.\.\/\.\.\/rig-msvc-asan\.log)$/\1||true/' \
                's/^( +)(python \S*run-doctest-shards\.py .*rig-msvc-asan\.log)$/\1# \2/' \
                's/^( +)(python \S*run-doctest-shards\.py .*rig-msvc-asan\.log)$/\1! \2/' \
                's/^( +)(python \S*run-doctest-shards\.py .*rig-msvc-asan\.log)$/\1set +e\n\1\2\n\1echo done/'; do
        sed -E "$edit" "$NIGHTLY" > "$SANDBOX/edited.yml"
        run cmp -s "$NIGHTLY" "$SANDBOX/edited.yml"
        [ "$status" -ne 0 ]
        run _lint_nightly "$SANDBOX/edited.yml"
        [[ "$output" == *"sanitizer-nightly-rig: the rig"* ]]
    done
    # The step or the job switched off, or its failure ignored.
    for edit in 's/^( +)(- name: Run the instrumented doctest rig \(ASan\))$/\1\2\n\1  if: false/' \
                's/^( +)(- name: Run the instrumented doctest rig \(ASan\))$/\1\2\n\1  continue-on-error: true/' \
                's/^(  sanitizer-nightly-rig:)$/\1\n    if: false/' \
                's/^(  sanitizer-nightly-rig:)$/\1\n    continue-on-error: true/'; do
        sed -E "$edit" "$NIGHTLY" > "$SANDBOX/edited.yml"
        run cmp -s "$NIGHTLY" "$SANDBOX/edited.yml"
        [ "$status" -ne 0 ]
        run _lint_nightly "$SANDBOX/edited.yml"
        [[ "$output" == *"sanitizer-nightly-rig: the "*" has \`"* ]]
    done
    # The time-limit branch gone from the Issue step.
    grep -vF 'verdict=time-limit' "$NIGHTLY" > "$SANDBOX/nobranch.yml"
    run _lint_nightly "$SANDBOX/nobranch.yml"
    [[ "$output" == *"sanitizer-nightly-rig: the Issue step does not tell"* ]]
}

# Prints one problem per line for the per-PR job of a build-and-test.yml; nothing when it holds.
_lint_per_pr() {
    "$PY" - "$1" <<'EOF'
import re, sys, yaml

job = yaml.safe_load(open(sys.argv[1], encoding="utf-8"))["jobs"]["sanitizer-asan"]
steps = job["steps"]
# The build took up to 25 minutes, and the steps before it up to 2.
BEFORE_RIG = 27
WHOLE = re.compile(r"python \.\./\.\./scripts/ci/run-doctest-shards\.py tests/SmatchetTests\.exe"
                   r" --jobs (\d+) --shards (\d+) --timeout-minutes (\d+) 2>&1 \| tee \.\./\.\./(rig-msvc-asan\.log)")
runs = [s for s in steps if "SmatchetTests.exe" in str(s.get("run") or "")]
if len(runs) != 1:
    print(f"the rig is not run in exactly one step (found {len(runs)})")
    sys.exit()
step = runs[0]
# Two lines and no more: an added filter, `|| true` or a later command could drop cases or hide the exit code.
lines = [line.strip() for line in step["run"].splitlines() if line.strip()]
call = WHOLE.fullmatch(lines[1]) if len(lines) == 2 and lines[0] == "set -o pipefail" else None
if not call:
    print("the rig step's script is not `set -o pipefail` and the runner's line, and nothing else")
    sys.exit()
jobs, shards, limit = (int(call.group(n)) for n in (1, 2, 3))
if not 1 < jobs <= shards:
    print(f"{jobs} ranges at a time out of {shards} do not run side by side")
step_limit, job_limit = step.get("timeout-minutes"), job.get("timeout-minutes")
if not isinstance(step_limit, int) or limit >= step_limit:
    print(f"the runner's limit ({limit}) is not below the step's ({step_limit}), so it prints no verdict")
elif BEFORE_RIG + step_limit > job_limit:
    print(f"the step's limit ({step_limit}) after a {BEFORE_RIG}-minute build is past the job's ({job_limit}), "
          "which cancels the job without a verdict")
if "if" in step:
    print("the rig step has `if`, which can leave the rig unrun")
if job.get("if") != "${{ needs.changes.outputs.source_core_cpp == 'true' }}":
    print("the job's `if` is not the one of the sanitizer lanes, and a skipped check counts as passed")
if "continue-on-error" in job:
    print("the job's failure is ignored")
if step.get("id") != "rig_asan":
    print("the rig step's id is not `rig_asan`, which the warning about the label reads")
if step.get("continue-on-error") not in (None, "${{ steps.oob.outputs.oob == '1' }}"):
    print("the rig step's failure is ignored without the label")
report = re.compile(r"grep [^\n|]*'ERROR: AddressSanitizer' " + re.escape(call.group(4)) + r"(?=\s)")
if not any(report.search(str(s.get("run") or "")) for s in steps):
    print("no step that shows the sanitizer report reads the rig's log")
EOF
}

@test "the per-PR MSVC rig runs through the runner, which ends before the step and the job do" {
    "$PY" -c 'import yaml' 2>/dev/null || skip "PyYAML unavailable"
    run _lint_per_pr "$PER_PR"
    echo "$output"
    [ "$status" -eq 0 ]
    [ -z "$output" ]
}

@test "selftest: a per-PR job that holds the defect is refused" {
    "$PY" -c 'import yaml' 2>/dev/null || skip "PyYAML unavailable"
    local line='python \S*run-doctest-shards\.py tests\/SmatchetTests\.exe' edit want
    while IFS='|' read -r edit want; do
        sed -E "${edit//LINE/$line}" "$PER_PR" > "$SANDBOX/edited.yml"
        run cmp -s "$PER_PR" "$SANDBOX/edited.yml"
        [ "$status" -ne 0 ] || { echo "no edit: $edit"; false; }
        run _lint_per_pr "$SANDBOX/edited.yml"
        [[ "$output" == *"$want"* ]] || { echo "$edit: $output"; false; }
    done <<'EOF'
s/LINE .*$/.\/tests\/SmatchetTests.exe/|script is not
s/(LINE) /\1 --test-case-exclude=x /|script is not
s/(LINE .*)$/\1; true/|script is not
s/(LINE --jobs) [0-9]+/\1 1/|do not run side by side
s/(LINE .*--timeout-minutes) [0-9]+/\1 999/|is not below the step's
s/^( +)(- name: Run sanitized doctest rig \(ASan\))$/\1\2\n\1  if: false/|has `if`
s/(ERROR: AddressSanitizer.) rig-msvc-asan\.log/\1 LastTest.log/|reads the rig's log
s/^( +)id: rig_asan$/\1id: rig/|id is not `rig_asan`
s/^(  sanitizer-asan:)$/\1\n    continue-on-error: true/|the job's failure is ignored
/^  sanitizer-asan:$/,/^    runs-on:/s/^(    if:) .*$/\1 false/|the job's `if` is not
EOF
    # The job's limit back to where the build and the rig no longer fit in it.
    "$PY" - "$PER_PR" "$SANDBOX/short.yml" <<'EOF'
import re, sys
text = open(sys.argv[1], encoding="utf-8").read()
head, job = text.split("\n  sanitizer-asan:\n")
open(sys.argv[2], "w", encoding="utf-8").write(
    head + "\n  sanitizer-asan:\n" + re.sub(r"(\n    timeout-minutes:) \d+", r"\1 45", job, count=1))
EOF
    run _lint_per_pr "$SANDBOX/short.yml"
    [[ "$output" == *"is past the job's (45)"* ]]
}
