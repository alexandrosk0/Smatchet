#!/usr/bin/env python3
"""soak-profile.py -- the size of a release soak, read from release-gate.json (gate R7).

The soak lanes (command monkey, UI monkey, fuzzers, perf) run nightly at a small
size and, before a release, at the size written under each lane's `soak` entry in
scripts/publish/release-gate.json. This script is the only reader of those sizes
in the workflows, so a lane cannot carry a copy that drifts from the manifest.

  request --workflow <file.yml>
      Print the lane's requested sizes as `name=value` lines (appended to
      $GITHUB_OUTPUT by the lane). Exit 0.

  verify --workflow <file.yml> --measured name=value [--measured ...]
      Compare what the run measured against the lane's `minimum`. Every name in
      `minimum` must be measured, as a whole number, at or above the minimum.
      This is the lane's proof job: release-gate.py accepts a release soak only
      when that job passed. Exit 0 when every minimum is met, 1 when one is not.

Exit 2: bad usage, an unreadable manifest, or a workflow with no soak entry.
Nothing is read from the network and nothing is written but stdout/stderr.
"""

import argparse
import json
import os
import re
import sys

EXIT_OK = 0
EXIT_BELOW = 1
EXIT_USAGE = 2

DEFAULT_MANIFEST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "release-gate.json")
NAME = re.compile(r"[a-z][a-z0-9_]*\Z")
# A measured value is digits only: no sign, no fraction, no exponent, no surrounding space.
COUNT = re.compile(r"[0-9]{1,18}\Z")


class ProfileError(Exception):
    """The manifest or the request cannot be used. Exit 2."""


def _is_count(value):
    return isinstance(value, int) and not isinstance(value, bool) and value > 0


def load_soak(manifest_path, workflow):
    try:
        with open(manifest_path, encoding="utf-8") as handle:
            manifest = json.load(handle)
    except (OSError, ValueError) as error:
        raise ProfileError("cannot read %s: %s" % (manifest_path, error))
    try:
        entry = manifest["workflows"]["required"][workflow]
    except (KeyError, TypeError):
        raise ProfileError("%s is not a required workflow in %s" % (workflow, manifest_path))
    soak = entry.get("soak") if isinstance(entry, dict) else None
    if not isinstance(soak, dict):
        raise ProfileError("%s has no soak entry in %s" % (workflow, manifest_path))
    for key in ("request", "minimum"):
        sizes = soak.get(key)
        if (not isinstance(sizes, dict) or not sizes
                or not all(isinstance(name, str) and NAME.match(name) and _is_count(value)
                           for name, value in sizes.items())):
            raise ProfileError("%s: soak.%s must map lower-case names to whole numbers above zero"
                               % (workflow, key))
    return soak


def parse_measured(pairs):
    measured = {}
    for pair in pairs:
        name, sep, value = pair.partition("=")
        if not sep or not NAME.match(name):
            raise ProfileError("--measured takes name=value, got \"%s\"" % pair)
        if name in measured:
            raise ProfileError("--measured names \"%s\" twice" % name)
        # An empty or non-numeric value is what a lane that never reported looks like. It is
        # kept as None and fails the comparison by name, instead of ending the run as a usage error.
        measured[name] = int(value) if COUNT.match(value) else None
    return measured


def verify(soak, measured):
    """Returns the list of unmet minimums as text. Empty means the soak reached its size."""
    short = []
    for name in sorted(soak["minimum"]):
        need = soak["minimum"][name]
        if name not in measured:
            short.append("%s: not measured (minimum %d)" % (name, need))
        elif measured[name] is None:
            short.append("%s: the run reported no whole number (minimum %d)" % (name, need))
        elif measured[name] < need:
            short.append("%s: measured %d, minimum %d" % (name, measured[name], need))
    return short


def main(argv=None):
    parser = argparse.ArgumentParser(description="Release soak sizes from release-gate.json (gate R7).")
    sub = parser.add_subparsers(dest="command", required=True)
    for name in ("request", "verify"):
        command = sub.add_parser(name)
        command.add_argument("--workflow", required=True, help="workflow file name, e.g. fuzz-smoke.yml")
        command.add_argument("--manifest", default=DEFAULT_MANIFEST)
        if name == "verify":
            command.add_argument("--measured", action="append", default=[], metavar="NAME=VALUE")
    options = parser.parse_args(argv)
    try:
        soak = load_soak(options.manifest, options.workflow)
        if options.command == "request":
            for name in sorted(soak["request"]):
                print("%s=%d" % (name, soak["request"][name]))
            return EXIT_OK
        measured = parse_measured(options.measured)
    except ProfileError as error:
        print("soak-profile: %s" % error, file=sys.stderr)
        return EXIT_USAGE
    short = verify(soak, measured)
    for name in sorted(measured):
        print("soak-profile: %s measured %s=%s" % (options.workflow, name,
                                                    "?" if measured[name] is None else measured[name]))
    if short:
        for line in short:
            print("soak-profile: %s is below release size: %s" % (options.workflow, line), file=sys.stderr)
        return EXIT_BELOW
    print("soak-profile: %s reached release size" % options.workflow)
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
