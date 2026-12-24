#!/usr/bin/env bats
# tests/bats/gui_user_data_override.bats
# ----------------------------------------------------------------------------
# scripts/dev/test-gui-user-data-override.sh launches the real window, so its
# verdict on a real build comes from the `Bucket launch-smoke (Mesa GL)` lane.
# These cases run it on a stub exe instead: a driver that cannot fail is no
# check, so every way the app can use the wrong directory must turn it red.
#
# The stub writes the profile files a launch leaves behind, into the directory
# STUB_MODE picks.
# ----------------------------------------------------------------------------

bats_require_minimum_version 1.5.0

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    DRIVER="$REPO_ROOT/scripts/dev/test-gui-user-data-override.sh"
    FIX="$(mktemp -d)"
    export SMATCHET_EXE="$FIX/Smatchet" SMATCHET_ALLOW_STALE_EXE=1 DISPLAY=:stub
    cat >"$SMATCHET_EXE" <<'STUB'
#!/usr/bin/env bash
platform="$XDG_CONFIG_HOME/Smatchet"
dir="${SMATCHET_USER_DATA:-$platform}"
import=1
[ -z "${SMATCHET_USER_DATA:-}" ] || import=0
case "$STUB_MODE" in
    ignores-override) dir="$platform" ;;
    imports-older) import=1 ;;
    no-window) exit 0 ;;
    crashes) echo '[fps-measure] frames=9'; exit 139 ;;
esac
mkdir -p "$dir/crashes"
for f in smatchet_config.json imgui.ini Smatchet_LocalCache.sqlite crashes/session_log.txt; do echo x >"$dir/$f"; done
[ "$STUB_MODE" != also-platform ] || { mkdir -p "$platform"; echo x >"$platform/imgui.ini"; }
[ "$STUB_MODE" != no-config ] || rm "$dir/smatchet_config.json"
echo 'Logger file sink' >"$SMATCHET_DEBUG_LOG"
if [ "$import" = 1 ] && [ -f Smatchet_LocalCache.sqlite ]; then
    echo "LocalCacheLocationMigration: imported 'a' into 'b'" >>"$SMATCHET_DEBUG_LOG"
fi
echo '[fps-measure] frames=9'
STUB
    chmod +x "$SMATCHET_EXE"
}

teardown() { rm -rf "$FIX"; }

@test "today: a window launch that ignores SMATCHET_USER_DATA is what the driver expects" {
    STUB_MODE=ignores-override run bash "$DRIVER"
    [ "$status" -eq 0 ]
    [[ "$output" == *"Passed: 3  Failed: 0"* ]]
}

@test "a launch that never drew the window fails" {
    STUB_MODE=no-window run bash "$DRIVER"
    [ "$status" -eq 1 ]
    [[ "$output" == *"(override): the window did not draw"* ]]
}

@test "a launch that exits non-zero fails even after it drew" {
    STUB_MODE=crashes run bash "$DRIVER"
    [ "$status" -eq 1 ]
    [[ "$output" == *"exit 139"* ]]
}

@test "a missing binary is exit 2, not a pass" {
    SMATCHET_EXE="$FIX/none" run bash "$DRIVER"
    [ "$status" -eq 2 ]
}
