#!/usr/bin/env bash
# scripts/publish/lib/own-processes.sh
#
# Helpers for release scripts that start the packaged app. Source this file; it sets nothing
# and runs nothing by itself.
#
# Both helpers exist for the same reason: a release check must act on, and be answered by, the
# package under test only. The person running the script may have their own Smatchet open.

# kill_started_from <exe>
# Ends the processes started from this exact file. Not by image name: that would also end a
# Smatchet the person running the script has open. A no-op where cygpath or PowerShell is
# missing (anything but Windows).
kill_started_from() {
    local native
    native="$(cygpath -wa "$1" 2>/dev/null)" || return 0
    MSYS_NO_PATHCONV=1 powershell.exe -NoProfile -NonInteractive -Command \
        "Get-CimInstance Win32_Process | Where-Object { \$_.ExecutablePath -eq '${native//\'/\'\'}' } | ForEach-Object { Stop-Process -Id \$_.ProcessId -Force -ErrorAction SilentlyContinue }" \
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
