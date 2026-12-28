#!/usr/bin/env python3
"""ui-test-coverage.py -- fail when a UI test did its work in no CI lane.

A UI test that cannot run logs "SKIP: ..." and returns, and the engine counts it as passed. Most of
them wait for a fixture only another lane has, so each lane is green on its own and a test that skips
in every one of them is never noticed.

Usage:
    ui-test-coverage.py --records DIR --allow FILE

DIR holds the records of every lane, searched recursively: ui_test.run (UiTestScenario.cpp) writes one
JSON file per run, {"filter", "ran", "skipped", "failed"}, when SMATCHET_UI_TEST_RECORD_DIR is set. The
run without a filter (`--all`) has to be among them. A file cut off in the middle, from an app killed
while it wrote, counts for nothing.

FILE lists the tests that run in no lane on purpose, one per line: `Category/Name  # reason`.

Exit status: 0 every test ran or is listed; 1 a test ran nowhere, or a listed one ran or no longer
exists; 2 the records or the list cannot be used.

Python 3, standard library only.
"""

import argparse
import json
import os
import sys


def read_records(root):
    """Return (registered, ran) over every record below root; registered is None without an --all run."""
    registered = set()
    ran = set()
    has_full_run = False
    for folder, _, files in sorted(os.walk(root)):
        for file_name in sorted(files):
            path = os.path.join(folder, file_name)
            try:
                with open(path, encoding="utf-8") as handle:
                    record = json.load(handle)
            except ValueError:
                print("::warning::ui-test-coverage: %s is not whole and is ignored" % path)
                continue
            try:
                lists = {key: set(record[key]) for key in ("ran", "skipped", "failed")}
                has_full_run = has_full_run or record["filter"] == ""
            except (KeyError, TypeError) as error:
                raise ValueError("%s is no record of a UI test run: %r" % (path, error))
            ran |= lists["ran"]
            registered |= lists["ran"] | lists["skipped"] | lists["failed"]
    return (registered if has_full_run else None), ran


def read_allowed(path):
    allowed = set()
    with open(path, encoding="utf-8-sig") as handle:
        for number, raw in enumerate(handle, 1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            name, _, reason = line.partition("#")
            if not reason.strip():
                raise ValueError("%s:%d: '%s' has no reason" % (path, number, name.strip()))
            allowed.add(name.strip())
    return allowed


def main():
    parser = argparse.ArgumentParser(description="Fail when a UI test did its work in no CI lane.")
    parser.add_argument("--records", required=True)
    parser.add_argument("--allow", required=True)
    args = parser.parse_args()
    try:
        registered, ran = read_records(args.records)
        allowed = read_allowed(args.allow)
    except (OSError, ValueError) as error:
        print("::error::ui-test-coverage: %s" % error)
        return 2
    if not registered:
        print("::error::ui-test-coverage: no record of the run without a filter below %s" % args.records)
        return 2

    problems = [(name, "skips in every lane. Give it a lane, or list it in %s with a reason" % args.allow)
                for name in sorted(registered - ran - allowed)]
    problems += [(name, "is listed in %s and ran. Remove its line" % args.allow) for name in sorted(allowed & ran)]
    problems += [(name, "is listed in %s and is no test. Remove its line" % args.allow)
                 for name in sorted(allowed - registered)]
    for name, what in problems:
        print("::error::ui-test-coverage: %s %s." % (name, what))
    print("ui-test-coverage: %d tests, %d ran in a lane, %d listed as run in none." %
          (len(registered), len(ran), len(allowed)))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
