#!/usr/bin/env bats
# Verdict logic of scripts/publish/run-release-ui-suite.sh, against a stand-in exe that prints
# the `ui_test.run` envelope it is told to. What is pinned: an attempt in which a test failed is
# a result and is never retried; only an attempt that ran no test is retried.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SUITE="$REPO_ROOT/scripts/publish/run-release-ui-suite.sh"
    W="$BATS_TEST_TMPDIR"
    EXE="$W/Smatchet.exe"
    # Each call prints the next line of $W/script (the last line repeats) and counts itself.
    cat > "$EXE" <<'SH'
#!/usr/bin/env bash
dir="$(dirname "$0")"
n="$(cat "$dir/calls" 2>/dev/null || echo 0)"; n=$((n + 1)); echo "$n" > "$dir/calls"
line="$(sed -n "${n}p" "$dir/script")"; [ -n "$line" ] || line="$(tail -n 1 "$dir/script")"
rc="${line%% *}"; counts="${line#* }"
[ -n "${SMATCHET_MCP_PORT+set}${SMATCHET_MCP_HOST+set}" ] && echo "inherited endpoint" > "$dir/leaked"
[ -f "$dir/attached" ] || echo "[spawn] launching ephemeral instance on port 51234 ..." >&2
[ -n "${UI_TEST_STDERR_FILE+set}" ] && echo "inherited stderr file" > "$dir/leaked"
[ -f "$dir/started" ] && [ "$n" -eq 1 ] && echo "[0000] Test: 'Views' 'ColumnsReorder'.."
if [ -f "$dir/childlog" ]; then printf '[spawn] child stdout/stderr \xe2\x86\x92 %s\n' "$dir/childlog" >&2; fi
if [ -f "$dir/lingers" ]; then
    echo "[spawn] WARN: ephemeral instance is still shutting down after 10 s" >&2
    echo 99 > "$dir/running"
fi
if [ -f "$dir/refuses" ]; then
    echo "[spawn] WARN: app.quit was refused (HTTP 401); stopping the ephemeral instance" >&2
fi
if [ "$counts" != none ]; then
    printf '{"command":"ui_test.run","data":{"failed":%s,"passed":%s},"ok":true}\n' "${counts#* }" "${counts%% *}"
fi
exit "$rc"
SH
    chmod +x "$EXE"
    export PYTHON=python3 RELEASE_UI_ATTEMPTS=3 RELEASE_UI_ATTEMPT_SECS=20
}

_calls() { cat "$W/calls"; }

@test "all tests passed: OK after one attempt" {
    echo "0 12 0" > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$(_calls)" -eq 1 ]
}

@test "every executed test failed: a failure, not retried into a later pass" {
    printf '1 0 3\n0 12 0\n' > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [ "$(_calls)" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"status=fail passed=0 failed=3"* ]]
}

@test "some tests failed: a failure after one attempt" {
    printf '1 10 2\n0 12 0\n' > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ]
    [ "$(_calls)" -eq 1 ]
}

@test "an attempt that ran no test is retried, and a later pass counts" {
    printf '1 none\n1 0 0\n0 12 0\n' > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ "$(_calls)" -eq 3 ]
}

@test "no attempt ever ran a test: refused, never a pass" {
    echo "0 none" > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ]
    [ "$(_calls)" -eq 3 ]
    [[ "$output" == *"never ran"* ]]
}

@test "all passed but the exe exited non-zero: a failure" {
    echo "3 12 0" > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ]
    [ "$(_calls)" -eq 1 ]
}

# ---------------------------------------------------------------- package-only process handling

@test "a --spawn reply counts as the package's only when the CLI started its own instance" {
    . "$REPO_ROOT/scripts/publish/lib/own-processes.sh"
    printf '%s\r\n' '[spawn] launching ephemeral instance on port 51234 ...' '{"ok": true}' > "$W/own.log"
    printf '%s\n' '{"ok": true}' > "$W/attached.log"
    printf '%s\n' 'note: [spawn] launching ephemeral instance on port x' '{"ok": true}' > "$W/lookalike.log"
    run spawned_own_instance "$W/own.log"
    [ "$status" -eq 0 ]
    run spawned_own_instance "$W/attached.log"
    [ "$status" -ne 0 ]
    run spawned_own_instance "$W/lookalike.log"
    [ "$status" -ne 0 ]
    run spawned_own_instance "$W/missing.log"
    [ "$status" -ne 0 ]
}

@test "counts from a Smatchet that was already running are refused, and not asked for again" {
    echo "0 12 0" > "$W/script"
    touch "$W/attached"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"did not start its own instance"* ]]
    [ "$(_calls)" -eq 1 ]
}

@test "an MCP endpoint or a stderr file inherited from the caller's shell does not reach the run" {
    echo "0 12 0" > "$W/script"
    SMATCHET_MCP_HOST=127.0.0.1 SMATCHET_MCP_PORT=7777 UI_TEST_STDERR_FILE="$W/elsewhere.log" run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ ! -e "$W/leaked" ]
}

@test "the child log is found behind the arrow the CLI really prints, and its counts stand in for a lost reply" {
    # The parent printed no envelope; the child log says a test failed. That is a failure, not
    # a broken attempt to retry into a later pass.
    printf '1 none\n0 12 0\n' > "$W/script"
    printf '%s\n' "[ui_test] run complete: filter='(all)' tested=12 passed=11 failed=1" \
        "[ui_test] Tests Result: Errors (11/12 passed)" > "$W/childlog"
    run bash "$SUITE" --exe "$EXE"
    [[ "$output" == *"last lines of the child log"* ]] || { echo "$output"; false; }
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [ "$(_calls)" -eq 1 ] || { echo "$output"; false; }
}

@test "a run that began a test and ended without counts is a failure, not retried into a later pass" {
    printf '1 none\n0 12 0\n' > "$W/script"
    touch "$W/started"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"began running tests and ended without a result"* ]] || { echo "$output"; false; }
    [ "$(_calls)" -eq 1 ] || { echo "$output"; false; }
}

@test "the same, when only the child log shows that a test began" {
    printf '1 none\n0 12 0\n' > "$W/script"
    printf '%s\n' "[0000] Test: 'Views' 'ColumnsReorder'.." > "$W/childlog"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"began running tests and ended without a result"* ]] || { echo "$output"; false; }
    [ "$(_calls)" -eq 1 ] || { echo "$output"; false; }
}

# The app outlives the CLI: process 99 runs from the exe until it was listed <n> times.
_app_lingers() {
    mkdir -p "$W/bin"
    echo "$1" > "$W/lingers"
    printf '%s\n' '#!/usr/bin/env bash' 'printf "%s\n" "${@: -1}"' > "$W/bin/cygpath"
    cat > "$W/bin/powershell.exe" <<'SH'
#!/usr/bin/env bash
dir="$(dirname "$0")/.."
case "${@: -1}" in *Stop-Process*) echo killed >> "$dir/kills"; exit 0 ;; esac
if [ -f "$dir/list-broken" ] && [ -f "$dir/running" ]; then
    # `once` breaks one listing only; anything else breaks them all.
    if [ "$(cat "$dir/list-broken")" = once ]; then rm "$dir/list-broken"; fi
    exit 1
fi
printf '4242 %s\r\n' "$(cat "$dir/running" 2>/dev/null)"
[ -f "$dir/running" ] || exit 0
left=$(($(cat "$dir/lingers") - 1)); echo "$left" > "$dir/lingers"
if [ "$left" -le 0 ]; then
    rm "$dir/running"
    if [ -f "$dir/late-report" ]; then cat "$dir/late-report" >> "$dir/childlog"; fi
fi
SH
    chmod +x "$W/bin/cygpath" "$W/bin/powershell.exe"
    export PATH="$W/bin:$PATH"
}

@test "an app that exits a little after the CLI is waited for, and is a pass" {
    echo "0 12 0" > "$W/script"
    _app_lingers 2
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ ! -e "$W/running" ]
}

@test "a sanitizer report written while the app shuts down is a failure" {
    echo "0 12 0" > "$W/script"
    echo "clean so far" > "$W/childlog"
    echo "==1==ERROR: AddressSanitizer: heap-use-after-free" > "$W/late-report"
    _app_lingers 2
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"status=sanitizer"* ]] || { echo "$output"; false; }
}

@test "an app that never exits is a failure after one attempt, and is ended" {
    echo "0 12 0" > "$W/script"
    _app_lingers 1000
    RELEASE_UI_EXIT_SECS=1 run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"the app (process 99) had not exited"* ]] || { echo "$output"; false; }
    [ "$(_calls)" -eq 1 ]
    [ -s "$W/kills" ]
}

@test "an app that refused to quit and was stopped is a pass, and the log says its exit was not checked" {
    echo "0 12 0" > "$W/script"
    run bash "$SUITE" --exe "$EXE"
    [[ "$output" != *"refused app.quit"* ]] || { echo "$output"; false; }
    touch "$W/refuses"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"the app refused app.quit in attempt 1 and was stopped"* ]] || { echo "$output"; false; }
}

@test "one listing that fails does not end the wait" {
    echo "0 12 0" > "$W/script"
    _app_lingers 2
    echo once > "$W/list-broken"
    run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ ! -e "$W/list-broken" ]
    [ ! -e "$W/running" ]
}

@test "an exit limit that is not a number of seconds is refused" {
    echo "0 12 0" > "$W/script"
    RELEASE_UI_EXIT_SECS=2m run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 2 ] || { echo "$output"; false; }
}

@test "an app whose processes cannot be listed counts as not exited" {
    echo "0 12 0" > "$W/script"
    _app_lingers 1000
    touch "$W/list-broken"
    RELEASE_UI_EXIT_SECS=1 run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
    [[ "$output" == *"process unknown"* ]] || { echo "$output"; false; }
}

@test "a failed test keeps its own verdict when the app also stays" {
    echo "1 11 1" > "$W/script"
    _app_lingers 1000
    RELEASE_UI_EXIT_SECS=1 run bash "$SUITE" --exe "$EXE"
    [ "$status" -eq 1 ]
    [[ "$output" == *"status=fail passed=11 failed=1"* ]] || { echo "$output"; false; }
}

@test "cleanup spares a process that was already running from the same exe" {
    # Stand-ins for the two Windows tools: the path is echoed back, the PowerShell command is
    # recorded, and the process listing says 4242 was already running.
    mkdir -p "$W/bin"
    printf '#!/usr/bin/env bash\n[ -f "$(dirname "$0")/../cygpath-broken" ] && exit 1\nprintf "%%s\\n" "${@: -1}"\n' > "$W/bin/cygpath"
    cat > "$W/bin/powershell.exe" <<'SH'
#!/usr/bin/env bash
cmd="${@: -1}"
printf '%s\n' "$cmd" >> "$(dirname "$0")/../ps.log"
case "$cmd" in *"-join ' '"*) [ -f "$(dirname "$0")/../ps-broken" ] && exit 1; printf '4242 77\r\n' ;; esac
SH
    chmod +x "$W/bin/cygpath" "$W/bin/powershell.exe"
    run env PATH="$W/bin:$PATH" bash -c '. "$1"; before="$(pids_started_from "$2")"; echo "before=[$before]"; kill_started_from "$2" "$before"; kill_started_from "$2" "12; Stop-Process 1"; kill_started_from "$2"; kill_started_from "$2" ""; touch "$3"; kill_started_from "$2" "$(pids_started_from "$2")"; rm "$3"; touch "$4"; before="$(pids_started_from "$2")"; rm "$4"; echo "noconv=[$before]"; kill_started_from "$2" "$before"' _ \
        "$REPO_ROOT/scripts/publish/lib/own-processes.sh" "$W/Smatchet.exe" "$W/ps-broken" "$W/cygpath-broken"
    [[ "$output" == *"noconv=[unknown]"* ]] || { echo "$output"; false; }
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"before=[4242 77]"* ]] || { echo "$output"; false; }
    # Exactly two kills ran: the one with the list, and the one where nothing was running
    # before. A list that is not ids, no list at all, a listing that failed and a path that
    # could not be converted when the list was taken end nothing.
    run grep -c 'Stop-Process' "$W/ps.log"
    [ "$output" = 2 ] || { cat "$W/ps.log"; false; }
    run grep -c 'ProcessId -notin @(4242,77) } | ForEach-Object { Stop-Process' "$W/ps.log"
    [ "$output" = 1 ] || { cat "$W/ps.log"; false; }
    run grep -c 'ProcessId -notin @() }' "$W/ps.log"
    [ "$output" = 1 ] || { cat "$W/ps.log"; false; }
    # Both callers take the list before they launch and hand it over afterwards.
    for f in run-release-ui-suite.sh test-release-smoke.sh; do
        run grep -cE '^ +before="\$\(pids_started_from "\$(EXE|exe)"\)"$' "$REPO_ROOT/scripts/publish/$f"
        [ "$output" = 1 ] || { echo "$f"; false; }
        run grep -cE '^ +kill_started_from "\$(EXE|exe)" "\$before"$' "$REPO_ROOT/scripts/publish/$f"
        [ "$output" = 1 ] || { echo "$f"; false; }
    done
}

@test "the release scripts never end processes by image name" {
    run grep -nE 'taskkill[^|]*//IM|Stop-Process +-Name' \
        "$REPO_ROOT/scripts/publish/run-release-ui-suite.sh" "$REPO_ROOT/scripts/publish/test-release-smoke.sh" \
        "$REPO_ROOT/scripts/publish/lib/own-processes.sh"
    [ "$status" -eq 1 ] || { echo "$output"; false; }
}

@test "the package launch drops an inherited MCP endpoint and refuses an attached reply" {
    SMOKE="$REPO_ROOT/scripts/publish/test-release-smoke.sh"
    run grep -c 'env -u SMATCHET_MCP_HOST -u SMATCHET_MCP_PORT' "$SMOKE"
    [ "$output" = 1 ]
    run grep -c 'if \[ "\$kind" = full \] && ! spawned_own_instance "\$out"; then' "$SMOKE"
    [ "$output" = 1 ]
    run grep -c '^launch_package "\$PORTABLE_EXE" full$' "$SMOKE"
    [ "$output" = 1 ]
    # Run the function itself against a stand-in that answers without the spawn marker.
    fn="$(sed -n '/^launch_package() {$/,/^}$/p' "$SMOKE")"
    printf '#!/usr/bin/env bash\necho \047{"ok": true}\047\n' > "$W/Attached.exe"; chmod +x "$W/Attached.exe"
    run bash -c '. "$1"; die() { echo "DIE: $*"; exit 9; }; LAUNCH_PACKAGES=1; eval "$2"; launch_package "$3" full' _ \
        "$REPO_ROOT/scripts/publish/lib/own-processes.sh" "$fn" "$W/Attached.exe"
    [ "$status" -eq 9 ] || { echo "$output"; false; }
    [[ "$output" == *"already running"* ]]
    run bash -c '. "$1"; die() { echo "DIE: $*"; exit 9; }; LAUNCH_PACKAGES=1; eval "$2"; launch_package "$3" light' _ \
        "$REPO_ROOT/scripts/publish/lib/own-processes.sh" "$fn" "$W/Attached.exe"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}
