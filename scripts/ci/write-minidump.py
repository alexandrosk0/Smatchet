#!/usr/bin/env python3
"""write-minidump.py: write a minidump of a running process from outside it (Windows only).

Used by scripts/ci/lib/hang-dump.sh for an app that did not exit after it was asked to quit,
or whose monkey walk or UI-test run timed out. The app's own `debug.dump_self` is not reachable then: a --spawn
instance accepts only the one-time token its parent CLI held, and shutdown stops the command
server first.

The dump type is the one the app's crash handler writes (MiniDumpNormal with
MiniDumpFilterModulePaths): every thread's stack and the module list, no heap.

Standard library only (ctypes). Exit: 0 the dump was written, 1 it was not (the reason is on
stderr and no file is left behind), 2 bad arguments.
"""

from __future__ import annotations

import argparse
import contextlib
import os
import sys

# MiniDumpNormal (0) | MiniDumpFilterModulePaths (0x80)
DUMP_TYPE = 0x80
PROCESS_VM_READ = 0x0010
PROCESS_QUERY_INFORMATION = 0x0400
GENERIC_WRITE = 0x40000000
CREATE_ALWAYS = 2
FILE_ATTRIBUTE_NORMAL = 0x80


class DumpError(Exception):
    """The dump was not written; the message is the reason."""


def _remove(path: str) -> None:
    with contextlib.suppress(OSError):
        os.remove(path)


def write_minidump(pid: int, out_path: str) -> None:
    """Write a minidump of process `pid` to `out_path`. Raises DumpError; leaves no file on failure."""
    if sys.platform != "win32":
        raise DumpError(
            f"a minidump of another process needs Windows (this is {sys.platform})"
        )

    import ctypes
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    dbghelp = ctypes.WinDLL("dbghelp", use_last_error=True)

    invalid_handle = wintypes.HANDLE(-1).value

    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.CreateFileW.argtypes = [
        wintypes.LPCWSTR,
        wintypes.DWORD,
        wintypes.DWORD,
        wintypes.LPVOID,
        wintypes.DWORD,
        wintypes.DWORD,
        wintypes.HANDLE,
    ]
    kernel32.CreateFileW.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL
    dbghelp.MiniDumpWriteDump.argtypes = [
        wintypes.HANDLE,
        wintypes.DWORD,
        wintypes.HANDLE,
        wintypes.DWORD,
        wintypes.LPVOID,
        wintypes.LPVOID,
        wintypes.LPVOID,
    ]
    dbghelp.MiniDumpWriteDump.restype = wintypes.BOOL

    def win_error(what: str) -> DumpError:
        # MiniDumpWriteDump reports an HRESULT here, the other calls a Win32 code: hex reads for both.
        code = ctypes.get_last_error()
        return DumpError(
            f"{what} failed for pid {pid} "
            f"(error 0x{code & 0xFFFFFFFF:08X}: {ctypes.FormatError(code).strip()})"
        )

    process = kernel32.OpenProcess(
        PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid
    )
    if not process:
        raise win_error("OpenProcess")
    try:
        # No sharing: nothing reads a half-written dump.
        file_handle = kernel32.CreateFileW(
            out_path, GENERIC_WRITE, 0, None, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, None
        )
        if not file_handle or file_handle == invalid_handle:
            raise win_error("CreateFileW")
        error = None
        try:
            if not dbghelp.MiniDumpWriteDump(
                process, pid, file_handle, DUMP_TYPE, None, None, None
            ):
                error = win_error("MiniDumpWriteDump")
        finally:
            closed = kernel32.CloseHandle(file_handle)
            if not closed and error is None:
                error = win_error("CloseHandle on the dump file")
        if error is not None:
            _remove(out_path)
            raise error
    finally:
        kernel32.CloseHandle(process)

    try:
        with open(out_path, "rb") as dump:
            magic = dump.read(4)
    except OSError as exc:
        _remove(out_path)
        raise DumpError(f"the dump of pid {pid} cannot be read back: {exc}") from exc
    if magic != b"MDMP":
        _remove(out_path)
        raise DumpError(
            f"the file written for pid {pid} is not a minidump (it does not start with MDMP)"
        )


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        description="Write a minidump of a running process (Windows only)."
    )
    parser.add_argument(
        "--pid", type=int, required=True, help="id of the process to dump"
    )
    parser.add_argument("--out", required=True, help="path of the .dmp file to write")
    args = parser.parse_args(argv)
    if args.pid <= 0:
        parser.error("--pid must be a positive process id")
    try:
        write_minidump(args.pid, args.out)
    except DumpError as exc:
        print(f"write-minidump: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:  # a missing dbghelp.dll, a path that cannot be created
        _remove(args.out)
        print(f"write-minidump: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
