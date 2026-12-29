#!/usr/bin/env bash
# test-stale-contract-snapshots-bats.sh — bats wrapper for tests/bats/stale_contract_snapshots.bats.
#
# Bucket A (CLI). Zero manual steps. Auto-enrolled by scripts/dev/test-all.sh via
# the test-*.sh glob. Emits the canonical `Passed: N  Failed: M` line test-all.sh
# greps for. Mirrors test-about-buildinfo-bats.sh.
#
# The wrapped suite runs scripts/ci/stale-contract-snapshots.py on a throwaway git repository against a
# stub gh, and compares its path list with .github/workflows/stale-contract-snapshots.yml. It needs bash,
# git, python3 with PyYAML, and bats.
#
# Fail-closed: a run with no parsed TAP result fails (the PASSED floor below).
#
# Exit codes follow the test-script convention (scripts/dev/test-all.sh header):
#   0 — every bats test passed
#   1 — at least one bats test failed, or no TAP result was parsed
#   2 — bats binary missing, or every test skipped

set -uo pipefail

cd "$(git rev-parse --show-toplevel)" || exit 2

if ! command -v bats >/dev/null 2>&1; then
    cat >&2 <<'EOF'
test-stale-contract-snapshots-bats: bats not on PATH.
  Install: npm i -g bats   (preferred — resolves on the bash-tool PATH)
           brew install bats-core  (macOS)
EOF
    echo "Passed: 0  Failed: 0  (skipped — bats missing)"
    exit 2
fi

BATS_FILE="tests/bats/stale_contract_snapshots.bats"
if [ ! -f "$BATS_FILE" ]; then
    echo "test-stale-contract-snapshots-bats: $BATS_FILE not found" >&2
    echo "Passed: 0  Failed: 1"
    exit 1
fi

OUT="$(bats --tap "$BATS_FILE" 2>&1)"
RC=$?

echo "$OUT"

SKIPPED=$(printf '%s\n' "$OUT" | grep -ciE '^ok [0-9]+.*# skip' || true)
PASSED=$(( $(printf '%s\n' "$OUT" | grep -cE '^ok [0-9]+' || true) - SKIPPED ))
FAILED=$(printf '%s\n' "$OUT" | grep -cE '^not ok [0-9]+' || true)

echo "Passed: ${PASSED}  Failed: ${FAILED}  Skipped: ${SKIPPED}"

# PASSED floor. A bats run that emits no TAP at all (vanished file, parse error,
# a suite with zero @test cases, a harness that dies before the plan line) leaves
# PASSED=FAILED=0, which a FAILED-only gate would report as green — the fail-open
# shape.
if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ] && [ "$SKIPPED" -eq 0 ]; then
    echo "test-stale-contract-snapshots-bats: no TAP results parsed from $BATS_FILE (expected >= 1)" >&2
    exit 1
fi

if [ "$FAILED" -gt 0 ] || [ "$RC" -ne 0 ]; then
    exit 1
fi
# Every test skipped (a prerequisite missing) proves nothing.
if [ "$PASSED" -eq 0 ]; then
    exit 2
fi
exit 0
