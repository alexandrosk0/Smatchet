#!/usr/bin/env bash
# scripts/publish/test-installer-smoke.sh — install/launch/uninstall smoke test
# for the packaged Windows installer.
#
# Bash port of the retired test_installer_smoke.ps1. Windows-only (Inno per-user
# installer + HKCU uninstall key), run from Git Bash.
#
# Round-trip: silent-uninstall any leftover install -> install silently -> assert
# the exe, uninstaller, and uninstall registry key exist -> validate the embedded
# version resource -> launch briefly -> silent-uninstall -> assert the install dir
# and registry key are gone. Prints a JSON summary on success.
#
# With --previous-installer-path it first installs the previous release, records the
# installed file list, removes it, and later compares the candidate's installed file
# list with it (scripts/publish/package-contents.py): a file that went missing or
# appeared between two releases fails unless the approved-changes file lists it.
#
# Protocol described in scripts/publish/INSTALLER_SMOKE_TEST.md.

set -Eeuo pipefail
# A command that fails without a message of its own must still say where: without this, a
# `set -e` exit leaves a red job and nothing to act on.
trap 'echo "test-installer-smoke: unexpected failure at line $LINENO (exit $?): $BASH_COMMAND" >&2' ERR

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

INSTALLER_PATH=""
RELEASE_DIR=""
EXPECTED_VERSION=""
LAUNCH_SECONDS=5
CHECK_SIGNATURES=0
CLEAR_USER_DATA_BEFORE_INSTALL=0
KEEP_USER_DATA_AFTER_TEST=0
REQUIRE_VALID_SIGNATURES=0
PREVIOUS_INSTALLER_PATH=""
PREVIOUS_TAG=""
APPROVED_CHANGES="$SCRIPT_DIR/package-contents-approved.txt"

usage() {
    cat <<'EOF'
Usage: bash scripts/publish/test-installer-smoke.sh (--installer-path <exe> | --release-dir <dir>) [options]

  --installer-path <exe>   Installer to test
  --release-dir <dir>      Release root; picks the newest assets/*windows-setup.exe
  --expected-version <ver> Assert the exe's FileVersion/ProductVersion
  --launch-seconds <n>     Seconds to leave the app running (default: 5)
  --check-signatures       Record Authenticode status for installer/exe/uninstaller
  --require-valid-signatures  Fail unless all three carry a valid Authenticode signature
  --previous-installer-path <exe>  Previous release's installer: compare installed file lists
  --previous-tag <tag>     Tag of that release (required with --previous-installer-path)
  --approved-changes <file>  Approved file-list changes (default: package-contents-approved.txt)
  --clear-user-data-before-install  Delete %LOCALAPPDATA%\Smatchet first
  --keep-user-data-after-test       Leave user data in place when done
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
        --installer-path)    need_value $# "$1"; INSTALLER_PATH="$2"; shift 2 ;;
        --installer-path=*)  INSTALLER_PATH="${1#*=}"; shift ;;
        --release-dir)       need_value $# "$1"; RELEASE_DIR="$2"; shift 2 ;;
        --release-dir=*)     RELEASE_DIR="${1#*=}"; shift ;;
        --expected-version)  need_value $# "$1"; EXPECTED_VERSION="$2"; shift 2 ;;
        --expected-version=*) EXPECTED_VERSION="${1#*=}"; shift ;;
        --launch-seconds)    need_value $# "$1"; LAUNCH_SECONDS="$2"; shift 2 ;;
        --launch-seconds=*)  LAUNCH_SECONDS="${1#*=}"; shift ;;
        --check-signatures)  CHECK_SIGNATURES=1; shift ;;
        --require-valid-signatures) REQUIRE_VALID_SIGNATURES=1; CHECK_SIGNATURES=1; shift ;;
        --previous-installer-path)   need_value $# "$1"; PREVIOUS_INSTALLER_PATH="$2"; shift 2 ;;
        --previous-installer-path=*) PREVIOUS_INSTALLER_PATH="${1#*=}"; shift ;;
        --previous-tag)      need_value $# "$1"; PREVIOUS_TAG="$2"; shift 2 ;;
        --previous-tag=*)    PREVIOUS_TAG="${1#*=}"; shift ;;
        --approved-changes)  need_value $# "$1"; APPROVED_CHANGES="$2"; shift 2 ;;
        --approved-changes=*) APPROVED_CHANGES="${1#*=}"; shift ;;
        --clear-user-data-before-install) CLEAR_USER_DATA_BEFORE_INSTALL=1; shift ;;
        --keep-user-data-after-test)      KEEP_USER_DATA_AFTER_TEST=1; shift ;;
        -h|--help)           usage; exit 0 ;;
        *)
            echo "test-installer-smoke: unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

die() { echo "test-installer-smoke: $*" >&2; exit 1; }

# resolve-py.sh is agent-layer content:
# the agent-layer/ mount once it holds the layer's project-config.sh (plan
# agent-surface-extraction-repo, row 12), else this tree.
_tis_layer="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
[ -f "$_tis_layer/agent-layer/scripts/dev/project-config.sh" ] && _tis_layer="$_tis_layer/agent-layer"
# shellcheck source=agents/scripts/core/lib/resolve-py.sh
. "$_tis_layer/agents/scripts/core/lib/resolve-py.sh"
PYTHON="$(resolve_py)" || PYTHON=""
command -v "$PYTHON" >/dev/null 2>&1 || die "python is required."

abs_path() { "$PYTHON" -c 'import os,sys; print(os.path.abspath(sys.argv[1]))' "$1"; }
winpath() { command -v cygpath >/dev/null 2>&1 && cygpath -w "$1" || printf '%s\n' "$1"; }

resolve_installer_path() {
    local full assets match
    if [ -n "${INSTALLER_PATH//[[:space:]]/}" ]; then
        full="$(abs_path "$INSTALLER_PATH")"
        [ -f "$full" ] || die "Installer not found: $full"
        printf '%s\n' "$full"
        return 0
    fi
    [ -n "${RELEASE_DIR//[[:space:]]/}" ] || die "Specify either --installer-path or --release-dir."
    assets="$(abs_path "$RELEASE_DIR")/assets"
    # Arch-agnostic: ARM64 assets carry an "-arm64" token between "windows" and
    # "setup", so an exact '*windows-setup.exe' glob misses them entirely.
    match="$(find "$assets" -maxdepth 1 -type f -name '*windows*setup.exe' -printf '%T@\t%p\n' 2>/dev/null \
        | sort -rn | head -1 | cut -f2- || true)"
    [ -n "$match" ] || die "Could not find *windows*setup.exe under $assets"
    printf '%s\n' "$match"
}

UNINSTALL_KEY='HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\{6A63A3FA-86B2-4574-B0F6-7C8781B10C0F}_is1'

uninstall_key_present() {
    reg query "$UNINSTALL_KEY" >/dev/null 2>&1
}

# Inno's uninstaller re-runs itself from a temporary copy with /SECONDPHASE="<unins000.exe>".
# The copy's file name differs between Inno versions (_iu14D2N.tmp, _unins.tmp), so look for
# the switch. An unreadable process list counts as "still running": the caller then times out
# with a message, which beats racing the uninstaller.
uninstaller_copy_running() {
    local count
    # -ne \$PID: this PowerShell's own command line contains the pattern.
    count="$(MSYS_NO_PATHCONV=1 powershell.exe -NoProfile -NonInteractive -Command \
        "@(Get-CimInstance Win32_Process | Where-Object { \$_.ProcessId -ne \$PID -and \$_.CommandLine -like '*/SECONDPHASE=*' }).Count" \
        2>/dev/null | tr -d '\r[:space:]')" || return 0
    [ "$count" = "0" ] && return 1
    return 0
}

invoke_silent_uninstall_if_present() {
    local uninstall_string
    uninstall_key_present || return 0
    # MSYS_NO_PATHCONV: Git Bash would rewrite /v into a path and reg would fail.
    uninstall_string="$(MSYS_NO_PATHCONV=1 reg query "$UNINSTALL_KEY" /v UninstallString 2>/dev/null \
        | sed -n 's/.*UninstallString[[:space:]]*REG_[A-Z_]*[[:space:]]*//p' | head -1 || true)"
    uninstall_string="${uninstall_string%$'\r'}"
    uninstall_string="${uninstall_string%\"}"
    uninstall_string="${uninstall_string#\"}"
    [ -n "${uninstall_string//[[:space:]]/}" ] || return 0
    local uninstaller
    uninstaller="$(cygpath -u "$uninstall_string" 2>/dev/null || printf '%s' "$uninstall_string")"
    MSYS_NO_PATHCONV=1 "$uninstaller" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART || true
    # Inno's uninstaller relaunches itself from a temp copy and returns before
    # the real work finishes, so wait for the registry key to disappear rather
    # than trusting the exit of the first process.
    local waited=0
    while uninstall_key_present && [ "$waited" -lt 60 ]; do
        sleep 1
        waited=$((waited + 1))
    done
    # The key goes before the temp copy is done: it deletes unins000.exe last, and would delete
    # the one a following install has just written. Wait until that process has ended.
    waited=0
    while uninstaller_copy_running && [ "$waited" -lt 60 ]; do
        sleep 1
        waited=$((waited + 1))
    done
    ! uninstaller_copy_running || die "The uninstaller was still running after 60 seconds."
}

# Authenticode summary via signtool (the bash analogue of Get-AuthenticodeSignature).
# Absent signtool or an unsigned file yields Status=Unknown rather than failing the
# run — signature checking is opt-in reporting, not a gate here.
signature_summary_json() {
    local path="$1" out status subject thumbprint
    if ! command -v signtool >/dev/null 2>&1 && ! command -v signtool.exe >/dev/null 2>&1; then
        "$PYTHON" -c 'import json,sys; print(json.dumps({"Path": sys.argv[1], "Status": "Unknown", "StatusMessage": "signtool.exe not found on PATH", "Subject": "", "Thumbprint": ""}))' "$path"
        return 0
    fi
    if out="$(MSYS_NO_PATHCONV=1 signtool verify /pa /v "$(winpath "$path")" 2>&1)"; then
        status="Valid"
    elif grep -qi 'No signature found' <<<"$out"; then
        status="NotSigned"
    else
        # signtool failed for a non-Authenticode reason (bad invocation, I/O):
        # report Unknown rather than a false NotSigned verdict on a signed file.
        status="Unknown"
    fi
    subject="$(printf '%s' "$out" | sed -n 's/.*Issued to:[[:space:]]*//p' | head -1 || true)"
    thumbprint="$(printf '%s' "$out" | sed -n 's/.*SHA1 hash:[[:space:]]*//p' | head -1 | tr -d '\r' || true)"
    "$PYTHON" -c '
import json, sys
print(json.dumps({
    "Path": sys.argv[1], "Status": sys.argv[2], "StatusMessage": sys.argv[3].strip(),
    "Subject": sys.argv[4].strip(), "Thumbprint": sys.argv[5].strip(),
}))' "$path" "$status" "$out" "$subject" "$thumbprint"
}

INSTALLER="$(resolve_installer_path)"
INSTALL_DIR="${LOCALAPPDATA:?LOCALAPPDATA is not set}/Programs/Smatchet"
USER_DATA_DIR="$LOCALAPPDATA/Smatchet"
START_MENU_LINK="${APPDATA:?APPDATA is not set}/Microsoft/Windows/Start Menu/Programs/Smatchet.lnk"

invoke_silent_uninstall_if_present
if [ -d "$INSTALL_DIR" ]; then
    rm -rf "$INSTALL_DIR"
fi
if [ "$CLEAR_USER_DATA_BEFORE_INSTALL" -eq 1 ] && [ -d "$USER_DATA_DIR" ]; then
    rm -rf "$USER_DATA_DIR"
fi

# With --require-valid-signatures anything but a verified signature fails, "Unknown" included:
# a missing signtool must not read as a pass.
require_valid_signature() {
    local what="$1" summary="$2" status
    [ "$REQUIRE_VALID_SIGNATURES" -eq 1 ] || return 0
    status="$("$PYTHON" -c 'import json,sys; print(json.loads(sys.argv[1]).get("Status", ""))' "$summary")"
    [ "$status" = "Valid" ] \
        || die "$what has no valid Authenticode signature (status: ${status:-none}). A signed release must not ship it; see scripts/publish/SIGNING.md."
}

# The previous release's installed file list, taken before the candidate is installed. Its
# uninstaller may leave Lua scripts behind (it did up to 0.6.9), so the directory is removed
# afterwards and the candidate installs into a clean one.
PREVIOUS_LIST=""
if [ -n "${PREVIOUS_INSTALLER_PATH//[[:space:]]/}" ]; then
    [ -n "${PREVIOUS_TAG//[[:space:]]/}" ] || die "--previous-installer-path needs --previous-tag."
    PREVIOUS_INSTALLER="$(abs_path "$PREVIOUS_INSTALLER_PATH")"
    [ -f "$PREVIOUS_INSTALLER" ] || die "Previous installer not found: $PREVIOUS_INSTALLER"
    MSYS_NO_PATHCONV=1 "$PREVIOUS_INSTALLER" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART \
        || die "The previous release's installer ($PREVIOUS_TAG) exited non-zero."
    PREVIOUS_LIST="$(mktemp -d)/installed-$PREVIOUS_TAG.list"
    "$PYTHON" "$SCRIPT_DIR/package-contents.py" list "$INSTALL_DIR" >"$PREVIOUS_LIST" \
        || die "Could not list the previous release's installed files."
    [ -s "$PREVIOUS_LIST" ] || die "The previous release ($PREVIOUS_TAG) installed no files into $INSTALL_DIR."
    invoke_silent_uninstall_if_present
    # Inno's uninstaller hands over to a temporary copy that is still deleting files when the
    # registry key is already gone: give it a moment before insisting.
    for _ in 1 2 3 4 5 6 7 8 9 10; do
        rm -rf "$INSTALL_DIR" 2>/dev/null && break
        sleep 1
    done
    [ ! -e "$INSTALL_DIR" ] || die "Could not clear $INSTALL_DIR after uninstalling $PREVIOUS_TAG (a file is still in use)."
fi

INSTALLER_SIGNATURE="null"
if [ "$CHECK_SIGNATURES" -eq 1 ]; then
    INSTALLER_SIGNATURE="$(signature_summary_json "$INSTALLER")"
    require_valid_signature "The installer" "$INSTALLER_SIGNATURE"
fi

MSYS_NO_PATHCONV=1 "$INSTALLER" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART || die "Installer exited non-zero."

# Compared right after the first install, before anything below edits or launches it.
if [ -n "$PREVIOUS_LIST" ]; then
    "$PYTHON" "$SCRIPT_DIR/package-contents.py" compare --package installer \
        --candidate "$INSTALL_DIR" --previous "$PREVIOUS_LIST" \
        --previous-tag "$PREVIOUS_TAG" --approved "$APPROVED_CHANGES" >&2 \
        || die "The installed file list differs from $PREVIOUS_TAG (see above)."
fi

INSTALLED_EXE="$INSTALL_DIR/Smatchet.exe"
INSTALLED_UNINSTALLER="$INSTALL_DIR/unins000.exe"
START_MENU_LINK_EXISTS=false
if [ -f "$START_MENU_LINK" ]; then
    START_MENU_LINK_EXISTS=true
fi

[ -f "$INSTALLED_EXE" ] || die "Installed exe missing: $INSTALLED_EXE"
[ -f "$INSTALLED_UNINSTALLER" ] || die "Installed uninstaller missing: $INSTALLED_UNINSTALLER"
uninstall_key_present || die "Uninstall registry key missing after install: $UNINSTALL_KEY"

# An upgrade keeps the user's edited script: install over an edited one and look at it again.
HOOKS_LUA="$INSTALL_DIR/Scripts/SmatchetHooks.lua"
[ -f "$HOOKS_LUA" ] || die "Installed hooks script missing: $HOOKS_LUA"
printf -- '-- edited by the installer smoke test\n' >"$HOOKS_LUA"
MSYS_NO_PATHCONV=1 "$INSTALLER" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART || die "Reinstall exited non-zero."
[ "$(cat "$HOOKS_LUA")" = "-- edited by the installer smoke test" ] \
    || die "A reinstall replaced the edited hooks script: $HOOKS_LUA"

INSTALLED_VERSION_JSON="$("$PYTHON" "$SCRIPT_DIR/test-windows-version-info.py" \
    "$INSTALLED_EXE" --expected-version "$EXPECTED_VERSION")" \
    || die "Installed exe version-info validation failed."

"$PYTHON" "$SCRIPT_DIR/check-dll-search.py" "$INSTALLED_EXE" >&2 \
    || die "The installed exe does not load its DLLs from System32 only: $INSTALLED_EXE"

EXE_SIGNATURE="null"
UNINSTALLER_SIGNATURE="null"
if [ "$CHECK_SIGNATURES" -eq 1 ]; then
    EXE_SIGNATURE="$(signature_summary_json "$INSTALLED_EXE")"
    UNINSTALLER_SIGNATURE="$(signature_summary_json "$INSTALLED_UNINSTALLER")"
    require_valid_signature "The installed exe" "$EXE_SIGNATURE"
    require_valid_signature "The installed uninstaller" "$UNINSTALLER_SIGNATURE"
fi

"$INSTALLED_EXE" >/dev/null 2>&1 &
APP_PID=$!
sleep "$LAUNCH_SECONDS"
# Liveness is the assertion, not just a kill precondition: an exe that dies on
# startup would otherwise sail through this step as a pass.
kill -0 "$APP_PID" 2>/dev/null \
    || die "Installed exe exited within ${LAUNCH_SECONDS}s of launch: $INSTALLED_EXE"
kill -9 "$APP_PID" 2>/dev/null || taskkill //F //PID "$APP_PID" >/dev/null 2>&1 || true
wait "$APP_PID" 2>/dev/null || true
sleep 1

USER_DATA_AFTER_LAUNCH=""
if [ -d "$USER_DATA_DIR" ]; then
    USER_DATA_AFTER_LAUNCH="$(find "$USER_DATA_DIR" -type f | sort)"
fi

invoke_silent_uninstall_if_present
sleep 1

# Only the user-editable Lua scripts stay behind; they are the test's own copies here, so drop them.
if [ -d "$INSTALL_DIR" ]; then
    # Relative paths: INSTALL_DIR holds backslashes, which a find pattern reads as escapes.
    LEFTOVER="$(cd "$INSTALL_DIR" && find . -type f ! -path './Scripts/*.lua')"
    [ -z "$LEFTOVER" ] || die "Files left in the install directory after uninstall: $LEFTOVER"
    [ -f "$HOOKS_LUA" ] || die "The uninstall deleted the edited hooks script: $HOOKS_LUA"
    rm -rf "$INSTALL_DIR"
else
    die "The uninstall deleted the user's Lua scripts: $INSTALL_DIR/Scripts"
fi
if uninstall_key_present; then
    die "Uninstall registry key still exists after uninstall: $UNINSTALL_KEY"
fi

USER_DATA_AFTER_UNINSTALL=""
if [ -d "$USER_DATA_DIR" ]; then
    USER_DATA_AFTER_UNINSTALL="$(find "$USER_DATA_DIR" -type f | sort)"
    if [ "$KEEP_USER_DATA_AFTER_TEST" -eq 0 ]; then
        rm -rf "$USER_DATA_DIR"
    fi
fi

export SMOKE_INSTALLER="$INSTALLER"
export SMOKE_START_MENU="$START_MENU_LINK_EXISTS"
export SMOKE_VERSION_JSON="$INSTALLED_VERSION_JSON"
export SMOKE_INSTALLER_SIG="$INSTALLER_SIGNATURE"
export SMOKE_EXE_SIG="$EXE_SIGNATURE"
export SMOKE_UNINST_SIG="$UNINSTALLER_SIGNATURE"
export SMOKE_USER_DATA_DIR="$USER_DATA_DIR"
export SMOKE_USER_DATA_LAUNCH="$USER_DATA_AFTER_LAUNCH"
export SMOKE_USER_DATA_UNINSTALL="$USER_DATA_AFTER_UNINSTALL"
export SMOKE_PREVIOUS_TAG="${PREVIOUS_LIST:+$PREVIOUS_TAG}"

"$PYTHON" - <<'PY'
import json, os

def lines(value):
    return [line for line in value.splitlines() if line.strip()]

summary = {
    "InstallerPath": os.environ["SMOKE_INSTALLER"],
    "StartMenuLinkExistsAfterInstall": os.environ["SMOKE_START_MENU"] == "true",
    "InstalledVersionInfo": json.loads(os.environ["SMOKE_VERSION_JSON"]),
    "InstallerSignature": json.loads(os.environ["SMOKE_INSTALLER_SIG"]),
    "InstalledExeSignature": json.loads(os.environ["SMOKE_EXE_SIG"]),
    "InstalledUninstallerSignature": json.loads(os.environ["SMOKE_UNINST_SIG"]),
    "UserDataDirectory": os.environ["SMOKE_USER_DATA_DIR"],
    "UserDataFilesAfterLaunch": lines(os.environ["SMOKE_USER_DATA_LAUNCH"]),
    "UserDataFilesAfterUninstall": lines(os.environ["SMOKE_USER_DATA_UNINSTALL"]),
    "OnlyLuaScriptsKeptAfterUninstall": True,
    "FileListComparedWith": os.environ["SMOKE_PREVIOUS_TAG"] or None,
}
print(json.dumps(summary, indent=2))
PY
