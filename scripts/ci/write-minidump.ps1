# write-minidump.ps1: write a minidump of a running process from outside it.
#
# Used by scripts/ci/ui-monkey-soak.sh for an app that did not exit after it was asked to quit.
# The app's own `debug.dump_self` is not reachable then: a --spawn instance accepts only the
# one-time token its parent CLI held, and shutdown stops the command server first.
#
# The dump type is the one the app's crash handler writes (MiniDumpNormal with
# MiniDumpFilterModulePaths): every thread's stack and the module list, no heap.
#
# Exit: 0 the dump was written, 1 it was not (the reason is on stderr; no file is left behind).
#
# ASCII only, no BOM, LF: Windows PowerShell 5.1 reads a file without a BOM as ANSI.
# SMATCHET_DEVIATION(rule=no-new-ps1; reason=calls dbghelp MiniDumpWriteDump on another process, proven on the windows-2022 runner in run 52409595290, a Python ctypes port is in the R7 follow-up backlog entry; owner=release-gates; revisit=2027-02-28)
param(
    [Parameter(Mandatory = $true)][int]$ProcessId,
    [Parameter(Mandatory = $true)][string]$Path
)
$ErrorActionPreference = 'Stop'
try {
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class SmatchetMiniDump {
    [DllImport("dbghelp.dll", SetLastError = true)]
    public static extern bool MiniDumpWriteDump(IntPtr process, uint processId, SafeFileHandle file,
                                                uint dumpType, IntPtr exception, IntPtr userStream, IntPtr callback);
}
"@
    $process = [System.Diagnostics.Process]::GetProcessById($ProcessId)
    $file = [System.IO.File]::Open($Path, [System.IO.FileMode]::Create, [System.IO.FileAccess]::ReadWrite,
                                   [System.IO.FileShare]::None)
    $written = $false
    $win32 = 0
    try {
        # 0x80 = MiniDumpNormal (0) | MiniDumpFilterModulePaths (0x80)
        $written = [SmatchetMiniDump]::MiniDumpWriteDump($process.Handle, [uint32]$ProcessId, $file.SafeFileHandle,
                                                          [uint32]0x80, [IntPtr]::Zero, [IntPtr]::Zero, [IntPtr]::Zero)
        $win32 = [System.Runtime.InteropServices.Marshal]::GetLastWin32Error()
    } finally {
        $file.Close()
    }
    if (-not $written) {
        Remove-Item -Force -ErrorAction SilentlyContinue $Path
        [Console]::Error.WriteLine("write-minidump: MiniDumpWriteDump failed for pid $ProcessId (Win32 error $win32)")
        exit 1
    }
    exit 0
} catch {
    Remove-Item -Force -ErrorAction SilentlyContinue $Path
    [Console]::Error.WriteLine("write-minidump: $($_.Exception.Message)")
    exit 1
}
