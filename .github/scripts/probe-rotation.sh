#!/usr/bin/env bash
# Temporary probe: who undoes accelerometer_rotation=0 shortly after boot?
set -uo pipefail
T0=$SECONDS
adb logcat -c
adb shell 'while :; do echo "S $(date +%T.%N | cut -c1-12) acc=$(settings get system accelerometer_rotation) usr=$(settings get system user_rotation) $(dumpsys window displays | grep -m1 -o "mUserRotationMode=[A-Z_]*") $(dumpsys window displays | grep -m1 -o "mUserRotation=ROTATION_[0-9]*")"; sleep 0.15; done' > sampler.txt 2>&1 &
who() { echo "-- $1"; adb shell dumpsys settings | grep -aE 'name:(accelerometer_rotation|user_rotation) ' | tr -d '\r'; }
who "at start"
sleep "${LOCK_AT:-4}"
adb shell am start -a android.settings.SETTINGS
echo "LOCK at $(adb shell date +%T.%N)"
adb shell settings put system accelerometer_rotation 0
adb shell settings put system user_rotation 0
sleep 6
who "6 s after the lock"
echo "LAND at $(adb shell date +%T.%N)"
adb shell settings put system user_rotation 1
sleep 12
who "12 s after land"
adb shell dumpsys window displays | grep -aE -A14 'DisplayRotation|mCurrentRotation|mRotation=' | head -50
echo "RELOCK at $(adb shell date +%T.%N)"
adb shell settings put system accelerometer_rotation 0
sleep 4
who "after a second lock"
kill %1
echo "== samples, changes only"
awk '{k=$3" "$4" "$5" "$6; if (k!=p) print; p=k} END{print "last:", $0}' sampler.txt
echo "== settings history"
adb shell dumpsys settings | grep -aiE 'accelerometer_rotation|user_rotation' | tail -20
echo "== logcat"
adb logcat -d -v time | grep -aiE 'rotation|orientation|setupwizard|sdksetup|provision|SettingsProvider|BOOT_COMPLETED|Start proc' | cut -c1-220 | tail -150
exit 0
