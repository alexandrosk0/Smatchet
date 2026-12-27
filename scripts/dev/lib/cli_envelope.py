#!/usr/bin/env python3
"""cli_envelope.py -- read the result envelope of one `Smatchet.exe cmd ...` run.

stdin is everything the run printed, stdout and stderr merged. The envelope is the JSON object
`{"command": ..., "data": ... | "error": ..., "ok": ...}`; it may have log lines with braces before
and after it, so each `{"` is tried as the start of an object instead of taking the first `{` to the
last `}`. The last envelope wins: an error reported after a result means the run failed.

Usage:
    cli_envelope.py          print `data` as JSON
    cli_envelope.py FIELD    print `data[FIELD]` as JSON, or "MISSING" when the field is absent

Exit 0 with one line on stdout; exit 1 with the reason on stderr when there is no envelope, or when
FIELD was not given and the envelope carries no `data` object. Python 3, standard library only.
"""

import json
import re
import sys

# A non-empty JSON object. Other braces are not tried: a failed decode costs a scan of the whole text.
OBJECT_START_RE = re.compile(r'\{\s*"')


def find_envelope(text):
    """Return the last CLI envelope in text, or None."""
    decoder = json.JSONDecoder()
    found = None
    match = OBJECT_START_RE.search(text)
    while match:
        end = match.start() + 1
        try:
            obj, end = decoder.raw_decode(text, match.start())
        except (ValueError, RecursionError):  # not JSON after all, or a truncated object
            obj = None
        if isinstance(obj, dict) and "command" in obj and ("data" in obj or "error" in obj):
            found = obj
        match = OBJECT_START_RE.search(text, end)
    return found


def main(argv):
    if len(argv) > 1:
        sys.stderr.write("usage: cli_envelope.py [FIELD] < output\n")
        return 2
    text = sys.stdin.buffer.read().decode("utf-8", "replace")
    envelope = find_envelope(text)
    if envelope is None:
        sys.stderr.write("cli_envelope: no command envelope in %d characters of output\n" % len(text))
        return 1
    data = envelope.get("data")
    if argv:
        value = data.get(argv[0], "MISSING") if isinstance(data, dict) else "MISSING"
    elif isinstance(data, dict):
        value = data
    else:
        sys.stderr.write("cli_envelope: the envelope has no data: %s\n" % json.dumps(envelope.get("error")))
        return 1
    # Bytes, so a Windows Python does not write CRLF into a shell comparison.
    sys.stdout.buffer.write((json.dumps(value) + "\n").encode("ascii"))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
