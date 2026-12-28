#!/usr/bin/env python3
"""differential_records.py -- hand-made records for tests/bats/release_differential.bats.

`make <dir> <tag> <version>` writes one small, valid record of scripts/publish/lib/differential.py:
every stream has one or two entries, and everything that differs from run to run in a real build
is there (times inside the run's window, the build's own version, an encrypted token, queue
columns that move, the command-line client's [spawn] lines). Two records made by this file for
two tags therefore compare equal only because the normalisation rules work.

`edit <dir> <python statements>` changes a record in place; the statements see it as `r`.
`png <path> <width> <height> <x,y,r,g,b> ...` writes a grey picture with the listed pixels set.
"""

import base64
import json
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts", "publish", "lib"))
import differential  # noqa: E402


def png(path, width, height, pixels=()):
    data = bytearray(bytes((90, 90, 90, 255)) * (width * height))
    for x, y, red, green, blue in pixels:
        data[(y * width + x) * 4:(y * width + x) * 4 + 3] = bytes((red, green, blue))
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "wb") as handle:
        handle.write(differential.encode_png(width, height, bytes(data)))


def make(directory, tag, version):
    now = time.time()
    stamp = time.strftime("%Y-%m-%dT%H:%M:%S", time.gmtime(now)) + ".000Z"
    blob = "AQAAANCMnd8BFdERjHoAwE/Cl+sBAAAA" + base64.b64encode(os.urandom(24)).decode("ascii")
    command = {"category": "app", "destructive": False, "params": []}
    create = {"method": "POST", "path": "/rest/api/3/issue", "query": {}, "status": 201,
              "headers": {"content-type": "application/json", "authorization": "<fixture credentials>"},
              "body": {"fields": {"summary": "one", "project": {"key": "UPG"}}}}
    search = {"method": "GET", "path": "/rest/api/3/search/jql", "query": {"jql": ["project = UPG"]}, "status": 200,
              "headers": {"authorization": "<fixture credentials>"}, "body": None}
    record = {
        "schema": differential.RECORD_SCHEMA,
        "meta": {"tag": tag, "version": version, "window": [now - 5, now + 5]},
        "surface": {"commands": {"app.version": command, "ticket.create": dict(command, destructive=True),
                                 "perf.snapshot": command, "commands.list": command},
                    "tools": {"app.version": {"type": "object"}}, "scenarios": {"dock": True},
                    "lua_main": {"smatchet.get_ticket": "function"}, "lua_core": {}},
        "steps": [
            {"id": "app.version#1", "session": "reads", "command": "app.version", "class": "call", "arguments": {},
             "expect": "ok",
             "answer": {"ok": True, "command": "app.version",
                        "data": {"version": version, "startedAt": stamp, "epoch": int(now), "note": "built as " + version,
                                 "items": [{"id": "UPG-1", "summary": "one"}, {"id": "UPG-2", "summary": "two"}]}}},
            {"id": "perf.snapshot#1", "session": "reads", "command": "perf.snapshot", "class": "shape", "arguments": {},
             "expect": "ok", "answer": {"ok": True, "data": {"frameMs": float(len(tag)) + 0.5, "threads": [1, 2]}}},
            {"id": "commands.list#1", "session": "reads", "command": "commands.list", "class": "listing", "arguments": {},
             "expect": "ok", "answer": {"ok": True, "data": {"listedBy": tag}}},
            {"id": "cli version", "session": "cli", "command": None, "class": "call", "arguments": {"argv": ["cmd"]},
             "expect": "exit 0",
             "answer": {"exit_code": 0, "stdout": {"ok": True},
                        "stderr": "[spawn] launching ephemeral instance on port %d ...\n[spawn] child stdout/stderr \u2192 C:\\Temp\\%s.log\n"
                                  "[spawn] sending app.quit ...\nwarning: kept\n" % (20000 + len(tag), tag)}},
            {"id": "exit", "session": "reads", "command": None, "class": "call", "arguments": {}, "expect": "exit 0",
             "answer": {"exit_code": 0}},
        ],
        "requests": {"writes": [search, create, search]},
        "database": {"writes": {
            "location": "user-data", "user_version": 1,
            "schema": {"table tickets_v2": "CREATE TABLE tickets_v2 (backend_key TEXT, id TEXT, summary TEXT)"},
            "tables": {
                "tickets_v2": {"key": ["backend_key", "id"], "rows": [
                    {"backend_key": "Jira", "id": "UPG-1", "summary": "one", "fetched_at": stamp},
                    {"backend_key": "Jira", "id": "UPG-2", "summary": "two", "fetched_at": stamp}]},
                "pending_creates": {"key": ["id"], "rows": [
                    {"id": 1, "backend_key": "Jira", "payload": json.dumps({"summary": "queued", "labels": ["a"]}),
                     "attempts": len(tag), "claimed_by": tag, "claimed_at": stamp, "last_error": None}]},
            }}},
        "files": {"writes": {"names": {"smatchet_config.json": True}, "beside-program": {}, "ini": {}, "other": {},
                             "json": {"smatchet_config.json": {"theme": "dark", "token_enc": blob, "last_started": stamp}}}},
        "images": {"dock": ["dock-1.png", "dock-2.png"]},
    }
    os.makedirs(directory, exist_ok=True)
    for name in record["images"]["dock"]:
        png(os.path.join(directory, "images", name), 80, 60)
    write(directory, record)


def write(directory, record):
    with open(os.path.join(directory, differential.RECORD_FILE), "w", encoding="utf-8") as handle:
        json.dump(record, handle)


def main(argv):
    if argv[0] == "make":
        make(argv[1], argv[2], argv[3])
    elif argv[0] == "edit":
        with open(os.path.join(argv[1], differential.RECORD_FILE), encoding="utf-8") as handle:
            r = json.load(handle)
        exec(argv[2], {"r": r, "json": json})  # test input, written in the bats file
        write(argv[1], r)
    elif argv[0] == "png":
        png(argv[1], int(argv[2]), int(argv[3]), [tuple(int(part) for part in item.split(",")) for item in argv[4:]])
    else:
        raise SystemExit("unknown mode %r" % argv[0])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
