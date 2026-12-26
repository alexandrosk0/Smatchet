#!/usr/bin/env bash
# test-first-run-fresh-profile.sh — first-run UX gate: a fresh profile and a moved install start clean.
#
# Stages the exe the way release-github.sh packages it (exe + Scripts/*.lua + Scripts/art) into a
# temp folder OUTSIDE the repo, then drives an ephemeral instance through `scenario.run idle --spawn`
# with SMATCHET_USER_DATA pointed at a throwaway profile and an empty working directory.
#
#   Phase 1 — empty profile (no smatchet_config.json, no cache):
#     * no "[ERROR] [LUA" line in the debug log (setup-script errors are always file-logged);
#     * Preferences opens on its own: the idle scenario's perf rows include drawPreferencesWindow,
#       and the persisted config has show_preferences_window=true.
#   Phase 2 — moved install (the "Lua script is not approved" first-launch bug):
#     a profile whose consent list approved SmatchetHooks.lua's exact bytes at ANOTHER folder
#     (an older install / another build tree). The same bytes must load from the new folder:
#     no Lua error and no "waiting for your approval" notice.
#   Phase 3 — unapproved startup script (consent initialized, nothing approved): a quiet
#     "waiting for your approval" notice, no "[ERROR] [LUA" line.
#
# FIRST_RUN_PACKAGE_DIR=<dir> tests an unpacked release package as it is (the release check sets
# it): the folder is copied whole, so the Lua scripts under test are the ones that ship, not the
# repository's. Without it the package is staged from the build tree and the repository.
#
# Exit codes:
#   0 — both phases passed
#   1 — a phase failed
#   2 — exe missing (cannot run)

set -euo pipefail

cd "$(dirname "$0")/../.."
REPO_ROOT="$(pwd)"

EXE="${SMATCHET_EXE:-build/ninja-iter-msvc/Smatchet.exe}"
PY="${PYTHON:-python}"

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-iter-msvc --target SmatchetStandalone" >&2
    echo "Passed: 0  Failed: 0"
    exit 2
fi
EXE_DIR="$(cd "$(dirname "$EXE")" && pwd)"

to_native() {
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -m "$1"
    else
        printf '%s' "$1"
    fi
}

WORK="$(mktemp -d 2>/dev/null || mktemp -d -t smatchet-first-run)"
cleanup() { rm -rf "$WORK"; }
trap cleanup EXIT

# --- Packaged layout (mirrors release-github.sh copy_standalone_runtime_payload) ----------------
PKG="$WORK/pkg"
mkdir -p "$WORK/cwd"
if [ -n "${FIRST_RUN_PACKAGE_DIR:-}" ]; then
    if [ ! -f "$FIRST_RUN_PACKAGE_DIR/Smatchet.exe" ]; then
        echo "FAIL: FIRST_RUN_PACKAGE_DIR=$FIRST_RUN_PACKAGE_DIR holds no Smatchet.exe." >&2
        echo "Passed: 0  Failed: 0"
        exit 2
    fi
    cp -R "$FIRST_RUN_PACKAGE_DIR" "$PKG"
    # Phases 2 and 3 are about the startup script: a package without it would pass them unseen.
    if [ ! -f "$PKG/Scripts/SmatchetHooks.lua" ]; then
        echo "FAIL: the package has no Scripts/SmatchetHooks.lua (the scripts were left out of it)." >&2
        echo "Passed: 0  Failed: 1"
        exit 1
    fi
else
    mkdir -p "$PKG/Scripts"
    cp -f "$EXE" "$PKG/Smatchet.exe"
    for f in "$EXE_DIR"/*.dll "$EXE_DIR"/*.ttf; do
        [ -f "$f" ] && cp -f "$f" "$PKG/"
    done
    cp -f "$REPO_ROOT"/scripts/*.lua "$PKG/Scripts/"
    [ -d "$REPO_ROOT/scripts/art" ] && cp -R "$REPO_ROOT/scripts/art" "$PKG/Scripts/art"
fi

unset SMATCHET_LUA_CONSENT

# run_idle <label> <profile-dir> <log-file> — runs the idle scenario against the staged exe from an
# empty cwd; leaves the CLI output in $WORK/<label>.out.
run_idle() {
    local label="$1" profile="$2" log="$3"
    SMATCHET_USER_DATA="$(to_native "$profile")"
    SMATCHET_DEBUG_LOG="$(to_native "$log")"
    export SMATCHET_USER_DATA SMATCHET_DEBUG_LOG
    # Attach to a port nothing listens on so the CLI always spawns its own child: on the default
    # port it would attach to whatever Smatchet the developer already has open (and its profile).
    local port
    port="$("$PY" -c "import socket; s=socket.socket(); s.bind(('127.0.0.1',0)); print(s.getsockname()[1]); s.close()")"
    echo "[first-run] ($label) SMATCHET_USER_DATA=$SMATCHET_USER_DATA probe-port=$port"
    (cd "$WORK/cwd" && "$PKG/Smatchet.exe" cmd scenario.run --name=idle --mcp-port="$port" --spawn --yes \
        >"$WORK/$label.out" 2>&1) || true
    tail -3 "$WORK/$label.out" | cut -c1-300
}

# check_no_lua_errors <label> <log-file> — returns 1 and prints the offending lines on any Lua error.
check_no_lua_errors() {
    local label="$1" log="$2"
    if [ ! -s "$log" ]; then
        echo "FAIL ($label): debug log missing or empty at $log" >&2
        return 1
    fi
    if grep -n '\[ERROR\] \[LUA' "$log" >&2; then
        echo "FAIL ($label): Lua setup errors on startup (lines above)." >&2
        return 1
    fi
    return 0
}

PASS=0
FAIL=0

# --- Phase 1: empty profile -------------------------------------------------------------------
P1="$WORK/profile-empty"
mkdir -p "$P1"
run_idle "empty" "$P1" "$WORK/empty.log"
phase_ok=1
check_no_lua_errors "empty" "$WORK/empty.log" || phase_ok=0
if ! grep -q '"ok":true' "$WORK/empty.out"; then
    echo "FAIL (empty): scenario.run did not return ok:true." >&2
    phase_ok=0
elif ! grep -q '"name":"drawPreferencesWindow"' "$WORK/empty.out"; then
    echo "FAIL (empty): Preferences did not open on a fresh profile (no drawPreferencesWindow perf row)." >&2
    phase_ok=0
fi
prefs_flag="$("$PY" -c "import json,sys; print(json.load(open(sys.argv[1])).get('show_preferences_window'))" \
    "$(to_native "$P1/smatchet_config.json")" 2>/dev/null || echo "missing")"
if [ "$prefs_flag" != "True" ]; then
    echo "FAIL (empty): smatchet_config.json show_preferences_window=$prefs_flag, expected True." >&2
    phase_ok=0
fi
if [ "$phase_ok" -eq 1 ]; then
    echo "PASS (empty): no Lua errors; Preferences opened."
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
fi

# --- Phase 2: moved install -------------------------------------------------------------------
P2="$WORK/profile-moved"
mkdir -p "$P2"
"$PY" - "$(to_native "$PKG/Scripts/SmatchetHooks.lua")" "$(to_native "$P2/smatchet_config.json")" <<'PYEOF'
import hashlib, json, sys
hooks, out = sys.argv[1], sys.argv[2]
sha = hashlib.sha256(open(hooks, "rb").read()).hexdigest()
cfg = {
    "lua_script_consent_initialized": True,
    "approved_lua_scripts": [{"path": "C:/old-install/Scripts/SmatchetHooks.lua", "sha256": sha}],
}
json.dump(cfg, open(out, "w"), indent=2)
PYEOF
run_idle "moved" "$P2" "$WORK/moved.log"
phase_ok=1
check_no_lua_errors "moved" "$WORK/moved.log" || phase_ok=0
if grep -n -e 'waiting for your approval' -e 'Lua consent: blocked' "$WORK/moved.log" >&2; then
    echo "FAIL (moved): approved SmatchetHooks.lua bytes were refused from the new install folder." >&2
    phase_ok=0
fi
if ! grep -q '"ok":true' "$WORK/moved.out"; then
    echo "FAIL (moved): scenario.run did not return ok:true." >&2
    phase_ok=0
fi
if [ "$phase_ok" -eq 1 ]; then
    echo "PASS (moved): same approved bytes load from a new install folder."
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
fi

# --- Phase 3: unapproved startup script -------------------------------------------------------
# Consent already initialized with NO approvals (a script that is genuinely new to this machine):
# the hooks are held back as a quiet pending notice, never as a red Lua error.
P3="$WORK/profile-unapproved"
mkdir -p "$P3"
printf '{\n  "lua_script_consent_initialized": true,\n  "approved_lua_scripts": []\n}\n' >"$P3/smatchet_config.json"
run_idle "unapproved" "$P3" "$WORK/unapproved.log"
phase_ok=1
check_no_lua_errors "unapproved" "$WORK/unapproved.log" || phase_ok=0
if ! grep -q 'SmatchetHooks.lua is waiting for your approval' "$WORK/unapproved.log"; then
    echo "FAIL (unapproved): no pending-approval notice for the unapproved SmatchetHooks.lua." >&2
    phase_ok=0
fi
if ! grep -q '"ok":true' "$WORK/unapproved.out"; then
    echo "FAIL (unapproved): scenario.run did not return ok:true." >&2
    phase_ok=0
fi
if [ "$phase_ok" -eq 1 ]; then
    echo "PASS (unapproved): unapproved hooks are a quiet pending notice, not a Lua error."
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
fi

echo
echo "Passed: $PASS  Failed: $FAIL"
[ "$FAIL" -eq 0 ] || exit 1
exit 0
