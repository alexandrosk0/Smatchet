#!/usr/bin/env bash
# scripts/publish/lib/own-processes.sh
#
# Helpers for release scripts that start the packaged app. Source this file; it sets nothing
# and runs nothing by itself.
#
# Both helpers exist for the same reason: a release check must act on, and be answered by, the
# package under test only. The person running the script may have their own Smatchet open.

# pids_started_from <exe>
# Prints the ids of the processes running from this exact file, on one line. Take it before a
# launch and hand it to kill_started_from afterwards. Prints nothing where cygpath or
# PowerShell is missing (anything but Windows).
pids_started_from() {
    local native
    native="$(cygpath -wa "$1" 2>/dev/null)" || return 0
    MSYS_NO_PATHCONV=1 powershell.exe -NoProfile -NonInteractive -Command \
        "(Get-CimInstance Win32_Process | Where-Object { \$_.ExecutablePath -eq '${native//\'/\'\'}' } | ForEach-Object { \$_.ProcessId }) -join ' '" \
        2>/dev/null | tr -d '\r' || true
}

# kill_started_from <exe> [<ids that were already running>]
# Ends the processes started from this exact file, except the ones listed. Not by image name,
# and not everything from the path either: the person running the script may have a Smatchet
# open, even one from this very file, and it is not this script's to end. A no-op where
# cygpath or PowerShell is missing.
kill_started_from() {
    local native keep="" id
    native="$(cygpath -wa "$1" 2>/dev/null)" || return 0
    for id in ${2:-}; do
        case "$id" in *[!0-9]* | "") ;; *) keep="${keep:+$keep,}$id" ;; esac
    done
    MSYS_NO_PATHCONV=1 powershell.exe -NoProfile -NonInteractive -Command \
        "Get-CimInstance Win32_Process | Where-Object { \$_.ExecutablePath -eq '${native//\'/\'\'}' -and \$_.ProcessId -notin @($keep) } | ForEach-Object { Stop-Process -Id \$_.ProcessId -Force -ErrorAction SilentlyContinue }" \
        >/dev/null 2>&1 || true
}

# spawned_own_instance <cli-log>
# True when the `cmd ... --spawn` run whose combined output is in <cli-log> started an instance
# of its own. `--spawn` first tries an instance that is already listening (SMATCHET_MCP_HOST and
# SMATCHET_MCP_PORT, then the default port) and starts one only when none answers, so an "ok"
# reply alone does not show that the package under test ever ran.
spawned_own_instance() {
    grep -q '^\[spawn\] launching ephemeral instance on port [0-9][0-9]* ' "$1" 2>/dev/null
}
