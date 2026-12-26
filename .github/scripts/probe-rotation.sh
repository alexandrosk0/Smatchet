#!/usr/bin/env bash
# Temporary probe. 1: which package turns auto-rotate on after boot. 2: the smoke's own
# turn logic, old and new, when auto-rotate comes on during the first turn.
set -uo pipefail
echo "== who writes accelerometer_rotation after boot (changes only)"
# shellcheck disable=SC2016
timeout 15 adb shell 'while :; do echo "$(date +%T) $(dumpsys settings | grep -m1 "name:accelerometer_rotation ")"; done' | tr -d '\r' | awk '{t=$1; $1=""; if ($0 != p) print t $0; p=$0}'
export SMATCHET_APK_PATH=unused
adb shell am start -W -a android.settings.SETTINGS
for v in old new; do
    # Everything up to the first top-level action: settings and functions only.
    sed '/^echo "==> waiting for device/,$d' ".github/scripts/smoke-$v.sh" > "$RUNNER_TEMP/functions-$v.sh"
    (
        # shellcheck disable=SC1090
        source "$RUNNER_TEMP/functions-$v.sh"
        set +e
        PKG=com.android.settings
        # shellcheck disable=SC2034
        ACT="$PKG/"
        pid="$(app_pid)"
        adb shell settings put system accelerometer_rotation 0
        (sleep 3; adb shell settings put system accelerometer_rotation 1) & # inside the first turn's 5 s settle
        if turn_to 0 port "$pid" && turn_to 1 land "$pid" && turn_to 0 port "$pid"; then r=PASS; else r=FAIL; fi
        echo "PROBE $v: $r"
        wait
    )
done
exit 0
