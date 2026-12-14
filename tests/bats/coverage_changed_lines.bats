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

@test "report-only: a missing XML is a note and exit 0" {
    run bash "$SCRIPT" --xml "$BATS_TEST_TMPDIR/no-such.xml" --base HEAD
    [ "$status" -eq 0 ]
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
