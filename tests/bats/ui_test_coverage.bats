#!/usr/bin/env bats
# tests/bats/ui_test_coverage.bats
# ----------------------------------------------------------------------------
# scripts/ci/ui-test-coverage.py fails when a UI test skipped in every CI lane.
#
# selftest: asserts-failure — a test no lane ran, a stale list line and unusable records
# are asserted to fail.
#
# Requires: bash, python3 (or python), bats.
# ----------------------------------------------------------------------------

# Empty until set: teardown deletes it, also when setup skips or fails.
SANDBOX=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SUT="$REPO_ROOT/scripts/ci/ui-test-coverage.py"
    PY="$(command -v python3 || command -v python || true)"
    [ -n "$PY" ] || { echo "python3/python is required" >&2; return 1; }
    SANDBOX="$(mktemp -d "${BATS_TMPDIR:-/tmp}/ui-test-coverage.XXXXXX")"
    RECORDS="$SANDBOX/records"
    ALLOW="$SANDBOX/allow.txt"
    mkdir -p "$RECORDS/lane-one" "$RECORDS/lane-two"
    : >"$ALLOW"
}

teardown() {
    if [ -n "$SANDBOX" ]; then rm -rf "$SANDBOX"; fi
}

# record <filter> <ran> <skipped> [failed]: each list is the inside of a JSON array.
record() { printf '{"failed":[%s],"filter":"%s","ran":[%s],"skipped":[%s]}\n' "${4:-}" "$1" "$2" "$3"; }

check() { run "$PY" "$SUT" --records "$RECORDS" --allow "$ALLOW"; }

@test "a test that skips in one lane and runs in another passes" {
    record "" '"A/one"' '"B/two"' >"$RECORDS/lane-one/all.json"
    record "B" '"B/two"' '' >"$RECORDS/lane-two/b.json"
    check
    [ "$status" -eq 0 ]
    [[ "$output" == *"2 tests, 2 ran in a lane, 0 listed"* ]]
}

@test "a test that skips in every lane fails and is named" {
    record "" '"A/one"' '"B/two","C/three"' >"$RECORDS/lane-one/all.json"
    record "B" '"B/two"' '"C/three"' >"$RECORDS/lane-two/b.json"
    check
    [ "$status" -eq 1 ]
    [[ "$output" == *"C/three skips in every lane"* ]]
    [[ "$output" != *"B/two skips"* ]]
}

@test "a record cut off in the middle is ignored, not fatal" {
    record "" '"A/one"' '"B/two"' >"$RECORDS/lane-one/all.json"
    printf '{"failed":[],"filter":"B","ran":["B/tw\377' >"$RECORDS/lane-two/b.json"
    check
    [ "$status" -eq 1 ]
    [[ "$output" == *"b.json is not whole"* ]]
    [[ "$output" == *"B/two skips in every lane"* ]]
}

@test "a listed test may skip everywhere, with a reason" {
    record "" '"A/one"' '"C/three"' >"$RECORDS/lane-one/all.json"
    printf '# comment\n\nC/three  # needs a microphone\n' >"$ALLOW"
    check
    [ "$status" -eq 0 ]
    printf 'C/three\n' >"$ALLOW"
    check
    [ "$status" -eq 2 ]
    [[ "$output" == *"has no reason"* ]]
}

@test "a listed test that ran, or is gone, fails" {
    record "" '"A/one"' '' >"$RECORDS/lane-one/all.json"
    printf 'A/one # was skipped once\nZ/gone # renamed\n' >"$ALLOW"
    check
    [ "$status" -eq 1 ]
    [[ "$output" == *"A/one is listed"*"and ran"* ]]
    [[ "$output" == *"Z/gone is listed"*"is no test"* ]]
}

@test "a test that only ever failed did not run" {
    # A collapsed attempt fails tests that skip in the attempt after it.
    record "" '"A/one"' '' '"B/two"' >"$RECORDS/lane-one/1.json"
    record "" '"A/one"' '"B/two"' >"$RECORDS/lane-one/2.json"
    check
    [ "$status" -eq 1 ]
    [[ "$output" == *"B/two skips in every lane"* ]]
}

@test "a test only a filtered run knows is checked too" {
    record "" '"A/one"' '' >"$RECORDS/lane-one/all.json"
    record "D" '' '"D/four"' >"$RECORDS/lane-two/d.json"
    check
    [ "$status" -eq 1 ]
    [[ "$output" == *"D/four skips in every lane"* ]]
}

@test "records without the full run, without the lists or without anything are refused" {
    check
    [ "$status" -eq 2 ]
    record "B" '"B/two"' '' >"$RECORDS/lane-two/b.json"
    check
    [ "$status" -eq 2 ]
    [[ "$output" == *"no record of the run without a filter"* ]]
    printf '{"filter":"","ran":["A/one"]}\n' >"$RECORDS/lane-one/all.json"
    check
    [ "$status" -eq 2 ]
    [[ "$output" == *"no record of a UI test run"* ]]
}
