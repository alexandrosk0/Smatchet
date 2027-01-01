#!/usr/bin/env bash
# ui-test-driver.sh — shared preamble for the bucket-E drivers (sourced, not run).
# ----------------------------------------------------------------------------
# Every scripts/dev/test-ui-*.sh boots the real exe (`cmd ui_test.run --spawn`).
# The hardening below used to live inline in a few drivers and drift out of the
# rest one script at a time; it lives here so a driver opts in with one call.
#
#   ui_test_require_fresh_exe <exe>
#       Call right after the driver's binary-missing check. Hard-fails (returns
#       2, the binary-missing class) when a source compiled into Smatchet.exe is
#       newer than <exe>, naming the newest offender — a stale exe gives a
#       product verdict on a binary that does not contain the change under test
#       (test 2026-08-06-bucket-e-driver-no-exe-staleness-guard). Only the trees
#       the exe links count (_UI_TEST_EXE_SOURCES): Source/Mobile and
#       Source/UnrealPlugins are not linked, so an edit there can never be
#       rebuilt into the exe and must not mark it stale forever. Delegates to
#       scripts/dev/is-exe-fresh.sh. Opt-out: SMATCHET_ALLOW_STALE_EXE=1 (warns,
#       runs anyway). Skipped when CI is set: CI runs an exe it just built or
#       downloaded, whose mtime against a fresh checkout means nothing.
#
#   ui_test_isolate_home [--seed] [--shadow-platform-dirs]
#       Point the run at a throwaway profile so it never reads or writes the
#       developer's real one (test 2026-08-05-bucket-e-inherits-developer-imgui-ini,
#       tooling 2026-08-07-bucket-e-runners-need-ephemeral-home). Creates a
#       mktemp dir removed by an EXIT trap (best-effort: a delete the OS refuses
#       never changes the driver's exit status) and exports:
#         SMATCHET_USER_DATA=<dir>  — config, imgui.ini, views, SQLite cache and
#                                     instance.json all resolve under it
#                                     (StandaloneAppBootstrap; inherited by the
#                                     --spawn child);
#         SMATCHET_UPDATE_CHECK=0   — no startup release check, so the
#                                     "Update Available" modal can never open and
#                                     swallow hover / nav / item registration
#                                     (ConfigManager env override; test
#                                     2026-08-06-bucket-e-prefs-body-and-modal-inhibition (c));
#         SMATCHET_UITEST_FAIL_HOLLOW_RUN=1
#                                   — a run whose every case logged "SKIP: ..." and
#                                     returned reports failed, not passed. Set it to 0
#                                     after the call in a driver whose whole filter
#                                     may legitimately skip.
#         SMATCHET_DB_PATH=<dir>/Smatchet_LocalCache.sqlite
#                                   — the SQLite cache. By default it already goes
#                                     under SMATCHET_USER_DATA; it is set here so a
#                                     developer's own SMATCHET_DB_PATH can never
#                                     reach a test run.
#         SMATCHET_MCP_PORT=<port>  — SMATCHET_TEST_PORT, or a random one when that is
#                                     unset or 0. The port `--spawn` tries before it
#                                     launches anything; an --mcp-port flag wins.
#       --seed writes UI_TEST_SEED_CONFIG as the profile's config: a configured
#       profile (not read-only, no auto-opened Preferences, no
#       ##WhisperSetupBanner floating over window headers). Leave it off for a
#       driver whose tests assert fresh-profile (first-run) defaults. In a
#       pinned dir (below) it seeds only when no config exists yet — the pinned
#       profile is kept, so an existing config is left untouched (and logged).
#       --shadow-platform-dirs also points LOCALAPPDATA / APPDATA /
#       XDG_CONFIG_HOME at the dir, for state ConfigManager resolves from the
#       platform-shared dir rather than the user-data dir.
#       SMATCHET_UI_TEST_HOME pins the dir instead (created if missing, KEPT on
#       exit — the app's own log lives under it, and a failing run is
#       undebuggable once a throwaway dir is gone). Sets UI_TEST_HOME.
#
#   ui_test_capture <timeout-secs> <cmd> [args...]
#       Run <cmd> under `timeout -k5 <secs>` with stdout+stderr redirected to a
#       temp FILE and stdin from /dev/null, then read the file into
#       UI_TEST_OUTPUT (exit status in UI_TEST_RC; returns 0). A `$(...)`
#       capture wedges forever when the `--spawn` grandchild inherits the pipe
#       and outlives the CLI (test
#       2026-08-18-test-lua-error-log-spawn-child-wedges-command-substitution);
#       a file has no reader to block. Without `timeout` on PATH it warns and
#       runs unguarded (the redirect alone still closes the wedge).
#       On a timeout it prints one `[<driver>] WARN: hard timeout ...` line to
#       stderr, so a hang reads as a timeout in the log instead of as silence.
#       `timeout` kills only <cmd>: a `--spawn` child it left running is the
#       caller's to reap (CI: `taskkill //F //IM Smatchet.exe //T`; infra
#       2026-12-11-bucket-e-timeout-520-does-not-bound-spawn-child).
#       With UI_TEST_STDERR_FILE set, stderr goes to that file instead, so the
#       `[spawn] ...` lines cannot land inside the one-line JSON envelope.
#       With UI_TEST_CAPTURE_DIR set (scripts/ci/ui-fixture-suite.sh), the whole output is also
#       kept as a file in that folder, because a driver prints only its tail. And when the CLI
#       says the app is still shutting down, the call waits for the app to go, at most
#       UI_TEST_EXIT_SECS (default 120), before the driver may kill it: a sanitizer can still
#       report. An app that stays adds a `[ui-test] the app had not exited` line to the file.
#       With UI_TEST_HANG_SCRIPT set as well, that script runs when an app stays or a run ends without
#       its result, before the driver ends the app, and its output becomes a hang-* file there.
#   ui_test_capture_or_fail <timeout-secs> <cmd> [args...]
#       ui_test_capture for a driver with nothing to salvage from a killed run:
#       on a timeout it prints the output's tail, a FAIL line and
#       `Passed: 0  Failed: 1`, and returns 1; the driver does `|| exit 1`. It
#       never retries: the killed run's child may still hold the port.
#   ui_test_probe <timeout-secs> <needle> <exe> <cmd args...>
#       Ask the exe a listing question (`cmd commands.list --spawn`) and look for
#       <needle> in the answer. Returns 0 when found, 1 when the exe answered
#       without it (the feature is compiled out: the driver may SKIP), and 2 when
#       there was no answer (non-zero exit, timeout, or no `"ok": true` envelope),
#       with the reason and the output tail on stderr. 2 is a FAIL: reporting it as
#       "feature off" exits 0 on a machine where the scenario can never run.
#   ui_test_reap_lingering [grace-secs]
#       For a CI runner only: it ends every Smatchet.exe on the machine. A driver that a
#       developer runs uses kill_started_from (scripts/publish/lib/own-processes.sh).
#       A no-op without tasklist/taskkill. The --spawn CLI waits
#       10 s for its child to exit, but not when it was killed at its own time limit
#       or the command failed, so give a healthy child
#       <grace-secs> (default 10) to finish tearing down; any Smatchet.exe still
#       running after that is force-killed with its tree and a ::warning:: names it.
#   ui_test_timed_out
#       True when the last ui_test_capture hit its timeout (exit 124, or 137
#       after the -k KILL) — callers report it as a FAILED row.
#
#   ui_test_require_int <name> <value>
#       Returns 0 only when <value> is a canonical non-negative integer: digits
#       only (no empty, sign, space, `None`/`null`, decimal point), no leading
#       zero (`03`), at most 9 digits (so shell arithmetic can never overflow).
#       Otherwise prints `<driver>: FAIL - <name> is not a non-negative integer
#       (got ...)` to stderr and returns 1.
#   ui_test_require_counts <passed> <failed>
#       The guard every ui_test.run driver calls on the parsed envelope counts,
#       right after its own "could not parse" check and BEFORE any numeric
#       compare: a missing or non-integer field is a FAILED run, never a pass
#       (`[ "None" -eq 0 ]` errors inside an `if`, falls through, and exits 0 —
#       tooling 2026-11-29-ui-test-drivers-do-not-guard-counts-as-integers).
#       On a bad count it prints the reason to stderr and `Passed: 0  Failed: 1`
#       to stdout and returns 1; the driver does `|| exit 1`. tests/bats/
#       ui_driver_filters.bats holds every driver to calling it.
#
# A driver whose run cannot use the throwaway profile carries a one-line
# `# ui-test-home: opt-out — <reason>` comment instead of the isolate call;
# tests/bats/ui_driver_filters.bats holds every driver to one or the other.
#
# This file is sourced; it defines functions and constants, sets no shell
# options, and has no side effects until a function is called.

_UI_TEST_DRIVER_DEV_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# The first-party sources compiled into Smatchet.exe (repo-root relative), for
# the staleness guard. Root CMakeLists.txt includes Source/Core, the static
# Source/Plugins, and Source/Standalone into the exe (Source/Mobile is the
# Android .so, Source/UnrealPlugins the DX12/Unreal libs); tests/ui/CMakeLists.txt
# adds the bucket-E TUs plus the tests/support files below (the Jira fixture TU
# and the headers it, StandaloneAppBootstrap.cpp and tests/ui include). The rest
# of tests/support is doctest-only. tests/bats/ui_test_driver_lib.bats pins this
# list against those includes.
_UI_TEST_EXE_SOURCES=(Source/Core Source/Plugins Source/Standalone tests/ui
    tests/support/JiraFakeTrackerFixture.cpp tests/support/JiraFakeTrackerFixture.h
    tests/support/DrainDispatcher.h tests/support/ScopedLimits.h
    tests/support/FakeNetworkSwitch.h tests/support/FakeTrackerClient.h
    tests/support/NamedViewFakeClient.h
    tests/support/CommandContractEntries.h tests/support/ConfigContractEntries.h
    tests/support/ContractSnapshot.h tests/support/RequestedDomainLog.h
    tests/support/SavedViews.h tests/support/ScriptedTrackerBackendFactory.h)

# Seed for a configured profile (see ui_test_isolate_home --seed).
UI_TEST_SEED_CONFIG='{"read_only_mode": false, "whisper_setup_completed": true, "backend_has_been_reachable": true}'

# UI_TEST_TAG names the caller in log lines where $0 is meaningless (a workflow step's temp script).
_ui_test_tag() { if [ -n "${UI_TEST_TAG:-}" ]; then printf '%s\n' "$UI_TEST_TAG"; else basename "$0" .sh; fi; }

ui_test_require_fresh_exe() {
    local exe="$1" tag exe_dir exe_abs out rc preset src
    local srcs=()
    tag="$(_ui_test_tag)"
    case "${CI:-}" in
        "" | false | 0) ;;
        *)
            echo "[$tag] exe staleness check skipped (CI=${CI}: the exe's mtime is not comparable to a fresh checkout)." >&2
            return 0
            ;;
    esac
    exe_dir="$(cd "$(dirname "$exe")" 2>/dev/null && pwd)" || return 0
    exe_abs="$exe_dir/$(basename "$exe")"
    preset="$(basename "$exe_dir")"
    for src in "${_UI_TEST_EXE_SOURCES[@]}"; do srcs+=(--src "$src"); done
    out="$(bash "$_UI_TEST_DRIVER_DEV_DIR/is-exe-fresh.sh" --exe "$exe_abs" --preset "$preset" \
        "${srcs[@]}" 2>&1)" && rc=0 || rc=$?
    [ "$rc" -eq 3 ] || return 0
    printf '%s\n' "$out" >&2
    if [ "${SMATCHET_ALLOW_STALE_EXE:-0}" = "1" ]; then
        echo "[$tag] WARN: running the STALE exe anyway (SMATCHET_ALLOW_STALE_EXE=1) — its verdict may not cover your change." >&2
        return 0
    fi
    echo "FAIL: STALE exe $exe — rebuild it, or set SMATCHET_ALLOW_STALE_EXE=1 to run it anyway." >&2
    return 2
}

# EXIT trap. Best-effort: on Windows the --spawn grandchild can still hold its
# log / SQLite / instance.json open under the dir, so the delete fails — and
# under a driver's `set -e` a failing command here would turn a passing run
# into exit 1. Keep (and re-exit with) the status the driver was exiting with.
_ui_test_cleanup_home() {
    local rc=$?
    if [ -n "${UI_TEST_HOME:-}" ]; then
        rm -rf "$UI_TEST_HOME" 2>/dev/null || true
    fi
    exit "$rc"
}

# shellcheck disable=SC2120 # every option is optional; a bare call is the common case
ui_test_isolate_home() {
    local seed=0 shadow=0 tag
    tag="$(_ui_test_tag)"
    while [ $# -gt 0 ]; do
        case "$1" in
            --seed) seed=1 ;;
            --shadow-platform-dirs) shadow=1 ;;
            *)
                echo "ui_test_isolate_home: unknown option: $1" >&2
                return 2
                ;;
        esac
        shift
    done
    if [ -n "${SMATCHET_UI_TEST_HOME:-}" ]; then
        mkdir -p "$SMATCHET_UI_TEST_HOME"
        # Absolute: a driver may start the app from another folder.
        UI_TEST_HOME="$(cd "$SMATCHET_UI_TEST_HOME" && pwd)"
        echo "[$tag] user-data dir pinned to $UI_TEST_HOME (kept on exit)"
        echo "[$tag] profile state (imgui.ini, config, views, panes, SQLite cache) persists across pinned runs — a red here may be"
        echo "[$tag] stale state; re-run unpinned to confirm before believing it."
    else
        UI_TEST_HOME="$(mktemp -d 2>/dev/null || echo "${TMPDIR:-/tmp}/smatchet-ui-test-$$")"
        mkdir -p "$UI_TEST_HOME"
        trap _ui_test_cleanup_home EXIT
    fi
    if [ "$seed" -eq 1 ]; then
        if [ -n "${SMATCHET_UI_TEST_HOME:-}" ] && [ -e "$UI_TEST_HOME/smatchet_config.json" ]; then
            echo "[$tag] --seed: kept the existing $UI_TEST_HOME/smatchet_config.json (pinned dir; delete it to re-seed)"
        else
            printf '%s\n' "$UI_TEST_SEED_CONFIG" > "$UI_TEST_HOME/smatchet_config.json"
        fi
    fi
    export UI_TEST_HOME
    export SMATCHET_USER_DATA="$UI_TEST_HOME" SMATCHET_UPDATE_CHECK=0
    export SMATCHET_UITEST_FAIL_HOLLOW_RUN=1
    # Without --mcp-port, `cmd ... --spawn` drives whatever already answers on this port, else on the default one: the
    # developer's running app. 0 means "any" to the drivers but "unset" to the exe.
    SMATCHET_MCP_PORT="${SMATCHET_TEST_PORT:-0}"
    if [ "$SMATCHET_MCP_PORT" = 0 ]; then SMATCHET_MCP_PORT="$((40000 + RANDOM % 20000))"; fi
    export SMATCHET_MCP_PORT
    export SMATCHET_DB_PATH="$UI_TEST_HOME/Smatchet_LocalCache.sqlite"
    if [ "$shadow" -eq 1 ]; then
        export LOCALAPPDATA="$UI_TEST_HOME" APPDATA="$UI_TEST_HOME" XDG_CONFIG_HOME="$UI_TEST_HOME"
    fi
}

_ui_test_keep_hang() {
    local kept
    [ -n "${UI_TEST_HANG_SCRIPT:-}" ] || return 0
    kept="$(mktemp "$UI_TEST_CAPTURE_DIR/hang-XXXXXX")" || return 0
    bash "$UI_TEST_HANG_SCRIPT" >"$kept" 2>&1 </dev/null || true
}

_ui_test_keep_capture() {
    local kept waited=0
    kept="$(mktemp "$UI_TEST_CAPTURE_DIR/capture-XXXXXX")" || return 0
    cat "$1" >"$kept" 2>/dev/null || true
    if [ -n "${UI_TEST_STDERR_FILE:-}" ]; then cat "$UI_TEST_STDERR_FILE" >>"$kept" 2>/dev/null || true; fi
    if ui_test_timed_out || grep -aqE '"code" *: *"timeout"' "$kept"; then
        _ui_test_keep_hang
        return 0
    fi
    grep -aq 'still shutting down after' "$kept" || return 0
    if ! command -v tasklist >/dev/null 2>&1; then
        echo "[ui-test] the app had not exited when the CLI returned, and there is no tasklist to wait with" >>"$kept"
        return 0
    fi
    while ! _ui_test_smatchet_gone; do
        if [ "$waited" -ge "${UI_TEST_EXIT_SECS:-120}" ]; then
            echo "[ui-test] the app had not exited ${waited} s after the CLI returned" >>"$kept"
            _ui_test_keep_hang
            return 0
        fi
        sleep 1
        waited=$((waited + 1))
    done
    return 0
}

# shellcheck disable=SC2034 # UI_TEST_OUTPUT is this function's result, read by the sourcing driver
ui_test_capture() {
    local secs="$1" out_file
    local -a cmd
    shift
    UI_TEST_OUTPUT=""
    UI_TEST_RC=0
    out_file="$(mktemp 2>/dev/null || echo "${TMPDIR:-/tmp}/smatchet-ui-test-capture-$$")"
    cmd=("$@")
    if command -v timeout >/dev/null 2>&1; then
        cmd=(timeout -k 5 "$secs" "$@")
    else
        echo "[$(_ui_test_tag)] WARN: 'timeout' not found — running without a wall-clock guard." >&2
    fi
    # Combined capture needs ONE shared handle (2>&1): opening the file twice gives a
    # native Windows child two file pointers, and the streams overwrite each other.
    if [ -n "${UI_TEST_STDERR_FILE:-}" ]; then
        "${cmd[@]}" >"$out_file" 2>"$UI_TEST_STDERR_FILE" </dev/null || UI_TEST_RC=$?
    else
        "${cmd[@]}" >"$out_file" 2>&1 </dev/null || UI_TEST_RC=$?
    fi
    if [ "${cmd[0]}" = timeout ] && ui_test_timed_out; then
        echo "[$(_ui_test_tag)] WARN: hard timeout — '$*' ran past ${secs}s and was killed (exit $UI_TEST_RC)." >&2
    fi
    UI_TEST_OUTPUT="$(cat "$out_file" 2>/dev/null || true)"
    if [ -n "${UI_TEST_CAPTURE_DIR:-}" ]; then _ui_test_keep_capture "$out_file"; fi
    # An orphaned grandchild may still hold the file open (Windows refuses the
    # delete then); a leftover temp file is harmless, a failed driver is not.
    rm -f "$out_file" 2>/dev/null || true
    return 0
}

ui_test_capture_or_fail() {
    ui_test_capture "$@"
    ui_test_timed_out || return 0
    printf '%s\n' "$UI_TEST_OUTPUT" | tail -40
    # The caller's own replay of the stderr file is skipped by its `|| exit`; the [spawn] lines
    # there name the child's log.
    if [ -n "${UI_TEST_STDERR_FILE:-}" ]; then tail -n 50 "$UI_TEST_STDERR_FILE" >&2 || true; fi
    echo "FAIL: the run exceeded its ${1}s hard timeout (hung spawn?) and was killed." >&2
    echo "Passed: 0  Failed: 1"
    return 1
}

ui_test_probe() {
    local secs="$1" needle="$2" why=""
    shift 2
    ui_test_capture "$secs" "$@"
    if ui_test_timed_out; then
        why="no answer within ${secs}s"
    elif [ "$UI_TEST_RC" -ne 0 ]; then
        why="exit $UI_TEST_RC"
    elif ! grep -qE '"ok"[[:space:]]*:[[:space:]]*true' <<<"$UI_TEST_OUTPUT"; then
        why="no ok:true envelope"
    fi
    if [ -n "$why" ]; then
        echo "[$(_ui_test_tag)] probe failed ($why): $*" >&2
        tail -n 20 <<<"$UI_TEST_OUTPUT" >&2
        if [ -s "${UI_TEST_STDERR_FILE:-}" ]; then tail -n 20 "$UI_TEST_STDERR_FILE" >&2; fi
        return 2
    fi
    grep -qF -- "$needle" <<<"$UI_TEST_OUTPUT" || return 1
    return 0
}

_ui_test_smatchet_running() { grep -qi 'smatchet\.exe' <<<"$(tasklist //FI "IMAGENAME eq Smatchet.exe" //NH 2>/dev/null)"; }
# A tasklist that fails says nothing about the app, so it counts as still there.
_ui_test_smatchet_gone() {
    local tasks
    tasks="$(tasklist //FI "IMAGENAME eq Smatchet.exe" //NH 2>/dev/null)" || return 1
    ! grep -qi 'smatchet\.exe' <<<"$tasks"
}

ui_test_reap_lingering() {
    local grace="${1:-10}" waited=0
    command -v tasklist >/dev/null 2>&1 && command -v taskkill >/dev/null 2>&1 || return 0
    while _ui_test_smatchet_running && [ "$waited" -lt "$grace" ]; do
        sleep 1
        waited=$((waited + 1))
    done
    if _ui_test_smatchet_running; then
        taskkill //F //IM Smatchet.exe //T >/dev/null 2>&1 || true
        echo "::warning::$(_ui_test_tag): a Smatchet.exe was still running ${grace}s after the CLI returned (rc=${UI_TEST_RC:-?}); killed it with its tree."
    fi
    return 0
}

ui_test_timed_out() { [ "${UI_TEST_RC:-0}" -eq 124 ] || [ "${UI_TEST_RC:-0}" -eq 137 ]; }

ui_test_require_int() {
    local name="$1" value="${2-}" ok=1
    case "$value" in
        '' | *[!0-9]*) ok=0 ;;
        0?*) ok=0 ;;
    esac
    [ "${#value}" -le 9 ] || ok=0
    if [ "$ok" -eq 0 ]; then
        printf '%s: FAIL - %s is not a non-negative integer (got %q).\n' "$(_ui_test_tag)" "$name" "$value" >&2
        return 1
    fi
    return 0
}

ui_test_require_counts() {
    if ui_test_require_int passed "${1-}" && ui_test_require_int failed "${2-}"; then
        return 0
    fi
    echo "Passed: 0  Failed: 1"
    return 1
}
