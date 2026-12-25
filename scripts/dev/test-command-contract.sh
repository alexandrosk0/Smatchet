#!/usr/bin/env bash
# test-command-contract.sh — registry-wide command error-envelope contract gate.
# Auto-enrolled by scripts/dev/test-all.sh.
#
# Drives the `command-contract-sweep` scenario (gap map Tier 3) through a spawned
# Smatchet.exe. The scenario dispatches every registered command through the real
# CommandRegistry guard path with invalid / unconfirmed inputs and asserts the
# error-envelope contract (missing-required-arg, validation-error, confirm-required,
# unknown-command). Every probe is rejected before any handler runs, so the sweep
# is mutation-free; this script asserts the scenario's JSON report carries ok=true.
#
# Self-guard: skips silently when the exe is missing (build not run yet).
# Runs in a throwaway profile (scripts/dev/lib/ui-test-driver.sh), never the
# developer's real one.
#
# Env overrides:
#   SMATCHET_EXE           path to Smatchet.exe (default build/ninja-iter-msvc/...)
#   SMATCHET_TEST_PORT     port probed for a running instance before --spawn
#                          launches one (default random in [40000, 60000))
#   SMATCHET_UI_TEST_HOME  pin the profile dir and keep it (to read the app log)
#   UI_TEST_TIMEOUT        seconds before a hung run is killed (default 240)
#
# Exit codes:
#   0 — scenario ok=true (or SKIP — no exe)
#   1 — scenario ok=false / dispatch failure / parse failure, or the run timed out

set -euo pipefail

cd "$(dirname "$0")/../.."

EXE="${SMATCHET_EXE:-build/ninja-iter-msvc/Smatchet.exe}"
TEST_PORT="${SMATCHET_TEST_PORT:-$((40000 + RANDOM % 20000))}"

if [ ! -x "$EXE" ] && [ ! -f "$EXE" ]; then
    echo "[command-contract] SKIP: $EXE not present (build not run yet)."
    exit 0
fi

# Throwaway profile. Without SMATCHET_USER_DATA the CLI parent does not see the
# developer's saved MCP token but the spawned app does, so the handshake fails
# (HTTP 401), and app startup writes config migrations into the real profile.
# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. scripts/dev/lib/ui-test-driver.sh
ui_test_isolate_home --seed

echo "[command-contract] Running command-contract-sweep scenario via $EXE ..."
# scenario.run is Destructive in the registry, so the CLI envelope demands --yes.
# --mcp-port names a port nothing should be listening on: --spawn first attaches to
# whatever answers on the resolved port (by default, a Smatchet already running on
# this machine) and launches its own instance only when nothing does.
# stderr stays out of RESULT so spawn log lines cannot interleave into the JSON
# envelope mid-line (same pitfall test-whisper-roundtrip.sh documents). It goes
# inside the throwaway profile, so the isolation's EXIT trap removes it.
# LOCALAPPDATA / APPDATA move for the exe alone: its log goes there rather than to
# SMATCHET_USER_DATA, while the report parser below keeps the real ones.
SPAWN_ERR="$UI_TEST_HOME/spawn-stderr.log"
LOCALAPPDATA="$UI_TEST_HOME" APPDATA="$UI_TEST_HOME" UI_TEST_STDERR_FILE="$SPAWN_ERR" \
    ui_test_capture_or_fail "${UI_TEST_TIMEOUT:-240}" "$EXE" cmd scenario.run --name=command-contract-sweep --mcp-port="$TEST_PORT" --yes --spawn || exit 1
RESULT="$UI_TEST_OUTPUT"

echo "$RESULT" | tail -100
if [ -s "$SPAWN_ERR" ]; then
    echo "[command-contract] --- spawn stderr ---"
    tail -30 "$SPAWN_ERR"
fi

OK="false"
# resolve-py.sh is agent-layer content:
# the agent-layer/ mount once it holds the layer's project-config.sh (plan
# agent-surface-extraction-repo, row 12), else this tree.
_tcc_layer="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[ -f "$_tcc_layer/agent-layer/scripts/dev/project-config.sh" ] && _tcc_layer="$_tcc_layer/agent-layer"
# shellcheck source=agents/scripts/core/lib/resolve-py.sh
. "$_tcc_layer/agents/scripts/core/lib/resolve-py.sh"
PY="$(resolve_py || true)"
if [ -n "$PY" ]; then
    OK=$(printf '%s' "$RESULT" | "$PY" -c '
import json, sys
ok = "false"
buf = sys.stdin.read()
# The envelope is the last parseable JSON object; spawn wrappers may prefix log lines.
for candidate in (buf, buf[buf.find("{"):] if "{" in buf else ""):
    try:
        env = json.loads(candidate)
    except Exception:
        continue
    data = env.get("data", {}) if isinstance(env, dict) else {}
    if isinstance(data, dict) and data.get("ok") is True:
        ok = "true"
    break
print(ok)
')
else
    # No Python: the envelope carries two "ok" keys, its own (true whenever a report
    # came back, violations or not) and the sweep's data.ok. One "ok": true alone
    # therefore proves nothing: both must be true and neither false. Whitespace is
    # optional because the CLI prints compact JSON unless given --pretty.
    ok_true=$(grep -oE '"ok"[[:space:]]*:[[:space:]]*true' <<<"$RESULT" | wc -l || true)
    ok_false=$(grep -oE '"ok"[[:space:]]*:[[:space:]]*false' <<<"$RESULT" | wc -l || true)
    if [ "$ok_true" -ge 2 ] && [ "$ok_false" -eq 0 ]; then
        OK="true"
    fi
fi

if [ "$OK" = "true" ]; then
    echo "[command-contract] PASS — every registered command honoured the error-envelope contract."
    echo "Passed: 1  Failed: 0"
    exit 0
fi

echo "[command-contract] FAIL — contract violations reported (see the violations array above)."
echo "Passed: 0  Failed: 1"
exit 1
