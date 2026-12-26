#!/usr/bin/env bash
# mobile-emulator-smoke.sh — WS5 item 18 boot smoke for the Android debug APK.
# (docs/plans/mobile-mvp-completion.md.)
#
# Runs INSIDE reactivecircus/android-emulator-runner (the emulator is already
# booted, adb is on PATH, and the repo is checked out). It installs the debug
# APK, launches the NativeActivity, and asserts the native shell reached
# first-frame readiness by polling logcat for the "ImGui ready" marker emitted
# by android_main.cpp (SLOG, tag "Smatchet"). It also notes the window-independent
# "Core booted" marker and fails if the process dies right after first frame.
# It then turns the screen to landscape and back: the activity handles orientation
# itself (AndroidManifest.xml configChanges), so the same process must live through
# both turns. This is the real Android window/surface path; the headless
# texture-guard lane covers the shared texture state only.
#
# BLOCKING, like every other check (see the workflow header).
#
# Inputs (env):
#   SMATCHET_APK_PATH        path to the built debug APK (required)
#   SMATCHET_SMOKE_TIMEOUT_S logcat poll budget in seconds (default 150)
#   SMATCHET_ROTATE_TIMEOUT_S budget for each turn to take effect (default 30)
#   SMATCHET_ROTATE_SETTLE_S  how long the app must live after a turn (default 5)
#   SMATCHET_PID_RETRY_S      pause before an empty pid is read again (default 1)
set -euo pipefail

PKG="com.smatchet.mobile"
ACT="${PKG}/.SmatchetActivity"
MARKER="ImGui ready"
BOOT_MARKER="Core booted"
TIMEOUT_S="${SMATCHET_SMOKE_TIMEOUT_S:-150}"
ROTATE_TIMEOUT_S="${SMATCHET_ROTATE_TIMEOUT_S:-30}"
ROTATE_SETTLE_S="${SMATCHET_ROTATE_SETTLE_S:-5}"
PID_RETRY_S="${SMATCHET_PID_RETRY_S:-1}"
APK="${SMATCHET_APK_PATH:?SMATCHET_APK_PATH must point at the built debug APK}"

# The app's pid, empty when it is not running. An empty answer is read again: a
# failed adb call looks the same as a dead process, and a crashed app stays gone.
app_pid() {
    local pid="" attempt
    for attempt in 1 2 3; do
        pid="$(adb shell pidof "$PKG" 2>/dev/null | tr -d '\r' || true)"
        [ -z "$pid" ] || break
        [ "$attempt" = 3 ] || sleep "$PID_RETRY_S"
    done
    printf '%s' "$pid"
}

dump_logs() {
    echo "---- last Smatchet logcat ----"
    adb logcat -d -s Smatchet:I 2>/dev/null | tr -d '\r' | tail -80 || true
    echo "---- recent crash buffer ----"
    adb logcat -d -b crash 2>/dev/null | tr -d '\r' | tail -40 || true
}

# The orientation the system server has for the app's activity: "land", "port", or
# empty when it cannot be read. It shows that the turn happened, not that the app
# has drawn since.
app_orientation() {
    adb shell dumpsys activity activities 2>/dev/null | tr -d '\r' |
        awk -v act="$ACT" '
            index($0, "* Hist") { ours = index($0, act) > 0 }
            ours && /CurrentConfiguration=/ {
                if (match($0, / (land|port) /)) { print substr($0, RSTART + 1, 4); exit }
            }' || true
}

# lock_rotation <0|1>: auto-rotate off and the screen in this rotation. With auto-rotate
# on, the emulator's upright sensor keeps the screen in portrait.
lock_rotation() {
    adb shell settings put system accelerometer_rotation 0
    adb shell settings put system user_rotation "$1"
}

auto_rotate() {
    adb shell settings get system accelerometer_rotation 2>/dev/null | tr -d '\r' || true
}

# turn_to <0|1> <port|land> <pid>: lock the rotation, then require both the new
# orientation and the same live process.
#
# The emulator turns auto-rotate on by itself 1 to 2 seconds after it reports "Boot
# completed", which can be after the first frame and undoes a lock set before it. So
# every turn sets the lock, and sets it again when auto-rotate came on. The app cannot
# hide behind this: it may not write system settings.
turn_to() {
    local rotation="$1" want="$2" pid="$3" deadline now
    echo "==> turning the screen to $want"
    lock_rotation "$rotation"
    deadline=$((SECONDS + ROTATE_TIMEOUT_S))
    # Only the orientation ends this wait, so no failed adb call can skip it.
    until [ "$(app_orientation)" = "$want" ]; do
        if [ "$SECONDS" -ge "$deadline" ]; then
            now="$(app_pid)"
            if [ "$now" != "$pid" ]; then
                report_dead "$want" "$pid" "$now"
                return 1
            fi
            echo "::error::the app never got the $want orientation within ${ROTATE_TIMEOUT_S}s"
            echo "---- rotation settings ----"
            echo "accelerometer_rotation=$(auto_rotate) (must be 0), user_rotation wanted: $rotation"
            echo "---- configurations in the activity dump ----"
            adb shell dumpsys activity activities 2>/dev/null | grep -E 'Hist #|Configuration' | head -20 || true
            dump_logs
            return 1
        fi
        if [ "$(auto_rotate)" = 1 ]; then
            echo "==> auto-rotate came on; locking the rotation again"
            lock_rotation "$rotation"
        fi
        sleep 1
    done
    sleep "$ROTATE_SETTLE_S"
    now="$(app_pid)"
    if [ "$now" != "$pid" ]; then
        report_dead "$want" "$pid" "$now"
        return 1
    fi
    echo "==> $PKG alive (pid $pid) in $want"
}

report_dead() {
    echo "::error::$PKG did not survive the turn to $1 (pid $2, now '${3:-none}')"
    dump_logs
}

echo "==> waiting for device + framework boot_completed"
adb wait-for-device
until [ "$(adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = "1" ]; do
    sleep 2
done

echo "==> uninstalling any stale $PKG (cached-AVD userdata may carry an older install)"
# The cached AVD's userdata can contain a previous run's install signed with THAT
# runner's auto-generated debug keystore — a different key than this run's APK, so
# a bare `install -r` fails INSTALL_FAILED_UPDATE_INCOMPATIBLE. Quick-boot used to
# hide this by rewinding the disk to the pre-install snapshot; the deterministic
# cold boot (-no-snapshot-load) exposes it. Uninstall-if-present keeps the install
# hermetic regardless of cache state; `|| true` — absent package is the clean case.
adb uninstall "$PKG" >/dev/null 2>&1 || true

echo "==> installing $APK"
# -t: debug APKs are stamped android:testOnly="true" by AGP, and adb rejects a
# testOnly package without it (INSTALL_FAILED_TEST_ONLY). Benign for a debug
# build; -t is the standard accept flag.
adb install -r -g -t "$APK"

echo "==> clearing logcat + launching $ACT"
adb logcat -c
adb shell am start -n "$ACT"

echo "==> polling logcat (tag Smatchet) up to ${TIMEOUT_S}s for first-frame marker: '$MARKER'"
deadline=$((SECONDS + TIMEOUT_S))
saw_boot=0
while [ "$SECONDS" -lt "$deadline" ]; do
    dump="$(adb logcat -d -s Smatchet:I 2>/dev/null | tr -d '\r')"
    if printf '%s\n' "$dump" | grep -qF "$BOOT_MARKER"; then
        saw_boot=1
    fi
    if printf '%s\n' "$dump" | grep -qF "$MARKER"; then
        echo "==> saw first-frame marker: '$MARKER'"
        [ "$saw_boot" = 1 ] && echo "==> window-independent '$BOOT_MARKER' marker also present"
        pid="$(app_pid)"
        if [ -n "$pid" ]; then
            echo "==> $PKG alive (pid $pid) and reached '$MARKER'"
            turn_to 0 port "$pid" || exit 1 # a known start: both turns below are real
            turn_to 1 land "$pid" || exit 1
            turn_to 0 port "$pid" || exit 1
            echo "==> PASS: first frame, landscape and back to portrait"
            exit 0
        fi
        echo "::error::reached '$MARKER' but $PKG is no longer running (crash after first frame)"
        printf '%s\n' "$dump" | tail -50
        exit 1
    fi
    sleep 3
done

echo "::error::timed out after ${TIMEOUT_S}s without seeing '$MARKER'"
dump_logs
exit 1
