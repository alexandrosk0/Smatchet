#!/usr/bin/env bats
# Verdict logic of scripts/publish/run-release-ui-suite.sh, against a stand-in exe that prints
# the `ui_test.run` envelope it is told to. What is pinned: an attempt in which a test failed is
# a result and is never retried; only an attempt that ran no test is retried.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SUITE="$REPO_ROOT/scripts/publish/run-release-ui-suite.sh"
    W="$BATS_TEST_TMPDIR"
    EXE="$W/Smatchet.exe"
    # Each call prints the next line of $W/script (the last line repeats) and counts itself.
    cat > "$EXE" <<'SH'
#!/usr/bin/env bash
dir="$(dirname "$0")"
n="$(cat "$dir/calls" 2>/dev/null || echo 0)"; n=$((n + 1)); echo "$n" > "$dir/calls"
line="$(sed -n "${n}p" "$dir/script")"; [ -n "$line" ] || line="$(tail -n 1 "$dir/script")"
rc="${line%% *}"; counts="${line#* }"
if [ "$counts" != none ]; then
    printf '{"command":"ui_test.run","data":{"failed":%s,"passed":%s},"ok":true}\n' "${counts#* }" "${counts%% *}"
fi
exit "$rc"
SH
    chmod +x "$EXE"
    export PYTHON=python3 RELEASE_UI_ATTEMPTS=3 RELEASE_UI_ATTEMPT_SECS=20
}

_calls() { cat "$W/calls"; }

@test "all tests passed: OK after one attempt" {
    echo "0 12 0" > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$(_calls)" -eq 1 ]
}

@test "every executed test failed: a failure, not retried into a later pass" {
    printf '1 0 3\n0 12 0\n' > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [ "$(_calls)" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"status=fail passed=0 failed=3"* ]]
}

@test "some tests failed: a failure after one attempt" {
    printf '1 10 2\n0 12 0\n' > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ]
    [ "$(_calls)" -eq 1 ]
}

@test "an attempt that ran no test is retried, and a later pass counts" {
    printf '1 none\n1 0 0\n0 12 0\n' > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$(_calls)" -eq 3 ]
}

@test "no attempt ever ran a test: refused, never a pass" {
    echo "0 none" > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ]
    [ "$(_calls)" -eq 3 ]
    [[ "$output" == *"never ran"* ]]
}

@test "all passed but the exe exited non-zero: a failure" {
    echo "3 12 0" > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ]
    [ "$(_calls)" -eq 1 ]
}
