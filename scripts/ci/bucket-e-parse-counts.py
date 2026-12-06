#!/usr/bin/env python3
"""bucket-e-parse-counts.py -- read the pass/fail counts of one Bucket-E attempt.

Used by the `Bucket-E UI tests (Mesa headless GL)` step of build-and-test.yml, once per
attempt of the `ui_test.run --all ... --spawn` retry loop.

Usage:
    bucket-e-parse-counts.py [--childlog PATH] < parent-output

stdin is everything the --spawn parent printed (stdout and stderr merged, as the lane captures
it). --childlog is the spawned child's log file (the path the parent announces as
`[spawn] child stdout/stderr -> <path>`); it may be empty or name a missing file.

Stdout: exactly one line, "<passed> <failed>", with exit status 0.
Exit status 2, nothing on stdout: no trustworthy counts. The lane maps that to status=broken, so
the fail-closed behaviour of a parse miss is unchanged.

Sources, in order:
  1. The `ui_test.run` JSON envelope the parent prints on stdout. It is a single line starting
     `{"command":"ui_test.run"` (nlohmann orders object keys alphabetically). It is located by that
     marker and decoded with raw_decode, so braces elsewhere in the captured output -- a JSON error
     object on stderr, a `{` in a log line -- cannot corrupt it. (The inline parser this replaces took
     the span from the FIRST `{` to the LAST `}` in the whole output, so one such brace failed the
     parse and read a clean attempt as a collapse.)
  2. Only if no envelope parses: the child log's last `[ui_test] Tests Result: OK|Errors (P/T passed)`
     line (Source/Core/src/Commands/Scenarios/UiTestOutcomeFormat.cpp). A `::warning::` is printed
     so the missing envelope stays visible in the run. Accepted only when the line is internally
     consistent AND positive: `OK` needs P == T > 0, `Errors` needs P < T. `OK (0/0 passed)` and a
     contradictory line are never a pass. The fallback is not used at all when the parent printed an
     error envelope (`"ok":false`); the parent's exit status is deliberately NOT consulted, because a
     parent that died in teardown after the suite finished is exactly the case it recovers.

Python 3, standard library only.
"""

import argparse
import json
import os
import re
import sys

# nlohmann::json sorts keys, so the envelope starts with "command", then "data", then "ok".
ENVELOPE_MARKER = '{"command":"ui_test.run"'
# A parent-printed error envelope (`{"ok":false,...}`: timeout, child-died, handler-error) means the
# parent itself reported that the run failed; the child log must not override that.
PARENT_ERROR_RE = re.compile(r'\{[^\n]*"ok"\s*:\s*false')
TESTS_RESULT_RE = re.compile(r"\[ui_test\] Tests Result: (OK|Errors) \((\d+)/(\d+) passed\)")
# A real child log is a few hundred KiB; refuse to slurp anything absurd into memory.
MAX_CHILDLOG_BYTES = 64 * 1024 * 1024


def _is_count(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def counts_from_envelope(text):
    """Return (passed, failed) from the last decodable ui_test.run envelope, or None."""
    decoder = json.JSONDecoder()
    found = None
    pos = text.find(ENVELOPE_MARKER)
    while pos != -1:
        try:
            obj, _ = decoder.raw_decode(text, pos)
        except (ValueError, RecursionError):  # garbled, truncated or absurdly nested: not an envelope
            obj = None
        data = obj.get("data") if isinstance(obj, dict) else None
        if isinstance(data, dict) and _is_count(data.get("passed")) and _is_count(data.get("failed")):
            found = (data["passed"], data["failed"])
        pos = text.find(ENVELOPE_MARKER, pos + 1)
    return found


def read_childlog(path):
    """Return the child log's text, or None when it is absent, unreadable or oversized."""
    if not path:
        return None
    try:
        if not os.path.isfile(path) or os.path.getsize(path) > MAX_CHILDLOG_BYTES:
            return None
        with open(path, "rb") as handle:
            return handle.read().decode("utf-8", "replace")
    except OSError:
        return None


def counts_from_childlog(text):
    """Return (passed, failed, matched_line) from the last Tests Result line, or None."""
    matches = list(TESTS_RESULT_RE.finditer(text))
    if not matches:
        return None
    last = matches[-1]
    verdict, passed, total = last.group(1), int(last.group(2)), int(last.group(3))
    if total <= 0:
        return None
    if verdict == "OK" and passed != total:
        return None
    if verdict == "Errors" and passed >= total:
        return None
    return passed, total - passed, last.group(0)


def emit_counts(passed, failed):
    """Write the single result line as bytes: no CRLF translation on a Windows runner."""
    sys.stdout.buffer.write(("%d %d\n" % (passed, failed)).encode("ascii"))
    sys.stdout.buffer.flush()


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--childlog", default="", help="path of the spawned child's log")
    args = parser.parse_args(argv)

    parent_output = sys.stdin.buffer.read().decode("utf-8", "replace")

    counts = counts_from_envelope(parent_output)
    if counts is not None:
        sys.stderr.write("[bucket-e-parse] source=envelope passed=%d failed=%d\n" % counts)
        emit_counts(*counts)
        return 0

    parent_failed = PARENT_ERROR_RE.search(parent_output) is not None
    log_text = None if parent_failed else read_childlog(args.childlog)
    recovered = counts_from_childlog(log_text) if log_text is not None else None
    if recovered is not None:
        passed, failed, line = recovered
        sys.stderr.write(
            "::warning::bucket-E: no ui_test.run envelope in the parent output (%d bytes captured); "
            "counts recovered from the spawned-child log: %s\n" % (len(parent_output), line)
        )
        sys.stderr.write("[bucket-e-parse] source=childlog passed=%d failed=%d\n" % (passed, failed))
        emit_counts(passed, failed)
        return 0

    sys.stderr.write(
        "[bucket-e-parse] source=none: no ui_test.run envelope in the parent output (%d bytes captured) "
        "and no usable 'Tests Result' line in the child log (%s)\n"
        % (
            len(parent_output),
            "the parent printed an error envelope; child log not consulted"
            if parent_failed
            else "log not found" if log_text is None else "no consistent result line",
        )
    )
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
