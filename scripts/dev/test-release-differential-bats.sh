#!/usr/bin/env bash
# test-release-differential-bats.sh — bats wrapper for
# tests/bats/release_differential.bats.
#
# Bucket A (CLI) per AGENTS.md § Verification automation. Zero manual steps.
# Auto-enrolled by scripts/dev/test-all.sh via the test-*.sh glob. Required by the
# orphan-bats gate (agents/scripts/core/test-orphan-bats.sh): a .bats with no
# wrapper naming it never runs. See that bats file's header for the system under
# test (release gate R5: the differential run, on hand-made records and against a stub installer and app).
#
# Exit codes:
#   0 — every bats test passed
#   1 — at least one bats test failed
#   2 — bats binary missing (BUILD.md § Dev-script CLI tools)

# Long, and it runs its own parts side by side: a run-selftests-parallel.sh that knows this line starts it first.
# selftests: first
set -uo pipefail
cd "$(git rev-parse --show-toplevel)" || exit 2

if ! command -v bats >/dev/null 2>&1; then
    echo "test-release-differential-bats: bats not on PATH (npm i -g bats). See BUILD.md § Dev-script CLI tools." >&2
    echo "Passed: 0  Failed: 0  (skipped — bats missing)"
    exit 2
fi

BATS_FILE="tests/bats/release_differential.bats"
if [ ! -f "$BATS_FILE" ]; then
    echo "test-release-differential-bats: $BATS_FILE not found" >&2
    echo "Passed: 0  Failed: 1"
    exit 1
fi

# The file runs as SHARDS copies side by side: a whole-run case drives two stand-in builds (some thirty starts of a stand-in
# build), and one after another the cases take minutes of a shared job. Each copy skips the tests of the
# others (setup() in the bats file) and gets a port range of its own. Every test must have run in one copy:
# the count is checked below, so a test that no copy ran fails the script.
TOTAL=$(bats --count "$BATS_FILE") || { echo "Passed: 0  Failed: 1"; exit 1; }
CORES=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)
SHARDS=$(( CORES < 4 ? CORES : 4 ))
[ "$SHARDS" -ge 1 ] || SHARDS=1
PARTS="$(mktemp -d)"
PIDS=()
trap 'rm -rf "$PARTS"' EXIT
trap 'kill "${PIDS[@]}" 2>/dev/null; exit 130' INT TERM
# One run of this script at a time on a machine: two would hand out the same ports.
if command -v flock >/dev/null 2>&1; then
    exec 9> "${TMPDIR:-/tmp}/smatchet-differential-bats.lock"
    flock 9
fi
for (( k = 0; k < SHARDS; k++ )); do
    DIFFERENTIAL_SHARD="$k/$SHARDS" UPGRADE_MATRIX_PORT_BASE=$(( 27000 + k * 1000 )) \
        bats --tap "$BATS_FILE" > "$PARTS/$k.tap" 2>&1 &
    PIDS+=("$!")
done
RC=0
for pid in "${PIDS[@]}"; do wait "$pid" || RC=1; done
OUT="$(cat "$PARTS"/*.tap)"
echo "$OUT"
# A skipped test (jq missing) is not a pass: left out, an all-skipped run hits the zero-run floor.
PASSED=$(printf '%s\n' "$OUT" | grep -E '^ok [0-9]+' | grep -civE '# skip' || true)
FAILED=$(printf '%s\n' "$OUT" | grep -cE '^not ok [0-9]+' || true)
echo "Passed: ${PASSED}  Failed: ${FAILED}"
# Zero-run floor (fail-open shape Z): a bats suite that parses to ZERO tests
# (vanished file / TAP parse error) leaves PASSED=FAILED=0 and would exit green.
if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ]; then
    echo "$(basename "$0" .sh): FAIL - the bats suite ran ZERO tests (vanished / unparsed)." >&2
    echo "Passed: 0  Failed: 1"
    exit 1
fi
if [ $(( PASSED + FAILED )) -ne "$TOTAL" ]; then
    echo "$(basename "$0" .sh): FAIL - $TOTAL tests in the file, $(( PASSED + FAILED )) ran across $SHARDS copies." >&2
    echo "Passed: ${PASSED}  Failed: 1"
    exit 1
fi
if [ "$FAILED" -gt 0 ] || [ "$RC" -ne 0 ]; then exit 1; fi
exit 0
