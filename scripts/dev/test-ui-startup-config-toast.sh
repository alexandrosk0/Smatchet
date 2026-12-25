#!/usr/bin/env bash
# test-ui-startup-config-toast.sh — bucket-E driver for the startup toast about a settings file that could not be
# opened (#2646). Starts the app on a settings file over the 64 MiB read cap, which no platform opens, and checks
# that the toast is raised and shows its whole text, in English and in French (StartupConfigToast in
# tests/ui/startup_config_toast.test.cpp; in a run without this driver the case skips). The app must also have left
# the file alone while it ran; that no later save replaces it is in tests/Core/ConfigUnreadableFile.test.cpp.
#
# Exit codes:
#   0 — the test passed and the file is untouched when the run ends
#   1 — it failed, or the app wrote over the file
#   2 — binary missing
#
# Env: SMATCHET_EXE, SMATCHET_TEST_PORT, UI_TEST_TIMEOUT (default 240 s).

set -euo pipefail

# Shared bucket-E preamble (exe staleness guard, throwaway profile, wedge-proof capture).
# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-ui-test-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"
TEST_PORT="${SMATCHET_TEST_PORT:-58891}"
FILTER="${UI_TEST_FILTER:-StartupConfigToast}"
OVER_THE_CAP=$((64 * 1024 * 1024 + 1))

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-ui-test-msvc --target SmatchetStandalone" >&2
    exit 2
fi
ui_test_require_fresh_exe "$EXE" || exit 2
ui_test_isolate_home --shadow-platform-dirs

fail() {
    echo "FAIL: $*" >&2
    echo "Passed: 0  Failed: 1"
    exit 1
}

SETTINGS="$UI_TEST_HOME/smatchet_config.json"
settings_size() { wc -c <"$SETTINGS" | tr -d ' '; }
if [ -s "$SETTINGS" ] && [ "$(settings_size)" -ne "$OVER_THE_CAP" ]; then
    fail "$SETTINGS has settings in it; pin an empty dir with SMATCHET_UI_TEST_HOME"
fi
truncate -s "$OVER_THE_CAP" "$SETTINGS"

echo "[test-ui-startup-config-toast] launching ephemeral Smatchet (port $TEST_PORT)..."
SMATCHET_UITEST_UNREADABLE_SETTINGS=1 ui_test_capture "${UI_TEST_TIMEOUT:-240}" \
    "$EXE" cmd ui_test.run --name="$FILTER" --spawn --yes --mcp-port="$TEST_PORT"
echo "$UI_TEST_OUTPUT" | tail -40
if ui_test_timed_out; then fail "the run went past its time limit"; fi

JSON_LINE="$(grep -oE '\{.*\}' <<<"$UI_TEST_OUTPUT" | tail -1 || true)"
[ -n "$JSON_LINE" ] || fail "the run printed no result envelope"
PASSED="$("$PY" -c "import sys,json; print(json.load(sys.stdin).get('data',{}).get('passed','?'))" <<<"$JSON_LINE" 2>/dev/null || echo "?")"
FAILED="$("$PY" -c "import sys,json; print(json.load(sys.stdin).get('data',{}).get('failed','?'))" <<<"$JSON_LINE" 2>/dev/null || echo "?")"
ui_test_require_counts "$PASSED" "$FAILED" || exit 1
if [ "$PASSED" -eq 0 ] && [ "$FAILED" -eq 0 ]; then fail "the run tested nothing"; fi
[ "$(settings_size)" -eq "$OVER_THE_CAP" ] || fail "the app wrote over the settings file it could not open"

echo "Passed: $PASSED  Failed: $FAILED"
[ "$FAILED" -eq 0 ]
