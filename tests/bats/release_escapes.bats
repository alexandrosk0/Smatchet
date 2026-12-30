#!/usr/bin/env bats
#
# release_escapes.bats — release gate R9: every release escape becomes a permanent test.
#
# System under test: scripts/publish/release-escapes.py. It reads the records under
# tests/release-escapes/ and proves that each test a closed record names is declared, is in
# the list its runner is built from, runs in a lane the release gate reads, and is not
# switched off. The first two cases run it on the tree as committed, which is what refuses a
# pull request that removes or disables an escape's test. Every other case builds a small
# stand-in tree, takes one safeguard away, and expects the refusal.
#
# selftest: asserts-failure — most cases assert a refusal; a checker that stopped refusing
# fails them.
#
# Bucket A (CLI). Requires: bash, python3, jq, git, bats.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    command -v jq >/dev/null 2>&1 || skip "jq not on PATH"
    ESCAPES="$REPO_ROOT/scripts/publish/release-escapes.py"
    W="$BATS_TEST_TMPDIR"
    T="$W/tree"
    _tree
}

# A tree with one test of each kind, each in its list and its lane, and one closed record.
_tree() {
    mkdir -p "$T/tests/release-escapes" "$T/tests/bats" "$T/tests/Core" "$T/tests/Commands" "$T/tests/Lua" \
        "$T/tests/ui" "$T/tests/contracts" "$T/scripts/dev" "$T/scripts/publish" "$T/.github/workflows"
    cp "$REPO_ROOT/scripts/publish/release-gate.json" "$T/scripts/publish/release-gate.json"
    cat > "$T/.github/workflows/agentic-selftests.yml" <<'EOF'
name: Agentic self-tests
jobs:
  agentic-selftests:
    name: Agentic self-tests (bats)
    steps:
      - name: test-all.sh
        run: bash scripts/dev/run-selftests-parallel.sh
EOF
    cat > "$T/.github/workflows/build-and-test.yml" <<'EOF'
name: Build and test
jobs:
  windows-msvc:
    name: Windows + MSVC
    steps:
      - name: Run ctest (MSVC)
        run: ctest --output-on-failure --no-tests=error
  bucket-e-ui-tests:
    name: Bucket-E UI tests (Mesa headless GL)
    steps:
      - name: verdict
        run: |
          if [ "$status" = "fail" ]; then
            exit 1
          fi
  ui-test-coverage:
    name: Every UI test runs in a lane
    steps:
      - name: compare
        run: python3 scripts/ci/ui-test-coverage.py --records ui-test-records --allow tests/ui/not-run-in-ci.txt
  mobile-posix-core-check:
    name: Mobile — POSIX core compile gate (Linux clang)
    steps:
      - name: run
        run: |
          cmake --build --preset posix-core-check --target SmatchetCommandsTests
          ./build/posix-core-check/tests/SmatchetCommandsTests
EOF
    printf "CI_SKIP_RE='(test-docs|test-doctor)'\n" > "$T/scripts/dev/test-all.sh"
    printf '#!/usr/bin/env bash\n# runs tests/bats/other.bats in a comment only\nBATS_FILE="tests/bats/pkg.bats"\nbats "$BATS_FILE"\n' \
        > "$T/scripts/dev/test-pkg-bats.sh"
    # Written with printf: bats rewrites every line of this file that starts a case, here-documents included.
    local at='@test'
    printf '%s\n' 'setup() {' '    command -v jq >/dev/null 2>&1 || skip "jq not on PATH"' '    # skip "in a comment"' '}' '' \
        "$at \"a package holds the scripts\" {" '    [ -f Scripts/a.lua ]' '}' '' \
        "$at \"another case\" {" '    true' '}' > "$T/tests/bats/pkg.bats"
    cat > "$T/tests/CMakeLists.txt" <<'EOF'
if(SMATCHET_TSAN)
    add_executable(SmatchetTsanTests
        Core/Tsan.test.cpp)
endif()
add_executable(SmatchetTests
    test_main.cpp
    # Core/Commented.test.cpp
    Core/Thing.test.cpp
)
add_test(NAME smatchet_tests COMMAND SmatchetTests)
if(UNIX AND SMATCHET_BUILD_POSIX_CORE_CHECK)
    add_executable(SmatchetCommandsTests
        Commands/CommandContractSnapshot.posix.test.cpp
        "${CMAKE_SOURCE_DIR}/Source/x.cpp")
endif()
EOF
    cat > "$T/tests/Core/Thing.test.cpp" <<'EOF'
#include "doctest.h"
// TEST_CASE("a commented case") {}
#if 0
TEST_CASE("a disabled case") { CHECK(false); }
#endif
TEST_CASE("thing: keeps "
          "its fields") {
    const char* text = "TEST_CASE(\"inside a string\") {";
    CHECK(text != nullptr);
}
TEST_CASE_FIXTURE(Fixture, "thing: with a fixture") { CHECK(true); }
EOF
    cp "$T/tests/Core/Thing.test.cpp" "$T/tests/Core/Tsan.test.cpp"
    cp "$T/tests/Core/Thing.test.cpp" "$T/tests/Core/Commented.test.cpp"
    printf 'add_executable(SmatchetLuaTests\n    lua_main.cpp\n)\n' > "$T/tests/Lua/CMakeLists.txt"
    printf 'TEST_CASE("contract snapshot: commands") { surface.FileName = "commands.snap"; }\n' \
        > "$T/tests/Commands/CommandContractSnapshot.posix.test.cpp"
    printf '# header\ncommand pane.new {}\ncommand view.save {}\n' > "$T/tests/contracts/commands.snap"
    printf 'command app.x {}\n' > "$T/tests/contracts/commands-app.snap"
    printf 'x\n' > "$T/tests/contracts/unknown.snap"
    cat > "$T/tests/ui/CMakeLists.txt" <<'EOF'
set(_SMATCHET_UI_TEST_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/ui_tests_registry.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/pane.test.cpp"
)
EOF
    cat > "$T/tests/ui/pane.test.cpp" <<'EOF'
static void Add(ImGuiTestEngine* engine, const char* name) {
    IM_REGISTER_TEST(engine, "Pane", name);
}
extern "C" void SmatchetRegisterPaneTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "Pane", "KeepsItsView");
    Add(engine, "Built");
}
EOF
    cat > "$T/tests/ui/ui_tests_registry.cpp" <<'EOF'
extern "C" void SmatchetRegisterPaneTests(ImGuiTestEngine* engine);
void SmatchetRegisterAllUiTests(ImGuiTestEngine* engine) {
    SmatchetRegisterPaneTests(engine);
}
EOF
    printf '# UI tests no lane runs\nOther/Test  # why\n' > "$T/tests/ui/not-run-in-ci.txt"
    _record 7 '.'
}

# Writes tests/release-escapes/<issue>.json: a closed record with the four tests, edited by a jq filter.
_record() {
    jq -n --argjson issue "$1" '{
        schema: 1, issue: $issue, versions: ["1.2.3"], state: "closed",
        what_escaped: "The packages of 1.2.3 hold no scripts.",
        root_cause: "The copy step did not follow a link.",
        gate: "R2", gate_existed: false, fixed_by: [5],
        tests: [
          {kind: "bats", path: "tests/bats/pkg.bats", name: "a package holds the scripts"},
          {kind: "doctest", path: "tests/Core/Thing.test.cpp", name: "thing: keeps its fields"},
          {kind: "ui", path: "tests/ui/pane.test.cpp", name: "Pane/KeepsItsView"},
          {kind: "contract-snapshot", path: "tests/contracts/commands.snap", name: "command pane.new {}"}
        ]}' | jq "$2" > "$T/tests/release-escapes/$1.json"
}

_check() { run python3 "$ESCAPES" check --root "$T" "$@"; }
_ok() { _check; [ "$status" -eq 0 ] || { echo "$output"; false; }; }
# The check fails and says why: every argument is a piece of text the output must hold.
_refused() {
    _check
    [ "$status" -eq 1 ] || { echo "status $status"; echo "$output"; false; }
    local needle
    for needle in "$@"; do
        [[ "$output" == *"$needle"* ]] || { echo "missing: $needle"; echo "$output"; false; }
    done
}
_sub() { python3 - "$T/$1" "$2" "$3" <<'EOF'
import sys
path, old, new = sys.argv[1:4]
text = open(path, encoding="utf-8").read()
if old not in text:
    sys.exit("the stand-in tree has no %r in %s" % (old, path))
open(path, "w", encoding="utf-8").write(text.replace(old, new))
EOF
}
_only() { _record 7 ".tests |= map(select(.kind == \"$1\"))"; }

# ---------------------------------------------------------------- the tree as committed

@test "the ledger as committed is well formed and every test it names is proven" {
    # The reminder: in CI the job summary of every run names the issues whose test is owed.
    summary=()
    if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then summary=(--summary-file "$GITHUB_STEP_SUMMARY"); fi
    run python3 "$ESCAPES" check --root "$REPO_ROOT" "${summary[@]}"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"release-escapes: OK"* ]]
}

@test "the reminder names the owed issues by number and carries no text of a record" {
    _record 7 '.'
    _record 8 '.state = "open" | del(.tests) | .reason = "Owed: a test, see ##[error] and <b>this</b>."'
    _record 9 '.state = "open" | del(.tests) | .reason = "The fix is not merged yet."'
    run python3 "$ESCAPES" check --root "$T" --summary-file "$T/summary.md"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    grep -qF '**2 owed.** The next release is refused until each has its test named in its record: #8, #9.' "$T/summary.md"
    if grep -nE 'error|<b>|merged' "$T/summary.md"; then false; fi
    # It is appended, and written when the check fails too.
    rm "$T/tests/bats/pkg.bats"
    run python3 "$ESCAPES" check --root "$T" --summary-file "$T/summary.md"
    [ "$status" -eq 1 ]
    [ "$(grep -c '^### Release escapes' "$T/summary.md")" -eq 2 ]
    grep -qF '1 problem(s) in the ledger' "$T/summary.md"
    rm "$T/tests/release-escapes/8.json" "$T/tests/release-escapes/9.json" "$T/summary.md"
    _tree
    _record 7 '.'
    run python3 "$ESCAPES" check --root "$T" --summary-file "$T/summary.md"
    grep -qF 'No release escape is owed.' "$T/summary.md"
    run python3 "$ESCAPES" check --root "$T" --summary-file "$T/no/such/dir/summary.md"
    [ "$status" -eq 3 ]
}

@test "nothing was taken from the ledger since develop" {
    if ! git -C "$REPO_ROOT" rev-parse --verify --quiet origin/develop >/dev/null; then
        # In CI the ref is fetched before the suites run; without it this case must not pass.
        [ -z "${GITHUB_ACTIONS:-}" ] || { echo "origin/develop is missing in CI"; false; }
        skip "no origin/develop in this clone"
    fi
    run python3 "$ESCAPES" check --root "$REPO_ROOT" --base origin/develop
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

# ---------------------------------------------------------------- the stand-in tree

@test "a closed record whose four tests are declared, listed and in a lane is proven, and each lane is named" {
    _ok
    [[ "$output" == *'proven  #7  bats  tests/bats/pkg.bats  "a package holds the scripts"  -- agentic-selftests.yml, job "Agentic self-tests (bats)"'* ]] || { echo "$output"; false; }
    [[ "$output" == *'doctest  tests/Core/Thing.test.cpp  "thing: keeps its fields"  -- build-and-test.yml, job "Windows + MSVC" (program SmatchetTests)'* ]] || { echo "$output"; false; }
    [[ "$output" == *'"Pane/KeepsItsView"  -- build-and-test.yml, job "Bucket-E UI tests (Mesa headless GL)"; build-and-test.yml, job "Every UI test runs in a lane"'* ]] || { echo "$output"; false; }
    [[ "$output" == *'"command pane.new {}"  -- build-and-test.yml, job "Mobile — POSIX core compile gate (Linux clang)" (program SmatchetCommandsTests)'* ]] || { echo "$output"; false; }
    [[ "$output" == *"1 record(s), 4 test(s) proven, 0 owed"* ]]
}

@test "bats: a case that was deleted or renamed is refused" {
    _sub tests/bats/pkg.bats '"a package holds the scripts" {' '"a package holds its scripts" {'
    _refused '7.json' 'tests/bats/pkg.bats has no case named "a package holds the scripts"'
    rm "$T/tests/bats/pkg.bats"
    _refused 'tests/bats/pkg.bats does not exist'
}

@test "bats: a case that can skip itself is refused, in each spelling" {
    local line
    for line in 'skip "later"' '[ -n "$X" ] || skip "no X"' 'if true; then skip; fi' 'true && skip "x"'; do
        _tree
        _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' "    $line"$'\n    [ -f Scripts/a.lua ]'
        _refused 'can skip itself'
    done
    # The word in a message or a comment is not the command.
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    echo "do not skip this"  # skip\n    [ -f Scripts/a.lua ]'
    _ok
}

@test "bats: a setup that can skip every case is refused unless it is a known guard" {
    _sub tests/bats/pkg.bats '    # skip "in a comment"' '    [ "$(date +%Y)" = 2026 ] || skip "the fixture no longer applies"'
    _refused 'setup() can skip every case'
    _tree
    _sub tests/bats/pkg.bats '    # skip "in a comment"' '    [ $(( BATS_TEST_NUMBER % ${PKG_SHARD#*/} )) -eq "${PKG_SHARD%/*}" ] || skip "runs in another shard"'
    _ok
}

@test "bats: a file no wrapper runs, or only a wrapper CI leaves out, is refused" {
    _sub scripts/dev/test-pkg-bats.sh 'BATS_FILE="tests/bats/pkg.bats"' '# BATS_FILE="tests/bats/pkg.bats"'
    _refused 'tests/bats/pkg.bats is run by no wrapper'
    _tree
    _sub scripts/dev/test-pkg-bats.sh 'tests/bats/pkg.bats' 'tests/bats/pkg.bats.old'
    _refused 'is run by no wrapper'
    _tree
    mv "$T/scripts/dev/test-pkg-bats.sh" "$T/scripts/dev/test-docs.sh"
    _refused 'is run only by test-docs.sh, which CI leaves out'
    # A wrapper whose name only contains a denied name still runs.
    mv "$T/scripts/dev/test-docs.sh" "$T/scripts/dev/test-docs-extra.sh"
    _ok
}

@test "bats: without the list of wrappers CI leaves out the check cannot decide" {
    printf 'CI_SKIP=none\n' > "$T/scripts/dev/test-all.sh"
    _check
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"CI_SKIP_RE"* ]]
}

@test "a lane that no longer runs its list, or that a release does not read, is refused" {
    _sub .github/workflows/agentic-selftests.yml 'run: bash scripts/dev/run-selftests-parallel.sh' 'run: bash scripts/dev/run-selftests-parallel.sh || true'
    _refused 'no longer has the line `run: bash scripts/dev/run-selftests-parallel.sh`'
    _tree
    _sub .github/workflows/agentic-selftests.yml 'run: bash scripts/dev/run-selftests-parallel.sh' '# run: bash scripts/dev/run-selftests-parallel.sh'
    _refused 'no longer has the line'
    _tree
    _sub .github/workflows/agentic-selftests.yml 'name: Agentic self-tests (bats)' 'name: Agentic self-tests'
    _refused 'the lane that runs it is gone'
    _tree
    jq 'del(.workflows.checked["agentic-selftests.yml"])' "$REPO_ROOT/scripts/publish/release-gate.json" > "$T/scripts/publish/release-gate.json"
    _refused 'agentic-selftests.yml is not a workflow the release gate reads'
    _tree
    jq '.workflows.required["build-and-test.yml"].required_jobs -= ["Windows + MSVC"]' "$REPO_ROOT/scripts/publish/release-gate.json" > "$T/scripts/publish/release-gate.json"
    _refused 'the job "Windows + MSVC" is not among the required jobs'
    _tree
    _sub .github/workflows/build-and-test.yml 'if [ "$status" = "fail" ]; then' 'if false; then'
    _refused 'Bucket-E UI tests (Mesa headless GL)' 'no longer has the line'
    _tree
    _sub .github/workflows/build-and-test.yml './build/posix-core-check/tests/SmatchetCommandsTests' 'true'
    _refused 'Mobile — POSIX core compile gate (Linux clang)' 'no longer has the line'
}

@test "doctest: a case that is gone, commented out or inside #if 0 is refused" {
    _only doctest
    _sub tests/Core/Thing.test.cpp '"its fields"' '"its values"'
    _refused 'has no case named "thing: keeps its fields"'
    _tree
    _only doctest
    _sub tests/Core/Thing.test.cpp $'TEST_CASE("thing: keeps "\n          "its fields") {' $'// TEST_CASE("thing: keeps " "its fields") {\nstatic void unused() {'
    _refused 'has no case named'
    _tree
    _record 7 '.tests = [{kind: "doctest", path: "tests/Core/Thing.test.cpp", name: "a disabled case"}]'
    _refused 'has no case named "a disabled case"'
    _record 7 '.tests = [{kind: "doctest", path: "tests/Core/Thing.test.cpp", name: "inside a string"}]'
    _refused 'has no case named "inside a string"'
    # A fixture case is found by its name.
    _record 7 '.tests = [{kind: "doctest", path: "tests/Core/Thing.test.cpp", name: "thing: with a fixture"}]'
    _ok
}

@test "doctest: a case that is skipped, may fail, or only warns is refused" {
    _only doctest
    _sub tests/Core/Thing.test.cpp '"its fields") {' '"its fields" * doctest::skip(true)) {'
    _refused 'carries doctest::skip'
    _tree
    _only doctest
    _sub tests/Core/Thing.test.cpp '"its fields") {' $'"its fields"\n    * doctest::may_fail()) {'
    _refused 'carries doctest::may_fail'
    _tree
    _only doctest
    _sub tests/Core/Thing.test.cpp $'TEST_CASE("thing: keeps "\n          "its fields") {' 'SMATCHET_QUARANTINED_TEST_CASE("thing: keeps its fields", "flaky", "someone") {'
    _refused 'is quarantined'
    _tree
    _only doctest
    _sub tests/Core/Thing.test.cpp 'CHECK(text != nullptr);' 'SMATCHET_QT_CHECK(text != nullptr);'
    _refused 'uses a quarantined check'
}

@test "doctest: a file that left its program's source list is refused, wherever else it is named" {
    _only doctest
    _sub tests/CMakeLists.txt '    Core/Thing.test.cpp' '    # Core/Thing.test.cpp'
    _refused 'tests/Core/Thing.test.cpp is in the source list of no test program'
    # Named in a comment of the list, and in the list of a program no lane of the table runs.
    _record 7 '.tests = [{kind: "doctest", path: "tests/Core/Commented.test.cpp", name: "thing: keeps its fields"}]'
    _refused 'tests/Core/Commented.test.cpp is in the source list of no test program'
    _record 7 '.tests = [{kind: "doctest", path: "tests/Core/Tsan.test.cpp", name: "thing: keeps its fields"}]'
    _refused 'tests/Core/Tsan.test.cpp is in the source list of no test program'
    _tree
    _only doctest
    _sub tests/CMakeLists.txt 'add_test(NAME smatchet_tests COMMAND SmatchetTests)' 'message(STATUS "no ctest")'
    _refused 'so ctest does not run SmatchetTests'
}

@test "ui: a test that is gone, has a built name, is not compiled or not registered is refused" {
    _only ui
    _sub tests/ui/pane.test.cpp '"KeepsItsView"' '"KeepsItsLayout"'
    _refused 'registers no test "Pane/KeepsItsView"'
    _record 7 '.tests = [{kind: "ui", path: "tests/ui/pane.test.cpp", name: "Pane/Built"}]'
    _refused 'a test whose name is built at run time cannot be named by a record'
    _record 7 '.tests = [{kind: "ui", path: "tests/ui/pane.test.cpp", name: "KeepsItsView"}]'
    _refused 'a UI test is named Group/Name'
    _tree
    _only ui
    _sub tests/ui/CMakeLists.txt '    "${CMAKE_CURRENT_SOURCE_DIR}/pane.test.cpp"' '    # "${CMAKE_CURRENT_SOURCE_DIR}/pane.test.cpp"'
    _refused 'is not in _SMATCHET_UI_TEST_SOURCES'
    _tree
    _only ui
    _sub tests/ui/ui_tests_registry.cpp '    SmatchetRegisterPaneTests(engine);' '    // SmatchetRegisterPaneTests(engine);'
    _refused 'calls none of the file'"'"'s register functions (SmatchetRegisterPaneTests)'
    _tree
    _only ui
    printf 'Pane/KeepsItsView  # hangs under Mesa\n' >> "$T/tests/ui/not-run-in-ci.txt"
    _refused 'tests/ui/not-run-in-ci.txt lists Pane/KeepsItsView: no CI lane runs it'
}

@test "contract-snapshot: a line the snapshot lost, a snapshot nothing compares, and an app snapshot are refused" {
    _only contract-snapshot
    _sub tests/contracts/commands.snap 'command pane.new {}' 'command pane.create {}'
    _refused 'tests/contracts/commands.snap has no line `command pane.new {}`'
    _tree
    _only contract-snapshot
    _sub tests/Commands/CommandContractSnapshot.posix.test.cpp '"commands.snap"' '"other.snap"'
    _refused 'no longer names commands.snap'
    _tree
    _only contract-snapshot
    _sub tests/CMakeLists.txt '        Commands/CommandContractSnapshot.posix.test.cpp' ''
    _refused 'is in the source list of no test program'
    _record 7 '.tests = [{kind: "contract-snapshot", path: "tests/contracts/commands-app.snap", name: "command app.x {}"}]'
    _refused 'is compared by a UI test: name that test'
    _record 7 '.tests = [{kind: "contract-snapshot", path: "tests/contracts/unknown.snap", name: "x"}]'
    _refused 'has no known reader'
}

# ---------------------------------------------------------------- the records

@test "a record that is not in the reviewed form is refused, each way" {
    bad() { # <jq filter> <text of the refusal>
        _record 7 "$1"
        _refused "$2"
    }
    bad '.schema = 2' '"schema" must be 1'
    bad '.issue = 8' '"issue" must be the issue number'
    bad '.versions = []' '"versions" must list'
    bad '.versions = ["v1.2.3"]' '"versions" must list'
    bad '.state = "done"' '"state" must be one of'
    bad '.what_escaped = "short"' '"what_escaped" must be 15 to 2000 characters'
    bad '.what_escaped = "two lines\nof text, which a record does not hold"' 'one paragraph'
    bad '.root_cause = "unknown"' 'or exactly "not established"'
    bad '.gate = "R9"' '"gate" must be the release gate'
    bad '.gate_existed = "no"' '"gate_existed" must be true or false'
    bad '.fixed_by = ["#5"]' '"fixed_by" must be a list of pull request numbers'
    bad '.severity = "high"' 'unknown field(s): severity'
    bad '.tests = []' 'a closed record names 1 to 8 tests'
    bad 'del(.tests)' 'a closed record names 1 to 8 tests'
    bad '.tests[0].kind = "manual"' 'unknown kind '"'"'manual'"'"''
    bad '.tests[0].path = "tests/bats/../../etc/passwd.bats"' 'is not a path of a bats test'
    bad '.tests[0].path = "scripts/dev/x.bats"' 'is not a path of a bats test'
    bad '.tests[0].lane = "x"' 'must hold exactly kind, path and name'
    bad '.tests += [.tests[0]]' 'names the same test twice'
    bad '.reason = "because it is fine now"' 'a closed record has no "reason"'
    bad '.state = "open" | del(.tests)' '"reason" must be text'
    bad '.state = "open" | .reason = "The fix is not written yet."' 'only a closed record names tests'
    bad '.state = "open" | del(.tests) | .reason = "The fix is not written yet." | .owner = "someone"' 'an open record has no "owner"'
    bad '.state = "no-test-possible" | del(.tests) | .reason = "Needs a GPU no runner has."' '"owner" must be the GitHub login'
    bad '.state = "not-an-escape" | del(.tests) | .reason = "The defect was in no release." | .owner = "someone"' '"decided" must be the date'
    bad '.state = "not-an-escape" | del(.tests) | .reason = "The defect was in no release." | .owner = "a person" | .decided = "2026-12-30"' '"owner" must be the GitHub login'
}

@test "a record in each state is accepted in its form, and the report shows what a person decided" {
    _record 8 '.state = "open" | del(.tests) | .reason = "The fix is not written yet." | .root_cause = "not established"'
    _record 9 '.state = "no-test-possible" | del(.tests) | .reason = "Needs a GPU no runner has." | .owner = "some-owner" | .decided = "2026-12-30"'
    _record 10 '.state = "not-an-escape" | del(.tests) | .reason = "The defect was in no release." | .owner = "some-owner" | .decided = "2026-12-30"'
    _ok
    [[ "$output" == *"owed    #8 (1.2.3): open. The fix is not written yet. Root cause: not established."* ]] || { echo "$output"; false; }
    [[ "$output" == *"4 record(s), 4 test(s) proven, 1 owed"* ]] || { echo "$output"; false; }
    run python3 "$ESCAPES" report --root "$T"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"closed (1)"*"#7 (1.2.3): closed, 4 test(s)"*"no-test-possible (1)"*"Needs a GPU no runner has. Decided by some-owner on 2026-12-30."*"not-an-escape (1)"*"The defect was in no release. Decided by some-owner on 2026-12-30."* ]] || { echo "$output"; false; }
}

@test "a file that is not a record, a repeated key, and a missing ledger are refused" {
    printf 'notes\n' > "$T/tests/release-escapes/notes.txt"
    _refused 'tests/release-escapes/notes.txt: not a record'
    rm "$T/tests/release-escapes/notes.txt"
    cp "$T/tests/release-escapes/7.json" "$T/tests/release-escapes/07.json"
    _refused '07.json: not a record'
    rm "$T/tests/release-escapes/07.json"
    printf '{"schema": 1, "issue": 7, "state": "open", "state": "closed"}\n' > "$T/tests/release-escapes/7.json"
    _refused "the key 'state' is given twice"
    printf '[]\n' > "$T/tests/release-escapes/7.json"
    _refused 'a record is a JSON object'
    printf '# Release escapes\n' > "$T/tests/release-escapes/README.md"
    _record 7 '.'
    _ok
    rm -r "$T/tests/release-escapes"
    _check
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    [[ "$output" == *"the ledger directory tests/release-escapes is missing"* ]]
}

@test "a private record holds a reference and nothing else" {
    printf '{"schema": 1, "visibility": "private", "reference": "GHSA-abcd-1234-efgh"}\n' > "$T/tests/release-escapes/private-1.json"
    printf '{"schema": 1, "visibility": "private", "reference": "SECURITY-2026-12-30"}\n' > "$T/tests/release-escapes/private-2.json"
    _ok
    run python3 "$ESCAPES" report --root "$T"
    [[ "$output" == *"private (2)"*"private-1: private (GHSA-abcd-1234-efgh). Its test is not named here and not checked by this script."* ]] || { echo "$output"; false; }
    local extra
    for extra in '"versions": ["1.2.3"]' '"what_escaped": "A token is written to the log file."' '"state": "open"' '"tests": []' '"issue": 5'; do
        printf '{"schema": 1, "visibility": "private", "reference": "CVE-2026-12345", %s}\n' "$extra" > "$T/tests/release-escapes/private-1.json"
        _refused 'a private record holds only reference, schema, visibility'
    done
    for extra in 'the token leak in the log' 'GHSA-abcd-1234-efgh: path traversal in the importer' ''; do
        jq -n --arg r "$extra" '{schema: 1, visibility: "private", reference: $r}' > "$T/tests/release-escapes/private-1.json"
        _refused '"reference" must be an advisory id'
    done
    # The private form under an issue's name, and a public record under a private name.
    printf '{"schema": 1, "visibility": "private", "reference": "CVE-2026-12345"}\n' > "$T/tests/release-escapes/9.json"
    rm "$T/tests/release-escapes/private-1.json"
    _refused '9.json: a private record is named private-<n>.json'
    rm "$T/tests/release-escapes/9.json"
    cp "$T/tests/release-escapes/7.json" "$T/tests/release-escapes/private-3.json"
    _refused 'private-3.json: a private record is named private-<n>.json'
}

# ---------------------------------------------------------------- what a change may not take away

_commit() { git -C "$T" add -A && git -C "$T" -c user.name=t -c user.email=t@example.invalid commit -q -m "$1"; }
_history() {
    git -C "$T" init -q -b develop
    _record 8 '.state = "open" | del(.tests) | .reason = "The fix is not written yet."'
    _commit base
    git -C "$T" checkout -q -b change
}

@test "history: a deleted record is refused" {
    _history
    git -C "$T" rm -q tests/release-escapes/8.json
    _commit "drop a record"
    _check --base develop
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"tests/release-escapes/8.json was deleted. A record of a release escape is never removed"* ]] || { echo "$output"; false; }
    # Without --base nothing compares, which is why the pull-request case passes it.
    _ok
}

@test "history: a closed record turned into not-an-escape, or left closed with fewer tests, is refused" {
    _history
    _record 7 '.state = "not-an-escape" | del(.tests) | .reason = "It was never in a release." | .owner = "some-owner" | .decided = "2026-12-30"'
    _commit "reclassify"
    _check --base develop
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *'7.json was closed with a test and is now "not-an-escape"'* ]] || { echo "$output"; false; }
    _record 7 '.tests |= .[0:2]'
    _commit "fewer tests"
    _check --base develop
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"7.json names fewer tests than before (2, was 4)"* ]] || { echo "$output"; false; }
}

@test "history: a replaced test, a reopened record and a new record are accepted" {
    _history
    _record 7 '.tests[0].name = "another case"'
    _record 9 '.'
    _commit "rename"
    _check --base develop
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    _record 7 '.state = "open" | del(.tests) | .reason = "The test did not fail on the defect."'
    _record 8 '.state = "closed" | del(.reason) | .tests = [{kind: "bats", path: "tests/bats/pkg.bats", name: "another case"}]'
    _commit "reopen one, close one"
    _check --base develop
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "history: a base that is not there cannot be decided, and a base that is not a ref is a usage error" {
    _history
    _check --base origin/nowhere
    [ "$status" -eq 3 ] || { echo "$output"; false; }
    _check --base '--upload-pack=x'
    [ "$status" -eq 2 ] || { echo "$output"; false; }
}
