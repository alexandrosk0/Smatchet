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
    needs: changes
    if: ${{ needs.changes.outputs.code == 'true' && needs.changes.outputs.android_only != 'true' }}
    steps:
      - name: Upload the log
        if: failure()
        continue-on-error: true
        run: echo upload
      - name: Run ctest (MSVC)
        run: ctest --output-on-failure --no-tests=error
  bucket-e-ui-tests:
    name: Bucket-E UI tests (Mesa headless GL)
    steps:
      - name: Run the UI suite
        id: run-bucket-e
        continue-on-error: true
        run: ./ui-tests
      - name: verdict
        if: always()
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
    printf 'TEST_CASE("contract snapshot: command names, aliases, flags and argument schemas") { surface.FileName = "commands.snap"; }\n' \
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
#if defined(SMATCHET_BUILD_UI_TESTS)
namespace {
void RegisterSplitVariant(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "Pane", "Split");
    t->TestFunc = [](ImGuiTestContext* ctx) { ctx->Yield(); };
}
void RegisterOrphanVariant(ImGuiTestEngine* engine) {
    IM_REGISTER_TEST(engine, "Pane", "Orphan");
}
} // namespace
extern "C" void SmatchetRegisterPaneTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "Pane", "KeepsItsView");
    Add(engine, "Built");
    RegisterSplitVariant(engine);
}
#endif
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

@test "the bats proof reads the bats files of this repository as bats does" {
    # Calibration: every case bats finds is found here (none lost in a string or here-document),
    # no file is said to skip outside its cases, and the proof holds for most of a sample.
    run python3 - "$ESCAPES" "$REPO_ROOT" <<'EOF'
import importlib.util, os, re, sys
spec = importlib.util.spec_from_file_location("release_escapes", sys.argv[1])
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
tree = module.Tree(sys.argv[2])
cases = tried = proven = 0
wrong = []
for file_name in sorted(os.listdir(os.path.join(sys.argv[2], "tests", "bats"))):
    if not file_name.endswith(".bats"):
        continue
    path = "tests/bats/" + file_name
    text = tree.text(path)
    units, _, lost = module._bats_units(text)
    names = [name for kind, name, _ in units if kind == "case"]
    code, plain, _ = module.shell_code(text)
    if lost:
        wrong.append("%s: the reading loses its place at line %s" % (path, lost))
    written = sum(1 for index, line in enumerate(text.split("\n")) if plain[index] and module.BATS_CASE.match(line))
    if written != len(names):
        wrong.append("%s: %d cases written, %d read" % (path, written, len(names)))
    cases += len(names)
    for name in names[::11]:
        tried += 1
        problems, _ = module.prove_bats(tree, path, name)
        proven += not problems
        wrong.extend(problem for problem in problems if "outside every case" in problem)
print("%d cases, %d tried, %d proven" % (cases, tried, proven))
if wrong or cases < 1000 or proven < 0.5 * tried:
    sys.exit("\n".join(wrong[:20]) or "too few are proven")
EOF
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "the UI proof holds for the UI tests as they are written in this repository" {
    # Calibration: a rule that refuses the shapes the real tests have would make every UI
    # escape impossible to close, and no record would show it until the first one.
    run python3 - "$ESCAPES" "$REPO_ROOT" <<'EOF'
import importlib.util, os, sys
spec = importlib.util.spec_from_file_location("release_escapes", sys.argv[1])
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
tree = module.Tree(sys.argv[2])
seen = proven = 0
refused = []
for file_name in sorted(os.listdir(os.path.join(sys.argv[2], "tests", "ui"))):
    if not file_name.endswith(".cpp"):
        continue
    path = "tests/ui/" + file_name
    text = tree.text(path)
    masked = module.mask_cpp(text)
    for match in module.UI_DECLARATION.finditer(masked):
        close = module._matching(masked, match.end() - 1, "(", ")")
        commas = module._split_arguments(masked, match.end(), close - 1) if close > 0 else []
        if len(commas) != 2:
            continue
        group, _ = module._literals(text, masked, commas[0] + 1, commas[1])
        name, _ = module._literals(text, masked, commas[1] + 1, close - 1)
        if group is None or name is None:
            continue
        seen += 1
        if seen % 5:
            continue
        problems, _ = module.prove_ui(tree, path, "%s/%s" % (group, name))
        if problems:
            refused.append(problems[0])
        else:
            proven += 1
print("%d UI tests with written names, every fifth tried: %d proven, %d refused" % (seen, proven, len(refused)))
if seen < 100 or proven < 0.95 * (proven + len(refused)):
    sys.exit("\n".join(refused[:20]))
EOF
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "the records the README shows are in the form the checker accepts" {
    run python3 - "$ESCAPES" "$REPO_ROOT/tests/release-escapes/README.md" <<'EOF'
import importlib.util, re, sys
spec = importlib.util.spec_from_file_location("release_escapes", sys.argv[1])
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
blocks = re.findall(r"```json\n(.*?)```", open(sys.argv[2], encoding="utf-8").read(), re.DOTALL)
names = ["3288.json", "private-1.json", "private-2.json"]
if len(blocks) != len(names):
    sys.exit("the README has %d json blocks, the test knows %d" % (len(blocks), len(names)))
for name, block in zip(names, blocks):
    record, problems = module.parse_record(block, name)
    if problems:
        sys.exit("%s: %s" % (name, "; ".join(problems)))
kinds = set(re.findall(r"^\| `([a-z-]+)` \| ", open(sys.argv[2], encoding="utf-8").read(), re.MULTILINE))
if not set(module.TEST_KINDS) <= kinds:
    sys.exit("the README does not name every kind: %s" % sorted(set(module.TEST_KINDS) - kinds))
EOF
    [ "$status" -eq 0 ] || { echo "$output"; false; }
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

@test "bats: a skip behind a helper, in a case arm, or after a brace in a here-document is refused" {
    # A helper of the file that skips, called by the case; and one that reaches it through another.
    printf '%s\n' '_need_x() { [ -n "$X" ] || skip "no X"; }' '_prepare() {' '    _need_x' '}' >> "$T/tests/bats/pkg.bats"
    _ok
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    _need_x\n    [ -f Scripts/a.lua ]'
    _refused 'the case "a package holds the scripts" can skip itself: it calls _need_x'
    _sub tests/bats/pkg.bats $'    _need_x\n    [ -f Scripts/a.lua ]' $'    _prepare\n    [ -f Scripts/a.lua ]'
    _refused 'it calls _prepare (it calls _need_x, which can skip)'
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    case "$(uname)" in\n        Linux) ;;\n        *) skip "linux only" ;;\n    esac'
    _refused 'can skip itself (`*) skip "linux only" ;;`)'
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    cat > "$T/x.sh" <<EOF\nf() {\n}\nEOF\n    skip "after the brace"'
    _refused 'can skip'
    # setup written another way, and a setup that skips through a helper.
    _tree
    _sub tests/bats/pkg.bats 'setup() {' $'setup () {\n    skip "all of it"'
    _refused 'setup can skip every case (`skip "all of it"`)'
    _tree
    _sub tests/bats/pkg.bats 'setup() {' $'function setup {\n    skip "all of it"'
    _refused 'setup can skip every case'
    _tree
    printf '%s\n' '_need_x() { [ -n "$X" ] || skip "no X"; }' >> "$T/tests/bats/pkg.bats"
    _sub tests/bats/pkg.bats '    # skip "in a comment"' '    _need_x'
    _refused 'setup can skip every case (it calls _need_x, which can skip)'
    _tree
    printf '%s\n' 'setup_file() {' '    [ -d /opt/tool ] || skip "no tool"' '}' >> "$T/tests/bats/pkg.bats"
    _refused 'setup_file can skip every case'
    # Other ways of reaching the command.
    local line
    for line in '! skip "x"' 'X=1 skip "x"' 'command skip' '[ -n "$X" ] ||skip'; do
        _tree
        _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' "    $line"
        _refused 'can skip itself'
    done
    # A string that runs over lines hides nothing: the skip after it is still a command.
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    python3 -c "\nimport yaml\n" || skip "no yaml"'
    _refused 'can skip itself'
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    python3 -c \'\nimport yaml\n\' 2>/dev/null || skip \'no yaml\''
    _refused 'can skip itself'
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    x="$(sed \'s/"//\' f)" || skip'
    _refused 'can skip itself'
    # The word in a message, in a here-document or behind a brace in a string is no command, and
    # a brace in the first column of a string does not end the case.
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    echo "we skip nothing"\n    cat > f <<EOF\nfiles: none\n}\nexit 0\nEOF\n    x="\n}\n"\n    [ -f Scripts/a.lua ]'
    _ok
    # The word in text that runs over lines: the reading may be right, or may have lost a quote.
    # The file is refused instead of proven on a guess.
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    cat > f <<EOF\nfiles to skip: none\nEOF'
    _refused 'tests/bats/pkg.bats cannot be read for sure: line'
    # A quote the reading loses and finds again hides the start of setup(): the skip in it would
    # be taken for a line of the function above.
    _tree
    _sub tests/bats/pkg.bats 'setup() {' $'fmt() {\n    v="${x//\'"\'/}"\n}\n\nsetup() {\n    # don\'t run without the tool\n    skip x'
    _refused 'tests/bats/pkg.bats: setup can skip every case (`skip x`)'
    # What follows a function-like line inside setup() is still setup's: a line of a script it
    # writes, a stub it defines (on one line, over lines, at the left margin).
    local inner
    for inner in $'    cat >/dev/null <<EOF\nfoo() {\n  echo hi\n}\nEOF' $'    s=\'\nfoo() {\n\''  \
                 $'    curl() { echo hi; }' $'    curl() {\n        echo hi\n    }' $'curl() {\n    echo hi\n}' $'curl() {\n    echo hi\n}\n    git() {\n        echo hi\n    }' \
                 $'    cat >/dev/null <<EOF\nc.commit()\nEOF'; do
        _tree
        _sub tests/bats/pkg.bats 'setup() {' $'setup() {\n'"$inner"$'\n    command -v zz || skip x'
        _refused 'tests/bats/pkg.bats: setup can skip every case (`command -v zz || skip x`)'
    done
    # A brace at the left margin that closes a group, or a stub closed by an indented brace, does
    # not end setup(): its braces are counted.
    for inner in $'    {\n    true\n}\nstub() {\n    :\n    }' $'curl() {\n    echo hi\n}\ngit() {\n    echo hi\n    }'; do
        _tree
        _sub tests/bats/pkg.bats 'setup() {' $'setup() {\n'"$inner"$'\n    command -v zz || skip x'
        _refused 'tests/bats/pkg.bats: setup can skip every case (`command -v zz || skip x`)'
    done
    # A closing brace that is a word or a pattern evens the count out early: such a file is refused.
    for inner in '    x=${y:-}}' '    [[ $x != *} ]]' '    echo }'; do
        _tree
        _sub tests/bats/pkg.bats 'setup() {' $'setup() {\n'"$inner"$'\ncurl() {\n    echo hi\n}\ngit() {\n    echo hi\n    }\n    command -v zz || skip x'
        _refused 'tests/bats/pkg.bats cannot be read for sure: its cases and functions close more braces than they open'
    done
    # A helper that follows setup() and skips is not setup's, and a case that does not call it runs.
    _tree
    printf '%s\n' '_unused() {' '    command -v tool >/dev/null || skip "no tool"' '}' >> "$T/tests/bats/pkg.bats"
    _ok
    _tree
    _sub tests/bats/pkg.bats 'setup() {' $'_unused() {\n    command -v zz || skip x\n}\n\nsetup() {'
    _ok
    local at='@test'
    _tree
    _sub tests/bats/pkg.bats "$at \"a package holds the scripts\" {" $'_unused() {\n    command -v zz || skip x\n}\n\n'"$at \"a package holds the scripts\" {"
    _ok
    # A function header with a comment, behind a quote the reading lost.
    _tree
    _sub tests/bats/pkg.bats 'setup() {' $'fmt() {\n    v="${x//\'"\'/}"\n}\n\nfunction setup # don\'t fail\n{\n    skip x'
    _refused 'setup can skip every case'
    # The same for a helper the case calls.
    _tree
    _sub tests/bats/pkg.bats 'setup() {' $'fmt() {\n    v="${x//\'"\'/}"\n}\n\n_need() {\n    # don\'t run without the tool\n    false || skip x\n}\n\nsetup() {'
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' '    _need'
    _refused 'can skip itself: it calls _need'
    # A line of a string that looks like the start of a case: bats takes it for one, and here it
    # shows that the reading is not where it must be, so nothing of the file is proven.
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    x="\n'"$at"$' \\"a package holds the scripts\\" {\n"\n    [ -f Scripts/a.lua ]'
    _sub tests/bats/pkg.bats $'    x="\n'"$at"$' \\"a package' $'    x="\n'"$at"' "a package'
    _sub tests/bats/pkg.bats 'the scripts\" {' 'the scripts" {'
    _refused 'tests/bats/pkg.bats cannot be read as shell: at line'
    # Where the reading loses its place, the skip after it is still found, or the file refused.
    local lines
    for lines in $'    x=$(cat <<EOF\nhello\nEOF\n)\n    skip "no tool"' $'    x=$((1 << n))\n    skip "no tool"' \
                 $'    (( x = 1 << n ))\n    skip "no tool"' $'    true;# it\'s\n    skip "no tool"' \
                 $'    cat <<END-X\nit\'s\nEND-X\n    skip "no tool"' $'    x=`echo \'"\'`\n    skip "no tool"'; do
        _tree
        _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' "$lines"
        _refused 'can skip itself (`skip "no tool"`)'
    done
    # The same for a call of a helper that skips.
    for lines in $'    x=$(cat <<EOF\nhello\nEOF\n)\n    _need' $'    x=`echo \'"\'`\n    _need' $'    (( x = 1 << n ))\n    _need'; do
        _tree
        _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' "$lines"
        printf '%s\n' '_need() {' '    command -v tool >/dev/null || skip "no tool"' '}' >> "$T/tests/bats/pkg.bats"
        _refused 'can skip itself: it calls _need'
    done
    # Shell the reading does lose its place in, and finds it again before the case ends: the
    # line between is blanked as if it were a string. Each line is read a second time as written.
    local off=$'    y="${x%\'"\'}"'
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' "$off"$'\n    skip "no tool"\n'"$off"
    _refused 'tests/bats/pkg.bats cannot be read for sure: line'
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' "$off"$'\n    _need\n'"$off"
    printf '%s\n' '_need() {' '    command -v tool >/dev/null || skip "no tool"' '}' >> "$T/tests/bats/pkg.bats"
    _refused 'can skip itself: it calls _need'
    # Lost to the end of the file.
    _tree
    _sub tests/bats/pkg.bats '    true' "$off"
    _refused 'tests/bats/pkg.bats cannot be read as shell'
    # A here-document that never ends leaves the file unreadable.
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    cat <<NEVER\n    [ -f Scripts/a.lua ]'
    _refused 'tests/bats/pkg.bats cannot be read as shell'
    # A skip outside every case and function: bats then finds no case in the file at all.
    _tree
    _sub tests/bats/pkg.bats 'setup() {' $'[ -n "$X" ] || skip "no X"\nsetup() {'
    _refused 'tests/bats/pkg.bats skips or leaves outside every case'
    _tree
    printf '%s\n' '_helper() {' '    true' '}' 'command -v tool >/dev/null || skip "no tool"' >> "$T/tests/bats/pkg.bats"
    _refused 'skips or leaves outside every case (`command -v tool >/dev/null || skip "no tool"`)'
    _tree
    printf '%s\n' '_need() { command -v tool >/dev/null || skip "no tool"; }' '_need' >> "$T/tests/bats/pkg.bats"
    _refused 'skips or leaves outside every case (`_need`)'
    # A function of a script the file writes at its top does not open anything.
    _tree
    printf '%s\n' 'cat > stub.sh <<EOF' 'stub() {' '  true; }' 'EOF' '[ -s stub.sh ] || skip "no stub"' >> "$T/tests/bats/pkg.bats"
    _refused 'skips or leaves outside every case (`[ -s stub.sh ] || skip "no stub"`)'
    _tree
    _sub tests/bats/pkg.bats 'setup() {' $'[ -n "$X" ] || return 0\nsetup() {'
    _refused 'skips or leaves outside every case (`[ -n "$X" ] || return 0`)'
}

@test "bats: a wrapper that hands bats a filter does not show the case runs" {
    _sub scripts/dev/test-pkg-bats.sh 'bats "$BATS_FILE"' 'bats --filter "another" "$BATS_FILE"'
    _refused 'is run only by test-pkg-bats.sh, which hands bats a filter'
    _tree
    _sub scripts/dev/test-pkg-bats.sh 'bats "$BATS_FILE"' 'bats -f another "$BATS_FILE"'
    _refused 'hands bats a filter'
    local spelling
    for spelling in $'bats --tap \\\n    --filter another "$BATS_FILE"' $'bats --tap \\\n    -f another "$BATS_FILE"' $'args=(--tap -f another)\nbats "${args[@]}" "$BATS_FILE"' $'ARGS="-f another"\nbats $ARGS "$BATS_FILE"' '"$BATS_BIN" --tap -f another "$BATS_FILE"' $'args=(--filter another)\nbats "${args[@]}" "$BATS_FILE"' 'bats --negative-filter scripts "$BATS_FILE"' '"$BATS" -f another "$BATS_FILE"'; do
        _tree
        _sub scripts/dev/test-pkg-bats.sh 'bats "$BATS_FILE"' "$spelling"
        _refused 'hands bats a filter'
    done
    # A second wrapper that runs the whole file is enough.
    printf 'bats --tap tests/bats/pkg.bats\n' > "$T/scripts/dev/test-pkg-all-bats.sh"
    _ok
}

@test "bats: a setup that can skip every case is refused unless it is a known guard" {
    _sub tests/bats/pkg.bats '    # skip "in a comment"' '    [ "$(date +%Y)" = 2026 ] || skip "the fixture no longer applies"'
    _refused 'setup can skip every case'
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
    # A step that is skipped, or whose failure is masked, leaves the job green.
    _tree
    _sub .github/workflows/agentic-selftests.yml '        run: bash scripts/dev/run-selftests-parallel.sh' $'        if: false\n        run: bash scripts/dev/run-selftests-parallel.sh'
    _refused 'in a step that carries `if: false`'
    _tree
    _sub .github/workflows/agentic-selftests.yml '        run: bash scripts/dev/run-selftests-parallel.sh' $'        run: bash scripts/dev/run-selftests-parallel.sh\n        continue-on-error: true'
    _refused 'in a step that carries `continue-on-error: true`'
    _tree
    _sub .github/workflows/agentic-selftests.yml '    name: Agentic self-tests (bats)' $'    name: Agentic self-tests (bats)\n    continue-on-error: true'
    _refused 'carries `continue-on-error: true`, so a failure does not fail it'
    _tree
    _sub .github/workflows/agentic-selftests.yml '    name: Agentic self-tests (bats)' $'    name: Agentic self-tests (bats)\n    if: github.event_name == \'push\''
    _refused 'carries the condition `if: github.event_name == '"'"'push'"'"'`, which is not the reviewed one'
    _tree
    _sub .github/workflows/build-and-test.yml "    if: \${{ needs.changes.outputs.code == 'true' && needs.changes.outputs.android_only != 'true' }}" '    if: false'
    _refused 'the job "Windows + MSVC" of build-and-test.yml carries the condition `if: false`'
    _tree
    _sub .github/workflows/build-and-test.yml $'        if: always()\n        run: |\n          if [ "$status"' $'        if: success()\n        run: |\n          if [ "$status"'
    _refused 'in a step that carries `if: success()`'
    # The same keys as YAML also reads them, and where YAML also takes them.
    local key
    for key in '        if : false' '        "if": false' "        'continue-on-error': true" '        continue-on-error : true'; do
        _tree
        _sub .github/workflows/agentic-selftests.yml '        run: bash scripts/dev/run-selftests-parallel.sh' "$key"$'\n        run: bash scripts/dev/run-selftests-parallel.sh'
        _refused 'in a step that carries'
    done
    for key in '    if: false' '    continue-on-error: true' '    "if": false'; do
        _tree
        printf '%s\n' "$key" >> "$T/.github/workflows/agentic-selftests.yml"
        _refused 'the job "Agentic self-tests (bats)" of agentic-selftests.yml carries'
    done
    _tree
    _sub .github/workflows/agentic-selftests.yml $'      - name: test-all.sh\n        run: bash scripts/dev/run-selftests-parallel.sh' $'      -   name: test-all.sh\n          if: false\n          run: bash scripts/dev/run-selftests-parallel.sh'
    _refused 'in a step that carries `if: false`'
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

@test "doctest: a decorator without its namespace, or on the suite, is refused" {
    _only doctest
    _sub tests/Core/Thing.test.cpp '"its fields") {' '"its fields" * skip()) {'
    _refused 'carries doctest::skip'
    _tree
    _only doctest
    _sub tests/Core/Thing.test.cpp '#include "doctest.h"' $'#include "doctest.h"\nTEST_SUITE_BEGIN("things" * doctest::skip());'
    _refused 'a test suite of the file carries doctest::skip'
    _tree
    _only doctest
    _sub tests/Core/Thing.test.cpp '#include "doctest.h"' $'#include "doctest.h"\nTEST_SUITE("things" * doctest::may_fail()) {\n}'
    _refused 'a test suite of the file carries doctest::may_fail'
    _tree
    _only doctest
    _sub tests/Core/Thing.test.cpp '"its fields") {' '"its fields" * dt::skip()) {'
    _refused 'carries doctest::skip'
    _tree
    _only doctest
    _sub tests/Core/Thing.test.cpp '#include "doctest.h"' $'#include "doctest.h"\nDOCTEST_TEST_SUITE_BEGIN("things" * doctest::skip());'
    _refused 'a test suite of the file carries doctest::skip'
    _tree
    _only doctest
    printf 'set_tests_properties(smatchet_tests PROPERTIES DISABLED TRUE)\n' >> "$T/tests/CMakeLists.txt"
    _refused 'tests/CMakeLists.txt sets DISABLED on a test'
    # A suite that only has a name changes nothing.
    _tree
    _only doctest
    _sub tests/Core/Thing.test.cpp '#include "doctest.h"' $'#include "doctest.h"\nTEST_SUITE_BEGIN("things * skip()");'
    _ok
}

@test "ui: a test in a register function the registry does not call is refused" {
    _only ui
    cat >> "$T/tests/ui/pane.test.cpp" <<'EOF'
extern "C" void SmatchetRegisterPaneExtraTests(ImGuiTestEngine* engine) {
    IM_REGISTER_TEST(engine, "Pane", "Extra");
}
void Loose(ImGuiTestEngine* engine) {
    IM_REGISTER_TEST(engine, "Pane", "Loose");
}
EOF
    _ok
    _record 7 '.tests = [{kind: "ui", path: "tests/ui/pane.test.cpp", name: "Pane/Extra"}]'
    _refused 'is registered in SmatchetRegisterPaneExtraTests, which no register function that tests/ui/ui_tests_registry.cpp calls reaches (SmatchetRegisterPaneTests)'
    _record 7 '.tests = [{kind: "ui", path: "tests/ui/pane.test.cpp", name: "Pane/Loose"}]'
    _refused 'is registered in Loose, which no register function'
    # A helper that the register function calls registers its test; one nobody calls does not.
    _record 7 '.tests = [{kind: "ui", path: "tests/ui/pane.test.cpp", name: "Pane/Split"}]'
    _ok
    _record 7 '.tests = [{kind: "ui", path: "tests/ui/pane.test.cpp", name: "Pane/Orphan"}]'
    _refused 'is registered in RegisterOrphanVariant, which no register function'
    # A name with a blank in it is found in the list of tests no lane runs.
    _sub tests/ui/pane.test.cpp '"KeepsItsView"' '"Keeps its view"'
    _record 7 '.tests = [{kind: "ui", path: "tests/ui/pane.test.cpp", name: "Pane/Keeps its view"}]'
    _ok
    printf 'Pane/Keeps its view# hangs\n' >> "$T/tests/ui/not-run-in-ci.txt"
    _refused 'not-run-in-ci.txt lists Pane/Keeps its view'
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
    _refused 'which no register function that tests/ui/ui_tests_registry.cpp calls reaches (it calls none of the file)'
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
    # The case that compares the snapshot is held like any recorded doctest.
    _tree
    _only contract-snapshot
    _sub tests/Commands/CommandContractSnapshot.posix.test.cpp 'argument schemas")' 'argument schemas" * doctest::skip())'
    _refused 'CommandContractSnapshot.posix.test.cpp: the case "contract snapshot: command names, aliases, flags and argument schemas" carries doctest::skip'
    _tree
    _only contract-snapshot
    printf '// "commands.snap" TEST_CASE("contract snapshot: command names, aliases, flags and argument schemas")\n' > "$T/tests/Commands/CommandContractSnapshot.posix.test.cpp"
    _refused 'has no case named "contract snapshot: command names'
    _tree
    _record 7 '.tests = [{kind: "contract-snapshot", path: "tests/contracts/commands.snap", name: "# header"}]'
    _refused '`# header` is a comment line of tests/contracts/commands.snap'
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
    bad '.severity = "high"' 'unknown field(s): "severity"'
    bad '.tests = []' 'a closed record names 1 to 8 tests'
    bad 'del(.tests)' 'a closed record names 1 to 8 tests'
    bad '.tests[0].kind = "manual"' 'unknown kind "manual"'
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
    _refused 'tests/release-escapes/"notes.txt": not a record'
    rm "$T/tests/release-escapes/notes.txt"
    cp "$T/tests/release-escapes/7.json" "$T/tests/release-escapes/07.json"
    _refused '"07.json": not a record'
    rm "$T/tests/release-escapes/07.json"
    printf '{"schema": 1, "issue": 7, "state": "open", "state": "closed"}\n' > "$T/tests/release-escapes/7.json"
    _refused 'a key is given twice'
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

@test "a private record holds a reference and a state, and is owed while it is open" {
    _private() { jq -n "{schema: 1, visibility: \"private\", reference: \"$2\", state: \"open\"} | $3" > "$T/tests/release-escapes/private-$1.json"; }
    _private 1 GHSA-abcd-1234-efgh '.'
    _private 2 SECURITY-2026-12-30 '.state = "closed" | .owner = "some-owner" | .decided = "2026-12-30"'
    run python3 "$ESCAPES" check --root "$T" --summary-file "$T/summary.md"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"owed    private-1: private (GHSA-abcd-1234-efgh), open."* ]] || { echo "$output"; false; }
    [[ "$output" == *"3 record(s), 4 test(s) proven, 1 owed"* ]]
    grep -qF '**1 owed.**' "$T/summary.md"
    grep -qF 'record: private-1.' "$T/summary.md"
    run python3 "$ESCAPES" report --root "$T"
    [[ "$output" == *"private (2)"*"private-2: private (SECURITY-2026-12-30), closed. some-owner vouched for its test on 2026-12-30; this script does not see it."* ]] || { echo "$output"; false; }
    # Closed is a person's word: by name and date. Open has neither.
    _private 2 SECURITY-2026-12-30 '.state = "closed"'
    _refused 'private-2.json: "owner" must be the GitHub login' '"decided" must be the date'
    _private 2 SECURITY-2026-12-30 '.owner = "some-owner"'
    _refused 'an open record has no "owner"'
    _private 2 SECURITY-2026-12-30 'del(.state)'
    _refused '"state" of a private record must be one of open, closed'
    _private 2 SECURITY-2026-12-30 '.state = "not-an-escape"'
    _refused '"state" of a private record must be one of open, closed'
    rm "$T/tests/release-escapes/private-2.json"
    # Nothing about the defect: no other key, and the names of such keys are not repeated.
    local extra
    for extra in '.versions = ["1.2.3"]' '.what_escaped = "A token is written to the log file."' '.tests = []' '.issue = 5' '.["heap overflow in the importer"] = 1'; do
        _private 1 CVE-2026-12345 "$extra"
        _refused 'a private record holds only decided, owner, reference, schema, state, visibility; remove the 1 other key(s)'
        if grep -E 'heap overflow|what_escaped|A token' <<<"$output"; then false; fi
    done
    printf '{"schema": 1, "visibility": "private", "heap overflow": 1, "heap overflow": 2}\n' > "$T/tests/release-escapes/private-1.json"
    _refused 'private-1.json: not readable as JSON: "a key is given twice'
    if grep -F 'heap overflow' <<<"$output"; then false; fi
    for extra in 'the token leak in the log' 'GHSA-abcd-1234-efgh: path traversal in the importer' ''; do
        _private 1 "$extra" '.'
        _refused '"reference" must be an advisory id'
        if grep -E 'token leak|path traversal' <<<"$output"; then false; fi
    done
    # The private form under an issue's name, and a public record under a private name.
    _private 1 CVE-2026-12345 '.["heap overflow in the importer"] = 1'
    mv "$T/tests/release-escapes/private-1.json" "$T/tests/release-escapes/9.json"
    _refused '9.json: a private record is named private-<n>.json'
    if grep -F 'heap overflow' <<<"$output"; then false; fi
    rm "$T/tests/release-escapes/9.json"
    cp "$T/tests/release-escapes/7.json" "$T/tests/release-escapes/private-3.json"
    _refused 'private-3.json: a private record is named private-<n>.json'
}

@test "text a record's author chose is printed on one line, quoted" {
    jq '.["x\n::error::pwn | <b>"] = 1' "$T/tests/release-escapes/7.json" > "$T/tests/release-escapes/8.json.tmp"
    mv "$T/tests/release-escapes/8.json.tmp" "$T/tests/release-escapes/7.json"
    : > "$T/tests/release-escapes/"$'a\n::warning::b.json'
    _check
    [ "$status" -eq 1 ]
    if grep -nE '^[[:space:]]*::' <<<"$output"; then false; fi
    [[ "$output" == *'unknown field(s): "x\n::error::pwn | <b>"'* ]] || { echo "$output"; false; }
    [[ "$output" == *'tests/release-escapes/"a\n::warning::b.json": not a record'* ]] || { echo "$output"; false; }
    rm "$T/tests/release-escapes/"$'a\n::warning::b.json'
    _record 7 '.tests[0].kind = ["bats"]'
    _refused 'tests[0]: unknown kind'
    _record 7 '.tests[0].path = ["tests/bats/pkg.bats"]'
    _refused 'is not a path of a bats test'
    _record 7 '.state = "no-test-possible" | del(.tests) | .reason = "Needs a GPU no runner has." | .owner = "some-owner" | .decided = "9999-12-31"'
    _refused 'and not in the future'
    _record 7 '.state = "no-test-possible" | del(.tests) | .reason = "Needs a GPU no runner has." | .owner = "some-owner" | .decided = "2026-99-99"'
    _refused '"decided" must be the date of the decision'
    python3 -c 'print("[" * 100000 + "]" * 100000)' > "$T/tests/release-escapes/7.json"
    # Refused either way: where the interpreter gives up on the nesting, and where it reads it
    # (a newer one does) and finds a list.
    _check
    [ "$status" -eq 1 ] || { echo "status $status"; echo "$output"; false; }
    [[ "$output" == *'7.json: not readable as JSON: nested too deeply'* || "$output" == *'7.json: a record is a JSON object'* ]] \
        || { echo "$output"; false; }
    # The same depth inside a field of an object, as a list and as an object: refused before
    # any field is looked at, whether the interpreter gives up on it or reads it.
    local shape
    for shape in '"reason": %s1%s' '"tests": %s1%s' '"extra": %s1%s'; do
        python3 - "$shape" > "$T/tests/release-escapes/7.json" <<'EOF'
import sys
print('{"schema": 1, "issue": 7, ' + sys.argv[1] % ("[" * 100000, "]" * 100000) + "}")
EOF
        _refused '7.json: not readable as JSON: nested too deeply'
        if grep -F 'Traceback' <<<"$output"; then false; fi
    done
    python3 -c 'print("{\"schema\": 1, \"issue\": 7, \"reason\": " + "{\"a\": " * 100000 + "1" + "}" * 100000 + "}")' > "$T/tests/release-escapes/7.json"
    _refused '7.json: not readable as JSON: nested too deeply'
    # A depth every interpreter reads: five levels where a record has at most four.
    _record 7 '.tests[0].name = [["x"]]'
    _refused '7.json: not readable as JSON: nested too deeply'
    _record 7 '.tests[0].name = ["x"]'
    _refused 'tests[0]'
    if grep -F 'nested too deeply' <<<"$output"; then false; fi
}

@test "no line the check or the report prints can be read as a command by the runner" {
    _tree
    # A state that is refused is still quoted where it is repeated.
    _record 7 '.state = "x\n::error::INJECTED \u001b[31m##[add-mask]"'
    _check
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *'this one is "x\n::error::INJECTED'* ]] || { echo "$output"; false; }
    if grep -E $'^[[:space:]]*::|##\\[|\x1b' <<<"$output"; then false; fi
    # A line of a test file that the check quotes: its carriage return does not reach the log.
    _tree
    _sub tests/bats/pkg.bats '    [ -f Scripts/a.lua ]' $'    false || skip x\r::error::INJECTED'
    _check
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *'skip x ::error::INJECTED'* ]] || { echo "$output"; false; }
    if grep -F $'\r' <<<"$output"; then false; fi
    # What cannot be decided is said on one inert line as well.
    _tree
    printf '\377\n' > "$T/scripts/dev/test-"$'x\n::error::INJECTED'".sh"
    _check
    [ "$status" -eq 3 ] || { echo "status $status"; echo "$output"; false; }
    if grep -E '^[[:space:]]*::' <<<"$output"; then false; fi
    rm -f "$T/scripts/dev/test-"*INJECTED*
    _tree
    # Text a valid record may hold (its reason) is printed with the marker broken up.
    _record 7 'del(.tests, .fixed_by) | .state = "open" | .reason = "The fix waits; the log said ##[add-mask] and more."'
    _check
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *'the log said ## [add-mask] and more.'* ]] || { echo "$output"; false; }
    run python3 "$ESCAPES" report --root "$T"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *'## [add-mask]'* ]] || { echo "$output"; false; }
    if grep -F '##[' <<<"$output"; then false; fi
}

@test "a file of the ledger over the size bound cannot be decided" {
    _tree
    head -c $((4 * 1024 * 1024 + 1)) /dev/zero | tr '\0' ' ' > "$T/tests/release-escapes/7.json"
    _check
    [ "$status" -eq 3 ] || { echo "status $status"; echo "$output" | cut -c1-400; false; }
    [[ "$output" == *'tests/release-escapes/7.json is larger than 4194304 bytes'* ]] || { echo "$output" | cut -c1-400; false; }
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

@test "history: a closed record turned into no-test-possible, or a record made private, is refused" {
    _history
    _record 7 '.state = "no-test-possible" | del(.tests) | .reason = "It cannot be driven from a test." | .owner = "some-owner" | .decided = "2026-12-30"'
    _commit "drop the tests"
    _check --base develop
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *'7.json was closed with a test and is now "no-test-possible"'* ]] || { echo "$output"; false; }
    git -C "$T" checkout -q develop -- tests/release-escapes/7.json
    # A private record cannot take the place of a public one: the public one would have to go.
    git -C "$T" mv tests/release-escapes/8.json tests/release-escapes/private-1.json
    jq -n '{schema: 1, visibility: "private", reference: "SECURITY-2026-12-30", state: "closed", owner: "some-owner", decided: "2026-12-30"}' > "$T/tests/release-escapes/private-1.json"
    _commit "make it private"
    _check --base develop
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"tests/release-escapes/8.json was deleted"* ]] || { echo "$output"; false; }
    # A private record is not pointed at another report: the first one would be gone unseen.
    git -C "$T" checkout -q develop -- tests/release-escapes/8.json
    _commit "back"
    git -C "$T" checkout -q -b later
    jq '.reference = "SECURITY-2027-01-02"' "$T/tests/release-escapes/private-1.json" > "$T/r.json"
    mv "$T/r.json" "$T/tests/release-escapes/private-1.json"
    _commit "another report"
    _check --base change
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"private-1.json points at another report than before"* ]] || { echo "$output"; false; }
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
