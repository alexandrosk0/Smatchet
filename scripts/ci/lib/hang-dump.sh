#!/usr/bin/env bash
# scripts/ci/lib/hang-dump.sh
#
# Keeps the evidence of an app that hangs, before the caller ends it. Source this file; it runs nothing by itself.
# The caller sets, before the first call:
#   HANG_DUMP_EXE     the app the processes were started from; its PDB beside it names the stacks
#   HANG_DUMP_DIR     where the minidumps go; created when needed
#   HANG_DUMP_TAG     how the caller's messages begin
#   HANG_DUMP_SECS    how long writing one dump may take                      (default 45)
#   HANG_DUMP_PYTHON  the Python that runs write-minidump.py                   (default python)
#   HANG_DUMP_CDB     the debugger that prints the stacks                      (default: cdb.exe on PATH, else the
#                     one of the Windows SDK)

_HANG_DUMP_CI_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
HANG_DUMP_SECS="${HANG_DUMP_SECS:-45}"
HANG_DUMP_PYTHON="${HANG_DUMP_PYTHON:-python}"
dump_note=""
dump_file=""

# print_stacks <dump>: every thread's stack, named from the PDB beside the exe, into the log, so the
# diagnosis does not need the dump's download. Needs cdb.exe (Windows SDK); says so when it is missing.
# Changes no verdict. No symbol server: only the build's own folder is searched.
print_stacks() {
    local exe_dir cdb="${HANG_DUMP_CDB:-}" sdk="/c/Program Files (x86)/Windows Kits/10/Debuggers/x64/cdb.exe"
    if [ -z "$cdb" ]; then
        cdb="$(command -v cdb.exe || true)"
        [ -n "$cdb" ] || [ ! -f "$sdk" ] || cdb="$sdk"
    fi
    if [ -z "$cdb" ]; then
        echo "$HANG_DUMP_TAG: no stacks: cdb.exe (Windows SDK debugger) is not on this machine; the dump itself is kept."
        return 0
    fi
    exe_dir="$(cygpath -w "$(dirname "$HANG_DUMP_EXE")")"
    # -i: the dump holds no unwind data, so the stacks need the system DLLs it was taken with.
    echo "===== stacks of the app that did not exit ====="
    env -u _NT_SYMBOL_PATH -u _NT_ALT_SYMBOL_PATH MSYS_NO_PATHCONV=1 timeout -k 5 120 "$cdb" \
        -z "$(cygpath -w "$1")" -y "$exe_dir" -i "$exe_dir;C:\Windows\System32" -c '~*kc 40; q' 2>&1 < /dev/null \
        | awk 'NR <= 900 { print substr($0, 1, 240) }' \
        || echo "$HANG_DUMP_TAG: cdb did not finish; the dump itself is kept."
    return 0
}

# capture_hang_dump <process ids, space separated>
# The app outlived its quit wait and is about to be killed. Take a minidump of it first, from
# outside (write-minidump.py: every thread's stack and the module list, no heap). The app's
# own debug.dump_self cannot be used here: a --spawn instance accepts only the one-time token
# its parent CLI held, and shutdown stops the command server first. Whatever happens here is
# logged and changes no verdict. Output goes to the caller's stdout; sets dump_file (the first
# dump written) and dump_note (one line: what was or was not captured).
capture_hang_dump() {
    local id target err rc triage
    dump_note=""
    dump_file=""
    if ! command -v cygpath >/dev/null 2>&1 || ! command -v "$HANG_DUMP_PYTHON" >/dev/null 2>&1; then
        dump_note="no dump: taking one needs Windows (cygpath and $HANG_DUMP_PYTHON)"
        return 0
    fi
    if ! mkdir -p "$HANG_DUMP_DIR"; then
        dump_note="no dump: cannot create $HANG_DUMP_DIR"
        return 0
    fi
    err="$(mktemp)" || { dump_note="no dump: mktemp failed"; return 0; }
    for id in $1; do
        [[ "$id" =~ ^[0-9]+$ ]] || continue
        target="$HANG_DUMP_DIR/smatchet-hang-$id.dmp"
        rc=0
        MSYS_NO_PATHCONV=1 timeout -k 5 "$HANG_DUMP_SECS" "$HANG_DUMP_PYTHON" \
            "$(cygpath -w "$_HANG_DUMP_CI_DIR/write-minidump.py")" --pid "$id" --out "$(cygpath -w "$target")" \
            > "$err" 2>&1 < /dev/null || rc=$?
        if [ "$rc" -eq 0 ] && [ -s "$target" ]; then
            [ -n "$dump_file" ] || dump_file="$target"
            dump_note="${dump_note:+$dump_note; }minidump of pid $id: $target (every thread's stack; open it with the PDB of this build)"
        else
            rm -f "$target"
            dump_note="${dump_note:+$dump_note; }no dump of pid $id (exit $rc: $(tr -d '\r' < "$err" | tr '\n' ' ' | cut -c1-300))"
        fi
    done
    rm -f "$err"
    [ -n "$dump_note" ] || dump_note="no dump: no process id to dump"
    triage="$_HANG_DUMP_CI_DIR/../../agent-layer/agents/scripts/core/dump-triage.sh"
    if [ -n "$dump_file" ] && [ -f "$triage" ]; then
        echo "===== dump triage (no symbols) ====="
        # awk reads to the end of its input, so the triage is never cut off by a closed pipe.
        timeout -k 5 60 bash "$triage" "$dump_file" 2>&1 | awk 'NR <= 80 { print substr($0, 1, 300) }' \
            || echo "$HANG_DUMP_TAG: dump triage did not finish; the dump itself is kept."
    fi
    [ -z "$dump_file" ] || print_stacks "$dump_file"
    return 0
}
