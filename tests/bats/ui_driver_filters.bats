#!/usr/bin/env bats
# tests/bats/ui_driver_filters.bats
# ----------------------------------------------------------------------------
# Build-free gate over the bucket-E drivers (scripts/dev/test-ui-*.sh).
#
# Orphan-driver class (test 2026-08-04-orphaned-bucket-e-driver): a driver whose
# default `UI_TEST_FILTER` names a suite nobody registers can only ever fail
# ("ui_test.run matched 0 tests"), and it went unnoticed because test-all.sh SKIPs
# every bucket-E driver on a tree with no built exe — the common local state. Two
# shipped that way (AgentProposalStore, Omnibar). This suite needs no build and no
# exe: for every driver it reads the default filter and asserts each term appears
# as a substring of some C++ string literal in tests/ui/*.cpp. Literals are
# searched rather than IM_REGISTER_TEST call sites because names reach the engine
# through helpers (RegisterOneVariant, per-variant tables) and calls split across
# lines; comment lines are dropped first so a name that survives only in prose
# cannot satisfy the gate.
#
# Second half — the preamble ratchet (tooling
# 2026-08-07-bucket-e-runners-need-ephemeral-home): every driver that launches
# the exe sources scripts/dev/lib/ui-test-driver.sh and calls its staleness
# guard, and every driver isolates its profile through it or carries a reasoned
# `# ui-test-home: opt-out — <reason>` line, so the hardening cannot drift back
# out one script at a time.
#
# selftest: asserts-failure — the fixture cases feed a reintroduced orphan, a
# comment-only name, a filter-less driver and preamble-less drivers and assert
# the check goes red.
#
# Requires: bash, grep, sed, bats.
# ----------------------------------------------------------------------------

# Empty until set: teardown deletes it, also when setup skips or fails.
FIX=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    export REPO_ROOT
    DEV="$REPO_ROOT/scripts/dev"
    UI_TESTS="$REPO_ROOT/tests/ui"
    FIX="$(mktemp -d)"
    mkdir -p "$FIX/dev" "$FIX/ui"
}

teardown() {
    [ -z "${FIX:-}" ] || rm -rf "$FIX"
}

# ui_drivers <dir> — the bucket-E drivers under <dir>, one path per line. A bats
# wrapper that happens to match the glob (test-ui-*-bats.sh) is not a driver.
ui_drivers() {
    local f
    for f in "$1"/test-ui-*.sh; do
        [ -e "$f" ] || continue
        case "$f" in *-bats.sh) continue ;; esac
        printf '%s\n' "$f"
    done
}

# driver_default_filter <driver> — X from the first `UI_TEST_FILTER:-X}` default
# (both the `FILTER="${UI_TEST_FILTER:-X}"` and the `export UI_TEST_FILTER=...`
# wrapper shapes). Empty when the driver declares none.
driver_default_filter() {
    grep -oE 'UI_TEST_FILTER:-[^}]*\}' "$1" | sed -nE '1{s/^UI_TEST_FILTER:-//;s/\}$//;p;}'
}

# ui_test_literals <dir> — every double-quoted C++ string literal in <dir>/*.cpp,
# skipping comment lines (`//`, `/*`, ` * `, `*/`).
ui_test_literals() {
    local f
    for f in "$1"/*.cpp; do
        [ -e "$f" ] || continue
        grep -vE '^[[:space:]]*(//|/\*|\*[[:space:]]|\*$|\*/)' "$f" | grep -oE '"([^"\\]|\\.)*"' || true
    done
}

# check_driver_filters <drivers-dir> <ui-tests-dir> — print one line per driver
# whose default filter is missing or names no registered test; return 1 if any.
# The engine filter is substring-match with optional ^ / $ anchors and
# comma-separated OR terms, so each term is checked on its own, anchors stripped.
check_driver_filters() {
    local drivers_dir="$1" tests_dir="$2" lits rc=0 d filter term n=0
    local -a terms
    lits="$(ui_test_literals "$tests_dir")"
    while IFS= read -r d; do
        [ -n "$d" ] || continue
        n=$((n + 1))
        filter="$(driver_default_filter "$d")"
        if [ -z "$filter" ]; then
            echo "NO-FILTER: $(basename "$d") declares no UI_TEST_FILTER default"
            rc=1
            continue
        fi
        IFS=',' read -r -a terms <<<"$filter"
        for term in "${terms[@]}"; do
            term="${term#^}"
            term="${term%\$}"
            [ -n "$term" ] || continue
            if ! grep -qF -- "$term" <<<"$lits"; then
                echo "ORPHAN: $(basename "$d") default filter '$term' matches no string literal in $tests_dir/*.cpp"
                rc=1
            fi
        done
    done < <(ui_drivers "$drivers_dir")
    echo "checked $n driver(s)"
    return "$rc"
}

# _mk_driver <path> <filter> — a minimal driver carrying the canonical default.
_mk_driver() {
    # shellcheck disable=SC2016 # the ${UI_TEST_FILTER:-…} text is written verbatim
    printf '#!/usr/bin/env bash\nFILTER="${UI_TEST_FILTER:-%s}"\n' "$2" > "$1"
}

# ---------------------------------------------------------------------------
# Live tree
# ---------------------------------------------------------------------------

@test "every bucket-E driver's default filter resolves to a registered ui-test name" {
    run check_driver_filters "$DEV" "$UI_TESTS"
    echo "$output"
    [ "$status" -eq 0 ]
    # Non-vacuous: a glob that silently matched nothing would pass every driver.
    local n
    n="$(sed -nE 's/^checked ([0-9]+) driver\(s\)$/\1/p' <<<"$output")"
    [ "${n:-0}" -ge 10 ]
}

@test "a reintroduced orphan driver (a real driver repointed at a dead suite) fails the gate" {
    cp "$DEV/test-ui-grid-search-apply.sh" "$FIX/dev/test-ui-omnibar-search-apply.sh"
    sed -i 's/UI_TEST_FILTER:-[^}]*}/UI_TEST_FILTER:-Omnibar}/' "$FIX/dev/test-ui-omnibar-search-apply.sh"
    grep -q 'UI_TEST_FILTER:-Omnibar}' "$FIX/dev/test-ui-omnibar-search-apply.sh"
    cp "$DEV/test-ui-window-expand.sh" "$FIX/dev/"
    run check_driver_filters "$FIX/dev" "$UI_TESTS"
    echo "$output"
    [ "$status" -eq 1 ]
    grep -q "ORPHAN: test-ui-omnibar-search-apply.sh default filter 'Omnibar'" <<<"$output"
    [[ "$output" != *"test-ui-window-expand.sh"* ]]
}

# ---------------------------------------------------------------------------
# Fixture semantics
# ---------------------------------------------------------------------------

@test "a name reached through a helper call split across lines resolves" {
    cat > "$FIX/ui/split.test.cpp" <<'CPP'
static void RegisterOneVariant(ImGuiTestEngine* e, const char* cat, const char* name);
void Register(ImGuiTestEngine* engine) {
    RegisterOneVariant(engine,
                       "SplitSuite",
                       "Case_A");
}
CPP
    _mk_driver "$FIX/dev/test-ui-split.sh" "SplitSuite"
    run check_driver_filters "$FIX/dev" "$FIX/ui"
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "a name that survives only in a comment does not satisfy the gate" {
    cat > "$FIX/ui/ghost.test.cpp" <<'CPP'
// IM_REGISTER_TEST(engine, "GhostSuite", "Removed") — the TU was deleted.
/* "GhostSuite" also mentioned in a block comment
 * "GhostSuite" continuation line
 */
void Register(ImGuiTestEngine* engine) { IM_REGISTER_TEST(engine, "LiveSuite", "Case"); }
CPP
    _mk_driver "$FIX/dev/test-ui-ghost.sh" "GhostSuite"
    _mk_driver "$FIX/dev/test-ui-live.sh" "LiveSuite"
    run check_driver_filters "$FIX/dev" "$FIX/ui"
    echo "$output"
    [ "$status" -eq 1 ]
    grep -q "ORPHAN: test-ui-ghost.sh" <<<"$output"
    [[ "$output" != *"test-ui-live.sh"* ]]
}

@test "every comma-separated term is checked, with ^ / \$ anchors stripped" {
    printf 'void R(E* e) { IM_REGISTER_TEST(e, "Alpha", "x"); }\n' > "$FIX/ui/a.test.cpp"
    _mk_driver "$FIX/dev/test-ui-ok.sh" '^Alpha$'
    run check_driver_filters "$FIX/dev" "$FIX/ui"
    [ "$status" -eq 0 ]
    _mk_driver "$FIX/dev/test-ui-half.sh" 'Alpha,Beta'
    run check_driver_filters "$FIX/dev" "$FIX/ui"
    echo "$output"
    [ "$status" -eq 1 ]
    grep -q "ORPHAN: test-ui-half.sh default filter 'Beta'" <<<"$output"
}

@test "a driver with no UI_TEST_FILTER default fails (a new shape cannot slip past)" {
    printf 'void R(E* e) { IM_REGISTER_TEST(e, "Alpha", "x"); }\n' > "$FIX/ui/a.test.cpp"
    printf '#!/usr/bin/env bash\nFILTER="Alpha"\n' > "$FIX/dev/test-ui-hardcoded.sh"
    run check_driver_filters "$FIX/dev" "$FIX/ui"
    echo "$output"
    [ "$status" -eq 1 ]
    grep -q "NO-FILTER: test-ui-hardcoded.sh" <<<"$output"
}

@test "a bats wrapper matching the test-ui-* glob is not treated as a driver" {
    printf 'void R(E* e) { IM_REGISTER_TEST(e, "Alpha", "x"); }\n' > "$FIX/ui/a.test.cpp"
    printf '#!/usr/bin/env bash\nBATS_FILE="tests/bats/x.bats"\n' > "$FIX/dev/test-ui-something-bats.sh"
    _mk_driver "$FIX/dev/test-ui-alpha.sh" "Alpha"
    run check_driver_filters "$FIX/dev" "$FIX/ui"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -q "checked 1 driver(s)" <<<"$output"
}

# ===========================================================================
# Preamble ratchet: every driver uses the shared helper or says why not
# ===========================================================================
# tooling 2026-08-07-bucket-e-runners-need-ephemeral-home: the profile isolation
# drifted back out one driver at a time (7 of 30 had it). Every driver that
# launches the exe must source scripts/dev/lib/ui-test-driver.sh and call its
# staleness guard, and every driver must either isolate its profile through it
# or carry a reasoned `# ui-test-home: opt-out — <reason>` line.

# Drivers held by another session's plan-lock when the ratchet landed, so they
# could not be migrated in the same change. The list only shrinks: a listed
# driver that now complies (or no longer exists) fails the suite until removed.
RATCHET_PENDING=()

# _noncomment <file> — the file minus whole-line comments.
_noncomment() { grep -vE '^[[:space:]]*#' "$1" || true; }

# The functions that may hold the count guard, because their driver parses more than one run through
# them: evaluate_ui_json (test-ui-views-columns-reorder.sh, also driven by its --selftest),
# run_fixture (test-ui-jira-link-gesture.sh, once per fixture) and launch
# (test-ui-window-relaunch.sh, once per launch on the same profile).
COUNT_PARSER_FNS='evaluate_ui_json|run_fixture|launch'

# reachable_code — stdin minus the lines on which a count guard would not run: each guard call that
# is indented or sits between an unindented `if`/loop/`case` and its end, and everything after an
# unindented `exit`, calls included. A guard directly in the body of a COUNT_PARSER_FNS function stays when that function is
# called unindented, or directly in an unindented `for` loop. Dropped lines become empty, so line
# numbers still match. Not caught: an early `return` above the guard inside a named function.
reachable_code() {
    awk -v fns="$COUNT_PARSER_FNS" '
        { line[NR] = $0 }
        /^for / { loop = 1 }
        /^done/ { loop = 0 }
        /^exit([[:space:]]|$)/ { over = 1 }
        !over && $0 ~ ("^" (loop ? "(    )?" : "") "(" fns ")([[:space:]]|$)") { name = $1; called[name] = 1 }
        END {
            for (i = 1; i <= NR; i++) {
                l = line[i]
                if (l ~ ("^(" fns ")\\(\\)")) { fn = l; sub(/\(\).*/, "", fn) }
                else if (l ~ /^}/) fn = ""
                if (l ~ /^(if|for|while|until|case)[[:space:]]/ && l !~ /(fi|done|esac)$/) block = 1
                else if (l ~ /^(fi|done|esac)/) block = 0
                if (dead || (block && l ~ /^ui_test_require_counts/)) l = ""
                else if (l ~ /^[[:space:]]+ui_test_require_counts/ && !(fn != "" && (fn in called) && l ~ /^    ui/)) l = ""
                else if (l ~ /^exit([[:space:]]|$)/) dead = 1
                print l
            }
        }'
}

# driver_count_problems <name> <body> — a driver that launches the exe must run the parsed
# ui_test.run counts through ui_test_require_counts before any arithmetic compare of them
# (tooling 2026-11-29-ui-test-drivers-do-not-guard-counts-as-integers: a null / string count
# makes `[ x -eq 0 ]` error inside an `if` and fall through to exit 0).
driver_count_problems() {
    local name="$1" body="$2" guard first
    # The guard must name the PASSED and FAILED counts (any case: evaluate_ui_json uses lowercase) and
    # fail the driver with `|| exit N` / `|| return N`; a bare call or other args fall through. It must
    # sit where every run reaches it: unindented (so inside no `if`, loop or function) with no earlier
    # unindented exit, or in one of COUNT_PARSER_FNS (reachable_code drops the rest).
    body="$(reachable_code <<<"$body")"
    # shellcheck disable=SC2016 # the literal text "$PASSED" is the pattern
    guard="$(grep -nEi '^[[:space:]]*ui_test_require_counts[[:space:]]+"\$\{?passed\}?"[[:space:]]+"\$\{?failed\}?"[[:space:]]*\|\|[[:space:]]*(exit|return)[[:space:]]+[1-9]' <<<"$body" | head -n 1 | cut -d: -f1 || true)"
    if [ -z "$guard" ]; then
        echo "NO-COUNT-GUARD: $name launches the exe but never calls 'ui_test_require_counts \"\$PASSED\" \"\$FAILED\" || exit 1' (a bare call, other arguments or a dead branch fall through)"
        return 0
    fi
    # shellcheck disable=SC2016 # the literal text "$PASSED" is the pattern
    first="$(grep -nEi '(\[|\[\[|test)[[:space:]]+"?\$\{?(PASSED|FAILED|TESTED)[^}" ]*\}?"?[[:space:]]+-(eq|ne|gt|ge|lt|le)[[:space:]]|-(eq|ne|gt|ge|lt|le)[[:space:]]+"?\$\{?(PASSED|FAILED|TESTED)\b|\(\([^)]*(PASSED|FAILED|TESTED)' <<<"$body" | head -n 1 | cut -d: -f1 || true)"
    if [ -n "$first" ] && [ "$first" -lt "$guard" ]; then
        echo "RAW-COUNT-COMPARE: $name compares a ui_test.run count numerically (line $first of its code) before ui_test_require_counts (line $guard)"
    fi
}

# driver_preamble_problems <driver> — one line per missing piece; empty = compliant.
driver_preamble_problems() {
    local d="$1" name body
    name="$(basename "$d")"
    body="$(_noncomment "$d")"
    # shellcheck disable=SC2016 # the literal text "$EXE" marks a driver that launches the exe
    if grep -qF '"$EXE"' <<<"$body"; then
        grep -qE '^[[:space:]]*(\.|source)[[:space:]].*lib/ui-test-driver\.sh' <<<"$body" \
            || echo "NO-HELPER: $name launches the exe but does not source scripts/dev/lib/ui-test-driver.sh"
        grep -qE '^[[:space:]]*ui_test_require_fresh_exe[[:space:]]' <<<"$body" \
            || echo "NO-STALE-GUARD: $name launches the exe without ui_test_require_fresh_exe"
        driver_count_problems "$name" "$body"
    fi
    if ! grep -qE '^[[:space:]]*ui_test_isolate_home([[:space:]]|$)' <<<"$body" \
        && ! grep -qE '^[[:space:]]*# ui-test-home: opt-out — .{20,}' "$d"; then
        echo "NO-ISOLATION: $name neither calls ui_test_isolate_home nor carries a reasoned '# ui-test-home: opt-out — <reason>' line"
    fi
}

# check_driver_preambles <drivers-dir> [pending-basename...] — return 1 on any problem.
check_driver_preambles() {
    local dir="$1" d name p rc=0 problems
    shift
    while IFS= read -r d; do
        name="$(basename "$d")"
        for p in "$@"; do [ "$p" = "$name" ] && continue 2; done
        problems="$(driver_preamble_problems "$d")"
        if [ -n "$problems" ]; then
            echo "$problems"
            rc=1
        fi
    done < <(ui_drivers "$dir")
    return "$rc"
}

@test "every bucket-E driver sources the shared preamble and isolates its profile (or opts out with a reason)" {
    run check_driver_preambles "$DEV" "${RATCHET_PENDING[@]}"
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "the ratchet's pending list only names drivers that still need migrating" {
    local p
    for p in "${RATCHET_PENDING[@]}"; do
        [ -f "$DEV/$p" ] || { echo "$p no longer exists — drop it from RATCHET_PENDING"; return 1; }
        [ -n "$(driver_preamble_problems "$DEV/$p")" ] || {
            echo "$p now complies — drop it from RATCHET_PENDING so the ratchet holds it"
            return 1
        }
    done
}

# _mk_raw_driver <path> <line>... — a fixture driver whose body is the given lines verbatim.
_mk_raw_driver() {
    local out="$1"
    shift
    { echo '#!/usr/bin/env bash'; printf '%s\n' "$@"; } > "$out"
}

# Fixture-driver lines, single-quoted on purpose: they are written verbatim.
# shellcheck disable=SC2016
L_SRC='. "$(dirname "$0")/lib/ui-test-driver.sh"'
# shellcheck disable=SC2016
L_STALE='ui_test_require_fresh_exe "$EXE" || exit 2'
# shellcheck disable=SC2016
L_COUNTS='ui_test_require_counts "$PASSED" "$FAILED" || exit 1'
# shellcheck disable=SC2016
L_RUN='RAW="$("$EXE" cmd ui_test.run)"'

@test "the preamble ratchet reds on a driver that skips the helper, the stale guard, or the isolation" {
    _mk_raw_driver "$FIX/dev/test-ui-bare.sh" "$L_RUN"
    _mk_raw_driver "$FIX/dev/test-ui-nostale.sh" "$L_SRC" 'ui_test_isolate_home --seed' "$L_RUN"
    _mk_raw_driver "$FIX/dev/test-ui-thin-reason.sh" "$L_SRC" "$L_STALE" '# ui-test-home: opt-out — tbd' "$L_RUN"
    run check_driver_preambles "$FIX/dev"
    echo "$output"
    [ "$status" -eq 1 ]
    grep -q "NO-HELPER: test-ui-bare.sh" <<<"$output"
    grep -q "NO-STALE-GUARD: test-ui-bare.sh" <<<"$output"
    grep -q "NO-ISOLATION: test-ui-bare.sh" <<<"$output"
    grep -q "NO-STALE-GUARD: test-ui-nostale.sh" <<<"$output"
    [[ "$output" != *"NO-ISOLATION: test-ui-nostale.sh"* ]]
    grep -q "NO-ISOLATION: test-ui-thin-reason.sh" <<<"$output"
}

@test "the preamble ratchet passes a migrated driver, a reasoned opt-out and an exe-less wrapper" {
    _mk_raw_driver "$FIX/dev/test-ui-good.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN" "$L_COUNTS"
    _mk_raw_driver "$FIX/dev/test-ui-optout.sh" "source ${L_SRC#. }" "$L_STALE" \
        '# ui-test-home: opt-out — needs the real profile for a reason spelled out here' "$L_RUN" "$L_COUNTS"
    _mk_raw_driver "$FIX/dev/test-ui-wrapper.sh" \
        '# ui-test-home: opt-out — launches no exe; the exec-ed driver isolates the profile' 'exec bash other.sh'
    run check_driver_preambles "$FIX/dev"
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "a commented-out helper call does not satisfy the ratchet" {
    _mk_raw_driver "$FIX/dev/test-ui-commented.sh" "# $L_SRC" "# $L_STALE" '# ui_test_isolate_home' "$L_RUN"
    run check_driver_preambles "$FIX/dev"
    echo "$output"
    [ "$status" -eq 1 ]
    grep -q "NO-HELPER: test-ui-commented.sh" <<<"$output"
    grep -q "NO-STALE-GUARD: test-ui-commented.sh" <<<"$output"
    grep -q "NO-ISOLATION: test-ui-commented.sh" <<<"$output"
}

@test "the count ratchet reds on a driver with no ui_test_require_counts, or a numeric compare ahead of it" {
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-noguard.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN"
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-early.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN" \
        'if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ]; then exit 1; fi' "$L_COUNTS"
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-commented-guard.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN" "# $L_COUNTS"
    run check_driver_preambles "$FIX/dev"
    echo "$output"
    [ "$status" -eq 1 ]
    grep -q "NO-COUNT-GUARD: test-ui-noguard.sh" <<<"$output"
    grep -q "RAW-COUNT-COMPARE: test-ui-early.sh" <<<"$output"
    grep -q "NO-COUNT-GUARD: test-ui-commented-guard.sh" <<<"$output"
}

@test "the count ratchet reds on a bare guard call, a reversed compare and a :- default compare ahead of it" {
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-bare-call.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN" \
        'ui_test_require_counts "$PASSED" "$FAILED"'
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-reversed.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN" \
        'if [ 0 -eq "$PASSED" ]; then exit 1; fi' "$L_COUNTS"
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-default.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN" \
        'if [ "${PASSED:-0}" -eq 0 ]; then exit 1; fi' "$L_COUNTS"
    run check_driver_preambles "$FIX/dev"
    echo "$output"
    [ "$status" -eq 1 ]
    grep -q "NO-COUNT-GUARD: test-ui-bare-call.sh" <<<"$output"
    grep -q "RAW-COUNT-COMPARE: test-ui-reversed.sh" <<<"$output"
    grep -q "RAW-COUNT-COMPARE: test-ui-default.sh" <<<"$output"
}

@test "the count ratchet reds on a guard that names the wrong variables" {
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-wrongargs.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN" \
        'ui_test_require_counts "$TESTED" "$TESTED" || exit 1'
    run check_driver_preambles "$FIX/dev"
    echo "$output"
    [ "$status" -eq 1 ]
    grep -q "NO-COUNT-GUARD: test-ui-wrongargs.sh" <<<"$output"
}

@test "the count ratchet reds on a guard no run reaches" {
    local pre=("$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN")
    _mk_raw_driver "$FIX/dev/test-ui-if-false.sh" "${pre[@]}" 'if false; then' "    $L_COUNTS" 'fi'
    _mk_raw_driver "$FIX/dev/test-ui-uncalled.sh" "${pre[@]}" 'check() {' "    $L_COUNTS" '}'
    _mk_raw_driver "$FIX/dev/test-ui-after-exit.sh" "${pre[@]}" 'exit 0' "$L_COUNTS"
    _mk_raw_driver "$FIX/dev/test-ui-parser-uncalled.sh" "${pre[@]}" 'evaluate_ui_json() {' "    $L_COUNTS" '}'
    _mk_raw_driver "$FIX/dev/test-ui-launch-uncalled.sh" "${pre[@]}" 'launch() {' "    $L_COUNTS" '}'
    _mk_raw_driver "$FIX/dev/test-ui-parser-if.sh" "${pre[@]}" 'evaluate_ui_json() {' '    if false; then' \
        "        $L_COUNTS" '    fi' '}' 'evaluate_ui_json "$JSON"'
    _mk_raw_driver "$FIX/dev/test-ui-parser-after-exit.sh" "${pre[@]}" 'evaluate_ui_json() {' "    $L_COUNTS" '}' \
        'exit 0' 'evaluate_ui_json "$JSON"'
    _mk_raw_driver "$FIX/dev/test-ui-if-false-flat.sh" "${pre[@]}" 'if false; then' "$L_COUNTS" 'fi'
    run check_driver_preambles "$FIX/dev"
    echo "$output"
    [ "$status" -eq 1 ]
    [ "$(grep -c '^NO-COUNT-GUARD: ' <<<"$output")" -eq 8 ]
}

@test "the count ratchet passes a guard inside the parser function the main path calls" {
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-parser.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN" \
        'evaluate_ui_json() {' '    ui_test_require_counts "$passed" "$failed" || return 1' \
        '    if [ "$failed" -eq 0 ]; then return 0; fi' '}' 'evaluate_ui_json "$JSON" && rc=0 || rc=$?' 'exit "$rc"'
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-loop.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' 'run_fixture() {' \
        "    $L_RUN" '    ui_test_require_counts "$PASSED" "$FAILED" || return 1' '}' \
        'for name in a b; do' '    run_fixture "$name" || rc=1' 'done' 'exit "$rc"'
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-launch.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' 'launch() {' \
        "    $L_RUN" '    ui_test_require_counts "$passed" "$failed" || exit 1' \
        '    if [ "$passed" -ne "$2" ]; then exit 1; fi' '}' 'launch quit 1' 'launch relaunch 1' 'exit 0'
    run check_driver_preambles "$FIX/dev"
    echo "$output"
    [ "$status" -eq 0 ]
}

@test "every script under scripts/dev that launches ui_test.run guards its counts, whatever its name" {
    local f body problems="" n=0
    for f in "$DEV"/test-*.sh; do
        body="$(_noncomment "$f")"
        # shellcheck disable=SC2016 # the literal text "$EXE" marks a script that launches the exe
        grep -qF '"$EXE"' <<<"$body" || continue
        grep -qF 'ui_test.run' <<<"$body" || continue
        n=$((n + 1))
        problems+="$(driver_count_problems "$(basename "$f")" "$body")"
    done
    echo "checked $n script(s)"
    echo "$problems"
    [ "$n" -ge 30 ]
    [ -z "$problems" ]
}

@test "the count ratchet passes a guarded driver whose later compares are numeric" {
    # shellcheck disable=SC2016
    _mk_raw_driver "$FIX/dev/test-ui-guarded.sh" "$L_SRC" "$L_STALE" 'ui_test_isolate_home' "$L_RUN" \
        'if [ "$PASSED" = "?" ]; then exit 1; fi' "$L_COUNTS" \
        'if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ]; then exit 1; fi'
    run check_driver_preambles "$FIX/dev"
    echo "$output"
    [ "$status" -eq 0 ]
}

# ---------------------------------------------------------------------------
# The same two hazards in every other script that launches the app with --spawn
# (test 2026-12-21-spawn-gates-attach-to-running-app): it drives the developer's
# running app when that answers on the default port, or runs on the real profile.
# ---------------------------------------------------------------------------

# --spawn as a word of its own, also quoted, in an array or before a `)` or `;`.
SPAWN_FLAG_RE='(^|[^[:alnum:]_-])--spawn([^[:alnum:]_-]|$)'

# spawn_script_problems <script> — one line per missing piece; empty = compliant or never spawns.
spawn_script_problems() {
    local f="$1" name body
    name="$(basename "$f")"
    body="$(_noncomment "$f")"
    grep -qE -- "$SPAWN_FLAG_RE" <<<"$body" || return 0
    # The shared helper sets both.
    ! grep -qE '^[[:space:]]*ui_test_isolate_home([[:space:]]|$)' <<<"$body" || return 0
    if ! grep -qE '(^|[[:space:]"])SMATCHET_USER_DATA=' <<<"$body" \
        && ! grep -qE '^[[:space:]]*# ui-test-home: opt-out — .{20,}' "$f"; then
        echo "REAL-PROFILE: $name passes --spawn but neither calls ui_test_isolate_home, sets SMATCHET_USER_DATA, nor carries a reasoned '# ui-test-home: opt-out — <reason>' line"
    fi
    if ! grep -qE -- '--mcp-port=|(^|[[:space:]])SMATCHET_MCP_PORT=' <<<"$body"; then
        echo "DEFAULT-PORT: $name passes --spawn but neither calls ui_test_isolate_home, passes --mcp-port, nor sets SMATCHET_MCP_PORT"
    fi
}

@test "every script under scripts/dev that passes --spawn has its own profile and port" {
    # local/ is left out: those run by hand, some on the real profile's provider keys on purpose.
    local f n=0 problems=""
    for f in "$DEV"/*.sh; do
        ! grep -qE -- "$SPAWN_FLAG_RE" <<<"$(_noncomment "$f")" || n=$((n + 1))
        problems+="$(spawn_script_problems "$f" | sed 's/$/;/')"
    done
    echo "checked $n script(s)"
    echo "$problems"
    [ "$n" -ge 40 ]
    [ -z "$problems" ]
}

@test "the --spawn ratchet reds on a script with the real profile or the default port" {
    # shellcheck disable=SC2016 # the scripts' own variables
    {
        printf '%s\n' '# ui_test_isolate_home' '"$EXE" cmd app.version --spawn --yes' >"$FIX/bare.sh"
        printf '%s\n' '"$EXE" cmd app.version --mcp-port="$P" --spawn' >"$FIX/port-only.sh"
        printf '%s\n' 'export SMATCHET_USER_DATA="$D"' '"$EXE" cmd app.version --spawn' >"$FIX/home-only.sh"
        printf '%s\n' 'ui_test_isolate_home --seed' '"$EXE" cmd app.version --spawn' >"$FIX/helper.sh"
        printf '%s\n' '# runs with --spawn elsewhere' 'echo hello' >"$FIX/none.sh"
    }
    run spawn_script_problems "$FIX/bare.sh"
    [[ "$output" == *REAL-PROFILE* && "$output" == *DEFAULT-PORT* ]]
    run spawn_script_problems "$FIX/port-only.sh"
    [[ "$output" == *REAL-PROFILE* && "$output" != *DEFAULT-PORT* ]]
    run spawn_script_problems "$FIX/home-only.sh"
    [[ "$output" != *REAL-PROFILE* && "$output" == *DEFAULT-PORT* ]]
    run spawn_script_problems "$FIX/helper.sh"
    [ -z "$output" ]
    run spawn_script_problems "$FIX/none.sh"
    [ -z "$output" ]
    local line
    # shellcheck disable=SC2016
    for line in 'OUT="$("$EXE" cmd x --spawn)"' 'ARGS=(--spawn)' 'ARGS=("--spawn" --yes)' '"$EXE" cmd x --spawn; echo'; do
        printf '%s\n' "$line" >"$FIX/shape.sh"
        run spawn_script_problems "$FIX/shape.sh"
        echo "$line: $output"
        [[ "$output" == *REAL-PROFILE* && "$output" == *DEFAULT-PORT* ]]
    done
}

# ---------------------------------------------------------------------------
# test-command-contract.sh: not a bucket-E driver, same profile hazard. A stub
# exe records what the gate would have launched with.
# ---------------------------------------------------------------------------

@test "the command-contract gate launches in a throwaway profile, on its own port" {
    # shellcheck disable=SC2016 # the stub's variables expand when the stub runs
    printf '%s\n' '#!/usr/bin/env bash' \
        '{ echo "args=$*"; echo "home=$SMATCHET_USER_DATA"; echo "db=$SMATCHET_DB_PATH"' \
        '  echo "local=$LOCALAPPDATA"; echo "seed=$(cat "$SMATCHET_USER_DATA/smatchet_config.json")"; } >"$STUB_SEEN"' \
        "echo '{\"data\":{\"ok\":true},\"ok\":true}'" >"$FIX/stub-exe"
    chmod +x "$FIX/stub-exe"

    run env -u SMATCHET_UI_TEST_HOME STUB_SEEN="$FIX/seen" SMATCHET_EXE="$FIX/stub-exe" \
        SMATCHET_USER_DATA="$FIX/real-profile" SMATCHET_TEST_PORT=45123 \
        bash "$DEV/test-command-contract.sh"
    echo "$output"
    [ "$status" -eq 0 ]

    cat "$FIX/seen"
    local home
    home="$(sed -n 's/^home=//p' "$FIX/seen")"
    [ -n "$home" ]
    [ "$home" != "$FIX/real-profile" ]
    grep -qF -- '--mcp-port=45123' "$FIX/seen"
    grep -qxF "db=$home/Smatchet_LocalCache.sqlite" "$FIX/seen"
    grep -qxF "local=$home" "$FIX/seen"
    grep -q '^seed=.*"read_only_mode": false' "$FIX/seen"
    [ ! -e "$home" ]
}

# _contract_gate_without_python <stdout> — run the gate against a stub exe that
# prints <stdout>, with resolve_py finding no interpreter.
_contract_gate_without_python() {
    printf '%s\n' "$1" >"$FIX/stub-out"
    # shellcheck disable=SC2016 # the stub's variable expands when the stub runs
    printf '%s\n' '#!/usr/bin/env bash' 'cat "$STUB_OUT"' >"$FIX/stub-exe"
    chmod +x "$FIX/stub-exe"
    run env -u SMATCHET_UI_TEST_HOME STUB_OUT="$FIX/stub-out" SMATCHET_EXE="$FIX/stub-exe" \
        SMATCHET_RESOLVE_PY_FORCE_NONE=1 bash "$DEV/test-command-contract.sh"
    echo "$output"
}

@test "without Python the command-contract gate passes a clean report, compact or indented" {
    _contract_gate_without_python \
        '{"command":"scenario.run","data":{"checked":77,"ok":true,"violations":[]},"ok":true}'
    [ "$status" -eq 0 ]

    _contract_gate_without_python '{
  "command": "scenario.run",
  "data": {
    "checked": 77,
    "ok": true,
    "violations": []
  },
  "ok": true
}'
    [ "$status" -eq 0 ]
}

@test "without Python the command-contract gate fails violations, a bare envelope and no output" {
    # The envelope's own ok stays true when the sweep reports violations.
    _contract_gate_without_python \
        '{"command":"scenario.run","data":{"ok":false,"violations":[{"command":"x"}]},"ok":true}'
    [ "$status" -eq 1 ]

    _contract_gate_without_python '{
  "data": {
    "ok": false
  },
  "ok": true
}'
    [ "$status" -eq 1 ]

    _contract_gate_without_python '{"command":"scenario.run","data":{},"ok":true}'
    [ "$status" -eq 1 ]

    _contract_gate_without_python ''
    [ "$status" -eq 1 ]
}
