#!/usr/bin/env bash
# test-ui-contract-app-profile.sh — bucket-E driver for the contract snapshots of the full application (release gate
# R6): the commands, MCP tools and settings keys that exist only with MCP, AI, Whisper and Lua on (ContractAppProfile
# in tests/ui/contract_app_profile.test.cpp; in a run without this driver the cases skip). The rule for a change is
# tests/contracts/README.md. To rewrite the files: bash scripts/dev/update-contract-snapshots.sh --only app
#
# Exit codes:
#   0 — the surfaces match tests/contracts/*-app.snap (or were rewritten)
#   1 — a surface differs; the entries are printed
#   2 — binary missing
#
# Env: SMATCHET_EXE, SMATCHET_TEST_PORT, UI_TEST_TIMEOUT (default 240 s).

set -euo pipefail

# Shared bucket-E preamble (exe staleness guard, throwaway profile, wedge-proof capture).
# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-ui-test-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"
TEST_PORT="${SMATCHET_TEST_PORT:-58893}"
FILTER="${UI_TEST_FILTER:-ContractAppProfile}"
OUTLOG_NAME="contract-app-profile.txt"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi
if [ ! -f tests/contracts/commands.snap ]; then
    echo "FAIL: tests/contracts/commands.snap not found; run this from the repository root" >&2
    exit 2
fi
ui_test_require_fresh_exe "$EXE" || exit 2
ui_test_isolate_home --seed

fail() {
    echo "FAIL: $*" >&2
    echo "Passed: 0  Failed: 1"
    exit 1
}

echo "[test-ui-contract-app-profile] launching ephemeral Smatchet (port $TEST_PORT)..."
SMATCHET_CONTRACTS_DIR=tests/contracts ui_test_capture "${UI_TEST_TIMEOUT:-240}" \
    "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes --outLog="$OUTLOG_NAME" --mcp-port="$TEST_PORT"
echo "$UI_TEST_OUTPUT" | tail -40
if ui_test_timed_out; then fail "the run went past its time limit"; fi

# The per-test log names each entry that differs, or each file that was written.
OUTLOG="$UI_TEST_HOME/ui-tests/$OUTLOG_NAME"
if [ -f "$OUTLOG" ]; then grep -vE "^=== .* \[ok\] ===$" "$OUTLOG" || true; fi

JSON_LINE="$(grep -oE '\{.*\}' <<<"$UI_TEST_OUTPUT" | tail -1 || true)"
[ -n "$JSON_LINE" ] || fail "the run printed no result envelope"
PASSED="$("$PY" -c "import sys,json; print(json.load(sys.stdin).get('data',{}).get('passed','?'))" <<<"$JSON_LINE" 2>/dev/null || echo "?")"
FAILED="$("$PY" -c "import sys,json; print(json.load(sys.stdin).get('data',{}).get('failed','?'))" <<<"$JSON_LINE" 2>/dev/null || echo "?")"
ui_test_require_counts "$PASSED" "$FAILED" || exit 1
if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ]; then fail "the run tested nothing"; fi

echo "Passed: $PASSED  Failed: $FAILED"
[ "$FAILED" -eq 0 ]
