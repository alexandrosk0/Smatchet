#!/usr/bin/env bats
# tests/bats/bucket_e_parse_counts.bats
# ----------------------------------------------------------------------------
# Pins scripts/ci/bucket-e-parse-counts.py, the per-attempt count reader of the
# `Bucket-E UI tests (Mesa headless GL)` step in build-and-test.yml.
#
# The defect this guards (tooling 2026-12-05-bucket-e-clean-attempt-treated-as-
# collapse, PR #2596 run 47114232479): attempt 1 ran all 396 tests and passed
# (the child log ends `[ui_test] Tests Result: OK (396/396 passed)`), but the
# parent's captured output held no ui_test.run envelope, so the inline parser
# reported a parse miss, the step logged "transient collapse" and burned a 4.5
# minute retry. The fixtures below are the real shapes from that job log:
#   - attempt 1: the five `[spawn]` lines and nothing else (no envelope);
#   - attempt 2: the single-line `{"command":"ui_test.run","data":{...},"ok":true}`.
#
# The helper reads the parent output on stdin and the spawned child's log via
# --childlog. It prints "<passed> <failed>" and exits 0, or exits 2 with no
# stdout when no trustworthy counts exist (the lane then records status=broken).
#
# Requires: bash, python3 (or python), bats.
# ----------------------------------------------------------------------------

# Empty until set: teardown deletes it, also when setup skips.
SANDBOX=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SUT="$REPO_ROOT/scripts/ci/bucket-e-parse-counts.py"
    PY="$(command -v python3 || command -v python || true)"
    [ -n "$PY" ] || { echo "python3/python is required" >&2; return 1; }
    SANDBOX="$(mktemp -d "${BATS_TMPDIR:-/tmp}/bucket-e-parse.XXXXXX")"
    CHILDLOG="$SANDBOX/spawn-child.log"
    SPAWN_LINES='[spawn] launching ephemeral instance on port 58225 ...
[spawn] child stdout/stderr → C:\Users\RUNNER~1\AppData\Local\Temp/Smatchet-spawn-3812-58225-7973ca350549d5df.log
[spawn] waiting for MCP ready (up to 30 s) ...
[spawn] scenario running (5400 frames / ~90 s) ...
[spawn] sending app.quit ...'
    PASS_ENVELOPE='{"command":"ui_test.run","data":{"failed":0,"failures":[],"filter":"","log":"ui_test.run: completed","outLog":"","outPath":"","passed":396,"tested":396},"ok":true}'
    FAIL_ENVELOPE='{"command":"ui_test.run","data":{"failed":1,"failures":[{"category":"WindowExpand","log":"[0000] Test: '"'"'WindowExpand'"'"' '"'"'SplitterDragAfterMinimizeKeepsDocking'"'"'..\n[0090] OK window_expand.test...","name":"SplitterDragAfterMinimizeKeepsDocking"}],"filter":"","log":"ui_test.run: completed","outLog":"","outPath":"","passed":395,"tested":396},"ok":true}'
}

teardown() {
    [ -z "${SANDBOX:-}" ] || rm -rf "$SANDBOX"
}

# write_childlog <Tests Result verdict line> — a child log in the real shape: per-test
# lines, then the engine's summary lines.
write_childlog() {
    {
        printf '%s\n' "[0000] Test: 'Views' 'ColumnsReorder_DragRow2_To_Top_NoWidths'.."
        printf '%s\n' "[0018] OK views_columns_reorder.test.cpp:125 'static_cast<int>(st->order.size()) [3] == 3 [3]'"
        printf '%s\n' "[0000] Success."
        printf '%s\n' "[ui_test] run complete: filter='(all)'"
        printf '%s\n' "$1"
    } > "$CHILDLOG"
}

# parse <parent-output-text> [childlog-path] — run the helper, set RC / OUT / ERR.
parse() {
    local text="$1" childlog="${2-}"
    printf '%s\n' "$text" > "$SANDBOX/parent.out"
    RC=0
    "$PY" "$SUT" --childlog "$childlog" < "$SANDBOX/parent.out" > "$SANDBOX/stdout" 2> "$SANDBOX/stderr" || RC=$?
    OUT="$(cat "$SANDBOX/stdout")"
    ERR="$(cat "$SANDBOX/stderr")"
}

# ---------------------------------------------------------------------------
# (i) attempt-1 shape: no envelope, child log says a full pass
# ---------------------------------------------------------------------------

@test "no envelope + child log 'OK (396/396 passed)' => 396 0, with a visible warning" {
    write_childlog "[ui_test] Tests Result: OK (396/396 passed)"
    parse "$SPAWN_LINES" "$CHILDLOG"
    [ "$RC" -eq 0 ]
    [ "$OUT" = "396 0" ]
    [[ "$ERR" == *"::warning::bucket-E: no ui_test.run envelope"* ]]
    [[ "$ERR" == *"Tests Result: OK (396/396 passed)"* ]]
    [[ "$ERR" == *"source=childlog"* ]]
}

@test "the result line is exactly '<passed> <failed>\\n' (no CR on a Windows runner)" {
    write_childlog "[ui_test] Tests Result: OK (396/396 passed)"
    parse "$SPAWN_LINES" "$CHILDLOG"
    # "396 0\n" as hex bytes; a CRLF line ending would append 0d.
    [ "$(od -An -tx1 "$SANDBOX/stdout" | tr -d ' \n')" = "33393620300a" ]
}

# ---------------------------------------------------------------------------
# (ii) a normal envelope: unchanged result, no warning
# ---------------------------------------------------------------------------

@test "single envelope => its passed/failed, no warning" {
    parse "$SPAWN_LINES
$PASS_ENVELOPE" ""
    [ "$RC" -eq 0 ]
    [ "$OUT" = "396 0" ]
    [[ "$ERR" == *"source=envelope"* ]]
    [[ "$ERR" != *"::warning::"* ]]
}

@test "envelope with a failure => 395 1 (same numbers the inline parser gave)" {
    parse "$SPAWN_LINES
$FAIL_ENVELOPE" ""
    [ "$RC" -eq 0 ]
    [ "$OUT" = "395 1" ]
}

@test "the envelope wins over a disagreeing child log" {
    write_childlog "[ui_test] Tests Result: OK (396/396 passed)"
    parse "$SPAWN_LINES
$FAIL_ENVELOPE" "$CHILDLOG"
    [ "$OUT" = "395 1" ]
    [[ "$ERR" != *"::warning::"* ]]
}

@test "envelope with passed 0 and failed 0 is a real '0 0' run, not a parse miss" {
    parse '{"command":"ui_test.run","data":{"failed":0,"passed":0,"tested":0},"ok":true}' ""
    [ "$RC" -eq 0 ]
    [ "$OUT" = "0 0" ]
}

@test "envelope with CRLF line endings still parses" {
    parse "$(printf '%s\r\n%s\r\n' "$SPAWN_LINES" "$PASS_ENVELOPE")" ""
    [ "$OUT" = "396 0" ]
}

@test "the envelope emitted after the [spawn] lines (stdout flushed at exit) parses" {
    # Attempt 2 of the real job: the envelope follows `sending app.quit`.
    parse "$SPAWN_LINES
$FAIL_ENVELOPE" ""
    [ "$OUT" = "395 1" ]
}

@test "the last envelope wins when the output holds two" {
    parse "$FAIL_ENVELOPE
$PASS_ENVELOPE" ""
    [ "$OUT" = "396 0" ]
}

# ---------------------------------------------------------------------------
# (iii) no envelope + no usable child log => no counts (lane: status=broken)
# ---------------------------------------------------------------------------

@test "no envelope and no child log argument => exit 2, empty stdout" {
    parse "$SPAWN_LINES" ""
    [ "$RC" -eq 2 ]
    [ -z "$OUT" ]
    [[ "$ERR" == *"source=none"* ]]
}

@test "no envelope and a child log path that does not exist => exit 2" {
    parse "$SPAWN_LINES" "$SANDBOX/missing.log"
    [ "$RC" -eq 2 ]
    [ -z "$OUT" ]
}

@test "no envelope and a child log without a Tests Result line (died mid-suite) => exit 2" {
    printf '%s\n' "[0000] Test: 'Views' 'ColumnsReorder'.." "[0018] OK views.test.cpp:1 'x'" > "$CHILDLOG"
    parse "$SPAWN_LINES" "$CHILDLOG"
    [ "$RC" -eq 2 ]
    [ -z "$OUT" ]
}

@test "empty parent output and no child log => exit 2" {
    parse "" ""
    [ "$RC" -eq 2 ]
    [ -z "$OUT" ]
}

# ---------------------------------------------------------------------------
# (iv) no envelope + child log reports failures
# ---------------------------------------------------------------------------

@test "no envelope + child log 'Errors (395/396 passed)' => 395 1" {
    write_childlog "[ui_test] Tests Result: Errors (395/396 passed)"
    parse "$SPAWN_LINES" "$CHILDLOG"
    [ "$RC" -eq 0 ]
    [ "$OUT" = "395 1" ]
    [[ "$ERR" == *"::warning::"* ]]
}

@test "no envelope + child log 'Errors (0/396 passed)' => 0 396 (the lane keeps it broken)" {
    write_childlog "[ui_test] Tests Result: Errors (0/396 passed)"
    parse "$SPAWN_LINES" "$CHILDLOG"
    [ "$RC" -eq 0 ]
    [ "$OUT" = "0 396" ]
}

# ---------------------------------------------------------------------------
# The child-log fallback never invents a pass
# ---------------------------------------------------------------------------

@test "'OK (0/0 passed)' is not a pass" {
    write_childlog "[ui_test] Tests Result: OK (0/0 passed)"
    parse "$SPAWN_LINES" "$CHILDLOG"
    [ "$RC" -eq 2 ]
    [ -z "$OUT" ]
}

@test "a contradictory 'OK (395/396 passed)' is not a pass" {
    write_childlog "[ui_test] Tests Result: OK (395/396 passed)"
    parse "$SPAWN_LINES" "$CHILDLOG"
    [ "$RC" -eq 2 ]
}

@test "a contradictory 'Errors (396/396 passed)' is not a pass" {
    write_childlog "[ui_test] Tests Result: Errors (396/396 passed)"
    parse "$SPAWN_LINES" "$CHILDLOG"
    [ "$RC" -eq 2 ]
}

@test "the LAST Tests Result line of the child log is the one read" {
    {
        printf '%s\n' "[ui_test] Tests Result: OK (5/5 passed)"
        printf '%s\n' "[ui_test] Tests Result: Errors (395/396 passed)"
    } > "$CHILDLOG"
    parse "$SPAWN_LINES" "$CHILDLOG"
    [ "$OUT" = "395 1" ]
}

@test "a parent error envelope (timeout) blocks the child-log fallback" {
    write_childlog "[ui_test] Tests Result: OK (396/396 passed)"
    parse "$SPAWN_LINES
{\"command\":\"ui_test.run\",\"error\":{\"code\":\"timeout\"},\"ok\":false}" "$CHILDLOG"
    [ "$RC" -eq 2 ]
    [ -z "$OUT" ]
    [[ "$ERR" == *"error envelope"* ]]
}

@test "an envelope that lacks data.passed falls through to the child log" {
    write_childlog "[ui_test] Tests Result: OK (396/396 passed)"
    parse '{"command":"ui_test.run","data":{"failed":0},"ok":true}' "$CHILDLOG"
    [ "$OUT" = "396 0" ]
    [[ "$ERR" == *"::warning::"* ]]
}

@test "non-integer or negative counts in the envelope are not trusted" {
    parse '{"command":"ui_test.run","data":{"failed":0,"passed":"396"},"ok":true}' ""
    [ "$RC" -eq 2 ]
    parse '{"command":"ui_test.run","data":{"failed":-1,"passed":396},"ok":true}' ""
    [ "$RC" -eq 2 ]
    parse '{"command":"ui_test.run","data":{"failed":0,"passed":true},"ok":true}' ""
    [ "$RC" -eq 2 ]
}

# ---------------------------------------------------------------------------
# (v) braces elsewhere in the captured output
# ---------------------------------------------------------------------------

@test "braces before and after the envelope do not break the parse" {
    local text
    text="$SPAWN_LINES
{\"ok\":false,\"command\":\"\",\"error\":{\"code\":\"handler-error\",\"message\":\"CLI hit std::terminate\"}}
$FAIL_ENVELOPE
[spawn] WARN: could not copy capture to {x} (denied)
}"
    parse "$text" ""
    [ "$RC" -eq 0 ]
    [ "$OUT" = "395 1" ]
    # The inline parser this replaced took the first '{' .. last '}' of the whole output; that
    # span is not JSON here, which is what made it read a clean attempt as a collapse.
    run bash -c 'printf "%s" "$1" | "$2" -c "import sys,json,re; t=sys.stdin.read(); m=re.search(r\"\{.*\}\",t,re.S); json.loads(m.group(0))"' _ "$text" "$PY"
    [ "$status" -ne 0 ]
}

@test "braces inside an embedded failure log string do not break the parse" {
    parse "$SPAWN_LINES
{\"command\":\"ui_test.run\",\"data\":{\"failed\":1,\"failures\":[{\"category\":\"X\",\"log\":\"} { \\\"command\\\":\\\"ui_test.run\\\" }\",\"name\":\"N\"}],\"passed\":3},\"ok\":true}" ""
    [ "$OUT" = "3 1" ]
}

@test "a garbled, truncated envelope with a clean child log recovers from the child log" {
    write_childlog "[ui_test] Tests Result: OK (396/396 passed)"
    parse "$SPAWN_LINES
{\"command\":\"ui_test.run\",\"data\":{\"failed\":0,\"passed\":39" "$CHILDLOG"
    [ "$OUT" = "396 0" ]
    [[ "$ERR" == *"::warning::"* ]]
}

@test "a garbled envelope with no child log is broken" {
    parse "$SPAWN_LINES
{\"command\":\"ui_test.run\",\"data\":{\"failed\":0,\"passed\":39" ""
    [ "$RC" -eq 2 ]
}

# ---------------------------------------------------------------------------
# Wiring: the workflow calls the helper and keeps the lane's teeth
# ---------------------------------------------------------------------------

@test "build-and-test.yml reads counts through the helper, not an inline python -c" {
    local wf="$REPO_ROOT/.github/workflows/build-and-test.yml"
    # Pin the real call site: the helper is invoked with the attempt's child log, or the fallback
    # is dead on CI while every other test here stays green.
    local call
    call="$(grep -F 'scripts/ci/bucket-e-parse-counts.py' "$wf" | grep -F -- '--childlog "$attempt_childlog"' || true)"
    [ -n "$call" ]
    # The old inline parser must be gone. (A leading `!` is ignored by set -e, so test explicitly.)
    if grep -qF "d=(json.loads(m.group(0)).get('data',{}) if m else {})" "$wf"; then
        echo "the inline first-{ .. last-} parser is back in build-and-test.yml" >&2
        false
    fi
    # Per-attempt diagnostics: the parent's exit status is logged.
    grep -q 'parent rc=\${rc}' "$wf"
    # A parse miss stays the broken class.
    grep -q 'status=broken; passed=0; failed=1' "$wf"
}

# ---------------------------------------------------------------------------
# (vi) scripts/dev/lib/cli_envelope.py: the same problem for any command, one field at a time
# ---------------------------------------------------------------------------

# envelope <output-text> [field] — run cli_envelope.py, set status / output (stderr dropped).
envelope() {
    printf '%s\n' "$1" > "$SANDBOX/run.out"
    shift
    run bash -c '"$1" "$2" "${@:4}" < "$3" 2>/dev/null' _ "$PY" "$REPO_ROOT/scripts/dev/lib/cli_envelope.py" \
        "$SANDBOX/run.out" "$@"
    echo "$output"
}

@test "cli_envelope reads a field with braces before and after the envelope" {
    envelope "[log] layout {1, 2} {
{\"command\":\"scenario.run\",\"data\":{\"captureRequested\":true,\"nested\":{\"a\":1}},\"ok\":true}
[spawn] WARN: could not copy {x}
}" captureRequested
    [ "$status" -eq 0 ]
    [ "$output" = "true" ]
}

@test "cli_envelope says MISSING for an absent field and prints all of data without one" {
    local text='{"command":"scenario.run","data":{"ok":true,"passed":3},"ok":true}'
    envelope "$text" captureRequested
    [ "$status" -eq 0 ]
    [ "$output" = '"MISSING"' ]
    envelope "$text"
    [ "$output" = '{"ok": true, "passed": 3}' ]
}

@test "cli_envelope lets a later error win over an earlier result" {
    envelope '{"command":"scenario.run","data":{"ok":true},"ok":true}
{"command":"","error":{"code":"handler-error","message":"CLI hit std::terminate"},"ok":false}'
    [ "$status" -eq 1 ]
    [ -z "$output" ]
}

@test "cli_envelope fails when there is no envelope, whole or truncated" {
    envelope 'started {"mcp":{"port":1}} {' ok
    [ "$status" -eq 1 ]
    envelope '{"command":"scenario.run","data":{"ok":tr' ok
    [ "$status" -eq 1 ]
    [ -z "$output" ]
}

@test "the drivers that read a field get it from cli_envelope.py, braces and all" {
    local driver fn body
    for driver in test-theme-roundtrip:extract_field test-lua-error-log:extract test-screenshot-diff:extract; do
        fn="${driver#*:}"
        body="$(sed -n "/^$fn() {/,/^}/p" "$REPO_ROOT/scripts/dev/${driver%%:*}.sh")"
        [ -n "$body" ]
        # $0 is the driver's own path, as when it runs: one of them finds the helper through it.
        run bash -c "cd \"\$1\"; PY=\"\$2\"; $body
            printf '%s\n' '{' '{\"command\":\"c\",\"data\":{\"f\":[1]},\"ok\":true}' '}' | $fn f" \
            "scripts/dev/${driver%%:*}.sh" "$REPO_ROOT" "$PY"
        echo "$driver: $output"
        [ "$status" -eq 0 ]
        [ "$output" = "[1]" ]
    done
}

@test "the mobile texture-guard step reads its result through cli_envelope.py" {
    [ -f "$REPO_ROOT/scripts/dev/lib/cli_envelope.py" ]
    # shellcheck disable=SC2016 # the workflow text, not this shell
    [ "$(grep -cF 'echo "$out" | python "${{ github.workspace }}/scripts/dev/lib/cli_envelope.py" |' \
        "$REPO_ROOT/.github/workflows/build-and-test.yml")" -eq 1 ]
}

@test "lint: no script or workflow parses the span from the first brace to the last" {
    run git -C "$REPO_ROOT" grep -nE "re\.search\(r.\\\\\{\.\*\\\\\}.*re\.S" -- scripts .github
    echo "$output"
    [ "$status" -eq 1 ]
}
