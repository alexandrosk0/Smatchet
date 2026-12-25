#!/usr/bin/env bash
# test-gui-user-data-override.sh — which profile directory a normal window launch uses.
#
# Starts the real window (no `cmd`, no --ephemeral: the boot a user gets) with the platform
# profile and SMATCHET_USER_DATA pointed at two different throwaway directories, lets it draw
# for a few seconds, and lists the files each directory got. The --spawn drivers cannot see
# this: their child takes the other boot path (StandaloneAppBootstrap.cpp).
#
#   override     — both directories set, nothing older around: every file goes to the override.
#   default      — no SMATCHET_USER_DATA: the platform profile is used, and an older cache in
#                  the working directory is imported. Proves that cache is importable at all.
#   older-cache  — both directories set and the same older cache in the working directory: it
#                  must not be imported, because an explicit directory is a sandbox.
#   non-ascii    — no SMATCHET_USER_DATA, and the platform profile and working directory have
#                  letters outside ASCII: the launch must start and use that profile (#3029).
#
# On Linux without a DISPLAY it runs under xvfb-run. The app log is not part of the profile
# (SMATCHET_DEBUG_LOG places it), so it is kept apart and not checked.
#
# Exit codes:
#   0 — every launch used the expected directory
#   1 — a launch failed or used another directory
#   2 — cannot run: binary or xvfb-run missing, or the build is in portable mode
#
# Env: SMATCHET_EXE, SMATCHET_TEST_PORT, GUI_LAUNCH_TIMEOUT (seconds per launch, default 90),
#      GUI_LAUNCH_SECONDS (how long the window draws, default 3).

set -euo pipefail

# shellcheck source=scripts/dev/lib/ui-test-driver.sh
. "$(dirname "$0")/lib/ui-test-driver.sh"

EXE="${SMATCHET_EXE:-build/ninja-iter-msvc/Smatchet.exe}"
TEST_PORT="${SMATCHET_TEST_PORT:-58893}"
LAUNCH_TIMEOUT="${GUI_LAUNCH_TIMEOUT:-90}"
CACHE_FILE="Smatchet_LocalCache.sqlite"
PROFILE_FILES=(smatchet_config.json imgui.ini "$CACHE_FILE" crashes/session_log.txt)
# The platform profile below the fake home (ConfigManager::GetPlatformSharedUserDataDirectory).
PLATFORM_PROFILE=platform/Smatchet
if [ "$(uname -s)" = Darwin ]; then PLATFORM_PROFILE="platform/Library/Application Support/Smatchet"; fi

if [ ! -f "$EXE" ]; then
    echo "FAIL: $EXE not found. Build with: cmake --build --preset ninja-iter-msvc --target SmatchetStandalone" >&2
    echo "Passed: 0  Failed: 0"
    exit 2
fi
ui_test_require_fresh_exe "$EXE" || exit 2
EXE="$(cd "$(dirname "$EXE")" && pwd)/$(basename "$EXE")" # each launch changes the working directory
# On Linux the app finds its own directory through /proc/self/exe, which follows symlinks.
if [ "$(uname -s)" = Linux ]; then EXE="$(readlink -f "$EXE")"; fi

# A portable build keeps its profile beside the exe, so the `default` launch would write into a
# profile somebody may be using. First content line decides, as in ConfigManager::GetStoragePreference.
STORAGE_MARKER="$(dirname "$EXE")/smatchet_storage_mode.txt"
if [ -f "$STORAGE_MARKER" ] &&
    [ "$(tr '\r' ' ' <"$STORAGE_MARKER" | awk '!/^[ \t]*(#|$)/ { sub(/#.*/, ""); print tolower($1); exit }')" = portable ]; then
    echo "FAIL: $STORAGE_MARKER puts this build in portable mode; use a build without it." >&2
    echo "Passed: 0  Failed: 0"
    exit 2
fi

DISPLAY_WRAP=()
if [ "$(uname -s)" = Linux ] && [ -z "${DISPLAY:-}" ]; then
    if ! command -v xvfb-run >/dev/null 2>&1; then
        echo "FAIL: no DISPLAY and no xvfb-run on PATH." >&2
        echo "Passed: 0  Failed: 0"
        exit 2
    fi
    DISPLAY_WRAP=(xvfb-run -a -s "-screen 0 1280x800x24")
fi

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK" 2>/dev/null || true' EXIT

to_native() { if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi; }

# launch <label> <override|none> [older-cache] — one window launch in fresh directories under
# $WORK/<label>. Returns 1 when the window did not draw and close by itself.
launch() {
    local label="$1" override="$2" older_cache="${3:-}" root="$WORK/$1" platform
    mkdir -p "$root/platform" "$root/override" "$root/cwd"
    if [ -n "$older_cache" ]; then cp "$older_cache" "$root/cwd/$CACHE_FILE"; fi
    platform="$(to_native "$root/platform")"
    local -a run_env=(env -u SMATCHET_USER_DATA -u SMATCHET_DB_PATH -u SMATCHET_AUTORUN_SCENARIO
        "XDG_CONFIG_HOME=$platform" "LOCALAPPDATA=$platform" "APPDATA=$platform" "HOME=$platform"
        "SMATCHET_DEBUG_LOG=$(to_native "$root/app.log")" SMATCHET_LOG_LEVEL=info
        SMATCHET_UPDATE_CHECK=0 "SMATCHET_MCP_PORT=$TEST_PORT"
        "SMATCHET_FPS_MEASURE_SECONDS=${GUI_LAUNCH_SECONDS:-3}")
    # An X cookie in the real home (ssh -X) must survive the HOME override; xvfb-run brings its own.
    if [ -n "${DISPLAY:-}" ]; then run_env+=("XAUTHORITY=${XAUTHORITY:-${HOME:-}/.Xauthority}"); fi
    if [ "$override" = override ]; then run_env+=("SMATCHET_USER_DATA=$(to_native "$root/override")"); fi

    echo "[gui-user-data] ($label) launching the window..."
    pushd "$root/cwd" >/dev/null
    ui_test_capture "$LAUNCH_TIMEOUT" "${run_env[@]}" ${DISPLAY_WRAP[@]+"${DISPLAY_WRAP[@]}"} "$EXE" --renderer gl
    popd >/dev/null
    # The line only the window's own frame loop prints: without it nothing below means anything.
    if [ "$UI_TEST_RC" -ne 0 ] || ! grep -q '\[fps-measure\] frames=' <<<"$UI_TEST_OUTPUT"; then
        echo "FAIL ($label): the window did not draw and close by itself (exit $UI_TEST_RC)." >&2
        tail -n 20 <<<"$UI_TEST_OUTPUT" >&2
        # The app's own errors go to its log only, and the log goes with $WORK.
        echo "--- app log:" >&2
        tail -n 40 "$root/app.log" >&2 2>/dev/null || true
        return 1
    fi
}

# uses_profile <label> <used-dir> <unused-dir> — the first holds the profile, the second no file at all.
uses_profile() {
    local label="$1" used="$2" unused="$3" ok=0 name stray
    for name in "${PROFILE_FILES[@]}"; do
        if [ ! -f "$used/$name" ]; then
            echo "FAIL ($label): $name is not in ${used#"$WORK"/}." >&2
            ok=1
        fi
    done
    stray="$(find "$unused" -type f 2>/dev/null || true)"
    if [ -n "$stray" ]; then
        echo "FAIL ($label): files in ${unused#"$WORK"/}, which this launch must not use:" >&2
        printf '%s\n' "$stray" >&2
        ok=1
    fi
    return "$ok"
}

# older_cache_import <label> <yes|no> — whether the launch copied the older cache in.
older_cache_import() {
    local label="$1" want="$2" got=no
    if grep -q 'LocalCacheLocationMigration: imported ' "$WORK/$label/app.log"; then got=yes; fi
    if [ "$got" != "$want" ]; then
        echo "FAIL ($label): older cache imported: $got, expected $want." >&2
        return 1
    fi
}

PASS=0
FAIL=0
verdict() {
    if [ "$2" -eq 0 ]; then
        echo "PASS ($1)"
        PASS=$((PASS + 1))
    else
        FAIL=$((FAIL + 1))
    fi
}

rc=0
launch override override || rc=1
[ "$rc" -ne 0 ] || uses_profile override "$WORK/override/override" "$WORK/override/$PLATFORM_PROFILE" || rc=1
verdict override "$rc"

OLDER_CACHE="$WORK/override/override/$CACHE_FILE"
if [ ! -f "$OLDER_CACHE" ]; then
    echo "FAIL: the first launch left no cache, so the other launches cannot run." >&2
    echo "Passed: $PASS  Failed: $((FAIL + 3))"
    exit 1
fi

rc=0
launch default none "$OLDER_CACHE" || rc=1
if [ "$rc" -eq 0 ]; then
    uses_profile default "$WORK/default/$PLATFORM_PROFILE" "$WORK/default/override" || rc=1
    older_cache_import default yes || rc=1
fi
verdict default "$rc"

rc=0
launch older-cache override "$OLDER_CACHE" || rc=1
if [ "$rc" -eq 0 ]; then
    uses_profile older-cache "$WORK/older-cache/override" "$WORK/older-cache/$PLATFORM_PROFILE" || rc=1
    older_cache_import older-cache no || rc=1
fi
verdict older-cache "$rc"

rc=0
NON_ASCII="non-ascii-$(printf 'J\303\274rgen-\320\226')" # u-umlaut and a Cyrillic letter: no one ANSI code page has both
launch "$NON_ASCII" none || rc=1
[ "$rc" -ne 0 ] || uses_profile non-ascii "$WORK/$NON_ASCII/$PLATFORM_PROFILE" "$WORK/$NON_ASCII/override" || rc=1
verdict non-ascii "$rc"

echo "Passed: $PASS  Failed: $FAIL"
[ "$FAIL" -eq 0 ] || exit 1
