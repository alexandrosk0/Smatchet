#!/usr/bin/env bats
# tests/bats/ui_test_driver_lib.bats
# ----------------------------------------------------------------------------
# Bats coverage for scripts/dev/lib/ui-test-driver.sh — the shared bucket-E
# driver preamble — and for the drivers that use it. The real exe is a Windows
# binary that cannot run here, so every case drives the helper (or a real
# driver) against a stub exe: one that dumps the environment it was handed, one
# that backgrounds a long `sleep` holding its stdout (the `--spawn` grandchild
# that outlives the CLI), or one that simply hangs.
#
# Covers: ui_test_isolate_home (throwaway SMATCHET_USER_DATA + update check off,
# seed — kept, not overwritten, in a pinned dir — platform-dir shadowing,
# SMATCHET_UI_TEST_HOME pin, trap cleanup that never changes the exit status);
# ui_test_require_fresh_exe (fresh / STALE exit 2 naming the newest offender
# across the exe-linked trees only — not Source/Mobile or Source/UnrealPlugins —
# with a drift pin on the exe-linked tests/support files /
# SMATCHET_ALLOW_STALE_EXE / CI skip / relative exe path); ui_test_reap_lingering
# (grace for a normal teardown, kill + warning after it, no-op off Windows); ui_test_capture
# (wedge-proof against an inherited pipe, timeout -> 124, TERM-ignoring child
# -> 137); ui_test_probe (found / absent / no answer, and the drivers on it); the timeout-as-FAILED-row contract in a
# migrated driver and scripts/dev/test-lua-error-log.sh; and an end-to-end run
# of every driver against a passing stub.
#
# selftest: asserts-failure — the stale, timeout and wedge cases assert the
# failure paths (exit 2 / FAILED row / bounded wall-clock), not just a pass.
#
# Requires: bash, coreutils `timeout`, bats; python for the driver-level cases.
# ----------------------------------------------------------------------------

# Empty until set: teardown deletes it, also when setup skips or fails.
FIX=""

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    export REPO_ROOT
    LIB="$REPO_ROOT/scripts/dev/lib/ui-test-driver.sh"
    export LIB
    FIX="$(mktemp -d)"
    export FIX
    ORPHANS="$FIX/orphans"
    export ORPHANS
    : > "$ORPHANS"
    unset SMATCHET_UI_TEST_HOME SMATCHET_ALLOW_STALE_EXE SMATCHET_USER_DATA SMATCHET_UPDATE_CHECK SMATCHET_DB_PATH
    command -v timeout >/dev/null 2>&1 || skip "coreutils timeout not on PATH"
}

teardown() {
    # Reap any `sleep` a wedge stub left behind holding its capture file.
    local pid
    if [ -f "${ORPHANS:-}" ]; then
        while read -r pid; do
            [ -n "$pid" ] && kill "$pid" 2>/dev/null
        done < "$ORPHANS"
    fi
    [ -n "${FIX:-}" ] && rm -rf "$FIX"
    return 0
}

_py() {
    local c
    for c in python3 python py; do
        if command -v "$c" >/dev/null 2>&1 && "$c" -c "" >/dev/null 2>&1; then echo "$c"; return 0; fi
    done
    return 1
}

# _mk_env_stub <path> — a fake exe that records the env vars the helper sets
# into $STUB_ENV_OUT.<pid> and prints a passing ui_test.run envelope. Like the
# app, it writes its session log where SMATCHET_DEBUG_LOG says: a driver that
# scans that log for leaked credentials (test-ui-jira-link-gesture.sh) fails
# closed without one, and wants a line of the gesture as proof the UI process
# wrote it.
_mk_env_stub() {
    cat > "$1" <<'EOF'
#!/usr/bin/env bash
env | grep -E '^(SMATCHET_USER_DATA|SMATCHET_UPDATE_CHECK|SMATCHET_UITEST_FAIL_HOLLOW_RUN|SMATCHET_DB_PATH|LOCALAPPDATA|APPDATA|XDG_CONFIG_HOME)=' \
    | sort > "${STUB_ENV_OUT:-/dev/null}.$$"
# STUB_LOG_MODE: clean (default) | nomarker (no line of the gesture) | none (no log at all);
# STUB_LOG_EXTRA: one more line for the log.
if [ -n "${SMATCHET_DEBUG_LOG:-}" ] && [ "${STUB_LOG_MODE:-clean}" != none ]; then
    printf '%s\n' 'Logger file sink: stub' > "$SMATCHET_DEBUG_LOG"
    if [ "${STUB_LOG_MODE:-clean}" != nomarker ]; then
        printf '%s\n' 'link gesture: stub run' >> "$SMATCHET_DEBUG_LOG"
    fi
    if [ -n "${STUB_LOG_EXTRA:-}" ]; then
        printf '%s\n' "$STUB_LOG_EXTRA" >> "$SMATCHET_DEBUG_LOG"
    fi
fi
printf '%s\n' '{"ok":true,"command":"ui_test.run","data":{"passed":3,"failed":0,"tested":3,"log":"ok"}}'
exit 0
EOF
    chmod +x "$1"
}

# _mk_wedge_stub <path> <secs> [json] — a fake exe that prints [json], then
# backgrounds `sleep <secs>` holding its stdout/stderr (the --spawn grandchild
# that outlives the CLI) and exits 0 at once. fd 3 (bats' TAP channel) is closed
# for the sleeper so it cannot hold bats itself open.
_mk_wedge_stub() {
    local json="${3:-{\"ok\":true,\"command\":\"ui_test.run\",\"data\":{\"passed\":1,\"failed\":0,\"log\":\"ok\"\}\}}"
    cat > "$1" <<EOF
#!/usr/bin/env bash
printf '%s\n' '$json'
sleep $2 3>&- &
echo "\$!" >> "$ORPHANS"
exit 0
EOF
    chmod +x "$1"
}

# _mk_hang_stub <path> — a fake exe that never returns on its own.
_mk_hang_stub() {
    printf '#!/usr/bin/env bash\nexec sleep 300\n' > "$1"
    chmod +x "$1"
}

# _run_bounded <secs> <outfile> <cmd...> — run <cmd> with output to a FILE (never a
# pipe a leaked grandchild could hold) under a hard cap; sets RC and ELAPSED.
_run_bounded() {
    local cap="$1" out="$2"
    shift 2
    local start=$SECONDS
    RC=0
    timeout "$cap" "$@" > "$out" 2>&1 < /dev/null 3>&- || RC=$?
    ELAPSED=$((SECONDS - start))
}

# ---------------------------------------------------------------------------
# ui_test_isolate_home
# ---------------------------------------------------------------------------

@test "isolate_home exports a throwaway SMATCHET_USER_DATA with the update check off, removed on exit" {
    _mk_env_stub "$FIX/stub"
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home
STUB_ENV_OUT="$FIX/env" "$FIX/stub" >/dev/null
echo "HOME_DIR=$UI_TEST_HOME"
[ -d "$UI_TEST_HOME" ] && echo "EXISTS_DURING_RUN"
[ -f "$UI_TEST_HOME/smatchet_config.json" ] && echo SEEDED || echo UNSEEDED
EOF
    run bash "$FIX/drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    local home
    home="$(sed -n 's/^HOME_DIR=//p' <<<"$output")"
    [ -n "$home" ]
    grep -q EXISTS_DURING_RUN <<<"$output"
    grep -q UNSEEDED <<<"$output"
    [ ! -e "$home" ]
    grep -qx "SMATCHET_USER_DATA=$home" "$FIX"/env.*
    grep -qx "SMATCHET_UPDATE_CHECK=0" "$FIX"/env.*
    ! grep -q "LOCALAPPDATA=$home" "$FIX"/env.* || return 1
}

@test "isolate_home points the SQLite cache into the throwaway dir, over a caller's SMATCHET_DB_PATH" {
    _mk_env_stub "$FIX/stub"
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home
STUB_ENV_OUT="$FIX/env" "$FIX/stub" >/dev/null
echo "HOME_DIR=$UI_TEST_HOME"
EOF
    SMATCHET_DB_PATH="$FIX/developer-real-cache.sqlite" run bash "$FIX/drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    local home
    home="$(sed -n 's/^HOME_DIR=//p' <<<"$output")"
    [ -n "$home" ]
    grep -qx "SMATCHET_DB_PATH=$home/Smatchet_LocalCache.sqlite" "$FIX"/env.*
}

@test "isolate_home asks the exe to fail a run whose every case skipped; a driver may switch it off after" {
    _mk_env_stub "$FIX/stub"
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home
STUB_ENV_OUT="$FIX/env.on" "$FIX/stub" >/dev/null
export SMATCHET_UITEST_FAIL_HOLLOW_RUN=0
STUB_ENV_OUT="$FIX/env.off" "$FIX/stub" >/dev/null
EOF
    run bash "$FIX/drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -qx "SMATCHET_UITEST_FAIL_HOLLOW_RUN=1" "$FIX"/env.on*
    grep -qx "SMATCHET_UITEST_FAIL_HOLLOW_RUN=0" "$FIX"/env.off*
}

@test "isolate_home --seed writes the configured-profile seed" {
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home --seed
cat "$UI_TEST_HOME/smatchet_config.json"
EOF
    run bash "$FIX/drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    [ "$output" = '{"read_only_mode": false, "whisper_setup_completed": true, "backend_has_been_reachable": true}' ]
}

@test "isolate_home --shadow-platform-dirs points LOCALAPPDATA / APPDATA / XDG_CONFIG_HOME at the dir" {
    _mk_env_stub "$FIX/stub"
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home --shadow-platform-dirs
STUB_ENV_OUT="$FIX/env" "$FIX/stub" >/dev/null
echo "HOME_DIR=$UI_TEST_HOME"
EOF
    run bash "$FIX/drv.sh"
    [ "$status" -eq 0 ]
    local home
    home="$(sed -n 's/^HOME_DIR=//p' <<<"$output")"
    grep -qx "LOCALAPPDATA=$home" "$FIX"/env.*
    grep -qx "APPDATA=$home" "$FIX"/env.*
    grep -qx "XDG_CONFIG_HOME=$home" "$FIX"/env.*
    grep -qx "SMATCHET_USER_DATA=$home" "$FIX"/env.*
}

@test "SMATCHET_UI_TEST_HOME pins the dir: created, used, and kept on exit" {
    _mk_env_stub "$FIX/stub"
    local pin="$FIX/pinned/profile"
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home --seed
STUB_ENV_OUT="$FIX/env" "$FIX/stub" >/dev/null
EOF
    SMATCHET_UI_TEST_HOME="$pin" run bash "$FIX/drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -q "pinned to $pin (kept on exit)" <<<"$output"
    [ -f "$pin/smatchet_config.json" ]
    grep -qx "SMATCHET_USER_DATA=$pin" "$FIX"/env.*
}

@test "a relative pinned dir is exported absolute, so a driver may change folder" {
    _mk_env_stub "$FIX/stub"
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
cd "$FIX"
ui_test_isolate_home --seed
STUB_ENV_OUT="$FIX/env" "$FIX/stub" >/dev/null
EOF
    SMATCHET_UI_TEST_HOME=relative-pin run bash "$FIX/drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    [ -f "$FIX/relative-pin/smatchet_config.json" ]
    grep -qx "SMATCHET_USER_DATA=$FIX/relative-pin" "$FIX"/env.*
}

@test "pinned --seed keeps an existing config instead of overwriting it" {
    local pin="$FIX/pinned"
    mkdir -p "$pin"
    printf '%s\n' '{"read_only_mode": true, "kept": "yes"}' > "$pin/smatchet_config.json"
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home --seed
EOF
    SMATCHET_UI_TEST_HOME="$pin" run bash "$FIX/drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    [ "$(cat "$pin/smatchet_config.json")" = '{"read_only_mode": true, "kept": "yes"}' ]
    grep -q "kept the existing $pin/smatchet_config.json" <<<"$output"
}

@test "ui_test_isolate_home gives --spawn a port of its own, whatever the caller exported" {
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home
bash -c 'echo "port=$SMATCHET_MCP_PORT"'
EOF
    SMATCHET_MCP_PORT=39999 SMATCHET_TEST_PORT=45123 run bash "$FIX/drv.sh"
    grep -qx 'port=45123' <<<"$output"
    local port unset_or_zero # 39999 is outside the random range, so a kept caller port fails here
    for unset_or_zero in "" 0; do
        SMATCHET_MCP_PORT=39999 SMATCHET_TEST_PORT="$unset_or_zero" run bash "$FIX/drv.sh"
        echo "$output"
        port="$(sed -n 's/^port=//p' <<<"$output")"
        [ "$port" -ge 40000 ]
        [ "$port" -lt 60000 ]
    done
}

# _mk_failing_rm — an `rm` shim that always fails, standing in for Windows
# refusing the delete while the --spawn grandchild holds files open in the dir.
_mk_failing_rm() {
    mkdir -p "$FIX/shim" "$FIX/tmp"
    printf '#!/usr/bin/env bash\necho "rm: cannot remove: Device or resource busy" >&2\nexit 1\n' \
        > "$FIX/shim/rm"
    chmod +x "$FIX/shim/rm"
}

@test "a failing cleanup rm under set -e keeps a passing driver at exit 0" {
    _mk_failing_rm
    cat > "$FIX/drv.sh" <<'EOF'
set -e
. "$LIB"
ui_test_isolate_home
echo "RAN_TO_END"
exit 0
EOF
    TMPDIR="$FIX/tmp" PATH="$FIX/shim:$PATH" run bash "$FIX/drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -q RAN_TO_END <<<"$output"
}

@test "a failing cleanup rm under set -e keeps a failing driver's own exit status" {
    _mk_failing_rm
    cat > "$FIX/drv.sh" <<'EOF'
set -e
. "$LIB"
ui_test_isolate_home
exit 3
EOF
    TMPDIR="$FIX/tmp" PATH="$FIX/shim:$PATH" run bash "$FIX/drv.sh"
    echo "$output"
    [ "$status" -eq 3 ]
}

@test "the throwaway dir is removed even when the driver fails" {
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home
echo "$UI_TEST_HOME" > "$FIX/home"
exit 1
EOF
    run bash "$FIX/drv.sh"
    [ "$status" -eq 1 ]
    [ -s "$FIX/home" ]
    [ ! -e "$(cat "$FIX/home")" ]
}

@test "isolate_home refuses an unknown option" {
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_isolate_home --sed
EOF
    run bash "$FIX/drv.sh"
    [ "$status" -eq 2 ]
    grep -q "unknown option: --sed" <<<"$output"
}

# ---------------------------------------------------------------------------
# ui_test_require_fresh_exe — against a throwaway repo layout, since
# is-exe-fresh.sh resolves Source/ + tests/ui/ from its own repo root.
# ---------------------------------------------------------------------------

_mk_fake_repo() {
    R="$FIX/repo"
    mkdir -p "$R/scripts/dev/lib" "$R/Source/Core" "$R/tests/ui" "$R/build/ninja-ui-test-msvc"
    cp "$REPO_ROOT/scripts/dev/is-exe-fresh.sh" "$R/scripts/dev/"
    cp "$LIB" "$R/scripts/dev/lib/"
    : > "$R/Source/Core/a.cpp"
    : > "$R/tests/ui/b.test.cpp"
    touch -t 200101010000 "$R/Source/Core/a.cpp" "$R/tests/ui/b.test.cpp"
    EXE_PATH="$R/build/ninja-ui-test-msvc/Smatchet.exe"
    : > "$EXE_PATH"
    touch -t 200201010000 "$EXE_PATH"
    cat > "$FIX/stale-drv.sh" <<'EOF'
. "$R/scripts/dev/lib/ui-test-driver.sh"
ui_test_require_fresh_exe "$EXE" || exit 2
echo "GUARD_PASSED"
EOF
    export R
}

@test "a fresh exe passes the staleness guard" {
    _mk_fake_repo
    CI="" EXE="$EXE_PATH" run bash "$FIX/stale-drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -q GUARD_PASSED <<<"$output"
    [[ "$output" != *STALE* ]]
}

@test "a source newer than the exe fails exit 2, naming the newest offender across Source/ + tests/ui/" {
    _mk_fake_repo
    touch -t 200301010000 "$R/Source/Core/a.cpp"
    touch -t 200501010000 "$R/tests/ui/b.test.cpp"
    CI="" EXE="$EXE_PATH" run bash "$FIX/stale-drv.sh"
    echo "$output"
    [ "$status" -eq 2 ]
    grep -q "STALE" <<<"$output"
    grep -q "Newest offending source: tests/ui/b.test.cpp" <<<"$output"
    grep -q "SMATCHET_ALLOW_STALE_EXE=1" <<<"$output"
    [[ "$output" != *GUARD_PASSED* ]]
}

@test "SMATCHET_ALLOW_STALE_EXE=1 downgrades a stale exe to a warning" {
    _mk_fake_repo
    touch -t 200301010000 "$R/Source/Core/a.cpp"
    CI="" SMATCHET_ALLOW_STALE_EXE=1 EXE="$EXE_PATH" run bash "$FIX/stale-drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -q "STALE" <<<"$output"
    grep -q "WARN: running the STALE exe anyway" <<<"$output"
    grep -q GUARD_PASSED <<<"$output"
}

@test "the staleness guard is skipped when CI is set" {
    _mk_fake_repo
    touch -t 200301010000 "$R/Source/Core/a.cpp"
    CI=true EXE="$EXE_PATH" run bash "$FIX/stale-drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -q "staleness check skipped (CI=true" <<<"$output"
    grep -q GUARD_PASSED <<<"$output"
}

@test "an edit under Source/Mobile or Source/UnrealPlugins (not linked into the exe) is not stale" {
    _mk_fake_repo
    mkdir -p "$R/Source/Mobile" "$R/Source/UnrealPlugins/P"
    : > "$R/Source/Mobile/m.cpp"
    : > "$R/Source/UnrealPlugins/P/u.h"
    touch -t 200501010000 "$R/Source/Mobile/m.cpp" "$R/Source/UnrealPlugins/P/u.h"
    CI="" EXE="$EXE_PATH" run bash "$FIX/stale-drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -q GUARD_PASSED <<<"$output"
    [[ "$output" != *STALE* ]]
}

@test "a newer exe-linked tests/support file is stale; a doctest-only one is not" {
    _mk_fake_repo
    mkdir -p "$R/tests/support" "$R/Source/Plugins/Mcp"
    : > "$R/tests/support/DoctestOnlyHelper.h"
    touch -t 200501010000 "$R/tests/support/DoctestOnlyHelper.h"
    CI="" EXE="$EXE_PATH" run bash "$FIX/stale-drv.sh"
    echo "$output"
    [ "$status" -eq 0 ]
    : > "$R/tests/support/JiraFakeTrackerFixture.cpp"
    touch -t 200401010000 "$R/tests/support/JiraFakeTrackerFixture.cpp"
    CI="" EXE="$EXE_PATH" run bash "$FIX/stale-drv.sh"
    echo "$output"
    [ "$status" -eq 2 ]
    grep -q "Newest offending source: tests/support/JiraFakeTrackerFixture.cpp" <<<"$output"
    : > "$R/Source/Plugins/Mcp/p.cpp"
    touch -t 200601010000 "$R/Source/Plugins/Mcp/p.cpp"
    CI="" EXE="$EXE_PATH" run bash "$FIX/stale-drv.sh"
    [ "$status" -eq 2 ]
    grep -q "Newest offending source: Source/Plugins/Mcp/p.cpp" <<<"$output"
}

# Drift pin: every tests/support file the exe compiles — a TU tests/ui/CMakeLists.txt
# adds, or a header (transitively) included from Source/{Core,Plugins,Standalone} or
# tests/ui, by name or by a relative path ("../support/X.h") — must be in the staleness
# guard's list, or an edit to it leaves a stale exe "fresh".
@test "the staleness guard lists every tests/support file compiled into the exe" {
    # shellcheck source=/dev/null
    . "$LIB"
    local queue=() seen=" " f h i=0 missing=""
    while read -r f; do queue+=("$f"); done < <(
        grep -oE 'tests/support/[A-Za-z0-9_]+\.cpp' "$REPO_ROOT/tests/ui/CMakeLists.txt" | sort -u)
    while read -r h; do
        [ -f "$REPO_ROOT/tests/support/$h" ] && queue+=("tests/support/$h")
    done < <(grep -rhoE '^[[:space:]]*#include "[A-Za-z0-9_./]+\.h"' "$REPO_ROOT/Source/Core" "$REPO_ROOT/Source/Plugins" \
        "$REPO_ROOT/Source/Standalone" "$REPO_ROOT/tests/ui" | sed -E 's|^.*["/]([^"/]+)"$|\1|' | sort -u)
    [ "${#queue[@]}" -gt 0 ]
    while [ "$i" -lt "${#queue[@]}" ]; do
        f="${queue[$i]}"
        i=$((i + 1))
        [[ "$seen" == *" $f "* ]] && continue
        seen="$seen$f "
        while read -r h; do
            [ -f "$REPO_ROOT/tests/support/$h" ] && queue+=("tests/support/$h")
        done < <(grep -oE '^[[:space:]]*#include "[A-Za-z0-9_./]+\.h"' "$REPO_ROOT/$f" | sed -E 's|^.*["/]([^"/]+)"$|\1|')
    done
    for f in $seen; do
        [[ " ${_UI_TEST_EXE_SOURCES[*]} " == *" $f "* ]] || missing="$missing $f"
    done
    echo "exe-linked tests/support files:$seen"
    echo "missing from _UI_TEST_EXE_SOURCES:$missing"
    [ -z "$missing" ]
}

@test "a relative exe path resolves from the driver's cwd, not the repo root" {
    _mk_fake_repo
    touch -t 200301010000 "$R/Source/Core/a.cpp"
    cd "$R/build"
    CI="" EXE="ninja-ui-test-msvc/Smatchet.exe" run bash "$FIX/stale-drv.sh"
    echo "$output"
    [ "$status" -eq 2 ]
    grep -q "Newest offending source: Source/Core/a.cpp" <<<"$output"
}

# ---------------------------------------------------------------------------
# ui_test_capture
# ---------------------------------------------------------------------------

@test "capture records stdout + stderr and the exit status, with stdin at EOF" {
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_capture 30 bash -c 'echo to-out; echo to-err >&2; if read -r x; then echo "read:$x"; fi; exit 3'
echo "RC=$UI_TEST_RC"
printf '%s\n' "$UI_TEST_OUTPUT"
ui_test_timed_out && echo TIMED_OUT || echo NOT_TIMED_OUT
EOF
    printf 'leaked-stdin\n' > "$FIX/stdin"
    bash "$FIX/drv.sh" < "$FIX/stdin" > "$FIX/out" 2>&1
    cat "$FIX/out"
    grep -qx "RC=3" "$FIX/out"
    grep -qx "to-out" "$FIX/out"
    grep -qx "to-err" "$FIX/out"
    ! grep -q "read:" "$FIX/out" || return 1
    grep -qx NOT_TIMED_OUT "$FIX/out"
}

@test "control: a grandchild holding stdout wedges a plain \$(...) capture until it exits" {
    _mk_wedge_stub "$FIX/wedge" 4
    local start=$SECONDS out
    out="$("$FIX/wedge")"
    [ $((SECONDS - start)) -ge 3 ]
    grep -q '"passed":1' <<<"$out"
}

@test "capture returns at once when a --spawn-style grandchild outlives the command" {
    _mk_wedge_stub "$FIX/wedge" 300
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_capture 60 "$FIX/wedge"
echo "RC=$UI_TEST_RC"
printf '%s\n' "$UI_TEST_OUTPUT"
EOF
    _run_bounded 30 "$FIX/out" bash "$FIX/drv.sh"
    cat "$FIX/out"
    [ "$RC" -eq 0 ]
    [ "$ELAPSED" -lt 15 ]
    grep -qx "RC=0" "$FIX/out"
    grep -q '"passed":1' "$FIX/out"
}

@test "a hung command times out (exit 124) and ui_test_timed_out reports it" {
    _mk_hang_stub "$FIX/hang"
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_capture 1 "$FIX/hang"
echo "RC=$UI_TEST_RC"
ui_test_timed_out && echo TIMED_OUT
EOF
    _run_bounded 30 "$FIX/out" bash "$FIX/drv.sh"
    cat "$FIX/out"
    [ "$ELAPSED" -lt 15 ]
    grep -qx "RC=124" "$FIX/out"
    grep -qx TIMED_OUT "$FIX/out"
}

@test "a command ignoring TERM is KILLed after the grace period (exit 137) and still counts as timed out" {
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_capture 1 bash -c 'trap "" TERM; sleep 300'
echo "RC=$UI_TEST_RC"
ui_test_timed_out && echo TIMED_OUT
EOF
    _run_bounded 30 "$FIX/out" bash "$FIX/drv.sh"
    cat "$FIX/out"
    [ "$ELAPSED" -lt 20 ]
    grep -qx "RC=137" "$FIX/out"
    grep -qx TIMED_OUT "$FIX/out"
}

# A native Windows exe started from MSYS bash drops the append mode of an inherited handle, so two
# separate opens of one file give stdout and stderr their own offsets and each overwrites the other.
# The stub clears O_APPEND to do the same here.
@test "merged stdout and stderr share one handle, so neither overwrites the other without append mode" {
    PYTHON="$(_py)" || skip "no working python"
    "$PYTHON" -c 'import fcntl' 2>/dev/null || skip "no fcntl"
    cat > "$FIX/noappend.py" <<'EOF'
import fcntl, os
for fd in (1, 2):
    fcntl.fcntl(fd, fcntl.F_SETFL, fcntl.fcntl(fd, fcntl.F_GETFL) & ~os.O_APPEND)
os.write(2, b"[spawn] launching\n")
os.write(1, b'{"captureRequested":true,"ok":true}\n')
os.write(2, b"[spawn] sending app.quit ...\n")
EOF
    export PYTHON
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
ui_test_capture 30 "$PYTHON" "$FIX/noappend.py"
printf '%s\n' "$UI_TEST_OUTPUT"
EOF
    _run_bounded 30 "$FIX/out" bash "$FIX/drv.sh"
    cat "$FIX/out"
    [ "$(cat "$FIX/out")" = $'[spawn] launching\n{"captureRequested":true,"ok":true}\n[spawn] sending app.quit ...' ]
}

@test "capture_or_fail prints the separate stderr of a killed run" {
    cat > "$FIX/drv.sh" <<'EOF'
. "$LIB"
UI_TEST_STDERR_FILE="$FIX/err" ui_test_capture_or_fail 1 \
    bash -c 'echo to-out; echo "[spawn] child log at X" >&2; exec sleep 300' || exit 7
echo UNREACHED
EOF
    _run_bounded 30 "$FIX/out" bash "$FIX/drv.sh"
    cat "$FIX/out"
    [ "$RC" -eq 7 ]
    grep -qx 'to-out' "$FIX/out"
    grep -qxF '[spawn] child log at X' "$FIX/out"
    grep -qx 'Passed: 0  Failed: 1' "$FIX/out"
}

@test "every script using capture_or_fail reports a hung run as FAILED at its bound, on the first attempt" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    _mk_hang_stub "$FIX/hang"
    cd "$REPO_ROOT"
    local d name n=0 bad=0 pids=()
    for d in scripts/dev/test-*.sh; do
        grep -q '^[^#]*ui_test_capture_or_fail ' "$d" || continue
        n=$((n + 1))
        name="$(basename "$d")"
        (
            rc=0
            CI="" SMATCHET_DEBUG_LOG="" UI_TEST_TIMEOUT=1 SMATCHET_EXE="$FIX/hang" SMATCHET_TEST_PORT=0 \
                timeout 40 bash "$d" > "$FIX/hung.$name" 2>&1 < /dev/null 3>&- || rc=$?
            echo "$rc" > "$FIX/rc.$name"
        ) 3>&- &
        pids+=("$!")
        # Eight at a time.
        if [ "${#pids[@]}" -eq 8 ]; then wait "${pids[@]}"; pids=(); fi
    done
    [ "${#pids[@]}" -eq 0 ] || wait "${pids[@]}"
    for d in "$FIX"/rc.*; do
        name="${d##*/rc.}"
        case "$(cat "$d")" in
            1 | 2) ;;
            *) echo "FAIL: $name exited $(cat "$d") on a hung run"; bad=1 ;;
        esac
        [ "$(grep -c 'WARN: hard timeout' "$FIX/hung.$name")" -eq 1 ] || { echo "FAIL: $name: expected one timed-out run"; bad=1; }
        grep -qx 'Passed: 0  Failed: 1' "$FIX/hung.$name" || { echo "FAIL: $name printed no failed row"; bad=1; }
    done
    echo "ran $n script(s)"
    [ "$n" -ge 30 ]
    [ "$bad" -eq 0 ]
}

# _mk_win_stubs <polls-alive> — stub tasklist (lists Smatchet.exe for the first <polls-alive>
# calls, or on every call when negative) and taskkill (logs its argv) in $FIX/bin.
_mk_win_stubs() {
    mkdir -p "$FIX/bin"
    cat > "$FIX/bin/tasklist" <<STUB
#!/usr/bin/env bash
n=\$(( \$(cat "$FIX/polls" 2>/dev/null || echo 0) + 1 )); echo "\$n" > "$FIX/polls"
if [ $1 -lt 0 ] || [ "\$n" -le $1 ]; then echo "Smatchet.exe  4242 Console  1  90,000 K"; else echo "INFO: No tasks are running"; fi
STUB
    printf '#!/usr/bin/env bash\necho "taskkill $*" >> "%s/taskkill.log"\n' "$FIX" > "$FIX/bin/taskkill"
    chmod +x "$FIX/bin/tasklist" "$FIX/bin/taskkill"
}

@test "reap_lingering waits out a child's normal teardown without killing or warning" {
    _mk_win_stubs 2
    run env PATH="$FIX/bin:$PATH" bash -c '. "$1"; ui_test_reap_lingering 10' _ "$LIB"
    echo "$output"
    [ "$status" -eq 0 ]
    [ ! -e "$FIX/taskkill.log" ]
    ! grep -q '::warning::' <<<"$output" || return 1
}

@test "reap_lingering kills a child still alive after the grace period, with a warning" {
    _mk_win_stubs -1
    run env PATH="$FIX/bin:$PATH" UI_TEST_TAG=launch-smoke bash -c '. "$1"; UI_TEST_RC=0; ui_test_reap_lingering 1' _ "$LIB"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -qx 'taskkill //F //IM Smatchet.exe //T' "$FIX/taskkill.log"
    grep -q '^::warning::launch-smoke: a Smatchet.exe was still running 1s after the CLI returned (rc=0)' <<<"$output"
}

@test "reap_lingering is a no-op where tasklist / taskkill do not exist" {
    mkdir -p "$FIX/nobin"
    ln -s "$(command -v bash)" "$FIX/nobin/bash"
    ln -s "$(command -v grep)" "$FIX/nobin/grep"
    run env PATH="$FIX/nobin" "$FIX/nobin/bash" -c '. "$1"; ui_test_reap_lingering 5; echo rc=$?' _ "$LIB"
    echo "$output"
    [ "$status" -eq 0 ]
    grep -qx 'rc=0' <<<"$output"
}

@test "no driver ends the app by image name: a developer may have one open" {
    # relaunch-smatchet.sh is left out: ending the running app is what it is for. The library's
    # ui_test_reap_lingering is for a CI runner, so no script under scripts/dev may call it.
    run grep -rnE --include='*.sh' --exclude=relaunch-smatchet.sh --exclude-dir=lib \
        '^[^#]*(taskkill.*/IM|Stop-Process +-Name|pkill|killall|ui_test_reap_lingering)' "$REPO_ROOT/scripts/dev"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
}

# ---------------------------------------------------------------------------
# Drivers on the helper
# ---------------------------------------------------------------------------

@test "a timeout-wrapped driver survives a --spawn grandchild that outlives the CLI" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    _mk_wedge_stub "$FIX/wedge" 300
    cd "$REPO_ROOT"
    SMATCHET_EXE="$FIX/wedge" SMATCHET_TEST_PORT=0 \
        _run_bounded 30 "$FIX/out" bash scripts/dev/test-ui-ai-assistant-model-change.sh
    cat "$FIX/out"
    [ "$RC" -eq 0 ]
    [ "$ELAPSED" -lt 15 ]
    grep -q "Passed: 1  Failed: 0" "$FIX/out"
}

@test "a timeout-wrapped driver reports a hung run as a FAILED row" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    _mk_hang_stub "$FIX/hang"
    cd "$REPO_ROOT"
    SMATCHET_EXE="$FIX/hang" SMATCHET_TEST_PORT=0 UI_TEST_TIMEOUT=1 \
        _run_bounded 30 "$FIX/out" bash scripts/dev/test-ui-callstack-tooltip-hover.sh
    cat "$FIX/out"
    [ "$RC" -eq 1 ]
    [ "$ELAPSED" -lt 15 ]
    grep -q "exceeded 1s hard timeout" "$FIX/out"
    grep -q "Passed: 0  Failed: 1" "$FIX/out"
}

@test "test-lua-error-log.sh records each hung snippet run as a FAILED row instead of wedging" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    _mk_hang_stub "$FIX/hang"
    cd "$REPO_ROOT"
    SMATCHET_EXE="$FIX/hang" SMATCHET_TEST_PORT=0 SMATCHET_RUN_TIMEOUT_SECS=1 \
        _run_bounded 40 "$FIX/out" bash scripts/dev/test-lua-error-log.sh
    cat "$FIX/out"
    [ "$RC" -eq 1 ]
    [ "$ELAPSED" -lt 30 ]
    [ "$(grep -c "timed out after 1s" "$FIX/out")" -eq 4 ]
    grep -q "Passed: 0  Failed: 4" "$FIX/out"
}

@test "test-lua-error-log.sh returns promptly when the --spawn child outlives the CLI" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    _mk_wedge_stub "$FIX/wedge" 300 \
        '{"command":"debug.lua_log_test","ok":true,"data":{"ok_snippet":true,"log_lines":["hello-from-test"],"window_requested":false,"err_lines":[]}}'
    cd "$REPO_ROOT"
    SMATCHET_EXE="$FIX/wedge" SMATCHET_TEST_PORT=0 \
        _run_bounded 40 "$FIX/out" bash scripts/dev/test-lua-error-log.sh
    cat "$FIX/out"
    [ "$ELAPSED" -lt 20 ]
    # Test 1's four assertions match the stub's envelope; the rest legitimately fail.
    grep -qE "Passed: 4  Failed: [1-9]" "$FIX/out"
}

@test "every bucket-E case spells a skip the way the runner counts it" {
    # UiTestSkipped (UiTestOutcomeFormat.cpp) reads "SKIP: "; any other case counts as a test that ran.
    cd "$REPO_ROOT"
    local found
    found="$(grep -rniE 'Log(Info|Warning|Debug|Error)\([^)]*"skip(ped)?:' tests/ui --include='*.cpp' --include='*.h' | grep -v '"SKIP: ' || true)"
    [ -z "$found" ] || { echo "write these as \"SKIP: <reason>\":"; echo "$found"; return 1; }
    [ "$(grep -rlF '"SKIP: ' tests/ui | wc -l)" -ge 20 ]
}

@test "test-lua-error-log.sh turns Lua over MCP on in a throwaway profile only" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    cat > "$FIX/stub" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' "$SMATCHET_USER_DATA" >> "$STUB_OUT.home"
cat "$SMATCHET_USER_DATA/smatchet_config.json" >> "$STUB_OUT.config"
printf '%s\n' '{"ok":true,"data":{}}'
EOF
    chmod +x "$FIX/stub"
    cd "$REPO_ROOT"
    mkdir "$FIX/own"
    SMATCHET_USER_DATA="$FIX/own" STUB_OUT="$FIX/seen" SMATCHET_EXE="$FIX/stub" SMATCHET_TEST_PORT=0 \
        bash scripts/dev/test-lua-error-log.sh > "$FIX/out" 2>&1 || true # the stub's empty data fails the assertions
    cat "$FIX/out"
    grep -q '"mcp_allow_lua_execution": true' "$FIX/seen.config"
    run grep -qxF "$FIX/own" "$FIX/seen.home"
    [ "$status" -eq 1 ]
    [ -z "$(ls -A "$FIX/own")" ]
    [ ! -e "$(head -1 "$FIX/seen.home")" ]
}

@test "every driver fails when the app crashed after its result" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    # What the CLI does then: `child-died` on stderr, nothing on stdout, exit 4.
    cat > "$FIX/crash" <<'EOF'
#!/usr/bin/env bash
printf '%s\n' '{"command":"ui_test.run","error":{"childExitCode":139,"code":"child-died","hint":"see the log","logTail":"[ui_test] Tests Result: OK (3/3 passed)","message":"crashed"},"ok":false}' >&2
exit 4
EOF
    chmod +x "$FIX/crash"
    cd "$REPO_ROOT"
    local d name n=0 bad=0
    for d in scripts/dev/test-ui-*.sh scripts/dev/test-ai-prefs-validator.sh; do
        case "$d" in *-bats.sh) continue ;; esac
        grep -q 'EXE' "$d" || grep -q 'exec bash' "$d" || continue
        name="$(basename "$d")"
        n=$((n + 1))
        if CI="" SMATCHET_DEBUG_LOG="" UI_TEST_INI_WAIT_SECS=1 SMATCHET_EXE="$FIX/crash" SMATCHET_TEST_PORT=0 \
            bash "$d" > "$FIX/out.$name" 2>&1 < /dev/null; then
            echo "FAIL: $name passed although the app crashed"; tail -5 "$FIX/out.$name"; bad=1
        fi
    done
    echo "checked $n driver(s)"
    [ "$n" -ge 40 ]
    [ "$bad" -eq 0 ]
}

@test "every bucket-E driver runs green against a passing stub and leaves no throwaway profile behind" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    _mk_env_stub "$FIX/stub"
    cd "$REPO_ROOT"
    local d name n=0 bad=0 home
    for d in scripts/dev/test-ui-*.sh; do
        case "$d" in *-bats.sh) continue ;; esac
        # Needs an exe that writes imgui.ini at exit: its own cases below.
        [ "$(basename "$d")" != test-ui-window-relaunch.sh ] || continue
        grep -q 'lib/ui-test-driver.sh\|ui-test-home: opt-out' "$d" || continue
        name="$(basename "$d")"
        rm -f "$FIX"/env.*
        n=$((n + 1))
        # SMATCHET_DEBUG_LOG is emptied: the stub writes its log there, and a developer's exported log file
        # must not be the target (a driver that needs one sets its own).
        if ! CI="" SMATCHET_DEBUG_LOG="" STUB_ENV_OUT="$FIX/env" SMATCHET_EXE="$FIX/stub" SMATCHET_TEST_PORT=0 \
            bash "$d" > "$FIX/out.$name" 2>&1 < /dev/null; then
            echo "FAIL: $name exited non-zero against a passing stub"; tail -5 "$FIX/out.$name"; bad=1; continue
        fi
        # The drivers that keep the real profile owe this one too.
        grep -qx "SMATCHET_UITEST_FAIL_HOLLOW_RUN=1" "$FIX"/env.* || { echo "FAIL: $name lets an all-skipped run pass"; bad=1; }
        if grep -qE '^[[:space:]]*ui_test_isolate_home' "$d" || grep -q 'exec bash' "$d"; then
            home="$(sed -n 's/^SMATCHET_USER_DATA=//p' "$FIX"/env.* 2>/dev/null | head -n 1)"
            [ -n "$home" ] || { echo "FAIL: $name ran the exe without SMATCHET_USER_DATA"; bad=1; continue; }
            grep -qx "SMATCHET_UPDATE_CHECK=0" "$FIX"/env.* || { echo "FAIL: $name left the update check on"; bad=1; }
            [ ! -e "$home" ] || { echo "FAIL: $name left $home behind"; bad=1; }
        fi
    done
    echo "ran $n driver(s)"
    [ "$n" -ge 10 ]
    [ "$bad" -eq 0 ]
}

# _relaunch <saved DockId> [<passed> <failed> of the stepless launch, default 0 2] — runs the relaunch driver against a
# stub that passes one case in each stepped launch and, on the quit launch, saves Log with that dock id (CRLF, as
# Windows writes it) beside another window docked in the central node. Output lands in $FIX/out.rl; the launches' steps and filters in $FIX/rl.
_relaunch() {
    cat > "$FIX/rlstub" <<'EOF'
#!/usr/bin/env bash
name=""
for a in "$@"; do case "$a" in --name=*) name="${a#--name=}" ;; esac; done
echo "$SMATCHET_UITEST_RELAUNCH_STEP $name $SMATCHET_USER_DATA" >> "$FIX/rl"
if [ "$SMATCHET_UITEST_RELAUNCH_STEP" = quit ]; then
    printf '[Window][Log]\r\nPos=0,0\r\nDockId=%s,1\r\n\r\n[Window][Other]\r\nDockId=0x00000002,0\r\n\r\n' "$STUB_DOCK_ID" > "$SMATCHET_USER_DATA/imgui.ini"
fi
counts='"passed":1,"failed":0'
[ "$SMATCHET_UITEST_RELAUNCH_STEP" != none ] || counts="\"passed\":$STUB_NONE_PASSED,\"failed\":$STUB_NONE_FAILED"
printf '%s\n' "{\"ok\":true,\"command\":\"ui_test.run\",\"data\":{$counts}}"
EOF
    chmod +x "$FIX/rlstub"
    rm -f "$FIX/rl"
    local rc=0
    CI="" STUB_DOCK_ID="$1" STUB_NONE_PASSED="${2:-0}" STUB_NONE_FAILED="${3:-2}" UI_TEST_INI_WAIT_SECS=1 SMATCHET_EXE="$FIX/rlstub" SMATCHET_TEST_PORT=0 \
        bash scripts/dev/test-ui-window-relaunch.sh > "$FIX/out.rl" 2>&1 < /dev/null || rc=$?
    return "$rc"
}

@test "the relaunch driver boots on one profile, and fails on another saved dock node or on a hollow run that passed" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    cd "$REPO_ROOT"
    local rc=0
    _relaunch 0x00000002 || rc=$?
    [ "$rc" -eq 0 ] || { cat "$FIX/out.rl"; false; }
    [ "$(cut -d' ' -f1,2 "$FIX/rl" | paste -sd,)" = "quit RelaunchQuit,relaunch RelaunchBoot,none Relaunch" ]
    [ "$(cut -d' ' -f3 "$FIX/rl" | sort -u | wc -l)" -eq 1 ]

    rc=0; _relaunch 0x00000009 || rc=$?
    [ "$rc" -eq 1 ] || { cat "$FIX/out.rl"; false; }
    grep -q "did not save Log's own dock node" "$FIX/out.rl"
    [ "$(wc -l < "$FIX/rl")" -eq 1 ]

    rc=0; _relaunch 0x00000002 2 0 || rc=$?
    [ "$rc" -eq 1 ] || { cat "$FIX/out.rl"; false; }
    grep -q "launch 'none': passed=2 failed=0" "$FIX/out.rl"
}

# _lg_scan <log-mode> <extra-log-line> — runs the link-gesture driver against the stub; its output lands in
# $FIX/out.lg and its exit status is returned.
_lg_scan() {
    local rc=0
    CI="" SMATCHET_DEBUG_LOG="" STUB_LOG_MODE="$1" STUB_LOG_EXTRA="$2" STUB_ENV_OUT="$FIX/env" \
        SMATCHET_EXE="$FIX/stub" SMATCHET_TEST_PORT=0 \
        bash scripts/dev/test-ui-jira-link-gesture.sh > "$FIX/out.lg" 2>&1 < /dev/null || rc=$?
    return "$rc"
}

@test "the link-gesture driver's credential scan fails closed: no log, no gesture line, a sentinel in the clear or as base64" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    _mk_env_stub "$FIX/stub"
    cd "$REPO_ROOT"
    local rc b64
    b64="$("$PYTHON" -c 'import base64; print(base64.b64encode(b"link-gesture-sentinel@example.invalid:SENTINEL-TOKEN-7f3a").decode())')"
    [ -n "$b64" ]

    rc=0; _lg_scan clean "" || rc=$?
    [ "$rc" -eq 0 ] || { cat "$FIX/out.lg"; false; }

    rc=0; _lg_scan none "" || rc=$?
    [ "$rc" -eq 1 ] || { cat "$FIX/out.lg"; false; }
    grep -q "session log missing or empty" "$FIX/out.lg"

    rc=0; _lg_scan nomarker "" || rc=$?
    [ "$rc" -eq 1 ] || { cat "$FIX/out.lg"; false; }
    grep -q "holds no line of the gesture" "$FIX/out.lg"

    rc=0; _lg_scan clean "request for link-gesture-sentinel@example.invalid" || rc=$?
    [ "$rc" -eq 1 ] || { cat "$FIX/out.lg"; false; }
    grep -q "a sentinel credential was written to the session log" "$FIX/out.lg"

    rc=0; _lg_scan clean "token=SENTINEL-TOKEN-7f3a" || rc=$?
    [ "$rc" -eq 1 ] || { cat "$FIX/out.lg"; false; }
    grep -q "a sentinel credential was written to the session log" "$FIX/out.lg"

    rc=0; _lg_scan clean "Authorization: Basic $b64" || rc=$?
    [ "$rc" -eq 1 ] || { cat "$FIX/out.lg"; false; }
    grep -q "a sentinel credential was written to the session log" "$FIX/out.lg"
}

# ===========================================================================
# ui_test_require_int / ui_test_require_counts: a missing or non-integer count is a failure
# ===========================================================================
# tooling 2026-11-29-ui-test-drivers-do-not-guard-counts-as-integers.

# _req_int <value> — run the helper in a fresh shell so a value with spaces / newlines is passed verbatim.
_req_int() {
    run bash -c '. "$1"; ui_test_require_int passed "$2"' _ "$LIB" "$1"
}

@test "require_int accepts canonical non-negative integers" {
    local v
    for v in 0 3 42 123456789; do
        _req_int "$v"
        [ "$status" -eq 0 ] || { echo "rejected '$v': $output"; false; }
    done
}

@test "require_int rejects empty, null, None, text, sign, decimal, leading zero, whitespace, newline and overflow-length values" {
    local v
    local bad=("" null None "?" abc "-1" "+3" "3.0" "03" "00" " 3" "3 " "1 2" "0x10" "1234567890" "123456789012345678901234567890"
        $'3\n' $'\n3' '{"a":1}' 'Traceback (most recent call last)')
    for v in "${bad[@]}"; do
        _req_int "$v"
        [ "$status" -eq 1 ] || { echo "accepted '$v'"; false; }
        [[ "$output" == *"passed is not a non-negative integer"* ]] || { echo "no reason for '$v': $output"; false; }
    done
}

@test "require_int prefixes the driver tag and names the field" {
    run bash -c '. "$1"; ui_test_require_int failed null' my-driver.sh "$LIB"
    [ "$status" -eq 1 ]
    [[ "$output" == "my-driver: FAIL - failed is not a non-negative integer (got null)."* ]]
}

@test "require_counts passes valid counts silently and fails closed with the Passed/Failed row otherwise" {
    run bash -c '. "$1"; ui_test_require_counts 5 0' _ "$LIB"
    [ "$status" -eq 0 ]
    [ -z "$output" ]
    local pair
    for pair in "None 0" "5 None" "'' 0" "0 ''" "abc 0" "0 -1" "3 03"; do
        eval "set -- $pair"
        run bash -c '. "$1"; ui_test_require_counts "$2" "$3"' _ "$LIB" "$1" "$2"
        [ "$status" -eq 1 ] || { echo "accepted: $pair"; false; }
        [[ "$output" == *"Passed: 0  Failed: 1"* ]] || { echo "no row for $pair: $output"; false; }
    done
    run bash -c '. "$1"; ui_test_require_counts' _ "$LIB"
    [ "$status" -eq 1 ]
}

# _env_stub <path> <envelope-json> — a stub exe that prints the given ui_test.run envelope.
_env_stub() {
    printf '#!/usr/bin/env bash\nprintf "%%s\\n" '"'"'%s'"'"'\n' "$2" > "$1"
    chmod +x "$1"
}

@test "a migrated driver exits 1 on a null / string / negative / missing count, and 0 on a good one" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    cd "$REPO_ROOT"
    local env rc want
    local cases=(
        '{"data":{"passed":5,"failed":0}}|0'
        '{"data":{"passed":5,"failed":1}}|1'
        '{"data":{"passed":null,"failed":0}}|1'
        '{"data":{"passed":"x","failed":0}}|1'
        '{"data":{"passed":-1,"failed":0}}|1'
        '{"data":{"passed":true,"failed":0}}|1'
        '{"data":{"passed":3.5,"failed":0}}|1'
        '{"data":{"passed":1e3,"failed":0}}|1'
        '{"data":{"passed":5,"failed":false}}|1'
        '{"data":{"passed":{"error":"boom"},"failed":0}}|1'
        '{"data":{"passed":0,"failed":0}}|1'
    )
    for c in "${cases[@]}"; do
        env="${c%|*}"
        want="${c##*|}"
        _env_stub "$FIX/stub" "$env"
        rc=0
        CI="" SMATCHET_EXE="$FIX/stub" SMATCHET_TEST_PORT=0 bash scripts/dev/test-ui-ai-prefs-autosave-flow.sh \
            > "$FIX/out" 2>&1 < /dev/null || rc=$?
        [ "$rc" -eq "$want" ] || { echo "envelope $env: exit $rc, wanted $want"; cat "$FIX/out"; false; }
    done
}

@test "the older test-callstack-tooltip-hover.sh driver also fails closed on a non-integer count" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    cd "$REPO_ROOT"
    local env rc want c
    for c in '{"data":{"passed":5,"failed":0}}|0' '{"data":{"passed":null,"failed":0}}|1' '{"data":{"passed":-1,"failed":0}}|1' '{"data":{"passed":5,"failed":"x"}}|1'; do
        env="${c%|*}"
        want="${c##*|}"
        _env_stub "$FIX/stub" "$env"
        rc=0
        CI="" SMATCHET_EXE="$FIX/stub" SMATCHET_TEST_PORT=0 bash scripts/dev/test-callstack-tooltip-hover.sh \
            > "$FIX/out" 2>&1 < /dev/null || rc=$?
        [ "$rc" -eq "$want" ] || { echo "envelope $env: exit $rc, wanted $want"; cat "$FIX/out"; false; }
    done
}

# ---------------------------------------------------------------------------
# ui_test_probe: "feature off" (SKIP) is never confused with "no answer" (FAIL)
# ---------------------------------------------------------------------------

# _probe <stub> [timeout] — run the probe for "whisper.status"; status in $status.
_probe() {
    run bash -c '. "$LIB"; UI_TEST_TAG=probe; ui_test_probe "$1" "\"whisper.status\"" "$2" cmd commands.list --spawn' \
        _ "${2:-10}" "$1"
}

# _mk_answer_stub <path> <exit-code> <stdout> [stderr] — a fake exe with a fixed answer; records its env.
_mk_answer_stub() {
    {
        printf '#!/usr/bin/env bash\n'
        printf 'env | grep "^SMATCHET_USER_DATA=" > "%s"\n' "$FIX/answer.env"
        printf 'printf "%%s\\n" %q >&2\n' "${4:-}"
        printf 'printf "%%s\\n" %q\n' "$3"
        printf 'exit %s\n' "$2"
    } > "$1"
    chmod +x "$1"
}

@test "probe: 0 when the exe lists the needle, 1 when it answers without it" {
    _mk_answer_stub "$FIX/on" 0 '{"ok":true,"data":{"commands":[{"name":"whisper.status"}]}}'
    _probe "$FIX/on"
    [ "$status" -eq 0 ]
    _mk_answer_stub "$FIX/off" 0 '{"ok":true,"data":{"commands":[{"name":"app.quit"}]}}'
    _probe "$FIX/off"
    [ "$status" -eq 1 ]
}

@test "probe: 2 on a non-zero exit, an ok:false envelope, no envelope, or a timeout" {
    _mk_answer_stub "$FIX/rc" 3 '{"ok":true,"data":{"commands":[{"name":"whisper.status"}]}}'
    _probe "$FIX/rc"
    [ "$status" -eq 2 ]
    [[ "$output" == *"probe failed (exit 3)"* ]]
    _mk_answer_stub "$FIX/notok" 0 '{"ok":false,"error":{"message":"HTTP 401"}}'
    _probe "$FIX/notok"
    [ "$status" -eq 2 ]
    [[ "$output" == *"no ok:true envelope"* ]]
    [[ "$output" == *"HTTP 401"* ]]
    _mk_answer_stub "$FIX/silent" 0 ''
    _probe "$FIX/silent"
    [ "$status" -eq 2 ]
    _mk_hang_stub "$FIX/hang"
    _probe "$FIX/hang" 1
    [ "$status" -eq 2 ]
    [[ "$output" == *"no answer within 1s"* ]]
}

@test "capture: UI_TEST_STDERR_FILE keeps stderr out of UI_TEST_OUTPUT" {
    _mk_answer_stub "$FIX/both" 0 'the envelope' '[spawn] noise'
    run bash -c '. "$LIB"; UI_TEST_STDERR_FILE="$FIX/err"; ui_test_capture 10 "$FIX/both"; printf "<%s>" "$UI_TEST_OUTPUT"'
    [ "$status" -eq 0 ]
    [ "$output" = "<the envelope>" ]
    grep -qx '\[spawn\] noise' "$FIX/err"
}

@test "the probing scenario drivers FAIL when the probe gets no answer, SKIP only when the feature is absent" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    cd "$REPO_ROOT"
    local d rc
    _mk_answer_stub "$FIX/rejected" 1 '{"ok":false}' '--spawn: ephemeral instance rejected the MCP auth token (HTTP 401)'
    _mk_answer_stub "$FIX/off" 0 '{"ok":true,"data":{"commands":[],"scenarios":[]}}'
    _mk_hang_stub "$FIX/hang"
    for d in test-whisper-ai-assistant-autosend.sh test-whisper-roundtrip.sh test-ai-assistant.sh; do
        echo "== $d"
        rc=0; SMATCHET_EXE="$FIX/rejected" bash "scripts/dev/$d" > "$FIX/out" 2>&1 < /dev/null || rc=$?
        cat "$FIX/out"
        [ "$rc" -eq 1 ]
        grep -q 'FAIL: could not ask' "$FIX/out"
        grep -q 'HTTP 401' "$FIX/out"
        ! grep -q 'SKIP' "$FIX/out" || false
        # The run used a throwaway profile, removed on exit.
        [ -s "$FIX/answer.env" ]
        [ ! -e "$(sed 's/^SMATCHET_USER_DATA=//' "$FIX/answer.env")" ]

        rc=0; SMATCHET_EXE="$FIX/off" bash "scripts/dev/$d" > "$FIX/out" 2>&1 < /dev/null || rc=$?
        cat "$FIX/out"
        [ "$rc" -eq 0 ]
        grep -q 'SKIP' "$FIX/out"

        SMATCHET_EXE="$FIX/hang" SMATCHET_PROBE_TIMEOUT_SECS=1 \
            _run_bounded 30 "$FIX/out" bash "scripts/dev/$d"
        cat "$FIX/out"
        [ "$RC" -eq 1 ]
        grep -q 'no answer within 1s' "$FIX/out"
    done
}

@test "the probing scenario drivers FAIL a run that was killed after it printed a passing envelope" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    cd "$REPO_ROOT"
    local d rc
    # Answers the probe, then "passes" the scenario but exits 124, what `timeout` reports for a kill.
    cat > "$FIX/late" <<'STUB'
#!/usr/bin/env bash
case "$*" in
    *scenario.run*) echo '{"ok":true,"data":{"passed":true}}'; exit 124 ;;
esac
echo '{"ok":true,"data":{"commands":[{"name":"whisper.status"}],"scenarios":["ai-assistant-send-s2-s4-s5"]}}'
STUB
    chmod +x "$FIX/late"
    for d in test-whisper-ai-assistant-autosend.sh test-whisper-roundtrip.sh test-ai-assistant.sh; do
        echo "== $d"
        rc=0; SMATCHET_EXE="$FIX/late" bash "scripts/dev/$d" > "$FIX/out" 2>&1 < /dev/null || rc=$?
        cat "$FIX/out"
        [ "$rc" -eq 1 ]
        grep -q 'ran past its 180 s limit' "$FIX/out"
    done
}

@test "the scripts that judge a run by its ok:true envelope FAIL one that was killed after printing it" {
    PYTHON="$(_py)" || skip "no working python"
    export PYTHON
    cd "$REPO_ROOT"
    local d rc
    # 124 is what `timeout` reports for a kill.
    printf '#!/usr/bin/env bash\necho '"'"'{"ok": true, "data": {}}'"'"'\nexit 124\n' > "$FIX/late"
    printf '#!/usr/bin/env bash\necho '"'"'{"ok": true, "data": {}}'"'"'\n' > "$FIX/fine"
    chmod +x "$FIX/late" "$FIX/fine"
    for d in test-spawn-mcp-default-auth.sh local/manual-ai-anthropic-probe.sh local/manual-ai-anthropic-send.sh \
        local/manual-ai-lmstudio-send.sh; do
        echo "== $d"
        rc=0; SMATCHET_EXE="$FIX/late" bash "scripts/dev/$d" > "$FIX/out" 2>&1 < /dev/null || rc=$?
        cat "$FIX/out"
        [ "$rc" -eq 1 ]
        grep -q 'FAIL' "$FIX/out"
        rc=0; SMATCHET_EXE="$FIX/fine" bash "scripts/dev/$d" > "$FIX/out" 2>&1 < /dev/null || rc=$?
        cat "$FIX/out"
        [ "$rc" -eq 0 ]
    done
}

@test "capture: the combined mode shares one handle (2>&1), never opens its file twice" {
    # Two opens of one file overwrite each other in a native Windows child. The behaviour is tested above; this pins the text.
    local body
    body="$(sed -n '/^ui_test_capture()/,/^}/p' "$LIB")"
    [[ "$body" == *'>"$out_file" 2>&1 </dev/null'* ]]
    ! grep -q '2>>\?"$out_file"' <<<"$body" || false
}
