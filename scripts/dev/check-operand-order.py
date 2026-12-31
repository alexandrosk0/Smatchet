#!/usr/bin/env python3
"""Finds test comparisons whose result depends on which side runs first.

`CHECK(rule.Filter(rows) == (rows.size() == 3))` changes `rows` on one side and reads it on
the other. C++14 leaves the order open, and Clang and MSVC differ, so it passes on Linux and
fails on Windows. The fix is to store one side in a variable first. The rule itself is in
check-operand-order.query (clang-query matchers).

  check-operand-order.py --selftest      the query against tests/lint/operand_order.cases.cpp
  check-operand-order.py --base <ref>    test files changed since the merge base with <ref>
  check-operand-order.py --all           every compiled test file (about 3 minutes on 4 cores)
  check-operand-order.py <file.cpp> ...

Needs clang-query (package clang-tools; CLANG_QUERY names another binary) and a build directory
configured with SMATCHET_BUILD_TESTS=ON (--build-dir, default build/posix-core-check). A changed
file that this build does not compile (tests/ui, Windows-only tests) is named and left out.

Exit: 0 nothing found, 1 comparisons found, 2 the check could not run.
"""

import argparse
import json
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
QUERY = ROOT / "scripts/dev/check-operand-order.query"
CASES = ROOT / "tests/lint/operand_order.cases.cpp"
FILE_TIMEOUT_S = 300


class CannotRun(Exception):
    pass


def compiled_tests(build_dir):
    """The test sources the build directory compiles, as resolved paths."""
    database = build_dir / "compile_commands.json"
    try:
        entries = json.loads(database.read_text(encoding="utf-8"))
        paths = {(Path(e["directory"]) / e["file"]).resolve() for e in entries}
    except (OSError, ValueError, KeyError, TypeError) as error:
        raise CannotRun(f"cannot read {database}: {error}") from error
    tests = {p for p in paths if (ROOT / "tests") in p.parents}
    if not tests:
        raise CannotRun(f"{database} compiles no test file: configure with SMATCHET_BUILD_TESTS=ON")
    return tests


def changed_tests(base):
    """The .cpp files under tests/ changed since the merge base, uncommitted and new ones included."""
    merge_base = git("merge-base", base, "HEAD").strip()
    names = git("diff", "--name-only", "-z", "--diff-filter=d", merge_base, "--", "tests/*.cpp")
    names += git("ls-files", "--others", "--exclude-standard", "-z", "--", "tests/*.cpp")
    return sorted((ROOT / name).resolve() for name in names.split("\0") if name)


def git(*args):
    result = subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise CannotRun(f"git {args[0]} failed: {result.stderr.strip()}")
    return result.stdout


def query_file(path, build_dir):
    """The line numbers of the comparisons found in one file."""
    command = [os.environ.get("CLANG_QUERY", "clang-query"), "-p", str(build_dir), "-f", str(QUERY), str(path)]
    try:
        result = subprocess.run(command, capture_output=True, text=True, errors="replace",
                                timeout=FILE_TIMEOUT_S, check=False)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise CannotRun(f"clang-query on {path}: {error}") from error
    output = result.stdout + result.stderr
    # clang-query exits 0 after a parse error, and then has not seen the whole file.
    errors = [line for line in output.splitlines() if re.search(r"(^|\s)(fatal )?error: |^Error ", line)]
    # One count per `match` in the query; fewer means that one was not run.
    counts = re.findall(r"^\d+ match(?:es)?\.$", output, re.MULTILINE)
    expected = len(re.findall(r"^match ", QUERY.read_text(encoding="utf-8"), re.MULTILINE))
    if result.returncode != 0 or errors or len(counts) != expected:
        detail = "\n  ".join(errors[:5] or output.splitlines()[-5:])
        raise CannotRun(f"clang-query could not read {path}:\n  {detail}")
    found = re.findall(r'^(.*):(\d+):\d+: note: "comparison" binds here$', output, re.MULTILINE)
    return sorted({int(line) for _, line in found})


# selftest: asserts-failure (the lines marked FLAG must be found, and no other line)
def selftest(build_dir):
    lines = CASES.read_text(encoding="utf-8").splitlines()
    expected = [number for number, line in enumerate(lines, 1) if line.endswith("// FLAG")]
    found = query_file(CASES, build_dir)
    if not expected or found != expected:
        print(f"check-operand-order --selftest: FAIL, expected lines {expected}, found {found}")
        return 1
    print(f"check-operand-order --selftest: PASS ({len(expected)} cases found, the others left alone)")
    return 0


def check(paths, build_dir):
    with ThreadPoolExecutor(max_workers=os.cpu_count() or 1) as pool:
        results = list(pool.map(lambda path: query_file(path, build_dir), paths))
    count = 0
    for path, lines in zip(paths, results):
        source = path.read_text(encoding="utf-8", errors="replace").splitlines()
        for line in lines:
            count += 1
            print(f"{path.relative_to(ROOT)}:{line}: {source[line - 1].strip()}")
    if count:
        print(f"check-operand-order: {count} comparison(s) change a variable on one side and read it on the "
              "other; the order is not fixed. Store one side in a variable first.")
        return 1
    print(f"check-operand-order: nothing found in {len(paths)} file(s)")
    return 0


def run(args):
    build_dir = (ROOT / args.build_dir).resolve()
    if args.selftest:
        return selftest(build_dir)
    compiled = compiled_tests(build_dir)
    if args.all:
        wanted = sorted(compiled)
    elif args.base:
        wanted = changed_tests(args.base)
    else:
        wanted = [Path(name).resolve() for name in args.files]
        for path in wanted:
            if path not in compiled:
                raise CannotRun(f"{path} is not a test file that {args.build_dir} compiles")
    for path in wanted:
        if path not in compiled:
            print(f"check-operand-order: not compiled by {args.build_dir}, left out: {path}")
    return check([path for path in wanted if path in compiled], build_dir)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--selftest", action="store_true")
    mode.add_argument("--base", metavar="REF")
    mode.add_argument("--all", action="store_true")
    mode.add_argument("files", nargs="*", default=[], metavar="FILE")
    parser.add_argument("--build-dir", default="build/posix-core-check")
    args = parser.parse_args()
    try:
        return run(args)
    except CannotRun as error:
        print(f"check-operand-order: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
