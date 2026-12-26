#!/usr/bin/env bash
# Temporary probe: the smoke's own turn logic, old and new, against the Settings app,
# locking right after boot. No APK needed.
set -uo pipefail
src=".github/scripts/smoke-$SMOKE_VERSION.sh"
export SMATCHET_APK_PATH=unused
# Everything up to the first top-level action: settings and functions only.
sed '/^echo "==> waiting for device/,$d' "$src" > "$RUNNER_TEMP/functions.sh"
# shellcheck disable=SC1091
source "$RUNNER_TEMP/functions.sh"
set +e
PKG=com.android.settings
ACT="$PKG/"
adb shell am start -W -a android.settings.SETTINGS
pid="$(app_pid)"
echo "version=$SMOKE_VERSION pid=$pid auto-rotate before: $(adb shell settings get system accelerometer_rotation)"
[ "$SMOKE_VERSION" = new ] || adb shell settings put system accelerometer_rotation 0 # the old script set it once, here
if turn_to 0 port "$pid" && turn_to 1 land "$pid" && turn_to 0 port "$pid"; then echo "PROBE $SMOKE_VERSION: PASS"; else echo "PROBE $SMOKE_VERSION: FAIL"; fi
exit 0
