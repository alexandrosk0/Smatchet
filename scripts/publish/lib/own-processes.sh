#!/usr/bin/env bash
# scripts/publish/lib/own-processes.sh
#
# Helpers for release scripts that start the packaged app. Source this file; it sets nothing
# and runs nothing by itself.
#
# The process helpers exist for one reason: a release check must act on, and be answered by, the
# package under test only. The person running the script may have their own Smatchet open.

# pids_started_from <exe>
# Prints the ids of the processes running from this exact file, on one line. Take it before a
# launch and hand it to kill_started_from afterwards. Prints `unknown` when the path
# conversion or the listing failed, and nothing where cygpath is missing (anything but Windows).
pids_started_from() {
    local native listed
    command -v cygpath >/dev/null 2>&1 || return 0
    native="$(cygpath -wa "$1" 2>/dev/null)" || { echo unknown; return 0; }
    if listed="$(MSYS_NO_PATHCONV=1 powershell.exe -NoProfile -NonInteractive -Command \
        "(Get-CimInstance Win32_Process -ErrorAction Stop | Where-Object { \$_.ExecutablePath -eq '${native//\'/\'\'}' } | ForEach-Object { \$_.ProcessId }) -join ' '" \
        2>/dev/null)"; then
        printf '%s\n' "${listed//$'\r'/}"
    else
        echo unknown
    fi
}

# kill_started_from <exe> <ids that were already running>
# Ends the processes started from this exact file, except the ones listed. Not by image name,
# and not everything from the path either: the person running the script may have a Smatchet
# open, even one from this very file, and it is not this script's to end. When what was
# already running is not known (`unknown`, or anything that is not a list of ids), it ends
# nothing: a leftover process is the smaller harm. A no-op where cygpath is missing.
# Not covered: a Smatchet someone starts from this same file while the check is running.
kill_started_from() {
    local native keep="" id
    native="$(cygpath -wa "$1" 2>/dev/null)" || return 0
    for id in ${2-unknown}; do
        case "$id" in
            *[!0-9]* | "")
                echo "kill_started_from: what was already running from $1 is not known; ending nothing." >&2
                return 0
                ;;
            *) keep="${keep:+$keep,}$id" ;;
        esac
    done
    MSYS_NO_PATHCONV=1 powershell.exe -NoProfile -NonInteractive -Command \
        "Get-CimInstance Win32_Process | Where-Object { \$_.ExecutablePath -eq '${native//\'/\'\'}' -and \$_.ProcessId -notin @($keep) } | ForEach-Object { Stop-Process -Id \$_.ProcessId -Force -ErrorAction SilentlyContinue }" \
        >/dev/null 2>&1 || true
}

# wait_started_from_gone <exe> <ids that were already running> <seconds>
# Waits until no process started from this exact file is left but the ones listed. An app that is
# slow to exit may still write a sanitizer report; one that never exits is a finding. Prints and
# returns: nothing and 0 when they are gone, the ids and 1 when some are still there after
# <seconds>, `unknown` and 2 when they still cannot be listed then. One failed listing ends nothing;
# an `unknown` list of the ones already running does, because nothing can be told from it.
wait_started_from_gone() {
    local began=$SECONDS now left id
    if [ "$2" = unknown ]; then
        echo unknown
        return 2
    fi
    while :; do
        now="$(pids_started_from "$1")"
        left=""
        for id in $now; do
            case " $2 " in *" $id "*) ;; *) left="${left:+$left }$id" ;; esac
        done
        [ -n "$left" ] || return 0
        if [ "$((SECONDS - began))" -ge "$3" ]; then # by the clock: a listing takes seconds on Windows
            printf '%s\n' "$left"
            [ "$left" != unknown ] || return 2
            return 1
        fi
        sleep 1
    done
}

# sanitizer_report_pattern
# Prints the extended regular expression that matches a sanitizer's report in an app's output.
sanitizer_report_pattern() {
    printf '%s\n' 'ERROR: AddressSanitizer|SUMMARY: (Address|UndefinedBehavior)Sanitizer|:[0-9]+:[0-9]+: runtime error: '
}

# spawned_own_instance <cli-log>
# True when the `cmd ... --spawn` run whose combined output is in <cli-log> started an instance
# of its own. `--spawn` first tries an instance that is already listening (SMATCHET_MCP_HOST and
# SMATCHET_MCP_PORT, then the default port) and starts one only when none answers, so an "ok"
# reply alone does not show that the package under test ever ran.
spawned_own_instance() {
    grep -q '^\[spawn\] launching ephemeral instance on port [0-9][0-9]* ' "$1" 2>/dev/null
}
