#!/usr/bin/env bats
#
# release_package_contents.bats — what a release package holds beside its exe, and where
# the Unreal plugin installer accepts a project.
#
# System under test: the staging functions of scripts/publish/release-github.sh (lifted out by
# name, because sourcing that script runs a release), the [Files] section of the Inno Setup
# script, THIRD_PARTY_LICENSES.md, and scripts/publish/install-unreal-plugin.sh. The end-to-end
# check over real zips is scripts/publish/test-release-smoke.sh (Windows only).
#
# Bucket A (CLI) per AGENTS.md § Verification automation. Zero manual steps.

setup() {
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    cd "$REPO_ROOT" || return 1
    RELEASE_SH="$REPO_ROOT/scripts/publish/release-github.sh"
    BUILD="$BATS_TEST_TMPDIR/build"
    STAGE="$BATS_TEST_TMPDIR/stage"
    mkdir -p "$BUILD"
    : > "$BUILD/Smatchet.exe"
    printf 'font' > "$BUILD/fa-solid-900.ttf"
}

_extract_fn() {
    local body
    body="$(sed -n "/^$1() {\$/,/^}\$/p" "$RELEASE_SH")"
    [ -n "$body" ] || { echo "could not extract $1() — test is stale, update it" >&2; return 1; }
    printf '%s\n' "$body"
}

# Stages a portable package from $BUILD into $STAGE with the script's own functions; only the exe
# lookup and the zip step are stand-ins. $1: the third-party notices file.
_stage_portable() {
    local harness fn
    harness='
set -euo pipefail
die() { echo "release-github: $*" >&2; exit 1; }
standalone_exe_path() { printf "%s\n" "$1/$2"; }
compress_directory() { :; }
SIGN=0
PYTHON=python3
abs_path() { printf "%s\n" "$1"; }
'
    for fn in new_clean_directory copy_if_present copy_legal_notices copy_standalone_runtime_payload \
              new_standalone_portable_zip; do
        harness+="$(_extract_fn "$fn")"$'\n' || return 1
    done
    REPO_ROOT="$REPO_ROOT" LICENSE_PATH="$REPO_ROOT/LICENSE" README_PATH="$REPO_ROOT/README.md" THIRD_PARTY_LICENSES_PATH="$1" \
        bash -c "$harness"'new_standalone_portable_zip "$1" "$2" Smatchet.exe "$2.zip"' _ "$BUILD" "$STAGE"
}

@test "a package holds the Lua scripts when the build's Scripts folder is a link (#3288)" {
    ln -s "$REPO_ROOT/scripts" "$BUILD/Scripts"
    run _stage_portable "$REPO_ROOT/THIRD_PARTY_LICENSES.md"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    for name in Automation.lua LuaRecorderFuzz.lua RunLua.lua SmatchetHooks.lua; do
        [ -f "$STAGE/Scripts/$name" ] || { echo "missing $name"; ls -R "$STAGE"; false; }
    done
    # Only the scripts and the art: the source folder also holds dev/ and publish/.
    [ ! -e "$STAGE/Scripts/dev" ]
}

@test "a package holds the third-party notices, and none is made without them (#3304)" {
    mkdir "$BUILD/Scripts"
    run _stage_portable "$REPO_ROOT/THIRD_PARTY_LICENSES.md"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    cmp THIRD_PARTY_LICENSES.md "$STAGE/THIRD_PARTY_LICENSES.md"
    cmp LICENSE "$STAGE/LICENSE"

    run _stage_portable "$BATS_TEST_TMPDIR/no-such-file"
    [ "$status" -ne 0 ]
    [[ "$output" == *"no-such-file"* ]]
}

@test "a package holds the icon font, and none is made without it (#3024)" {
    mkdir "$BUILD/Scripts"
    run _stage_portable "$REPO_ROOT/THIRD_PARTY_LICENSES.md"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    cmp "$BUILD/fa-solid-900.ttf" "$STAGE/fa-solid-900.ttf"

    rm "$BUILD/fa-solid-900.ttf"
    run _stage_portable "$REPO_ROOT/THIRD_PARTY_LICENSES.md"
    [ "$status" -ne 0 ]
    [[ "$output" == *"fa-solid-900.ttf"* ]]
}

@test "the Unreal plugin package gets the notices too" {
    grep -Fq 'copy_legal_notices "$PLUGIN_DEST"' "$RELEASE_SH"
}

@test "THIRD_PARTY_LICENSES.md names every dependency of the credits list" {
    local names name missing=""
    names="$(sed -n 's/^ *list(APPEND _deps "\([^|]*\)|.*/\1/p' cmake/SmatchetDepManifest.cmake)"
    [ "$(printf '%s\n' "$names" | wc -l)" -ge 10 ]
    while IFS= read -r name; do
        grep -Eq "^(## |- \*\*)$name" THIRD_PARTY_LICENSES.md || missing+="$name; "
    done <<<"$names"
    [ -z "$missing" ] || { echo "no notice for: $missing"; false; }
    grep -Fq "SIL OPEN FONT LICENSE" THIRD_PARTY_LICENSES.md
}

@test "the installer never overwrites or deletes the Lua scripts a user can edit (#3288)" {
    local iss="scripts/publish/installer/SmatchetStandalone.iss" all scripts
    all="$(grep -F 'Source: "{#MySourceDir}\*"' "$iss")"
    scripts="$(grep -F 'Source: "{#MySourceDir}\Scripts\*.lua"' "$iss")"
    [[ "$all" == *'Excludes: "\Scripts\*.lua"'* ]]
    [[ "$scripts" == *onlyifdoesntexist* ]]
    [[ "$scripts" == *uninsneveruninstall* ]]
}

@test "the uninstaller holds every Lua script open before it works through its log (#3449)" {
    # Read from the installer script: what the upgrade matrix proves with real installers, pinned
    # where every pull request runs. A held file cannot be deleted, so the scripts an old uninstall
    # log still names stay.
    local iss="$BATS_TEST_TMPDIR/installer.iss" step
    # Without Pascal comments, so a line that was commented out is not found.
    python3 - scripts/publish/installer/SmatchetStandalone.iss > "$iss" <<'EOF'
import re, sys
text = open(sys.argv[1], encoding="utf-8-sig").read()
code = text[text.index("[Code]"):]
# A string is kept as it is: '{app}' is not a comment.
print(re.sub(r"('(?:[^'\n]|'')*')|\{[^}]*\}|\(\*.*?\*\)|//[^\n]*", lambda found: found.group(1) or "", code, flags=re.S))
EOF
    grep -Fxq "  Dir := ExpandConstant('{app}\Scripts\');" "$iss"
    grep -Fxq "  if not FindFirst(Dir + '*.lua', Found) then" "$iss"
    grep -Fxq '          HeldScripts[Count] := TFileStream.Create(Dir + Found.Name, fmOpenRead or fmShareDenyNone);' "$iss"
    # A script that cannot be held ends the uninstall before anything is removed.
    grep -A12 -F 'HeldScripts[Count] := TFileStream.Create(' "$iss" | grep -Eq '^ +Abort;$'
    # It happens at the step before the first entry of the log, and the files are let go afterwards.
    step="$(grep -A7 -F 'procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);' "$iss" | tr -s ' \n' ' ')"
    [[ "$step" == *'begin if CurUninstallStep = usUninstall then HoldScripts else if CurUninstallStep = usPostUninstall then ReleaseScripts; end;'* ]] || { echo "$step"; false; }
}

@test "the Unreal plugin installs into a project reached through a symbolic link (#3290)" {
    mkdir -p "$BATS_TEST_TMPDIR/real" "$BATS_TEST_TMPDIR/plugin"
    : > "$BATS_TEST_TMPDIR/real/Game.uproject"
    : > "$BATS_TEST_TMPDIR/plugin/SmatchetImGuiPlugin.uplugin"
    ln -s real "$BATS_TEST_TMPDIR/proj"
    run bash scripts/publish/install-unreal-plugin.sh \
        --plugin-root "$BATS_TEST_TMPDIR/plugin" --project-root "$BATS_TEST_TMPDIR/proj"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ -f "$BATS_TEST_TMPDIR/real/Plugins/SmatchetImGuiPlugin/SmatchetImGuiPlugin.uplugin" ]
}
