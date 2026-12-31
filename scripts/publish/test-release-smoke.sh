#!/usr/bin/env bash
# scripts/publish/test-release-smoke.sh — end-to-end smoke test over a staged
# release directory produced by scripts/publish/release-github.sh.
#
# Bash port of the retired test_release_smoke.ps1. Windows-only (validates PE
# version resources and runs the packaged installer), run from Git Bash.
#
# Expands every published asset, validates the version stamped into each one,
# exercises the light standalone's CLI surface, asserts the source zip excludes
# agent-only directories, then delegates to test-installer-smoke.sh for the
# install/uninstall round-trip. Prints a JSON summary on success.
#
# With --previous-release-dir it also compares each package's file list with the previous
# release (scripts/publish/package-contents.py), before anything is launched: v0.7.0 lost
# its Lua scripts between two releases and no check compared them. With --launch-packages
# it starts the full and the light app once each (`cmd app.version --spawn`), under whatever
# renderer the environment selects.
#
# Protocol described in scripts/publish/INSTALLER_SMOKE_TEST.md.

set -Eeuo pipefail
# A command that fails without a message of its own must still say where: without this, a
# `set -e` exit leaves a red job and nothing to act on.
trap 'echo "test-release-smoke: unexpected failure at line $LINENO (exit $?): $BASH_COMMAND" >&2' ERR

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

RELEASE_DIR=""
EXPECTED_VERSION=""
CHECK_INSTALLER_SIGNATURES=0
CLEAR_USER_DATA_BEFORE_INSTALL=0
KEEP_USER_DATA_AFTER_TEST=0
SKIP_LIGHT_STANDALONE=0
SKIP_UNREAL=0
SKIP_FAB_BUNDLE=0
SKIP_SOURCE_ZIP=0
LAUNCH_PACKAGES=0
REQUIRE_VALID_SIGNATURES=0
PREVIOUS_RELEASE_DIR=""
PREVIOUS_TAG=""
APPROVED_CHANGES="$SCRIPT_DIR/package-contents-approved.txt"

usage() {
    cat <<'EOF'
Usage: bash scripts/publish/test-release-smoke.sh --release-dir <dir> [options]

  --release-dir <dir>      Release root containing an assets/ directory (required)
  --expected-version <ver> Assert the version stamped into every asset
  --check-installer-signatures      Record Authenticode status during the installer test
  --clear-user-data-before-install  Delete %LOCALAPPDATA%\Smatchet before installing
  --keep-user-data-after-test       Leave user data in place when done
  --skip-light-standalone           Skip the light portable zip and its CLI checks
  --skip-unreal / --skip-fab-bundle / --skip-source-zip
                                    Skip a package the release was built without
  --previous-release-dir <dir>      Previous release's assets: compare each package's file list
  --previous-tag <tag>              Tag of that release (required with --previous-release-dir)
  --approved-changes <file>         Approved file-list changes (default: package-contents-approved.txt)
  --launch-packages                 Start the full and the light app once each
  --require-valid-signatures        Fail unless every shipped exe has a valid Authenticode signature
  -h, --help               Show this help
EOF
}

# `shift 2` fails WITHOUT shifting when the option value is missing; under
# `set -e` that aborts with no explanation. Reject it up front with a message.
need_value() {
    [ "$1" -ge 2 ] || { echo "$(basename "$0"): $2 requires a value" >&2; exit 2; }
}

while [ $# -gt 0 ]; do
    case "$1" in
        --release-dir)        need_value $# "$1"; RELEASE_DIR="$2"; shift 2 ;;
        --release-dir=*)      RELEASE_DIR="${1#*=}"; shift ;;
        --expected-version)   need_value $# "$1"; EXPECTED_VERSION="$2"; shift 2 ;;
        --expected-version=*) EXPECTED_VERSION="${1#*=}"; shift ;;
        --check-installer-signatures)     CHECK_INSTALLER_SIGNATURES=1; shift ;;
        --clear-user-data-before-install) CLEAR_USER_DATA_BEFORE_INSTALL=1; shift ;;
        --keep-user-data-after-test)      KEEP_USER_DATA_AFTER_TEST=1; shift ;;
        --skip-light-standalone)          SKIP_LIGHT_STANDALONE=1; shift ;;
        --skip-unreal)                    SKIP_UNREAL=1; shift ;;
        --skip-fab-bundle)                SKIP_FAB_BUNDLE=1; shift ;;
        --skip-source-zip)                SKIP_SOURCE_ZIP=1; shift ;;
        --launch-packages)                LAUNCH_PACKAGES=1; shift ;;
        --require-valid-signatures)       REQUIRE_VALID_SIGNATURES=1; shift ;;
        --previous-release-dir)   need_value $# "$1"; PREVIOUS_RELEASE_DIR="$2"; shift 2 ;;
        --previous-release-dir=*) PREVIOUS_RELEASE_DIR="${1#*=}"; shift ;;
        --previous-tag)           need_value $# "$1"; PREVIOUS_TAG="$2"; shift 2 ;;
        --previous-tag=*)         PREVIOUS_TAG="${1#*=}"; shift ;;
        --approved-changes)       need_value $# "$1"; APPROVED_CHANGES="$2"; shift 2 ;;
        --approved-changes=*)     APPROVED_CHANGES="${1#*=}"; shift ;;
        -h|--help)            usage; exit 0 ;;
        *)
            echo "test-release-smoke: unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

die() { echo "test-release-smoke: $*" >&2; exit 1; }

[ -n "${RELEASE_DIR//[[:space:]]/}" ] || die "--release-dir is required."

# resolve-py.sh is agent-layer content:
# the agent-layer/ mount once it holds the layer's project-config.sh (plan
# agent-surface-extraction-repo, row 12), else this tree.
_trs_layer="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[ -f "$_trs_layer/agent-layer/scripts/dev/project-config.sh" ] && _trs_layer="$_trs_layer/agent-layer"
# shellcheck source=agents/scripts/core/lib/resolve-py.sh
. "$_trs_layer/agents/scripts/core/lib/resolve-py.sh"
# shellcheck source=scripts/publish/lib/own-processes.sh
. "$SCRIPT_DIR/lib/own-processes.sh"
PYTHON="$(resolve_py)" || PYTHON=""
command -v "$PYTHON" >/dev/null 2>&1 || die "python is required."

abs_path() { "$PYTHON" -c 'import os,sys; print(os.path.abspath(sys.argv[1]))' "$1"; }

RELEASE_ROOT="$(abs_path "$RELEASE_DIR")"
[ -d "$RELEASE_ROOT" ] || die "Release directory not found: $RELEASE_ROOT"
ASSETS_DIR="$RELEASE_ROOT/assets"
[ -d "$ASSETS_DIR" ] || die "Release assets directory not found: $ASSETS_DIR"

# First match wins, exactly as the PowerShell version's Get-ChildItem | Select-Object -First 1.
find_asset() {
    local pattern="$1" description="$2" exclude="${3:-}" match
    if [ -n "$exclude" ]; then
        match="$(find "$ASSETS_DIR" -maxdepth 1 -type f -name "$pattern" ! -name "$exclude" | sort | head -1 || true)"
    else
        match="$(find "$ASSETS_DIR" -maxdepth 1 -type f -name "$pattern" | sort | head -1 || true)"
    fi
    [ -n "$match" ] || die "Could not find $description ($pattern) under $ASSETS_DIR"
    printf '%s\n' "$match"
}

expand_archive() {
    local archive="$1" destination="$2"
    "$PYTHON" - "$archive" "$destination" <<'PY'
import sys, zipfile
archive, destination = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(archive) as zf:
    zf.extractall(destination)
PY
}

new_clean_directory() {
    local path="$1"
    if [ -d "$path" ]; then
        rm -rf "$path"
    fi
    mkdir -p "$path"
}

json_field() {
    local file="$1" field="$2"
    "$PYTHON" - "$file" "$field" <<'PY'
import json, sys
path, field = sys.argv[1], sys.argv[2]
with open(path, "r", encoding="utf-8-sig") as fh:
    data = json.load(fh)
value = data.get(field)
if value is None:
    sys.exit("Missing '%s' in %s" % (field, path))
print(value)
PY
}

# The files a package must hold beside its exe: the Lua scripts the guide says are included, and
# the third-party notices and the icon font.
require_package_files() {
    local dir="$1" zip="$2" name
    for name in Automation.lua LuaRecorderFuzz.lua RunLua.lua SmatchetHooks.lua; do
        [ -f "$dir/Scripts/$name" ] || die "Scripts/$name is missing from $zip"
    done
    for name in LICENSE THIRD_PARTY_LICENSES.md fa-solid-900.ttf; do
        [ -s "$dir/$name" ] || die "$name is missing from $zip"
    done
}

# The previous release's package of one kind, by the same globs as the candidate's.
PREVIOUS_ASSETS=""
if [ -n "${PREVIOUS_RELEASE_DIR//[[:space:]]/}" ]; then
    [ -n "${PREVIOUS_TAG//[[:space:]]/}" ] || die "--previous-release-dir needs --previous-tag."
    PREVIOUS_ASSETS="$(abs_path "$PREVIOUS_RELEASE_DIR")"
    [ -d "$PREVIOUS_ASSETS" ] || die "Previous release directory not found: $PREVIOUS_ASSETS"
fi
find_previous_asset() {
    local pattern="$1" exclude="${2:-}" match
    if [ -n "$exclude" ]; then
        match="$(find "$PREVIOUS_ASSETS" -maxdepth 1 -type f -name "$pattern" ! -name "$exclude" | sort | head -1 || true)"
    else
        match="$(find "$PREVIOUS_ASSETS" -maxdepth 1 -type f -name "$pattern" | sort | head -1 || true)"
    fi
    [ -n "$match" ] || die "The previous release ($PREVIOUS_TAG) has no $pattern under $PREVIOUS_ASSETS"
    printf '%s\n' "$match"
}

# compare_with_previous <package> <candidate zip> <pattern> [exclude]: no-op without a previous release.
compare_with_previous() {
    local package="$1" candidate="$2" previous
    [ -n "$PREVIOUS_ASSETS" ] || return 0
    previous="$(find_previous_asset "$3" "${4:-}")"
    "$PYTHON" "$SCRIPT_DIR/package-contents.py" compare --package "$package" \
        --candidate "$candidate" --previous "$previous" \
        --previous-tag "$PREVIOUS_TAG" --approved "$APPROVED_CHANGES" >&2 \
        || die "The $package package's file list differs from $PREVIOUS_TAG (see above)."
}

winpath() { command -v cygpath >/dev/null 2>&1 && cygpath -w "$1" || printf '%s\n' "$1"; }

# With --require-valid-signatures a shipped exe must verify. A missing signtool fails too:
# "could not check" is not "signed".
require_valid_signature() {
    local path="$1" out
    [ "$REQUIRE_VALID_SIGNATURES" -eq 1 ] || return 0
    command -v signtool >/dev/null 2>&1 || command -v signtool.exe >/dev/null 2>&1 \
        || die "signtool is not on PATH, so signatures cannot be verified (run inside an MSVC developer environment)."
    out="$(MSYS_NO_PATHCONV=1 signtool verify /pa "$(winpath "$path")" 2>&1)" \
        || die "$path has no valid Authenticode signature: $out"
}

# launch_package <exe> <full|light>: start the app once and ask it for its version through the
# CLI. The app runs on a throwaway profile; the renderer is whatever SMATCHET_RENDERER selects
# (the shipped default, DX12, when unset). A full build must have started an instance of its
# own: an answer from a Smatchet that was already running says nothing about the package. The
# light build has no MCP server and answers in-process, so there is nothing to attach to.
launch_package() {
    local exe="$1" kind="$2" profile out before rc=0
    [ "$LAUNCH_PACKAGES" -eq 1 ] || return 0
    profile="$(mktemp -d)"
    out="$profile/launch.log"
    before="$(pids_started_from "$exe")"
    SMATCHET_USER_DATA="$(cygpath -m "$profile" 2>/dev/null || printf '%s' "$profile")" \
        env -u SMATCHET_MCP_HOST -u SMATCHET_MCP_PORT \
        timeout -k 5 120 "$exe" cmd app.version --spawn --yes >"$out" 2>&1 </dev/null || rc=$?
    kill_started_from "$exe" "$before"
    if [ "$rc" -ne 0 ] || ! grep -Eq '"ok"[[:space:]]*:[[:space:]]*true' "$out"; then
        cat "$out" >&2 || true
        die "$(basename "$exe") did not start and answer app.version (exit $rc, renderer ${SMATCHET_RENDERER:-default})."
    fi
    if [ "$kind" = full ] && ! spawned_own_instance "$out"; then
        cat "$out" >&2 || true
        die "app.version was answered by a Smatchet that was already running, not by $(basename "$exe") from the package. Close it and run again."
    fi
    echo "test-release-smoke: $(basename "$exe") started and answered app.version (renderer ${SMATCHET_RENDERER:-default})." >&2
}

# Globs stay arch-agnostic: release-github.sh stamps an "-arm64" arch token into
# the middle of every Windows asset name, so '*windows-portable.zip' would miss
# every ARM64 release. The portable glob excludes the light zip explicitly.
PORTABLE_ZIP="$(find_asset '*windows*portable.zip' 'the portable zip' '*light-portable.zip')"
LIGHT_ZIP=""
if [ "$SKIP_LIGHT_STANDALONE" -eq 0 ]; then
    LIGHT_ZIP="$(find_asset '*windows*light-portable.zip' 'the light portable zip')"
fi
INSTALLER="$(find_asset '*windows*setup.exe' 'the installer')"
PLUGIN_ZIP=""
FAB_ZIP=""
SOURCE_ZIP=""
[ "$SKIP_UNREAL" -eq 1 ] || PLUGIN_ZIP="$(find_asset '*unreal-plugin.zip' 'the Unreal plugin zip')"
[ "$SKIP_FAB_BUNDLE" -eq 1 ] || FAB_ZIP="$(find_asset '*fab-submission.zip' 'the Fab submission zip')"
[ "$SKIP_SOURCE_ZIP" -eq 1 ] || SOURCE_ZIP="$(find_asset '*source.zip' 'the source zip')"

# File lists first, straight from the zips: nothing has been extracted or launched yet.
compare_with_previous portable "$PORTABLE_ZIP" '*windows*portable.zip' '*light-portable.zip'
if [ "$SKIP_LIGHT_STANDALONE" -eq 0 ]; then
    compare_with_previous light "$LIGHT_ZIP" '*windows*light-portable.zip'
fi

PORTABLE_DIR="$RELEASE_ROOT/smoke-portable"
LIGHT_DIR="$RELEASE_ROOT/smoke-portable-light"
PLUGIN_DIR="$RELEASE_ROOT/smoke-plugin"
FAB_DIR="$RELEASE_ROOT/smoke-fab"
SOURCE_DIR="$RELEASE_ROOT/smoke-source"

new_clean_directory "$PORTABLE_DIR"
expand_archive "$PORTABLE_ZIP" "$PORTABLE_DIR"
PORTABLE_EXE="$PORTABLE_DIR/Smatchet.exe"
[ -f "$PORTABLE_EXE" ] || die "Portable zip does not contain Smatchet.exe: $PORTABLE_ZIP"
require_package_files "$PORTABLE_DIR" "$PORTABLE_ZIP"
PORTABLE_VERSION_JSON="$("$PYTHON" "$SCRIPT_DIR/test-windows-version-info.py" \
    "$PORTABLE_EXE" --expected-version "$EXPECTED_VERSION")"
require_valid_signature "$PORTABLE_EXE"
"$PYTHON" "$SCRIPT_DIR/check-dll-search.py" "$PORTABLE_EXE" >&2
launch_package "$PORTABLE_EXE" full

LIGHT_VERSION_JSON="null"
LIGHT_CLI_JSON="null"
if [ "$SKIP_LIGHT_STANDALONE" -eq 0 ]; then
    new_clean_directory "$LIGHT_DIR"
    expand_archive "$LIGHT_ZIP" "$LIGHT_DIR"
    LIGHT_EXE="$LIGHT_DIR/Smatchet-Light.exe"
    [ -f "$LIGHT_EXE" ] || die "Light portable zip does not contain Smatchet-Light.exe: $LIGHT_ZIP"
    LIGHT_VERSION_JSON="$("$PYTHON" "$SCRIPT_DIR/test-windows-version-info.py" \
        "$LIGHT_EXE" --expected-version "$EXPECTED_VERSION" \
        --expected-file-description "Smatchet Light Standalone")"
    require_package_files "$LIGHT_DIR" "$LIGHT_ZIP"
    require_valid_signature "$LIGHT_EXE"
    "$PYTHON" "$SCRIPT_DIR/check-dll-search.py" "$LIGHT_EXE" >&2

    # The light build must expose the command surface minus every ai.* command,
    # so an unknown-command exit 2 from ai.send-once is the positive assertion
    # that the AI surface really was compiled out.
    commands_list_output=""
    commands_list_exit=0
    commands_list_output="$("$LIGHT_EXE" cmd commands.list --pretty 2>&1)" || commands_list_exit=$?
    [ "$commands_list_exit" -eq 0 ] \
        || die "commands.list failed on the light build (exit $commands_list_exit): $commands_list_output"
    command_count="$(SMOKE_COMMANDS_LIST="$commands_list_output" "$PYTHON" - <<'PY'
import json, os, sys
envelope = json.loads(os.environ["SMOKE_COMMANDS_LIST"])
if not envelope.get("ok"):
    sys.exit("commands.list envelope reported ok=false on the light build.")
data = envelope.get("data") or {}
# PaginateJsonArray names the page "items"; a "commands" key would silently read
# back an empty list and turn the ai.* leak check below into a no-op.
commands = data.get("items") or []
names = [c.get("name", "") if isinstance(c, dict) else str(c) for c in commands]
if not names:
    sys.exit("commands.list returned no commands on the light build (envelope shape changed?).")
leaked = [n for n in names if n.startswith("ai.")]
if leaked:
    sys.exit("Light build exposes ai.* commands: %s" % ", ".join(sorted(leaked)))
print(len(names))
PY
)"
    ai_exit=0
    "$LIGHT_EXE" cmd ai.send-once >/dev/null 2>&1 || ai_exit=$?
    [ "$ai_exit" -eq 2 ] \
        || die "ai.send-once should exit 2 (unknown command) on the light build, got $ai_exit."
    launch_package "$LIGHT_EXE" light
    LIGHT_CLI_JSON="$("$PYTHON" -c 'import json,sys; print(json.dumps({"CommandsListExitCode": 0, "AiSendOnceExitCode": 2, "CommandCount": int(sys.argv[1])}))' "$command_count")"
fi

PLUGIN_VERSION_NAME=""
PLUGIN_VERSION_NUMBER=""
if [ "$SKIP_UNREAL" -eq 0 ]; then
    new_clean_directory "$PLUGIN_DIR"
    expand_archive "$PLUGIN_ZIP" "$PLUGIN_DIR"
    UPLUGIN="$PLUGIN_DIR/SmatchetImGuiPlugin/SmatchetImGuiPlugin.uplugin"
    [ -f "$UPLUGIN" ] || die "Plugin zip does not contain SmatchetImGuiPlugin.uplugin: $PLUGIN_ZIP"
    [ -s "$PLUGIN_DIR/SmatchetImGuiPlugin/THIRD_PARTY_LICENSES.md" ] \
        || die "Plugin zip does not contain THIRD_PARTY_LICENSES.md: $PLUGIN_ZIP"
    PLUGIN_VERSION_NAME="$(json_field "$UPLUGIN" VersionName)"
    PLUGIN_VERSION_NUMBER="$(json_field "$UPLUGIN" Version)"
    if [ -n "${EXPECTED_VERSION//[[:space:]]/}" ] && [ "$PLUGIN_VERSION_NAME" != "$EXPECTED_VERSION" ]; then
        die "Plugin VersionName mismatch. Expected '$EXPECTED_VERSION' but found '$PLUGIN_VERSION_NAME'."
    fi
fi

FAB_VERSION=""
FAB_TAG=""
if [ "$SKIP_FAB_BUNDLE" -eq 0 ]; then
    new_clean_directory "$FAB_DIR"
    expand_archive "$FAB_ZIP" "$FAB_DIR"
    FAB_JSON="$FAB_DIR/fab-submission.json"
    [ -f "$FAB_JSON" ] || die "Fab submission zip does not contain fab-submission.json: $FAB_ZIP"
    FAB_VERSION="$(json_field "$FAB_JSON" version)"
    FAB_TAG="$(json_field "$FAB_JSON" tag)"
    if [ -n "${EXPECTED_VERSION//[[:space:]]/}" ] && [ "$FAB_VERSION" != "$EXPECTED_VERSION" ]; then
        die "Fab submission version mismatch. Expected '$EXPECTED_VERSION' but found '$FAB_VERSION'."
    fi
fi

if [ "$SKIP_SOURCE_ZIP" -eq 0 ]; then
    new_clean_directory "$SOURCE_DIR"
    expand_archive "$SOURCE_ZIP" "$SOURCE_DIR"
    source_top_count="$(find "$SOURCE_DIR" -mindepth 1 -maxdepth 1 -type d | wc -l | tr -d ' ')"
    [ "$source_top_count" -eq 1 ] \
        || die "Source zip should expand to exactly one top-level directory, found $source_top_count."
    SOURCE_TREE="$(find "$SOURCE_DIR" -mindepth 1 -maxdepth 1 -type d)"
    for excluded in .claude backlog; do
        if [ -e "$SOURCE_TREE/$excluded" ]; then
            die "Source zip should not contain '$excluded': $SOURCE_ZIP"
        fi
    done
fi

installer_args=(--installer-path "$INSTALLER" --expected-version "$EXPECTED_VERSION")
if [ "$CHECK_INSTALLER_SIGNATURES" -eq 1 ]; then
    installer_args+=(--check-signatures)
fi
if [ "$CLEAR_USER_DATA_BEFORE_INSTALL" -eq 1 ]; then
    installer_args+=(--clear-user-data-before-install)
fi
if [ "$KEEP_USER_DATA_AFTER_TEST" -eq 1 ]; then
    installer_args+=(--keep-user-data-after-test)
fi
if [ "$REQUIRE_VALID_SIGNATURES" -eq 1 ]; then
    installer_args+=(--require-valid-signatures)
fi
if [ -n "$PREVIOUS_ASSETS" ]; then
    installer_args+=(--previous-installer-path "$(find_previous_asset '*windows*setup.exe')"
                     --previous-tag "$PREVIOUS_TAG" --approved-changes "$APPROVED_CHANGES")
fi
INSTALLER_SMOKE_JSON="$(bash "$SCRIPT_DIR/test-installer-smoke.sh" "${installer_args[@]}")"

export SMOKE_RELEASE_DIR="$RELEASE_ROOT"
export SMOKE_PORTABLE_VERSION="$PORTABLE_VERSION_JSON"
export SMOKE_LIGHT_VERSION="$LIGHT_VERSION_JSON"
export SMOKE_LIGHT_CLI="$LIGHT_CLI_JSON"
export SMOKE_PLUGIN_VERSION="$PLUGIN_VERSION_NAME"
export SMOKE_PLUGIN_VERSION_NUMBER="$PLUGIN_VERSION_NUMBER"
export SMOKE_FAB_VERSION="$FAB_VERSION"
export SMOKE_FAB_TAG="$FAB_TAG"
export SMOKE_INSTALLER_SMOKE="$INSTALLER_SMOKE_JSON"
export SMOKE_PREVIOUS_TAG="${PREVIOUS_ASSETS:+$PREVIOUS_TAG}"
export SMOKE_LAUNCHED="$LAUNCH_PACKAGES"

"$PYTHON" - <<'PY'
import json, os

summary = {
    "ReleaseDir": os.environ["SMOKE_RELEASE_DIR"],
    "PortableVersionInfo": json.loads(os.environ["SMOKE_PORTABLE_VERSION"]),
    "LightPortableVersionInfo": json.loads(os.environ["SMOKE_LIGHT_VERSION"]),
    "LightCliSmoke": json.loads(os.environ["SMOKE_LIGHT_CLI"]),
    # Empty when the release was built without that package (--skip-unreal / --skip-fab-bundle).
    "PluginVersion": os.environ["SMOKE_PLUGIN_VERSION"] or None,
    "PluginVersionNumber": os.environ["SMOKE_PLUGIN_VERSION_NUMBER"] or None,
    "FabSubmissionVersion": os.environ["SMOKE_FAB_VERSION"] or None,
    "FabSubmissionTag": os.environ["SMOKE_FAB_TAG"] or None,
    "FileListsComparedWith": os.environ["SMOKE_PREVIOUS_TAG"] or None,
    "PackagesLaunched": os.environ["SMOKE_LAUNCHED"] == "1",
    "InstallerSmoke": json.loads(os.environ["SMOKE_INSTALLER_SMOKE"]),
}
print(json.dumps(summary, indent=2))
PY
