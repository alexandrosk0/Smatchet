#!/usr/bin/env bats
# tests/bats/coverage_changed_lines.bats
# ----------------------------------------------------------------------------
# scripts/dev/coverage-changed-lines.sh — the REPORT-ONLY changed-line coverage
# summary in the Windows coverage lane (test-first evidence; ship-loops.md
# § Test-first). Its --selftest covers the arithmetic on a synthetic Cobertura
# XML; these cases pin the never-blocks contract and the CLI.
#
# Requires: bash, bats, python, git.
# ----------------------------------------------------------------------------

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SCRIPT="$REPO_ROOT/scripts/dev/coverage-changed-lines.sh"
}

@test "coverage-changed-lines.sh --selftest passes (totals, per-file row, absent file, summary)" {
    run bash "$SCRIPT" --selftest
    [ "$status" -eq 0 ]
    [[ "$output" == *"coverage-changed-lines --selftest: PASS"* ]]
}

@test "report-only: a missing XML (with product lines changed) is a note and exit 0" {
    local fix="$BATS_TEST_TMPDIR/repo"
    git init -q -b develop "$fix"
    git -C "$fix" config user.email t@t
    git -C "$fix" config user.name t
    mkdir -p "$fix/src"
    echo a > "$fix/src/f.cpp"
    printf '{"coverage":{"test_first":{"product_globs":["src/*"],"test_globs":["tests/*"]}}}' > "$fix/cfg.json"
    git -C "$fix" add -A && git -C "$fix" commit -qm base
    echo b > "$fix/src/f.cpp" && git -C "$fix" commit -qam change
    run bash -c "cd '$fix' && bash '$SCRIPT' --xml no-such.xml --base HEAD~1 --config cfg.json"
    [ "$status" -eq 0 ]
    [[ "$output" == *"no coverage XML"* ]]
}

@test "report-only: an unresolvable base is a note and exit 0" {
    run bash "$SCRIPT" --xml "$BATS_TEST_TMPDIR/no-such.xml" --base refs/heads/no-such-branch-xyz
    [ "$status" -eq 0 ]
    [[ "$output" == *"Not computed"* ]]
}

@test "no --xml is a usage error (exit 2)" {
    run bash "$SCRIPT" --base HEAD
    [ "$status" -eq 2 ]
}
