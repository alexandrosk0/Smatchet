#!/usr/bin/env bats
#
# mobile_emulator_smoke.bats: the pass and fail rules of
# .github/scripts/mobile-emulator-smoke.sh against a stub `adb`. The real lane
# (mobile-emulator-smoke.yml) needs an emulator; these cases show that each leg
# can fail, which a green lane cannot.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SCRIPT="$REPO_ROOT/.github/scripts/mobile-emulator-smoke.sh"
    export STUB_STATE="$BATS_TEST_TMPDIR"
    export SMATCHET_APK_PATH="$BATS_TEST_TMPDIR/app.apk"
    # Long budgets: a case that expects a pass must not depend on how fast this machine
    # is. The script counts whole seconds, so a budget of 1 s can end after a few
    # milliseconds. The cases that expect a timeout set a short one.
    export SMATCHET_SMOKE_TIMEOUT_S=60 SMATCHET_ROTATE_TIMEOUT_S=60 SMATCHET_ROTATE_SETTLE_S=0 SMATCHET_PID_RETRY_S=0
    export STUB_MARKER="ImGui ready" STUB_CRASH_ON="" STUB_RESTART_ON="" STUB_IGNORE_ROTATION="" STUB_PID_FAILS=""
    export STUB_AUTO_ROTATE_AT="" # the turns (1 2 3) right after which the system turns auto-rotate on
    echo 1 > "$STUB_STATE/rotation" # the device starts in landscape
    echo 0 > "$STUB_STATE/auto_rotate"
    echo 4242 > "$STUB_STATE/pid"

    mkdir -p "$BATS_TEST_TMPDIR/bin"
    cat > "$BATS_TEST_TMPDIR/bin/adb" <<'STUB'
#!/usr/bin/env bash
echo "$*" >> "$STUB_STATE/calls"
case "$*" in
    "shell getprop sys.boot_completed") printf '1\r\n' ;;
    "shell pidof "*)
        n=$(($(cat "$STUB_STATE/pidofs" 2>/dev/null || echo 0) + 1))
        echo "$n" > "$STUB_STATE/pidofs"
        case " $STUB_PID_FAILS " in *" $n "*) exit 1 ;; esac
        printf '%s\r\n' "$(cat "$STUB_STATE/pid")"
        ;;
    "logcat -d -s "*) printf 'I Smatchet: Core booted\r\nI Smatchet: %s\r\n' "$STUB_MARKER" ;;
    "shell settings get system accelerometer_rotation") printf '%s\r\n' "$(cat "$STUB_STATE/auto_rotate")" ;;
    "shell settings put system accelerometer_rotation "*) echo "${*: -1}" > "$STUB_STATE/auto_rotate" ;;
    "shell settings put system user_rotation "*)
        r="${*: -1}"
        [ -n "$STUB_IGNORE_ROTATION" ] || echo "$r" > "$STUB_STATE/rotation"
        # The first turn is only the reset to portrait; a crash is staged on a real one.
        [ "$STUB_CRASH_ON" != "$r" ] || [ "$(grep -c user_rotation "$STUB_STATE/calls")" -lt 2 ] || : > "$STUB_STATE/pid"
        [ "$STUB_RESTART_ON" != "$r" ] || echo 5151 > "$STUB_STATE/pid"
        case " $STUB_AUTO_ROTATE_AT " in
            *" all "* | *" $(grep -c user_rotation "$STUB_STATE/calls") "*) echo 1 > "$STUB_STATE/auto_rotate" ;;
        esac
        ;;
    "shell dumpsys activity activities")
        # The launcher stays in portrait: only the app's own record counts.
        printf '  mGlobalConfiguration={1.0 en-US ldltr sw411dp 420dpi nrml long port finger}\r\n'
        printf '    * Hist #0: ActivityRecord{1a u0 com.smatchet.mobile/.SmatchetActivity t5}\r\n'
        # With auto-rotate on, the emulator's upright sensor decides: portrait.
        if [ "$(cat "$STUB_STATE/auto_rotate")" = 0 ] && [ "$(cat "$STUB_STATE/rotation")" = 1 ]; then o=land; else o=port; fi
        printf '      CurrentConfiguration={1.0 en-US ldltr sw411dp 420dpi nrml long %s finger}\r\n' "$o"
        printf '    * Hist #0: ActivityRecord{2b u0 com.android.launcher3/.Launcher t1}\r\n'
        printf '      CurrentConfiguration={1.0 en-US ldltr sw411dp 420dpi nrml long port finger}\r\n'
        ;;
esac
exit 0
STUB
    chmod +x "$BATS_TEST_TMPDIR/bin/adb"
    PATH="$BATS_TEST_TMPDIR/bin:$PATH"
}

@test "first frame, then landscape and back, passes and turns the screen both ways" {
    run bash "$SCRIPT"
    [ "$status" -eq 0 ]
    [[ "$output" == *"alive (pid 4242) in land"* ]]
    [[ "$output" == *"alive (pid 4242) in port"* ]]
    [[ "$output" == *"PASS: first frame, landscape and back to portrait"* ]]
    grep -qx "shell settings put system accelerometer_rotation 0" "$STUB_STATE/calls"
    # Portrait first, whatever the device started in, so that both later turns are real.
    [ "$(grep -o 'user_rotation .' "$STUB_STATE/calls" | tr -dc '01')" = 010 ]
}

@test "a crash on the turn to landscape fails and prints the crash buffer" {
    STUB_CRASH_ON=1 run bash "$SCRIPT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"did not survive the turn to land (pid 4242, now 'none')"* ]]
    [[ "$output" == *"recent crash buffer"* ]]
    [[ "$output" != *"PASS"* ]]
}

@test "a crash on the turn back to portrait fails" {
    STUB_CRASH_ON=0 run bash "$SCRIPT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"did not survive the turn to port"* ]]
    [[ "$output" != *"PASS"* ]]
}

@test "an app that was restarted under a new pid counts as a crash" {
    STUB_RESTART_ON=1 run bash "$SCRIPT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"(pid 4242, now '5151')"* ]]
}

@test "a turn the app never receives fails instead of passing untested" {
    echo 0 > "$STUB_STATE/rotation"
    SMATCHET_ROTATE_TIMEOUT_S=1 STUB_IGNORE_ROTATION=1 run bash "$SCRIPT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"never got the land orientation"* ]]
    [[ "$output" == *"CurrentConfiguration"* ]]
}

@test "no first frame still fails, before any turn" {
    SMATCHET_SMOKE_TIMEOUT_S=2 STUB_MARKER="nothing yet" run bash "$SCRIPT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"timed out after 2s"* ]]
    ! grep -q user_rotation "$STUB_STATE/calls"
}

@test "failed pid reads during a turn that never came do not make it pass" {
    echo 0 > "$STUB_STATE/rotation"
    SMATCHET_ROTATE_TIMEOUT_S=1 STUB_IGNORE_ROTATION=1 STUB_PID_FAILS="3 4 5" run bash "$SCRIPT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"turning the screen to land"* ]] # reads 1 and 2 belong to the start and the reset
    [[ "$output" != *"PASS"* ]]
}

@test "one failed pid read does not turn a healthy app red" {
    STUB_PID_FAILS="2 4" run bash "$SCRIPT"
    [ "$status" -eq 0 ]
    [[ "$output" == *"PASS: first frame, landscape and back to portrait"* ]]
}

# The emulator turns auto-rotate on 1 to 2 seconds after it reports "Boot completed".
# A run that had set its lock before that never got landscape.
@test "auto-rotate coming on after the reset to portrait does not stop the turn to landscape" {
    STUB_AUTO_ROTATE_AT=1 run bash "$SCRIPT"
    [ "$status" -eq 0 ]
    [[ "$output" == *"alive (pid 4242) in land"* ]]
}

@test "auto-rotate coming on during the turn to landscape is locked again" {
    STUB_AUTO_ROTATE_AT=2 run bash "$SCRIPT"
    [ "$status" -eq 0 ]
    [[ "$output" == *"auto-rotate came on; locking the rotation again"* ]]
    [[ "$output" == *"alive (pid 4242) in land"* ]]
}

@test "a lock that never holds fails at the deadline and shows the rotation settings" {
    # 6 s leaves room for several new locks, on a slow machine too: none of them may move the deadline.
    SMATCHET_ROTATE_TIMEOUT_S=6 STUB_AUTO_ROTATE_AT=all run timeout 60 bash "$SCRIPT"
    [ "$status" -eq 1 ]
    [ "$(grep -c "locking the rotation again" <<<"$output")" -ge 2 ]
    [[ "$output" == *"never got the land orientation"* ]]
    [[ "$output" == *"accelerometer_rotation=1"* ]]
    [[ "$output" != *"PASS"* ]]
}

@test "an app that ignores the turn fails even though the rotation stays locked" {
    echo 0 > "$STUB_STATE/rotation"
    SMATCHET_ROTATE_TIMEOUT_S=1 STUB_IGNORE_ROTATION=1 run bash "$SCRIPT"
    [ "$status" -eq 1 ]
    [[ "$output" == *"accelerometer_rotation=0"* ]]
    [[ "$output" != *"locking the rotation again"* ]]
}
