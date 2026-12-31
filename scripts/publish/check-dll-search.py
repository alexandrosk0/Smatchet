#!/usr/bin/env python3
"""Check that a Windows exe loads the DLLs it is linked with from System32 only.

The linker writes that rule (/DEPENDENTLOADFLAG:0x800) into the load configuration of the
exe. Without it Windows looks beside the exe first. Reads the file only, so it runs anywhere.

Usage: python scripts/publish/check-dll-search.py <exe>
Exit codes: 0 the rule is there, 1 it is not, or the file is not a 64-bit Windows program.
"""

import struct
import sys

SEARCH_SYSTEM32 = 0x800
PE32_PLUS = 0x20B
LOAD_CONFIG_DIRECTORY = 10
DATA_DIRECTORIES = 112  # offset in the PE32+ optional header
DEPENDENT_LOAD_FLAGS = 0x4E  # offset in IMAGE_LOAD_CONFIG_DIRECTORY64


def dependent_load_flags(data):
    """The flags, or a ValueError that says what is missing."""
    if data[:2] != b"MZ":
        raise ValueError("not a Windows program")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("not a Windows program")
    section_count, optional_size = struct.unpack_from("<2xH12xH", data, pe + 4)
    optional = pe + 24
    if struct.unpack_from("<H", data, optional)[0] != PE32_PLUS:
        raise ValueError("not a 64-bit program")
    directory_count = struct.unpack_from("<I", data, optional + DATA_DIRECTORIES - 4)[0]
    if directory_count <= LOAD_CONFIG_DIRECTORY:
        raise ValueError("it has no load configuration")
    address = struct.unpack_from("<I", data, optional + DATA_DIRECTORIES + 8 * LOAD_CONFIG_DIRECTORY)[0]
    if address == 0:
        raise ValueError("it has no load configuration")
    for index in range(section_count):
        header = optional + optional_size + 40 * index
        _, begin, raw_size, raw_begin = struct.unpack_from("<4I", data, header + 8)
        if begin <= address < begin + raw_size:
            config = raw_begin + address - begin
            if struct.unpack_from("<I", data, config)[0] < DEPENDENT_LOAD_FLAGS + 2:
                raise ValueError("its load configuration is too old to hold the rule")
            return struct.unpack_from("<H", data, config + DEPENDENT_LOAD_FLAGS)[0]
    raise ValueError("its load configuration is outside every section")


def main(argv):
    if len(argv) != 2:
        sys.stderr.write(__doc__)
        return 1
    try:
        with open(argv[1], "rb") as exe:
            flags = dependent_load_flags(exe.read())
    except (OSError, ValueError, struct.error) as error:
        sys.stderr.write("check-dll-search: %s: %s\n" % (argv[1], error))
        return 1
    if flags != SEARCH_SYSTEM32:
        sys.stderr.write("check-dll-search: %s: the DLL search rule is 0x%x, expected 0x%x (System32 only)\n"
                         % (argv[1], flags, SEARCH_SYSTEM32))
        return 1
    print("check-dll-search: OK: %s loads its DLLs from System32 only" % argv[1])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
