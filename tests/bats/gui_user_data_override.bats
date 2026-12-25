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
[ "$(uname -s)" != Darwin ] || platform="$HOME/Library/Application Support/Smatchet"
dir="${SMATCHET_USER_DATA:-$platform}"
import=1
[ -z "${SMATCHET_USER_DATA:-}" ] || import=0
case "$STUB_MODE" in
    ignores-override) dir="$platform" ;;
    imports-older) import=1 ;;
    no-window) exit 0 ;;
    ascii-only) case "$dir" in *[!\ -~]*) echo "cannot save" >&2; exit 1 ;; esac ;;
    crashes) echo 'boot went wrong' >"$SMATCHET_DEBUG_LOG"; echo '[fps-measure] frames=9'; exit 139 ;;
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

@test "a launch that honours SMATCHET_USER_DATA passes" {
    STUB_MODE=ok run bash "$DRIVER"
    [ "$status" -eq 0 ]
    [[ "$output" == *"Passed: 4  Failed: 0"* ]]
}

@test "a launch that ignores SMATCHET_USER_DATA fails (#3167)" {
    STUB_MODE=ignores-override run bash "$DRIVER"
    [ "$status" -eq 1 ]
    [[ "$output" == *"smatchet_config.json is not in override/override"* ]]
    [[ "$output" == *"files in override/platform/Smatchet, which this launch must not use"* ]]
}

@test "one stray file in the platform profile fails" {
    STUB_MODE=also-platform run bash "$DRIVER"
    [ "$status" -eq 1 ]
    [[ "$output" == *"override/platform/Smatchet/imgui.ini"* ]]
}

@test "a profile file missing from the override fails" {
    STUB_MODE=no-config run bash "$DRIVER"
    [ "$status" -eq 1 ]
    [[ "$output" == *"smatchet_config.json is not in override/override"* ]]
}

@test "importing an older cache into the override fails" {
    STUB_MODE=imports-older run bash "$DRIVER"
    [ "$status" -eq 1 ]
    [[ "$output" == *"(older-cache): older cache imported: yes, expected no"* ]]
    [[ "$output" == *"Passed: 3  Failed: 1"* ]]
}

@test "a launch that dies on a profile path outside ASCII fails (#3029)" {
    STUB_MODE=ascii-only LC_ALL=C run bash "$DRIVER"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Passed: 3  Failed: 1"* ]]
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
    [[ "$output" == *"boot went wrong"* ]]
}

@test "a missing binary is exit 2, not a pass" {
    SMATCHET_EXE="$FIX/none" run bash "$DRIVER"
    [ "$status" -eq 2 ]
}

@test "on macOS the platform profile is under Library/Application Support" {
    mkdir "$FIX/bin"
    printf '#!/usr/bin/env bash\necho Darwin\n' >"$FIX/bin/uname"
    chmod +x "$FIX/bin/uname"
    export PATH="$FIX/bin:$PATH"
    STUB_MODE=ok run bash "$DRIVER"
    [ "$status" -eq 0 ]
    [[ "$output" == *"Passed: 4  Failed: 0"* ]]
    STUB_MODE=also-platform run bash "$DRIVER"
    [ "$status" -eq 1 ]
    [[ "$output" == *"Application Support/Smatchet/imgui.ini"* ]]
}

@test "a portable build is refused before any launch" {
    printf '# comment\r\n  Portable\r\n' >"$FIX/smatchet_storage_mode.txt"
    STUB_MODE=ok run bash "$DRIVER"
    [ "$status" -eq 2 ]
    [[ "$output" == *"smatchet_storage_mode.txt puts this build in portable mode"* ]]
    [[ "$output" != *"launching the window"* ]]
}

@test "a build whose marker says shared still runs" {
    printf 'shared\n# or: portable\n' >"$FIX/smatchet_storage_mode.txt"
    STUB_MODE=ok run bash "$DRIVER"
    [ "$status" -eq 0 ]
}

@test "a portable build behind a symlink is refused too" {
    [ "$(uname -s)" = Linux ] || skip "only Linux resolves the exe path through symlinks"
    mkdir "$FIX/link"
    ln -s "$SMATCHET_EXE" "$FIX/link/Smatchet"
    printf 'portable\n' >"$FIX/smatchet_storage_mode.txt"
    SMATCHET_EXE="$FIX/link/Smatchet" STUB_MODE=ok run bash "$DRIVER"
    [ "$status" -eq 2 ]
    [[ "$output" != *"launching the window"* ]]
}

@test "a carriage return ends the word in the marker, as it does for the app" {
    printf 'portable\rshared\n' >"$FIX/smatchet_storage_mode.txt"
    STUB_MODE=ok run bash "$DRIVER"
    [ "$status" -eq 2 ]
    [[ "$output" != *"launching the window"* ]]
}
