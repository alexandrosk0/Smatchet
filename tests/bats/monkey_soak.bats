#!/usr/bin/env bats
#
# monkey_soak.bats — the two monkey runners pass only a run that proved something.
#
# Systems under test: scripts/ci/command-monkey-soak.sh and scripts/ci/ui-monkey-soak.sh, the
# run-and-judge steps of monkey-nightly.yml and ui-monkey-nightly.yml (release gate R7). Each
# is driven with a stand-in executable that prints what the real driver prints, so every way a
# run can end without a verdict is a case here: the real drivers cannot be made to do that on
# demand.
#
# selftest: asserts-failure — every non-clean case asserts a non-zero exit and its outputs.
#
# Bucket A (CLI). Requires: bash, coreutils `timeout`, bats.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    CMD_SOAK="$REPO_ROOT/scripts/ci/command-monkey-soak.sh"
    UI_SOAK="$REPO_ROOT/scripts/ci/ui-monkey-soak.sh"
    cd "$BATS_TEST_TMPDIR"
    export GITHUB_OUTPUT="$BATS_TEST_TMPDIR/out.txt"
    : > "$GITHUB_OUTPUT"
    unset GITHUB_ACTIONS GITHUB_RUN_ID GITHUB_RUN_ATTEMPT
    : > fixture.json

    # Stand-in for SmatchetMonkeyCli. STUB_<MODE> picks the ending of that mode.
    cat > monkey <<'SH'
#!/usr/bin/env bash
mode=""; seed="4242"; steps=""
for a in "$@"; do
    case "$a" in
        --mode=*) mode="${a#--mode=}" ;;
        --seed=*) seed="${a#--seed=}" ;;
        --steps=*) steps="${a#--steps=}" ;;
    esac
done
echo "$*" >> "$BATS_TEST_TMPDIR/monkey.calls"
echo "monkey seed=$seed"
how="STUB_${mode^^}"; how="${!how:-clean}"
case "$how" in
    clean) echo "monkey summary: seed=$seed mode=$mode stepsRun=$steps dispatched=9 ok=9"; echo "monkey: OK (no violations)" ;;
    zero) echo "monkey summary: seed=$seed mode=$mode stepsRun=0 dispatched=0 ok=0"; echo "monkey: OK (no violations)" ;;
    nonehandled) echo "monkey summary: seed=$seed mode=$mode stepsRun=$steps dispatched=$steps ok=0"; echo "monkey: OK (no violations)" ;;
    silent) ;;
    nook) echo "monkey summary: seed=$seed mode=$mode stepsRun=$steps dispatched=9 ok=9" ;;
    othermode) echo "monkey summary: seed=$seed mode=elsewhere stepsRun=$steps dispatched=9"; echo "monkey: OK (no violations)" ;;
    violation) echo "monkey VIOLATION: unexpected Ok"; exit 3 ;;
    hang) sleep 30 ;;
esac
SH
    chmod +x monkey
    export MONKEY_BIN="$BATS_TEST_TMPDIR/monkey" MONKEY_FIXTURE="$BATS_TEST_TMPDIR/fixture.json"
    export MONKEY_PREHANDLER_STEPS=500 MONKEY_HANDLERS_STEPS=70 MONKEY_PREHANDLER_SECONDS=5 MONKEY_HANDLERS_SECONDS=5

    # Stand-in for Smatchet.exe. STUB_UI picks the ending; `STUB_UI_AT` the walk it applies to.
    cat > app <<'SH'
#!/usr/bin/env bash
n=$(( $(cat "$BATS_TEST_TMPDIR/ui.count" 2>/dev/null || echo 0) + 1 ))
echo "$n" > "$BATS_TEST_TMPDIR/ui.count"
echo "seed=$SMATCHET_UI_MONKEY_SEED steps=$SMATCHET_UI_MONKEY_STEPS on=$SMATCHET_UI_MONKEY home=$SMATCHET_USER_DATA db=$SMATCHET_DB_PATH args=$*" >> "$BATS_TEST_TMPDIR/ui.calls"
[ -d "$SMATCHET_USER_DATA" ] || echo "no-home" >> "$BATS_TEST_TMPDIR/ui.calls"
how="${STUB_UI:-clean}"
[ -z "${STUB_UI_AT:-}" ] || [ "$n" -eq "$STUB_UI_AT" ] || how=clean
[ "$how" = "foreign" ] || [ "$how" = "mute" ] || echo "[spawn] launching ephemeral instance on port 51234 (pid 1)"
pass='{"ok":true,"data":{"tested":1,"passed":1,"failed":0}}'
case "$how" in
    clean) echo "[0100] ui-monkey seed=$SMATCHET_UI_MONKEY_SEED steps=$SMATCHET_UI_MONKEY_STEPS — random-input walk"
           echo "[9000] ui-monkey: completed 2500 steps without a crash"; echo "$pass" ;;
    heldquit) echo "[8000] ui-monkey: 3 app-quit request(s) were held during the walk"
              echo "[9000] ui-monkey: completed 2500 steps without a crash"; echo "$pass" ;;
    aborted) echo "[6884] ui-monkey: the engine stopped the test at step 1200 of 2500; no completion"; echo "$pass" ;;
    budget) echo "[9000] ui-monkey: stopping after 1800 of 999999 steps (240 s) — walk time budget reached"
            echo "[9004] ui-monkey: completed 1800 steps without a crash"; echo "$pass" ;;
    budgetabort) echo "[9000] ui-monkey: stopping after 1800 of 999999 steps (240 s) — walk time budget reached"
                 echo "[9001] ui-monkey: the engine stopped the test at step 1800 of 999999; no completion"; echo "$pass" ;;
    quit0) echo "[8300] ui-monkey: completed 999999 steps without a crash"; echo "[8300] Aborted."
           echo '{"command":"ui_test.run","error":{"childExitCode":0,"code":"child-died","message":"exited"},"ok":false}'; exit 4 ;;
    quit0asan) echo "==1234==ERROR: AddressSanitizer: heap-use-after-free on address 0x0"
               echo '{"command":"ui_test.run","error":{"childExitCode":0,"code":"child-died","message":"exited"},"ok":false}'; exit 4 ;;
    slowexitfailed) echo "[9000] ui-monkey: completed 2500 steps without a crash"
                    echo "[spawn] WARN: ephemeral instance is still shutting down after 10 s"
                    echo '{"ok":true,"data":{"tested":1,"passed":0,"failed":1}}' ;;
    slowexitasan) echo "[9000] ui-monkey: completed 2500 steps without a crash"
                  echo "==1234==ERROR: AddressSanitizer: heap-use-after-free on address 0x0"
                  echo "[spawn] WARN: ephemeral instance is still shutting down after 10 s"; echo "$pass" ;;
    refused) echo "[9000] ui-monkey: completed 2500 steps without a crash"
             echo "[spawn] WARN: app.quit was refused (HTTP 401); stopping the ephemeral instance"; echo "$pass" ;;
    slowexit) echo "[9000] ui-monkey: completed 2500 steps without a crash"
              echo "[spawn] WARN: ephemeral instance is still shutting down after 10 s"; echo "$pass" ;;
    died3) echo '{"command":"ui_test.run","error":{"childExitCode":3,"code":"child-died","message":"exited"},"ok":false}'; exit 4 ;;
    childlog) echo "[9000] ui-monkey: completed 300 steps without a crash" > "$BATS_TEST_TMPDIR/child.log"
              echo "spawn: child stdout/stderr: $BATS_TEST_TMPDIR/child.log"; echo "$pass" ;;
    unsettled) echo "[0100] ui-monkey: main UI never settled; skipping walk"; echo "$pass" ;;
    notbooted) echo "[0100] SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted"; echo "$pass" ;;
    zerosteps) echo "[9000] ui-monkey: completed 0 steps without a crash"; echo "$pass" ;;
    nomatch) echo '{"ok":true,"data":{"tested":0,"passed":0,"failed":0}}' ;;
    failed) echo "[9000] ui-monkey: completed 2500 steps without a crash"
            echo '{"ok":true,"data":{"tested":1,"passed":0,"failed":1}}' ;;
    killed*) echo "[0500] ui-monkey: still walking"; exit "${how#killed}" ;;
    timeout) echo '{"command":"ui_test.run","error":{"code":"timeout","message":"--spawn: scenario did not finish within expected time."},"ok":false}' ;;
    timeoutrefused) echo '{"command":"ui_test.run","error":{"code":"timeout","message":"--spawn: scenario did not finish within expected time."},"ok":false}'
                    if [ "${SMATCHET_SPAWN_KEEP_REFUSING_APP:-}" = 1 ]; then
                        echo "[spawn] WARN: the app does not take app.quit (HTTP 401) and is left running (pid 520)"
                    else
                        echo "[spawn] WARN: app.quit was refused (HTTP 401); stopping the ephemeral instance"
                    fi ;;
    died) echo "[0500] ui-monkey: completed 2500 steps without a crash"; echo "$pass"; exit 139 ;;
    foreign) echo "[9000] ui-monkey: completed 2500 steps without a crash"; echo "$pass" ;;
    asan) echo "[9000] ui-monkey: completed 2500 steps without a crash"
          echo "==4242==ERROR: AddressSanitizer: heap-use-after-free on address 0x1" > "$BATS_TEST_TMPDIR/child.log"
          echo "spawn: child stdout/stderr: $BATS_TEST_TMPDIR/child.log"; echo "$pass" ;;
    ubsan) echo "[9000] ui-monkey: completed 2500 steps without a crash"
           echo "Source/Core/src/Ui/Grid.cpp:120:17: runtime error: signed integer overflow"; echo "$pass" ;;
    crlf) printf '[9000] ui-monkey: completed 300 steps without a crash\r\n' > "$BATS_TEST_TMPDIR/child.log"
          printf 'spawn: child stdout/stderr: %s\r\n' "$BATS_TEST_TMPDIR/child.log"; printf '%s\r\n' "$pass" ;;
    luaerror) echo "[9000] ui-monkey: completed 2500 steps without a crash"
              echo "lua hook failed: runtime error: attempt to index a nil value"; echo "$pass" ;;
    renderer) printf '%s\n' 't=1.0 level=INFO other line' 't=2.0 level=WARN Standalone DX12: no new frame' 't=3.0 level=WARN MCP: auth denied remote=127.0.0.1 status=401' > "$SMATCHET_DEBUG_LOG"
              echo "[9000] ui-monkey: completed 2500 steps without a crash"; echo "$pass" ;;
    mute) ;;
esac
SH
    chmod +x app
}

_out() { grep -x "$1=.*" "$GITHUB_OUTPUT" | tail -1 | cut -d= -f2-; }

# ---- command monkey ----

@test "command monkey: a clean seed passes and reports what it measured" {
    run bash "$CMD_SOAK"
    [ "$status" -eq 0 ]
    [ "$(_out exit_code)" = "0" ]
    [ "$(_out seeds)" = "1" ]
    [ "$(_out prehandler_steps)" = "500" ]
    [ "$(_out handlers_steps)" = "70" ]
    [ "$(_out seed)" = "4242" ]
    [ "$(wc -l < monkey.calls)" -eq 2 ]
    grep -q -- "--mode=prehandler --steps=500 --time-budget-ms=5000" monkey.calls
    grep -q -- "--mode=handlers --steps=70 --time-budget-ms=5000 --fixture=$MONKEY_FIXTURE" monkey.calls
    grep -q "monkey: OK (no violations)" monkey.log
}

@test "command monkey: several seeds each run both modes and are all counted" {
    MONKEY_SEEDS=3 run bash "$CMD_SOAK"
    [ "$status" -eq 0 ]
    [ "$(_out seeds)" = "3" ]
    [ "$(_out prehandler_steps)" = "1500" ]
    [ "$(_out handlers_steps)" = "210" ]
    [ "$(wc -l < monkey.calls)" -eq 6 ]
    run grep -q -- "--seed=" monkey.calls
    [ "$status" -ne 0 ]
}

@test "command monkey: a fixed seed is passed to both modes" {
    MONKEY_SEED=77 run bash "$CMD_SOAK"
    [ "$status" -eq 0 ]
    [ "$(grep -c -- "--seed=77 " monkey.calls)" -eq 2 ]
    [ "$(_out seed)" = "77" ]
}

@test "command monkey: exit 0 without a summary, with zero steps, without the OK line or for another mode is a finding" {
    for how in silent zero nook othermode; do
        : > "$GITHUB_OUTPUT"
        STUB_PREHANDLER="$how" run bash "$CMD_SOAK"
        [ "$status" -eq 90 ]
        [[ "$output" == *"NO VERDICT"* ]]
        [ "$(_out exit_code)" = "90" ]
        [ "$(_out seeds)" = "0" ]
        [ "$(_out prehandler_seconds)" = "0" ]
    done
    : > "$GITHUB_OUTPUT"
    STUB_HANDLERS=silent run bash "$CMD_SOAK"
    [ "$status" -eq 90 ]
    [ "$(_out seeds)" = "0" ]
}

@test "command monkey: a handlers run in which no handler returned Ok is a finding" {
    STUB_HANDLERS=nonehandled run bash "$CMD_SOAK"
    [ "$status" -eq 90 ]
    [ "$(_out seeds)" = "0" ]
}

@test "command monkey: the driver's own failure code is kept and ends the run at that seed" {
    : > monkey.calls
    MONKEY_SEEDS=3 STUB_HANDLERS=violation run bash "$CMD_SOAK"
    [ "$status" -eq 3 ]
    [ "$(_out exit_code)" = "3" ]
    [ "$(_out seeds)" = "0" ]
    [ "$(_out seed)" = "4242" ]
    [ "$(wc -l < monkey.calls)" -eq 2 ]
}

@test "command monkey: a mode that outlives its budget and the slack is a hang (124)" {
    MONKEY_PREHANDLER_SECONDS=1 MONKEY_HANG_SLACK=1 STUB_PREHANDLER=hang run bash "$CMD_SOAK"
    [ "$status" -eq 124 ]
    [[ "$output" == *"monkey: HANG"* ]]
    [ "$(_out exit_code)" = "124" ]
}

@test "command monkey: bad sizes, a missing driver, or a fixed seed with several seeds are usage errors" {
    MONKEY_SEEDS=0 run bash "$CMD_SOAK"; [ "$status" -eq 2 ]
    MONKEY_PREHANDLER_SECONDS="" run bash "$CMD_SOAK"; [ "$status" -eq 0 ]
    MONKEY_PREHANDLER_SECONDS="9x" run bash "$CMD_SOAK"; [ "$status" -eq 2 ]
    MONKEY_HANDLERS_STEPS="-4" run bash "$CMD_SOAK"; [ "$status" -eq 2 ]
    MONKEY_SEED=5 MONKEY_SEEDS=2 run bash "$CMD_SOAK"; [ "$status" -eq 2 ]
    MONKEY_SEED="5; id" run bash "$CMD_SOAK"; [ "$status" -eq 2 ]
    MONKEY_BIN="$BATS_TEST_TMPDIR/absent" run bash "$CMD_SOAK"; [ "$status" -eq 2 ]
    MONKEY_FIXTURE="$BATS_TEST_TMPDIR/absent.json" run bash "$CMD_SOAK"; [ "$status" -eq 2 ]
}

# ---- UI monkey ----

@test "UI monkey: a clean walk passes and reports its steps and seed" {
    UI_MONKEY_SEED_BASE=1000 run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    [ "$(_out finding)" = "0" ]
    [ "$(_out kind)" = "none" ]
    [ "$(_out walks)" = "1" ]
    [ "$(_out steps)" = "2500" ]
    grep -q "steps=2500 on=1 " ui.calls
    grep -q -- "args=cmd ui_test.run --name=UiMonkey --frames=8000 --timeout=420000 --spawn --yes" ui.calls
    run grep -q "no-home" ui.calls
    [ "$status" -ne 0 ]
    grep -q "db=.*Smatchet_LocalCache.sqlite" ui.calls
}

@test "UI monkey: the renderer's lines of the app log are shown, and change no verdict" {
    STUB_UI=renderer run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    [ "$(_out finding)" = "0" ]
    grep -q "Standalone DX12: no new frame" <<<"$output"
    grep -q "MCP: auth denied" <<<"$output"
    run grep -q "other line" <<<"$output"
    [ "$status" -ne 0 ]
}

@test "UI monkey: several walks get distinct non-zero seeds and fresh profiles, and steps add up" {
    UI_MONKEY_WALKS=4 UI_MONKEY_STEPS=999999 STUB_UI=budget UI_MONKEY_SEED_BASE=7 run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    [ "$(_out walks)" = "4" ]
    [ "$(_out steps)" = "7200" ]
    [ "$(sed 's/ .*//' ui.calls | sort -u | wc -l)" -eq 4 ]
    run grep -q "^seed=0 " ui.calls
    [ "$status" -ne 0 ]
    [ "$(sed 's/.* home=\([^ ]*\) .*/\1/' ui.calls | sort -u | wc -l)" -eq 4 ]
    [ "$(_out seeds | tr ',' '\n' | wc -l)" -eq 4 ]
}

@test "UI monkey: seeds follow the run id and attempt, so a re-run walks elsewhere" {
    GITHUB_RUN_ID=555 GITHUB_RUN_ATTEMPT=1 run bash "$UI_SOAK" --exe ./app
    first="$(_out seed)"
    GITHUB_RUN_ID=555 GITHUB_RUN_ATTEMPT=1 run bash "$UI_SOAK" --exe ./app
    [ "$(_out seed)" = "$first" ]
    GITHUB_RUN_ID=555 GITHUB_RUN_ATTEMPT=2 run bash "$UI_SOAK" --exe ./app
    [ "$(_out seed)" != "$first" ]
}

@test "UI monkey: a fixed seed replays exactly that seed" {
    UI_MONKEY_SEED=24301 run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    grep -q "^seed=24301 " ui.calls
    [ "$(_out seed)" = "24301" ]
}

@test "UI monkey: the completion line is also read from the spawned child's log" {
    STUB_UI=childlog run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    [ "$(_out steps)" = "300" ]
}

@test "UI monkey: a test that passed without walking is a finding of kind incomplete" {
    for how in unsettled notbooted zerosteps; do
        : > "$GITHUB_OUTPUT"
        STUB_UI="$how" run bash "$UI_SOAK" --exe ./app
        [ "$status" -eq 1 ]
        [ "$(_out finding)" = "1" ]
        [ "$(_out kind)" = "incomplete" ]
        [ "$(_out walks)" = "0" ]
        [ "$(_out steps)" = "0" ]
    done
}

@test "UI monkey: held app-quit requests are counted across walks and written to the job summary" {
    export GITHUB_STEP_SUMMARY="$BATS_TEST_TMPDIR/summary.md"
    UI_MONKEY_WALKS=2 STUB_UI=heldquit run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    [ "$(_out held_quits)" = "6" ]
    [ "$(_out steps)" = "5000" ]
    grep -q "2 of 2 walk(s) passed, 5000 steps, 6 app-quit request(s) held" "$GITHUB_STEP_SUMMARY"
    : > "$GITHUB_OUTPUT"
    run bash "$UI_SOAK" --exe ./app
    [ "$(_out held_quits)" = "0" ]
}

@test "UI monkey: a walk the engine stopped, with clean counts and exit 0, is still a finding" {
    STUB_UI=aborted run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "incomplete" ]
    [ "$(_out walks)" = "0" ]
}

@test "UI monkey: the budget line alone is no completion" {
    STUB_UI=budgetabort run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "incomplete" ]
}

@test "UI monkey: an instance that exits 0 before the result is a finding of kind quit, any other exit a crash" {
    STUB_UI=quit0 run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "quit" ]
    [ "$(_out walks)" = "0" ]
    : > "$GITHUB_OUTPUT"
    STUB_UI=died3 run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "crash" ]
    : > "$GITHUB_OUTPUT"
    STUB_UI=quit0asan run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "crash" ]
}

# The process list is Windows-only (cygpath + powershell.exe). These stand-ins make it say that
# nothing ran before the walk and one process, 520, is there every time afterwards.
_app_never_exits() {
    mkdir -p "$BATS_TEST_TMPDIR/winbin"
    cat > "$BATS_TEST_TMPDIR/winbin/cygpath" <<'SH'
#!/usr/bin/env bash
case "$1" in -m|-w) printf '%s\n' "$2" ;; *) echo 'C:\fake\app' ;; esac
SH
    cat > "$BATS_TEST_TMPDIR/winbin/powershell.exe" <<'SH'
#!/usr/bin/env bash
n=$(( $(cat "$BATS_TEST_TMPDIR/ps.count" 2>/dev/null || echo 0) + 1 ))
echo "$n" > "$BATS_TEST_TMPDIR/ps.count"
[ "$n" -eq 1 ] && exit 0
case "${STUB_LIST:-ok}" in
    broken) exit 1 ;;
    once) [ "$n" -gt 2 ] || exit 1; exit 0 ;; # one listing fails, then the app is gone
esac
echo "520"
SH
    # Stands in for the Python that runs write-minidump.py <script> --pid <id> --out <file>.
    cat > "$BATS_TEST_TMPDIR/winbin/fakepython" <<'SH'
#!/usr/bin/env bash
echo "dump args=$*" >> "$BATS_TEST_TMPDIR/ui.calls"
case "${STUB_DUMP:-refused}" in
    ok) echo MDMP > "${*: -1}"; exit 0 ;;
    slow) sleep 30 ;;
    *) echo "write-minidump: OpenProcess failed for pid 520 (error 0x00000005: Access is denied.)" >&2
       echo '{"ok":true} ui-monkey: completed 0 steps'; exit 1 ;;
esac
SH
    chmod +x "$BATS_TEST_TMPDIR/winbin/"*
    # Stands in for the Windows SDK debugger.
    cat > "$BATS_TEST_TMPDIR/winbin/fakecdb" <<'SH'
#!/usr/bin/env bash
echo "cdb args=$*" >> "$BATS_TEST_TMPDIR/ui.calls"
echo " # Call Site"; echo "00 Smatchet!RunRenderLoop"
echo '{"ok":false} ui-monkey: completed 0 steps'
exit "${STUB_CDB_RC:-0}"
SH
    chmod +x "$BATS_TEST_TMPDIR/winbin/fakecdb"
    export UI_MONKEY_CDB=fakecdb
    export UI_MONKEY_PYTHON=fakepython
    export PATH="$BATS_TEST_TMPDIR/winbin:$PATH"
    export UI_MONKEY_EXIT_SECS=1 UI_MONKEY_DUMP_DIR="$BATS_TEST_TMPDIR/dumps"
}

@test "UI monkey: an app that has not exited after a passed walk is kind hung, and its minidump is kept" {
    _app_never_exits
    STUB_DUMP=ok STUB_UI=slowexit run bash "$UI_SOAK" --exe ./app
    [[ "$output" == *"had not exited 1 s after the walk"* ]]
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "hung" ]
    [ "$(_out walks)" = "0" ]
    [ -f "$BATS_TEST_TMPDIR/dumps/smatchet-hang-520.dmp" ]
    [ "$(_out dump)" = "$BATS_TEST_TMPDIR/dumps/smatchet-hang-520.dmp" ]
    [[ "$(_out dump_note)" == "minidump of pid 520:"* ]]
    grep -q -- "write-minidump.py --pid 520 --out $BATS_TEST_TMPDIR/dumps/smatchet-hang-520.dmp" "$BATS_TEST_TMPDIR/ui.calls"
}

@test "UI monkey: an app that refused to quit and is gone passes, and is counted" {
    STUB_UI=refused run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    [ "$(_out finding)" = "0" ]
    [ "$(_out refused_quits)" = "1" ]
    [[ "$output" == *"refused app.quit in walk 1"* ]]
}

@test "UI monkey: an app that refused to quit and is still running is kind hung" {
    _app_never_exits
    STUB_DUMP=ok STUB_UI=refused run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "hung" ]
    [ "$(_out refused_quits)" = "1" ]
    [ -f "$BATS_TEST_TMPDIR/dumps/smatchet-hang-520.dmp" ]
}

@test "UI monkey: the CLI still prints the lines the soak script looks for" {
    local cli="$REPO_ROOT/Source/Standalone"
    grep -q '\[spawn\] WARN: app.quit was refused (' "$cli/CliSpawn.cpp"
    grep -q '\[spawn\] WARN: could not stop the ephemeral instance' "$cli/CliSpawn.cpp"
    grep -q '"SMATCHET_SPAWN_KEEP_REFUSING_APP"' "$cli/CliSpawn.cpp"
    grep -q 'still shutting down after' "$cli/CliDispatch.cpp"
    # Both ways a walk can time out (no answer to the call, no result in time) leave a refusing app to the script.
    [ "$(grep -c 'QuitTimedOutChild(cli, child);' "$cli/CliDispatch.cpp")" -eq 2 ]
}

@test "UI monkey: where the script cannot end the app itself, the CLI still stops one that refuses to quit" {
    # No process list on this machine at all.
    if ! command -v cygpath >/dev/null 2>&1; then
        STUB_UI=timeoutrefused run bash "$UI_SOAK" --exe ./app
        [ "$status" -eq 1 ]
        [[ "$output" == *"app.quit was refused (HTTP 401); stopping the ephemeral instance"* ]]
        [[ "$output" != *"is left running"* ]]
    fi
    # Windows, and the list cannot be read before the walk.
    _app_never_exits
    printf '#!/usr/bin/env bash\nexit 1\n' > "$BATS_TEST_TMPDIR/winbin/powershell.exe"
    STUB_UI=timeoutrefused run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [[ "$output" == *"app.quit was refused (HTTP 401); stopping the ephemeral instance"* ]]
    [[ "$output" != *"is left running"* ]]
}

@test "UI monkey: the stacks of a hang dump are printed, and neither they nor a failing debugger change the verdict" {
    _app_never_exits
    for code in 0 1; do
        : > "$GITHUB_OUTPUT"; rm -f "$BATS_TEST_TMPDIR/ps.count"
        STUB_CDB_RC="$code" STUB_DUMP=ok STUB_UI=slowexit run bash "$UI_SOAK" --exe ./app
        [ "$status" -eq 1 ]
        [ "$(_out kind)" = "hung" ]
        [[ "$output" == *"00 Smatchet!RunRenderLoop"* ]]
    done
    [[ "$output" == *"cdb did not finish"* ]]
    grep -q -- "cdb args=-z .* -y .* -i .*System32 -c ~\*kc 40; q" "$BATS_TEST_TMPDIR/ui.calls"
}

@test "UI monkey: without the debugger the log says that no stacks are printed" {
    _app_never_exits
    UI_MONKEY_CDB="" STUB_DUMP=ok STUB_UI=slowexit run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "hung" ]
    [[ "$output" == *"no stacks: cdb.exe (Windows SDK debugger) is not on this machine"* ]]
}

@test "write-minidump.py: off Windows it exits 1 with the reason and leaves no file; bad arguments exit 2" {
    if command -v cygpath >/dev/null 2>&1; then skip "this case pins the answer off Windows"; fi
    run python3 "$REPO_ROOT/scripts/ci/write-minidump.py" --pid 520 --out "$BATS_TEST_TMPDIR/x.dmp"
    [ "$status" -eq 1 ]
    [[ "$output" == *"write-minidump: a minidump of another process needs Windows"* ]]
    [ ! -e "$BATS_TEST_TMPDIR/x.dmp" ]
    run python3 "$REPO_ROOT/scripts/ci/write-minidump.py" --pid 0 --out "$BATS_TEST_TMPDIR/x.dmp"
    [ "$status" -eq 2 ]
    run python3 "$REPO_ROOT/scripts/ci/write-minidump.py" --pid 520
    [ "$status" -eq 2 ]
}

@test "UI monkey: a run without the dump's Python says so and takes no dump" {
    _app_never_exits
    UI_MONKEY_PYTHON=no-such-python STUB_UI=slowexit run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "hung" ]
    [[ "$(_out dump_note)" == "no dump: taking one needs Windows (cygpath and no-such-python)" ]]
}

@test "UI monkey: a dump that fails or never finishes changes no verdict, whatever it prints, and says why" {
    _app_never_exits
    STUB_DUMP=refused STUB_UI=slowexit run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "hung" ]
    [ -z "$(_out dump)" ]
    [[ "$(_out dump_note)" == "no dump of pid 520 (exit 1: write-minidump: OpenProcess failed for pid 520 (error 0x00000005: Access is denied.)"* ]]
    : > "$GITHUB_OUTPUT"; rm -f "$BATS_TEST_TMPDIR/ps.count"
    UI_MONKEY_DUMP_SECS=1 STUB_DUMP=slow STUB_UI=slowexit run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "hung" ]
    [[ "$(_out dump_note)" == "no dump of pid 520 (exit 124:"* ]]
}

@test "UI monkey: a walk that timed out with the app still running is kind crash, and its minidump is kept" {
    _app_never_exits
    STUB_DUMP=ok STUB_UI=timeout run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "crash" ]
    [[ "$output" == *"the walk timed out and the app (pid 520) is still running"* ]]
    [ -f "$BATS_TEST_TMPDIR/dumps/smatchet-hang-520.dmp" ]
    [[ "$(_out dump_note)" == "minidump of pid 520:"* ]]
}

@test "UI monkey: an app that hangs and refuses to quit is left to the script, which dumps it at once" {
    _app_never_exits
    STUB_DUMP=ok STUB_UI=timeoutrefused run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "crash" ]
    [[ "$output" == *"is left running (pid 520)"* ]]
    [[ "$output" == *"the walk timed out and the app (pid 520) is still running"* ]] # not after the wait for an exit
    [ "$(_out refused_quits)" = "0" ] # that counts the ones the CLI stopped
    [ -f "$BATS_TEST_TMPDIR/dumps/smatchet-hang-520.dmp" ]
}

@test "UI monkey: a walk whose parent was ended by the time bound (124, 137) also leaves a minidump of the app" {
    _app_never_exits
    for code in 124 137; do
        : > "$GITHUB_OUTPUT"; rm -rf "$BATS_TEST_TMPDIR/ps.count" "$BATS_TEST_TMPDIR/dumps"
        STUB_DUMP=ok STUB_UI="killed$code" run bash "$UI_SOAK" --exe ./app
        [ "$status" -eq 1 ]
        [ "$(_out kind)" = "crash" ]
        [ "$(_out rc)" = "$code" ]
        [[ "$output" == *"the walk timed out and the app (pid 520) is still running"* ]]
        [ -f "$BATS_TEST_TMPDIR/dumps/smatchet-hang-520.dmp" ]
        [[ "$(_out dump_note)" == "minidump of pid 520:"* ]]
    done
}

@test "UI monkey: when the process list cannot be read, the log and the outputs say why there is no dump" {
    _app_never_exits
    for how in timeout slowexit; do
        : > "$GITHUB_OUTPUT"; rm -f "$BATS_TEST_TMPDIR/ps.count"
        STUB_LIST=broken STUB_DUMP=ok STUB_UI="$how" run bash "$UI_SOAK" --exe ./app
        [ "$status" -eq 1 ]
        [[ "$output" == *"could not be listed"* ]]
        [ "$(_out dump_note)" = "no dump: the processes started from this exe could not be listed" ]
        [ -z "$(_out dump)" ]
        if [ "$how" = timeout ]; then [ "$(_out kind)" = "crash" ]; else [ "$(_out kind)" = "hung" ]; fi
    done
}

@test "UI monkey: one listing that fails while the app exits is not a finding" {
    _app_never_exits
    UI_MONKEY_EXIT_SECS=30 STUB_LIST=once STUB_UI=slowexit run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    [ "$(_out finding)" = "0" ]
    [ "$(cat "$BATS_TEST_TMPDIR/ps.count")" -ge 3 ]
}

@test "UI monkey: a failed walk or a sanitizer report keeps kind crash when the app also does not exit" {
    _app_never_exits
    for how in slowexitfailed slowexitasan; do
        : > "$GITHUB_OUTPUT"; rm -f "$BATS_TEST_TMPDIR/ps.count"
        STUB_DUMP=ok STUB_UI="$how" run bash "$UI_SOAK" --exe ./app
        [ "$status" -eq 1 ]
        [ "$(_out kind)" = "crash" ]
    done
}

@test "UI monkey: a sanitizer report in the output or the child log is kind crash although the counts are clean" {
    for how in asan ubsan; do
        : > "$GITHUB_OUTPUT"
        STUB_UI="$how" run bash "$UI_SOAK" --exe ./app
        [ "$status" -eq 1 ]
        [ "$(_out kind)" = "crash" ]
        [ "$(_out walks)" = "0" ]
        [[ "$output" == *"a sanitizer report is in the walk's output"* ]]
    done
}

@test "UI monkey: the words runtime error outside a sanitizer's file:line:col line are not a report" {
    STUB_UI=luaerror run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    [ "$(_out walks)" = "1" ]
}

@test "UI monkey: a child-log path that ends in a carriage return is still read" {
    STUB_UI=crlf run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    [ "$(_out steps)" = "300" ]
}

@test "UI monkey: a clean answer from an instance the CLI did not start is kind harness, not a pass" {
    STUB_UI=foreign run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "harness" ]
    [ "$(_out walks)" = "0" ]
    [[ "$output" == *"did not start its own instance"* ]]
}

@test "UI monkey: an inherited MCP endpoint is not passed on to the app" {
    cat >> app <<'SH'
echo "endpoint=${SMATCHET_MCP_HOST:-}${SMATCHET_MCP_PORT:-}" >> "$BATS_TEST_TMPDIR/ui.calls"
SH
    SMATCHET_MCP_HOST=10.0.0.9 SMATCHET_MCP_PORT=7 run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 0 ]
    grep -qx "endpoint=" ui.calls
}

@test "UI monkey: a zero-match is kind harness; a failed test, a timeout envelope, a dead parent or no output is kind crash" {
    STUB_UI=nomatch run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out kind)" = "harness" ]
    for how in failed timeout died mute; do
        : > "$GITHUB_OUTPUT"
        STUB_UI="$how" run bash "$UI_SOAK" --exe ./app
        [ "$status" -eq 1 ]
        [ "$(_out finding)" = "1" ]
        [ "$(_out kind)" = "crash" ]
        [ "$(_out walks)" = "0" ]
    done
}

@test "UI monkey: a finding in a later walk stops there, names that walk's seed and counts only the clean walks" {
    UI_MONKEY_WALKS=5 STUB_UI=timeout STUB_UI_AT=3 UI_MONKEY_SEED_BASE=9 run bash "$UI_SOAK" --exe ./app
    [ "$status" -eq 1 ]
    [ "$(_out walks)" = "2" ]
    [ "$(_out steps)" = "5000" ]
    [ "$(_out kind)" = "crash" ]
    [ "$(wc -l < ui.calls)" -eq 3 ]
    [ "seed=$(_out seed)" = "$(sed -n '3s/ .*//p' ui.calls)" ]
}

@test "UI monkey: bad sizes, a step count the test would ignore, or a fixed seed with several walks are usage errors" {
    run bash "$UI_SOAK"; [ "$status" -eq 2 ]
    run bash "$UI_SOAK" --exe ./absent; [ "$status" -eq 2 ]
    UI_MONKEY_WALKS=0 run bash "$UI_SOAK" --exe ./app; [ "$status" -eq 2 ]
    UI_MONKEY_STEPS=1000000 run bash "$UI_SOAK" --exe ./app; [ "$status" -eq 2 ]
    UI_MONKEY_STEPS=abc run bash "$UI_SOAK" --exe ./app; [ "$status" -eq 2 ]
    UI_MONKEY_SEED=0 run bash "$UI_SOAK" --exe ./app; [ "$status" -eq 2 ]
    UI_MONKEY_SEED=4294967296 run bash "$UI_SOAK" --exe ./app; [ "$status" -eq 2 ]
    UI_MONKEY_SEED=5 UI_MONKEY_WALKS=2 run bash "$UI_SOAK" --exe ./app; [ "$status" -eq 2 ]
    UI_MONKEY_WALK_SECS=300 run bash "$UI_SOAK" --exe ./app; [ "$status" -eq 2 ]
    [ ! -s "$GITHUB_OUTPUT" ]
}
