#!/usr/bin/env bash
# test-appcontroller-growth-bats.sh — bats wrapper for
# tests/bats/appcontroller_growth.bats.
#
# Bucket A (CLI) per AGENTS.md § Verification automation. Zero manual steps.
# Auto-enrolled by scripts/dev/test-all.sh via the test-*.sh glob.
#
# What scripts/dev/check-appcontroller-growth.py counts as growth of AppController, and that a
# check that could not run is an error. Emits the canonical
# `Passed: N  Failed: M` line that test-all.sh greps for.
#
# Exit codes follow the test-script convention (scripts/dev/test-all.sh header):
#   0 — every bats test passed
#   1 — at least one bats test failed
#   2 — bats binary missing (BUILD.md § Dev-script CLI tools lists the install)

set -uo pipefail

cd "$(git rev-parse --show-toplevel)" || exit 2

if ! command -v bats >/dev/null 2>&1; then
    cat >&2 <<'EOF'
test-appcontroller-growth-bats: bats not on PATH.
  Install: npm i -g bats   (preferred — resolves on the bash-tool PATH)
           pacman -S bats  (MSYS2)
           brew install bats-core  (macOS)
  See BUILD.md § Dev-script CLI tools.
EOF
    echo "Passed: 0  Failed: 0  (skipped — bats missing)"
    exit 2
fi

BATS_FILE="tests/bats/appcontroller_growth.bats"
if [ ! -f "$BATS_FILE" ]; then
    echo "test-appcontroller-growth-bats: $BATS_FILE not found" >&2
    echo "Passed: 0  Failed: 1"
    exit 1
fi

# TAP mode so we can parse `ok N` / `not ok N` without depending on a
# version-specific reporter shape.
OUT="$(bats --tap "$BATS_FILE" 2>&1)"
RC=$?

echo "$OUT"

PASSED=$(printf '%s\n' "$OUT" | grep -cE '^ok [0-9]+' || true)
FAILED=$(printf '%s\n' "$OUT" | grep -cE '^not ok [0-9]+' || true)

echo "Passed: ${PASSED}  Failed: ${FAILED}"

# Zero-run floor (fail-open shape Z): a bats suite that parses to ZERO tests
# (vanished file / TAP parse error) leaves PASSED=FAILED=0 and would exit green.
if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ]; then
    echo "$(basename "$0" .sh): FAIL - the bats suite ran ZERO tests (vanished / unparsed)." >&2
    echo "Passed: 0  Failed: 1"
    exit 1
fi
# Every case skipped on this host: nothing was tested,
# so report the missing-prerequisite class (exit 2) instead of a green pass.
SKIPPED=$(printf '%s\n' "$OUT" | grep -cE '^ok [0-9]+ .*# skip' || true)
if [ "$FAILED" -eq 0 ] && [ "$SKIPPED" -eq "$PASSED" ]; then
    echo "$(basename "$0" .sh): every case skipped (missing prerequisites, see above) — nothing was tested." >&2
    exit 2
fi
if [ "$FAILED" -gt 0 ] || [ "$RC" -ne 0 ]; then
    exit 1
fi
exit 0
