#!/usr/bin/env bats
#
# ui_fixture_suite.bats — the verdict of scripts/ci/ui-fixture-suite.sh, which runs the UI tests
# that need a fixture on the sanitizer builds (sanitizer-nightly.yml).
#
# The drivers here are stubs, but they launch through the real ui_test_capture. The stub app says
# what `--spawn` says and writes an app log into the temp folder. Each driver appends its name and
# fixture to $CALLS. No app and no GL context is needed.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SUITE="$REPO_ROOT/scripts/ci/ui-fixture-suite.sh"
    WORKFLOW="$REPO_ROOT/.github/workflows/build-and-test.yml"
    export UI_FIXTURE_DRIVER_DIR="$BATS_TEST_TMPDIR/drivers"
    export CALLS="$BATS_TEST_TMPDIR/calls"
    mkdir -p "$UI_FIXTURE_DRIVER_DIR"
    : > "$CALLS"
    touch "$BATS_TEST_TMPDIR/Smatchet.exe"
    local driver
    for driver in $(suite_drivers); do stub "$driver" :; done
}

# The driver names in the script's DRIVERS list, one per line, each once.
suite_drivers() {
    sed -n '/^DRIVERS=(/,/^)/p' "$SUITE" | grep -oE 'test-[a-z-]+' | sort -u
}

# stub <driver> <what the CLI does after its app wrote a clean log> [<what the driver does then>]
# $log is the app's log in both.
stub() {
    cat > "$UI_FIXTURE_DRIVER_DIR/$1.app" <<STUB
log="\$TMPDIR/Smatchet-spawn-\$\$-1-x.log"
echo "[spawn] launching ephemeral instance on port 1 ..."
echo "[ui_test] run complete" > "\$log"
$2
STUB
    cat > "$UI_FIXTURE_DRIVER_DIR/$1.sh" <<STUB
. "$REPO_ROOT/scripts/dev/lib/ui-test-driver.sh"
echo "$1 \${SMATCHET_TEST_JIRA_BACKEND_FIXTURE:-none} \${UI_TEST_FILTER:-none}" >> "\$CALLS"
ui_test_capture 30 bash "$UI_FIXTURE_DRIVER_DIR/$1.app"
tail -n 2 <<<"\$UI_TEST_OUTPUT"
${3:-exit 0}
STUB
}

# A tasklist that shows the app for the first $1 calls, or does $2 instead.
fake_tasklist() {
    mkdir -p "$BATS_TEST_TMPDIR/bin"
    cat > "$BATS_TEST_TMPDIR/bin/tasklist" <<STUB
echo x >> "$BATS_TEST_TMPDIR/asked"
[ "\$(wc -l < "$BATS_TEST_TMPDIR/asked")" -gt $1 ] || ${2:-echo "Smatchet.exe 1"}
STUB
    chmod +x "$BATS_TEST_TMPDIR/bin/tasklist"
    PATH="$BATS_TEST_TMPDIR/bin:$PATH"
}

calls_of() { grep -c "^$1 " "$CALLS" || true; }

run_suite() { run bash "$SUITE" --exe "$BATS_TEST_TMPDIR/Smatchet.exe"; }

@test "every driver passes: OK, each entry ran once, with its own fixture and filter" {
    run_suite
    [ "$status" -eq 0 ]
    [ "$(wc -l < "$CALLS")" -eq "$(sed -n '/^DRIVERS=(/,/^)/p' "$SUITE" | grep -c 'test-')" ]
    grep -q '^test-ui-jira-deterministic-backend .*/basic-grid.json JiraDeterministic$' "$CALLS"
    grep -q '^test-ui-jira-deterministic-backend .*/parent-hierarchy-grid.json GridParentHierarchyDeepChain$' "$CALLS"
    grep -q '^test-ui-offline-first none none$' "$CALLS"
}

@test "a driver that fails twice fails the run, and the others still run" {
    stub test-ui-grid-search-apply : 'exit 1'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [fail]"* ]]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 2 ]
    [ "$(calls_of test-ui-offline-first)" -eq 1 ]
}

@test "a driver that fails once and then passes is a pass" {
    stub test-ui-grid-search-apply : '[ "$(grep -c "^test-ui-grid-search-apply " "$CALLS")" -gt 1 ]'
    run_suite
    [ "$status" -eq 0 ]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 2 ]
}

@test "a report in the app's log fails the run although the driver passed, and is not tried again" {
    stub test-ui-grid-search-apply 'echo "sol.hpp:7210:66: runtime error: applying non-zero offset 8 to null pointer" >> "$log"'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"applying non-zero offset 8"* ]]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [sanitizer]"* ]]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 1 ]
}

@test "an ASan report of a failing driver is not hidden by a second try" {
    stub test-ui-grid-search-apply 'echo "==1==ERROR: AddressSanitizer: heap-use-after-free" >> "$log"' 'exit 1'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"[sanitizer]"* ]]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 1 ]
}

@test "a driver that leaves no app log is refused: a report could go unseen" {
    stub test-ui-grid-search-apply 'rm "$log"'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [nolog]"* ]]
}

@test "one of two launches without an app log is refused" {
    stub test-ui-grid-search-apply 'echo "[spawn] launching ephemeral instance on port 2 ..."'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [nolog]"* ]]
}

@test "a report of the CLI itself is found, also above the lines the driver prints" {
    stub test-ui-grid-search-apply 'echo "==1==ERROR: AddressSanitizer: heap-buffer-overflow"; printf "%s\n" 1 2 3 4 5'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [sanitizer]"* ]]
}

@test "an app that died without a report is a crash, and is not tried again" {
    stub test-ui-grid-search-apply \
        '[ "$(grep -c "^test-ui-grid-search-apply " "$CALLS")" -gt 1 ] || echo "{\"code\":\"child-died\",\"childExitCode\":3}"' \
        '! grep -q child-died <<<"$UI_TEST_OUTPUT"'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [crash]"* ]]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 1 ]
}

@test "an app that is slow to exit is waited for, and its late report is found" {
    fake_tasklist 3
    stub test-ui-grid-search-apply 'echo "[spawn] WARN: ephemeral instance is still shutting down after 10 s"
(sleep 1; echo "==1==ERROR: AddressSanitizer: heap-use-after-free" >> "$log") >/dev/null 2>&1 &'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [sanitizer]"* ]]
}

@test "an app that is slow to exit and then exits cleanly is a pass" {
    fake_tasklist 1
    stub test-ui-grid-search-apply 'echo "[spawn] WARN: ephemeral instance is still shutting down after 10 s"'
    run_suite
    [ "$status" -eq 0 ]
}

@test "an app that never exits is a failure, also when it cannot be watched" {
    stub test-ui-grid-search-apply 'echo "[spawn] WARN: ephemeral instance is still shutting down after 10 s"'
    if ! command -v tasklist >/dev/null 2>&1; then
        run_suite
        [ "$status" -eq 1 ]
        [[ "$output" == *"FAILED: test-ui-grid-search-apply [hung]"* ]]
    fi
    fake_tasklist 999
    UI_TEST_EXIT_SECS=1 run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"had not exited 1 s after"* ]]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [hung]"* ]]
}

@test "an app that came up and gives no result is a timeout, and is not tried again" {
    local said
    for said in "scenario did not finish within expected time." "no answer within 365 s" "No answer from Smatchet at 127.0.0.1:58831 within 365 s." "command dispatch failed after launch."; do
        : > "$CALLS"
        stub test-ui-grid-search-apply \
            "[ \"\$(grep -c '^test-ui-grid-search-apply ' \"\$CALLS\")\" -gt 1 ] || echo 'message: --spawn: $said'" \
            '! grep -q "message:" <<<"$UI_TEST_OUTPUT"'
        run_suite
        [ "$status" -eq 1 ]
        [[ "$output" == *"FAILED: test-ui-grid-search-apply [timeout]"* ]]
        [ "$(calls_of test-ui-grid-search-apply)" -eq 1 ]
    done
}

# Stand-ins for the process list, the dump writer and the debugger of a Windows runner: app 520 runs until taskkill.
fake_windows() {
    local bin="$BATS_TEST_TMPDIR/bin"
    mkdir -p "$bin"
    fake_tasklist 999 "case \"\$*\" in *Smatchet.exe*) [ ! -f '$BATS_TEST_TMPDIR/app-runs' ] || echo 'Smatchet.exe 520' ;; *) echo 'runner-agent.exe 77' ;; esac"
    printf '#!/usr/bin/env bash\nprintf "%%s\n" "${@: -1}"\n' >"$bin/cygpath"
    cat >"$bin/powershell.exe" <<STUB
#!/usr/bin/env bash
[ ! -f "$BATS_TEST_TMPDIR/app-runs" ] || echo 520
STUB
    printf '#!/usr/bin/env bash\nrm -f "%s"\n' "$BATS_TEST_TMPDIR/app-runs" >"$bin/taskkill"
    printf '#!/usr/bin/env bash\necho dump >"${@: -1}"\n' >"$bin/fakepython"
    printf '#!/usr/bin/env bash\necho "00 Smatchet!RunRenderLoop"\n' >"$bin/fakecdb"
    printf '#!/usr/bin/env bash\necho "  TCP    127.0.0.1:58831    0.0.0.0:0    LISTENING    77"\n' >"$bin/netstat"
    chmod +x "$bin/"*
    export HANG_DUMP_DIR="$BATS_TEST_TMPDIR/dumps" HANG_DUMP_PYTHON=fakepython HANG_DUMP_CDB=fakecdb
}

@test "an app that hangs leaves its stacks and a minidump, although its driver ends it" {
    local said
    fake_windows
    for said in '"code":"timeout","message":"--spawn: no answer within 365 s."' 'WARN: ephemeral instance is still shutting down after 10 s'; do
        rm -rf "$HANG_DUMP_DIR"
        stub test-ui-grid-search-apply "touch '$BATS_TEST_TMPDIR/app-runs'; echo '$said'" 'taskkill; exit 1'
        UI_TEST_EXIT_SECS=1 run_suite
        [ "$status" -eq 1 ]
        [[ "$output" == *"the app (pid 520) is still running"* ]]
        [[ "$output" == *"00 Smatchet!RunRenderLoop"* ]]
        [ -s "$HANG_DUMP_DIR/smatchet-hang-520.dmp" ]
    done
}

@test "a program that already held the port is named, and is no failure when the run passed" {
    fake_windows
    stub test-ui-grid-search-apply 'echo "[spawn] a program holds 127.0.0.1:58831 but gives no HTTP answer; not using it"'
    run_suite
    [ "$status" -eq 0 ]
    [[ "$output" == *"port 58831 is held by: runner-agent.exe 77"* ]]
}

@test "a CLI that the driver's outer limit ends is a timeout, and is not tried again" {
    stub test-ui-grid-search-apply 'sleep 20' 'exit 1'
    sed -i 's/ui_test_capture 30/ui_test_capture 1/' "$UI_FIXTURE_DRIVER_DIR/test-ui-grid-search-apply.sh"
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [timeout]"* ]]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 1 ]
}

@test "an app that did not come up in time gets its second try" {
    stub test-ui-grid-search-apply \
        '[ "$(grep -c "^test-ui-grid-search-apply " "$CALLS")" -gt 1 ] || echo "{\"code\":\"timeout\",\"message\":\"--spawn: ephemeral instance did not become reachable in time.\"}"' \
        '! grep -q "become reachable" <<<"$UI_TEST_OUTPUT"'
    run_suite
    [ "$status" -eq 0 ]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 2 ]
}

@test "a tasklist that fails does not count as an app that has gone" {
    fake_tasklist 999 'exit 1'
    stub test-ui-grid-search-apply 'echo "[spawn] WARN: ephemeral instance is still shutting down after 10 s"'
    UI_TEST_EXIT_SECS=1 run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [hung]"* ]]
}

@test "the messages the timeout verdict tells apart are the ones the CLI prints" {
    grep -qF 'command dispatch failed after launch' "$REPO_ROOT/Source/Standalone/CliDispatch.cpp"
    grep -qF '"No answer from Smatchet at "' "$REPO_ROOT/Source/Standalone/CliHelpAndAttach.cpp"
    grep -qF '[spawn] a program holds %s:%d but gives no HTTP answer' "$REPO_ROOT/Source/Standalone/CliHelpAndAttach.cpp"
    grep -qF 'no answer within ' "$REPO_ROOT/Source/Standalone/CliDispatch.cpp"
    grep -qF 'scenario did not finish within expected time' "$REPO_ROOT/Source/Standalone/CliDispatch.cpp"
    grep -qF 'did not become reachable in time' "$REPO_ROOT/Source/Standalone/CliDispatch.cpp"
}

@test "exit 2 (exe, feature or fixture missing) fails without a second try" {
    stub test-ui-grid-search-apply : 'exit 2'
    run_suite
    [ "$status" -eq 1 ]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 1 ]
}

@test "a fixture or filter from the caller's shell does not reach a driver" {
    SMATCHET_TEST_JIRA_BACKEND_FIXTURE=/mine.json UI_TEST_FILTER=Mine run_suite
    [ "$status" -eq 0 ]
    ! grep -qiE 'mine' "$CALLS"
}

@test "every driver runs with the sanitizer limits, not its own" {
    local driver real="$REPO_ROOT/scripts/dev" name missing=""
    for driver in $(suite_drivers); do
        # Every limit a driver has must come from a variable that the suite sets.
        while IFS= read -r name; do
            grep -qE "export .*\b$name=" "$SUITE" || missing+=" $driver:$name"
        done < <(grep -oE '\$\{[A-Z_]*TIMEOUT[A-Z_]*:-' "$real/$driver.sh" | tr -d '${:-' | sort -u)
        if grep -qE -- '--timeout=["$]*[0-9]|ui_test_capture(_or_fail)? "?[0-9]|TIMEOUT[A-Z_]*="?[0-9]' "$real/$driver.sh"; then missing+=" $driver:fixed"; fi
    done
    [ -z "$missing" ] || { echo "limits the suite does not set:$missing"; false; }
}

@test "the drivers get the limits, and a caller's shorter one does not reach them" {
    stub test-ui-offline-first 'echo "$SMATCHET_SPAWN_TIMEOUT_MS $UI_TEST_SPAWN_TIMEOUT_MS $UI_TEST_CLI_TIMEOUT_MS $UI_TEST_TIMEOUT" >> "$CALLS"'
    export SMATCHET_SPAWN_TIMEOUT_MS=1 UI_TEST_TIMEOUT=1
    run_suite
    [ "$status" -eq 0 ]
    grep -q '^360000 360000 360000 480$' "$CALLS"
}

@test "bad usage exits 2" {
    run bash "$SUITE"
    [ "$status" -eq 2 ]
    run bash "$SUITE" --exe "$BATS_TEST_TMPDIR/none.exe"
    [ "$status" -eq 2 ]
}

# Every driver call in the fixture lane's job text on stdin, one line each, in any shape: a name
# in the middle of another word (ninja-ui-test-msvc, ui-test-records) is none.
lane_calls() {
    sed -n '/^  bucket-e-jira-fixture-mesa-gl:/,/^  ui-test-coverage:/p' | grep -vE '^ *#' \
        | grep -oP '(?<![\w-])test-[a-z]+(-[a-z]+)*' | sort
}

suite_calls() { sed -n '/^DRIVERS=(/,/^)/p' "$SUITE" | grep -oE 'test-[a-z-]+' | sort; }

# A driver added to the fixture lane has to be added here too, or its tests skip on the sanitizer
# builds without a word. The two left out test the --spawn command line, one with a deliberate crash.
@test "the list is the fixture lane's of build-and-test.yml, without the two --spawn checks" {
    run diff <(lane_calls < "$WORKFLOW" | grep -vxE 'test-spawn-outcome|test-spawn-mcp-default-auth') <(suite_calls)
    echo "$output"
    [ "$status" -eq 0 ]
    [ "$(lane_calls < "$WORKFLOW" | grep -cE '^test-spawn-(outcome|mcp-default-auth)$')" -eq 2 ]
    local filter count=0
    for filter in $(sed -n '/^  bucket-e-jira-fixture-mesa-gl:/,/^  ui-test-coverage:/p' "$WORKFLOW" \
        | sed -nE 's/^ *UI_TEST_FILTER: *//p'); do
        grep -qF "|$filter\"" "$SUITE"
        count=$((count + 1))
    done
    [ "$count" -ge 1 ]
}

@test "the lane's drivers are read in every shape: a call, a second call, a loop over lines, quotes" {
    run lane_calls <<'JOB'
  bucket-e-jira-fixture-mesa-gl:
      # test-ui-comment
          key: sccache-ui-test-x
          bash scripts/dev/test-ui-a.sh
          bash "scripts/dev/test-ui-a.sh"
          for driver in \
            test-ui-b \
            "test-ui-c"; do
  ui-test-coverage:
          bash scripts/dev/test-ui-d.sh
JOB
    [ "$output" = "$(printf 'test-ui-a\ntest-ui-a\ntest-ui-b\ntest-ui-c')" ]
}
