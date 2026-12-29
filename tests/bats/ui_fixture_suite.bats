#!/usr/bin/env bats
#
# ui_fixture_suite.bats — the verdict of scripts/ci/ui-fixture-suite.sh, which runs the UI tests
# that need a fixture on the sanitizer builds (sanitizer-nightly.yml).
#
# The drivers here are stubs. Each writes an app log into its temp folder, as `--spawn` does, and
# appends its name and fixture to $CALLS. No app and no GL context is needed.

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
    for driver in $(suite_drivers); do stub "$driver" 'exit 0'; done
}

# The driver names in the script's DRIVERS list, one per line, each once.
suite_drivers() {
    sed -n '/^DRIVERS=(/,/^)/p' "$SUITE" | grep -oE 'test-[a-z-]+' | sort -u
}

# stub <driver> <what it does after it wrote a clean app log>
stub() {
    cat > "$UI_FIXTURE_DRIVER_DIR/$1.sh" <<STUB
log="\$TMPDIR/Smatchet-spawn-1-1-x.log"
echo "[ui_test] run complete" > "\$log"
echo "$1 \${SMATCHET_TEST_JIRA_BACKEND_FIXTURE:-none} \${UI_TEST_FILTER:-none}" >> "\$CALLS"
$2
STUB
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
    stub test-ui-grid-search-apply 'exit 1'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [fail]"* ]]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 2 ]
    [ "$(calls_of test-ui-offline-first)" -eq 1 ]
}

@test "a driver that fails once and then passes is a pass" {
    stub test-ui-grid-search-apply '[ "$(grep -c "^test-ui-grid-search-apply " "$CALLS")" -gt 1 ]'
    run_suite
    [ "$status" -eq 0 ]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 2 ]
}

@test "a report in the app's log fails the run although the driver passed, and is not tried again" {
    stub test-ui-grid-search-apply 'echo "sol.hpp:7210:66: runtime error: applying non-zero offset 8 to null pointer" >> "$log"; exit 0'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"applying non-zero offset 8"* ]]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [sanitizer]"* ]]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 1 ]
}

@test "an ASan report of a failing driver is not hidden by a second try" {
    stub test-ui-grid-search-apply 'echo "==1==ERROR: AddressSanitizer: heap-use-after-free" >> "$log"; exit 1'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"[sanitizer]"* ]]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 1 ]
}

@test "a driver that leaves no app log is refused: a report could go unseen" {
    stub test-ui-grid-search-apply 'rm "$log"; exit 0'
    run_suite
    [ "$status" -eq 1 ]
    [[ "$output" == *"FAILED: test-ui-grid-search-apply [nolog]"* ]]
}

@test "exit 2 (exe, feature or fixture missing) fails without a second try" {
    stub test-ui-grid-search-apply 'exit 2'
    run_suite
    [ "$status" -eq 1 ]
    [ "$(calls_of test-ui-grid-search-apply)" -eq 1 ]
}

@test "a fixture or filter from the caller's shell does not reach a driver" {
    SMATCHET_TEST_JIRA_BACKEND_FIXTURE=/mine.json UI_TEST_FILTER=Mine run_suite
    [ "$status" -eq 0 ]
    ! grep -qiE 'mine' "$CALLS"
}

@test "bad usage exits 2" {
    run bash "$SUITE"
    [ "$status" -eq 2 ]
    run bash "$SUITE" --exe "$BATS_TEST_TMPDIR/none.exe"
    [ "$status" -eq 2 ]
}

# A driver added to the fixture lane has to be added here too, or its tests skip on the sanitizer
# builds without a word. The two left out test the --spawn command line, one with a deliberate crash.
@test "the list is the fixture lane's of build-and-test.yml, without the two --spawn checks" {
    local lane
    lane="$(sed -n '/^  bucket-e-jira-fixture-mesa-gl:/,/^  ui-test-coverage:/p' "$WORKFLOW" | grep -vE '^ *#' \
        | grep -oE '(scripts/dev/|for driver in |[a-z] )test-[a-z -]+' | grep -oE 'test-[a-z]+(-[a-z]+)+' | sort -u)"
    [ "$(wc -l <<<"$lane")" -ge 20 ]
    run diff <(grep -vxE 'test-spawn-outcome|test-spawn-mcp-default-auth' <<<"$lane") <(suite_drivers)
    echo "$output"
    [ "$status" -eq 0 ]
    grep -qx test-spawn-outcome <<<"$lane"
}
