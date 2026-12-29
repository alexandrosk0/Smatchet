#!/usr/bin/env bats
# tests/bats/release_fixtures.bats
# ----------------------------------------------------------------------------
# Guards scripts/publish/capture-release-fixtures.py (release gate R4,
# docs/audits/TESTING_INFRA_AUDIT.md § 6.3) and the committed fixture sets.
#
# Properties:
#   1. the committed sets under tests/fixtures/releases/ match their manifests,
#      and the two floor releases are among them;
#   2. `capture` writes a set whose manifest records the build's own data, and
#      never overwrites a set;
#   3. `verify` refuses a changed file, an unlisted file, a set missing from
#      the index, an index entry with no set, and an empty index;
#   4. the privacy scan refuses machine or credential data instead of
#      rewriting a captured file;
#   5. `published` refuses when a published release has no stored set, and
#      `add` stores a verified capture and indexes it, or changes nothing.
#
# The capture cases run a STUB executable (a small local HTTP server that answers
# the command endpoint and writes a profile); a real capture needs a released Windows
# build and runs in .github/workflows/release-fixtures-capture.yml.
#
# selftest: every NEGATIVE case asserts a non-zero exit AND the reason text.
# ----------------------------------------------------------------------------

setup() {
    # The script checks its final error more strictly on a hosted runner; each case sets that itself.
    unset GITHUB_ACTIONS
    REPO_ROOT="$(git rev-parse --show-toplevel)"
    SCRIPT="$REPO_ROOT/scripts/publish/capture-release-fixtures.py"
    INPUT="$REPO_ROOT/tests/fixtures/releases/_capture-input/linear-backend.json"
    PY="$(command -v python3 || command -v python)"
    WORK="$BATS_TEST_TMPDIR"
    STUB="$WORK/stub/Smatchet"
    mkdir -p "$WORK/stub" "$WORK/out"
    cat > "$STUB" <<STUB_EOF
#!$PY
STUB_EOF
    cat >> "$STUB" <<'STUB_EOF'
# A stand-in for a released build: `--ephemeral --mcp-port N` serves the command endpoint the capture drives,
# writes a small profile on the first ticket listing, and exits 0 on app.quit.
import json, os, sqlite3, sys, threading
from http.server import BaseHTTPRequestHandler, HTTPServer

ud = os.environ["SMATCHET_USER_DATA"]
token = os.environ["SMATCHET_MCP_SPAWN_TOKEN"]
assert os.environ["SMATCHET_TRACKER_TYPE"] == "Linear"
ids = ["FIX-1", "FIX-2", "FIX-3"]


def read_only():
    """As the released builds: a profile with no config file, or one that does not say otherwise, is read-only."""
    try:
        with open(os.path.join(ud, "smatchet_config.json"), encoding="utf-8") as handle:
            return json.load(handle).get("read_only_mode", True) is not False
    except (OSError, ValueError):
        return True


def write_profile():
    race = os.environ.get("STUB_RACE_DIR", "")
    if race:
        os.makedirs(race, exist_ok=True)
    extra = os.environ.get("STUB_CONFIG_EXTRA", "")
    # As the released builds: a save keeps the keys already in the file.
    keep = "" if read_only() else ', "read_only_mode": false'
    with open(os.path.join(ud, "smatchet_config.json"), "w") as f:
        f.write('{"layout_schema_version": 9, "log_min_level": "info"%s%s}\n' % (keep, extra))
    with open(os.path.join(ud, "instance.json"), "w") as f:
        f.write("not kept\n")
    c = sqlite3.connect(os.path.join(ud, "Smatchet_LocalCache.sqlite"))
    c.execute("CREATE TABLE IF NOT EXISTS tickets_v2 (backend_key TEXT NOT NULL, id TEXT NOT NULL, PRIMARY KEY(backend_key, id))")
    c.execute("CREATE TABLE IF NOT EXISTS ticket_field_values_v2 (backend_key TEXT, ticket_id TEXT, field_key TEXT, field_value TEXT)")
    c.execute("CREATE TABLE IF NOT EXISTS pending_creates (id INTEGER PRIMARY KEY, payload TEXT NOT NULL, backend_key TEXT NOT NULL)")
    for i in ids:
        c.execute("INSERT OR IGNORE INTO tickets_v2 VALUES ('linear', ?)", (i,))
        c.execute("INSERT INTO ticket_field_values_v2 VALUES ('linear', ?, 'summary', ?)", (i, "Summary of " + i))
    c.commit()
    c.close()


def queue_create():
    c = sqlite3.connect(os.path.join(ud, "Smatchet_LocalCache.sqlite"))
    c.execute("INSERT INTO pending_creates (payload, backend_key) VALUES ('{\"summary\":\"queued\"}', 'linear')")
    c.commit()
    c.close()


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.headers.get("X-Smatchet-Token") != token:
            self.send_response(401)
            self.end_headers()
            return
        name = body["name"]
        envelope = {"ok": True, "data": {"items": []}}
        if name == "app.version":
            envelope["data"] = {"version": os.environ.get("STUB_VERSION", "9.9.9") + os.environ.get("STUB_VERSION_SUFFIX", "")}
        elif name == "tickets.list_active":
            write_profile()
            envelope["data"] = {"items": [{"id": i, "summary": "Summary of " + i} for i in ids]}
        elif name == "ticket.create" and body["arguments"].get("__confirm") is not True:
            envelope = {"ok": False, "error": {"code": "confirm-required"}}
        elif name == "ticket.create" and read_only():
            envelope = {"ok": False, "error": {"code": "handler-error", "message": "Failed to queue offline create."}}
        elif name == "ticket.create" and os.environ.get("STUB_NO_QUEUE") != "1":
            queue_create()
        elif name == "config.set" and os.environ.get("STUB_CONFIRM") and body["arguments"].get("__confirm") is not True:
            envelope = {"ok": False, "error": {"code": "confirm-required"}}
        elif name == "config.set" and body["arguments"].get("__confirm") is True and not os.environ.get("STUB_CONFIRM"):
            envelope = {"ok": False, "error": {"code": "unknown-argument"}}
        elif name == "pane.list":
            envelope = {"ok": False, "error": {"code": "unsupported", "message": os.environ.get("STUB_ERROR_TEXT", "")}}
        elif name == "app.quit":
            threading.Thread(target=self.server.shutdown).start()
        # The MCP result shape: the envelope as the text of the first content item.
        payload = json.dumps({"content": [{"type": "text", "text": json.dumps(envelope)}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


assert sys.argv[1:3] == ["--ephemeral", "--mcp-port"], sys.argv
HTTPServer(("127.0.0.1", int(sys.argv[3])), Handler).serve_forever()
sys.exit(int(os.environ.get("STUB_EXIT_CODE", "0")))
STUB_EOF
    chmod +x "$STUB"
}

# Captures one set with the stub. $1 = version, rest = extra capture arguments.
capture_stub() {
    local version="$1"
    shift
    STUB_VERSION="${version#v}" "$PY" "$SCRIPT" capture --version "$version" --out "$WORK/out" \
        --work "$WORK/work-$version-$RANDOM" --input "$INPUT" --exe "$STUB" "$@"
}

write_index() {
    printf '{"schema": 1, "sets": [%s]}\n' "$1" > "$WORK/out/index.json"
}

needs_posix_stub() {
    case "$(uname -s)" in
        MINGW* | MSYS* | CYGWIN*) skip "the stub executable is a script; Windows cannot spawn it as a process" ;;
    esac
}

@test "committed sets: every set matches its manifest, and the floor releases are present" {
    run "$PY" "$SCRIPT" verify --root "$REPO_ROOT/tests/fixtures/releases" --require v0.6.9 --require v0.7.0
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"v0.6.9"* ]]
    [[ "$output" == *"v0.7.0"* ]]
}

@test "committed sets: verify fails when a required release has no set" {
    run "$PY" "$SCRIPT" verify --root "$REPO_ROOT/tests/fixtures/releases" --require v99.0.0
    [ "$status" -eq 1 ]
    [[ "$output" == *"required set v99.0.0 is not in index.json"* ]]
}

@test "capture: the manifest records the files, the steps and the build's own data" {
    needs_posix_stub
    run capture_stub v9.9.9
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ -f "$WORK/out/v9.9.9/smatchet_config.json" ]
    [ -f "$WORK/out/v9.9.9/Smatchet_LocalCache.sqlite" ]
    [ ! -e "$WORK/out/v9.9.9/instance.json" ]
    run "$PY" - "$WORK/out/v9.9.9/manifest.json" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
assert m["schema"] == 1 and m["version"] == "v9.9.9", m
assert sorted(f["name"] for f in m["files"]) == ["Smatchet_LocalCache.sqlite", "smatchet_config.json"], m["files"]
assert all(len(f["sha256"]) == 64 and f["size"] > 0 for f in m["files"])
assert [t["id"] for t in m["expect"]["tickets"]] == ["FIX-1", "FIX-2", "FIX-3"], m["expect"]
assert m["expect"]["tickets"][0] == {"backend_key": "linear", "id": "FIX-1", "summary": "Summary of FIX-1"}
assert m["expect"]["backend_keys"] == ["linear"]
assert m["expect"]["pending_creates"] == [{"backend_key": "linear", "payload": '{"summary":"queued"}'}]
assert m["expect"]["user_version"] == 0 and m["expect"]["layout_schema_version"] == 9
assert len(m["reported"]["tickets"]) == 3
assert "instance.json" in m["not_kept"]
failed = [s["command"] for s in m["steps"] if not s["ok"]]
assert failed == ["pane.list"], failed
assert m["steps"][-1]["command"] == "app.quit" and m["steps"][-1]["exit_code"] == 0
assert m["captured"]["input_sha256"] and "work-" not in json.dumps(m)
PY
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    write_index '"v9.9.9"'
    run "$PY" "$SCRIPT" verify --root "$WORK/out" --require v9.9.9
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "capture: a build that wants a setting confirmed gets the confirmation, an older one is not sent it" {
    needs_posix_stub
    STUB_CONFIRM=1 capture_stub v9.9.9
    capture_stub v9.9.8
    run "$PY" - "$WORK/out" <<'PY'
import json, sys
for version, wanted in (("v9.9.9", True), ("v9.9.8", None)):
    steps = json.load(open("%s/%s/manifest.json" % (sys.argv[1], version)))["steps"]
    sent = [s for s in steps if s["command"] == "config.set"]
    assert len(sent) == 1 and sent[0]["ok"] and sent[0]["arguments"].get("__confirm") is wanted, (version, sent)
print("ok")
PY
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "capture: a set that exists is never overwritten" {
    needs_posix_stub
    capture_stub v9.9.9
    before="$(cksum < "$WORK/out/v9.9.9/manifest.json")"
    run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"never overwritten"* ]]
    [ "$(cksum < "$WORK/out/v9.9.9/manifest.json")" = "$before" ]
}

@test "capture: a build that reports another version is refused" {
    needs_posix_stub
    run env STUB_VERSION=1.2.3 "$PY" "$SCRIPT" capture --version v9.9.9 --out "$WORK/out" \
        --work "$WORK/work-mismatch" --input "$INPUT" --exe "$STUB"
    [ "$status" -eq 1 ]
    [[ "$output" == *"reports version"* ]]
    [ ! -e "$WORK/out/v9.9.9" ]
}

@test "capture: a build that queues no create, or exits uncleanly, yields no set" {
    needs_posix_stub
    STUB_NO_QUEUE=1 run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"no queued create"* ]]
    [ ! -e "$WORK/out/v9.9.9" ]
    STUB_EXIT_CODE=3 run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"exited with code 3"* ]]
    [ ! -e "$WORK/out/v9.9.9" ]
}

@test "verify: a manifest whose expectations were edited is refused" {
    needs_posix_stub
    capture_stub v9.9.9
    write_index '"v9.9.9"'
    "$PY" - "$WORK/out/v9.9.9/manifest.json" <<'PY'
import json, sys
m = json.load(open(sys.argv[1]))
m["expect"]["pending_creates"] = []
m["expect"]["tickets"] = m["expect"]["tickets"][:1]
json.dump(m, open(sys.argv[1], "w"))
PY
    run "$PY" "$SCRIPT" verify --root "$WORK/out"
    [ "$status" -eq 1 ]
    [[ "$output" == *"expect.pending_creates does not match"* ]]
    [[ "$output" == *"expect.tickets does not match"* ]]
}

@test "capture: the privacy scan refuses a credential instead of rewriting the file" {
    needs_posix_stub
    STUB_CONFIG_EXTRA=', "api_token": "ghp_0123456789abcdefghijABCDEFGHIJ012345"' run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"privacy scan"* ]]
    [[ "$output" == *"github-token"* ]]
    [ ! -e "$WORK/out/v9.9.9" ]
}

@test "capture: the privacy scan reads a stored JSON file's strings decoded, so an escaped line break hides nothing" {
    needs_posix_stub
    STUB_CONFIG_EXTRA=', "auth_header": "Bearer\nCCCCCCCCCCCCCCCCCCCCCCCC"' run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"privacy scan"* ]]
    [[ "$output" == *"bearer"* ]]
    [ ! -e "$WORK/out/v9.9.9" ]
}

@test "capture: a credential in the build's error text reaches neither the log nor the diagnostics" {
    needs_posix_stub
    STUB_ERROR_TEXT="denied for ghp_0123456789abcdefghijABCDEFGHIJ012345" run capture_stub v9.9.9
    [ "$status" -eq 0 ]
    [[ "$output" == *"withheld: matched github-token"* ]]
    [[ "$output" != *"ghp_0123456789"* ]]
    run grep -rl "ghp_0123456789" "$WORK"/work-v9.9.9-*/diagnostics.json "$WORK/out/v9.9.9/manifest.json"
    [ "$status" -eq 1 ]
    # A pattern that spans whitespace is met in the decoded text; the serialized form spells the newline "\\n".
    rm -rf "$WORK/out/v9.9.9"
    STUB_ERROR_TEXT=$'denied: Bearer\nAAAAAAAAAAAAAAAAAAAAAAAA' run capture_stub v9.9.9
    [ "$status" -eq 0 ]
    [[ "$output" == *"withheld: matched bearer"* ]]
    [[ "$output" != *"AAAAAAAAAAAAAAAAAAAAAAAA"* ]]
    run grep -rl "AAAAAAAAAAAAAAAAAAAAAAAA" "$WORK"/work-v9.9.9-*/diagnostics.json "$WORK/out/v9.9.9/manifest.json"
    [ "$status" -eq 1 ]
    # A value the build reports is not printed, but it is kept: the whole file is withheld then.
    rm -rf "$WORK/out/v9.9.9"
    STUB_VERSION_SUFFIX=" ghp_0123456789abcdefghijABCDEFGHIJ012345" run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" != *"ghp_0123456789"* ]]
    # The same for a value the script quotes in its own error, newline and all.
    STUB_VERSION_SUFFIX=$' Bearer\nBBBBBBBBBBBBBBBBBBBBBBBB' run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"reports version <withheld: matched bearer>"* ]]
    [[ "$output" != *"BBBBBBBBBBBBBBBBBBBBBBBB"* ]]
    run grep -rl "ghp_0123456789" "$WORK"/work-v9.9.9-*/diagnostics.json
    [ "$status" -eq 1 ]
}

@test "capture: an account name in the capture input is not printed when the ticket lists differ" {
    needs_posix_stub
    printf '{"data": {"issues": {"nodes": [{"identifier": "fixtureperson-9"}]}}}\n' > "$WORK/named-input.json"
    USER=fixtureperson SMATCHET_CAPTURE_TICKET_WAIT_S=2 STUB_VERSION=9.9.9 \
        run "$PY" "$SCRIPT" capture --version v9.9.9 --out "$WORK/out" --work "$WORK/work-named" \
        --input "$WORK/named-input.json" --exe "$STUB"
    [ "$status" -eq 1 ]
    [[ "$output" == *"not the capture input's <withheld: matched user>"* ]]
    [[ "$output" != *"fixtureperson-9"* ]]
}

@test "capture: on a hosted runner the final error passes the full check, on a person's machine it names its paths" {
    needs_posix_stub
    mkdir -p "$WORK/out/v9.9.9"
    HOME="$WORK" run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"never overwritten: $WORK/out/v9.9.9"* ]]
    GITHUB_ACTIONS=true HOME="$WORK" run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"withheld: matched home-path"* ]]
    [[ "$output" != *"$WORK/out"* ]]
}

@test "capture: a file error is reported through the filtered handler, with no traceback" {
    # A missing executable stands in for any file or network error (a missing --zip is the same on Windows).
    GITHUB_ACTIONS=true HOME="$WORK" run "$PY" "$SCRIPT" capture --version v9.9.9 --out "$WORK/out" \
        --work "$WORK/work-noexe" --input "$INPUT" --exe "$WORK/absent-exe"
    [ "$status" -eq 1 ]
    [[ "$output" == *"capture: <withheld: matched home-path>"* ]]
    [[ "$output" != *"Traceback"* ]]
    [[ "$output" != *"absent-exe"* ]]
}

@test "capture: a set another capture published meanwhile is refused, not nested into" {
    needs_posix_stub
    # The stub publishes the same version while the capture is still running, after the capture's first check.
    STUB_CONFIG_EXTRA="" STUB_RACE_DIR="$WORK/out/v9.9.9" run capture_stub v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"never overwritten"* ]]
    [ -z "$(ls -A "$WORK/out/v9.9.9")" ]
}

# Runs python code with the capture script loaded as the module `cap` (its file name is not an identifier).
with_capture_module() {
    "$PY" - "$SCRIPT" "$@" <<PY_EOF
import importlib.util, sys
spec = importlib.util.spec_from_file_location("cap", sys.argv[1])
cap = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cap)
args = sys.argv[2:]
$CODE
PY_EOF
}

@test "privacy scan: a byte-order mark does not switch off the decoded scan of a JSON file" {
    CODE='
data = b"\xef\xbb\xbf" + b"{\"h\": \"Bearer\\nDDDDDDDDDDDDDDDDDDDDDDDD\"}"
print(cap.scan_file_bytes(data, ()))
' run with_capture_module
    [ "$status" -eq 0 ]
    [[ "$output" == *"bearer"* ]]
}

@test "verify: a credential-shaped value in a manifest is named as a problem without being printed" {
    cp -R "$REPO_ROOT/tests/fixtures/releases" "$WORK/sets"
    "$PY" - "$WORK/sets/v0.7.0/manifest.json" <<'PY'
import json, sys
path = sys.argv[1]
manifest = json.load(open(path))
manifest["version"] = "ghp_0123456789abcdefghijABCDEFGHIJ012345"
json.dump(manifest, open(path, "w"))
PY
    run "$PY" "$SCRIPT" verify --root "$WORK/sets"
    [ "$status" -eq 1 ]
    [[ "$output" == *"<withheld: matched github-token>"* ]]
    [[ "$output" != *"ghp_0123456789"* ]]
}

@test "verify: a manifest or index whose top level is not an object is reported, not a traceback" {
    cp -R "$REPO_ROOT/tests/fixtures/releases" "$WORK/sets"
    printf '[]' > "$WORK/sets/v0.6.9/manifest.json"
    run "$PY" "$SCRIPT" verify --root "$WORK/sets"
    [ "$status" -eq 1 ]
    [[ "$output" == *"v0.6.9: manifest.json is not JSON"* ]]
    [[ "$output" != *"Traceback"* ]]
    [[ "$output" != *"v0.7.0"* ]]
    printf '[]' > "$WORK/sets/index.json"
    run "$PY" "$SCRIPT" verify --root "$WORK/sets"
    [ "$status" -eq 1 ]
    [[ "$output" == "verify: "* ]]
    [[ "$output" != *"Traceback"* ]]
}

@test "verify: a config whose top level is not an object is a problem, not a set without a layout version" {
    cp -R "$REPO_ROOT/tests/fixtures/releases" "$WORK/sets"
    "$PY" - "$WORK/sets/v0.7.0" <<'PY'
import hashlib, json, os, sys
set_dir = sys.argv[1]
config = os.path.join(set_dir, "smatchet_config.json")
open(config, "wb").write(b"[]\n")
path = os.path.join(set_dir, "manifest.json")
manifest = json.load(open(path))
for entry in manifest["files"]:
    if entry["name"] == "smatchet_config.json":
        entry["size"] = os.path.getsize(config)
        entry["sha256"] = hashlib.sha256(open(config, "rb").read()).hexdigest()
manifest["expect"]["layout_schema_version"] = None
json.dump(manifest, open(path, "w"))
PY
    run "$PY" "$SCRIPT" verify --root "$WORK/sets"
    [ "$status" -eq 1 ]
    [[ "$output" == *"v0.7.0: smatchet_config.json is not a JSON object"* ]]
    [[ "$output" != *"Traceback"* ]]
}

@test "verify: an index that is not JSON is one filtered error, not a traceback" {
    mkdir -p "$WORK/broken"
    printf '{not json' > "$WORK/broken/index.json"
    run "$PY" "$SCRIPT" verify --root "$WORK/broken"
    [ "$status" -eq 1 ]
    [[ "$output" == "verify: "* ]]
    [[ "$output" != *"Traceback"* ]]
}

@test "capture: a damaged zip member is one filtered error that does not quote the member" {
    CODE='
import zipfile
path = args[0] + "/damaged.zip"
with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
    archive.writestr("private-member-name.txt", "x" * 4096)
raw = bytearray(open(path, "rb").read())
start = raw.index(b"private-member-name.txt") + len("private-member-name.txt")
raw[start:start + 8] = b"\xff" * 8
open(path, "wb").write(bytes(raw))
try:
    cap.extract_zip(path, args[0] + "/extracted")
except cap.CaptureError as error:
    print("refused: %s" % error)
' run with_capture_module "$WORK"
    [ "$status" -eq 0 ]
    [[ "$output" == "refused: the release zip could not be extracted ("*")" ]]
    [[ "$output" != *"private-member-name"* ]]
}

@test "capture: a publish that fails part-way leaves no half-filled set behind" {
    needs_posix_stub
    CODE='
import os
real_move = cap.shutil.move
moved = []
def failing_move(source, target):
    if moved:
        raise OSError("disk full")
    moved.append(target)
    return real_move(source, target)
cap.shutil.move = failing_move
os.environ["STUB_VERSION"] = "9.9.9"
code = cap.main(["capture", "--version", "v9.9.9", "--out", args[0] + "/out", "--work", args[0] + "/work-half",
                 "--input", args[1], "--exe", args[2]])
print("rc=%d moved=%d" % (code, len(moved)))
' run with_capture_module "$WORK" "$INPUT" "$STUB"
    [[ "$output" == *"rc=1 moved=1"* ]]
    [ ! -e "$WORK/out/v9.9.9" ]
}

@test "capture: a local zip is copied beside, not over, the capture's own files" {
    CODE='
import argparse, os, zipfile
work = args[0] + "/work-zipname"
os.makedirs(work)
open(work + "/linear-backend.json", "w").write("the input copy")
given = args[0] + "/given"
os.makedirs(given)
with zipfile.ZipFile(given + "/linear-backend.json", "w") as archive:
    archive.writestr("Smatchet.exe", "not a build")
path, asset = cap.obtain_asset(argparse.Namespace(exe=None, zip=given + "/linear-backend.json"), work)
print(os.path.relpath(path, work).replace(os.sep, "/"), asset["name"], open(work + "/linear-backend.json").read())
' run with_capture_module "$WORK"
    [ "$status" -eq 0 ]
    [ "$output" = "asset/linear-backend.json linear-backend.json the input copy" ]
}

@test "capture: a half-published set that cannot be removed is named, and the first error is still the result" {
    needs_posix_stub
    CODE='
import os
def failing_move(source, target):
    raise OSError("disk full")
def failing_rmtree(path, *rest, **more):
    raise PermissionError("locked")
cap.shutil.move = failing_move
cap.shutil.rmtree = failing_rmtree
os.environ["STUB_VERSION"] = "9.9.9"
code = cap.main(["capture", "--version", "v9.9.9", "--out", args[0] + "/out", "--work", args[0] + "/work-stuck",
                 "--input", args[1], "--exe", args[2]])
print("rc=%d" % code)
' run with_capture_module "$WORK" "$INPUT" "$STUB"
    [[ "$output" == *"must be deleted by hand: $WORK/out/v9.9.9 (PermissionError)"* ]]
    [[ "$output" == *"capture: disk full"* ]]
    [[ "$output" == *"rc=1"* ]]
}

@test "capture: the privacy scan refuses a path under the capturing account's home" {
    needs_posix_stub
    STUB_CONFIG_EXTRA=', "db_path": "/home/fixtureperson/Smatchet_LocalCache.sqlite"' STUB_VERSION=9.9.9 \
        HOME=/home/fixtureperson \
        run "$PY" "$SCRIPT" capture --version v9.9.9 --out "$WORK/out" --work "$WORK/work-leak" --input "$INPUT" --exe "$STUB"
    [ "$status" -eq 1 ]
    [[ "$output" == *"home-path"* ]]
    [ ! -e "$WORK/out/v9.9.9" ]
}

@test "capture: a path under the capture's own scratch directory is kept" {
    needs_posix_stub
    scratch="$WORK/work-scratch"
    STUB_CONFIG_EXTRA=", \"db_path\": \"$scratch/cwd/Smatchet_LocalCache.sqlite\"" STUB_VERSION=9.9.9 \
        HOME=/home/fixtureperson USER=fixtureperson LOGNAME=fixtureperson \
        run "$PY" "$SCRIPT" capture --version v9.9.9 --out "$WORK/out" --work "$scratch" --input "$INPUT" --exe "$STUB"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [ -f "$WORK/out/v9.9.9/manifest.json" ]
}

@test "capture: a work directory named after the account is refused, however short the name" {
    needs_posix_stub
    STUB_VERSION=9.9.9 USER=bob \
        run "$PY" "$SCRIPT" capture --version v9.9.9 --out "$WORK/out" --work "$WORK/bob/cap" --input "$INPUT" --exe "$STUB"
    [ "$status" -eq 1 ]
    [[ "$output" == *"must not name an account or machine (bob)"* ]]
    [ ! -e "$WORK/out/v9.9.9" ]
}

@test "verify: a file changed after capture is refused" {
    needs_posix_stub
    capture_stub v9.9.9
    write_index '"v9.9.9"'
    printf '{"layout_schema_version": 9, "log_min_level": "warn"}\n' > "$WORK/out/v9.9.9/smatchet_config.json"
    run "$PY" "$SCRIPT" verify --root "$WORK/out"
    [ "$status" -eq 1 ]
    [[ "$output" == *"smatchet_config.json was changed after capture"* ]]
}

@test "verify: a file the manifest does not list is refused" {
    needs_posix_stub
    capture_stub v9.9.9
    write_index '"v9.9.9"'
    echo "[Window]" > "$WORK/out/v9.9.9/imgui.ini"
    run "$PY" "$SCRIPT" verify --root "$WORK/out"
    [ "$status" -eq 1 ]
    [[ "$output" == *"imgui.ini is not in the manifest"* ]]
}

@test "verify: a set on disk that the index skips is refused, and so is an index entry with no set" {
    needs_posix_stub
    capture_stub v9.9.9
    write_index ''
    run "$PY" "$SCRIPT" verify --root "$WORK/out"
    [ "$status" -eq 1 ]
    [[ "$output" == *"index.json names no set"* ]]
    [[ "$output" == *"v9.9.9 is on disk but not in index.json"* ]]

    write_index '"v9.9.9", "v9.9.8"'
    run "$PY" "$SCRIPT" verify --root "$WORK/out"
    [ "$status" -eq 1 ]
    [[ "$output" == *"v9.9.8 is in index.json but not on disk"* ]]
}

@test "verify: a missing index is an error, not an empty pass" {
    run "$PY" "$SCRIPT" verify --root "$WORK/out"
    [ "$status" -eq 1 ]
    [[ "$output" == *"no index.json"* ]]
}

# A releases list as the GitHub API answers it. Each argument: <tag>[:draft].
write_releases() {
    "$PY" - "$WORK/releases.json" "$@" <<'PY'
import json, sys
json.dump([{"tag_name": a.split(":")[0], "draft": a.endswith(":draft"), "prerelease": a.endswith(":prerelease")}
           for a in sys.argv[2:]], open(sys.argv[1], "w"))
PY
}

published() { run "$PY" "$SCRIPT" published --root "$WORK/out" --releases "$WORK/releases.json" "$@"; }

@test "published: every published release has a committed set today" {
    write_releases v0.7.0 v0.6.9
    run "$PY" "$SCRIPT" published --root "$REPO_ROOT/tests/fixtures/releases" --releases "$WORK/releases.json"
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "published: a published release without a set is refused, and the message says how to add it" {
    write_index '"v9.9.8"'
    write_releases v9.9.9 v9.9.8
    published
    [ "$status" -eq 1 ]
    [[ "$output" == *"v9.9.9 is published but has no fixture set"* ]]
    [[ "$output" == *"release-fixtures/v9.9.9"* ]]
    [[ "$output" != *"v9.9.8 is published"* ]]
}

# R8, staged exposure: a prerelease was installed by the users who asked for prereleases, so its data
# format is on their disks whatever happens to the release afterwards.
@test "published: a prerelease needs its set like any published release (R8)" {
    write_index '"v9.9.8"'
    write_releases v9.9.9:prerelease v9.9.8
    published
    [ "$status" -eq 1 ]
    [[ "$output" == *"v9.9.9 is published but has no fixture set"* ]]
}

@test "published: the set of a prerelease that was withdrawn stays, and blocks nothing (R8)" {
    write_index '"v9.9.7", "v9.9.8", "v9.9.9"'
    # v9.9.9 was made a draft again; v9.9.8 was deleted by hand. Their sets are still stored.
    write_releases v9.9.9:draft v9.9.7
    published
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"every published release has a fixture set: v9.9.7"* ]]
}

@test "published: a draft and the release being made need no set yet" {
    write_index '"v9.9.7"'
    write_releases v9.9.9:draft v9.9.8 v9.9.7
    published --except v9.9.8
    [ "$status" -eq 0 ] || { echo "$output"; false; }
}

@test "published: a list that names no published release, or is not a list, is an error and not a pass" {
    write_index '"v9.9.8"'
    write_releases v9.9.9:draft
    published
    [ "$status" -eq 1 ]
    [[ "$output" == *"names no published release"* ]]
    printf '{"message": "Bad credentials"}\n' > "$WORK/releases.json"
    published
    [ "$status" -eq 1 ]
    [[ "$output" == *"not a list of releases"* ]]
    printf '[{"tag_name": "v9.9.9"}]\n' > "$WORK/releases.json"
    published
    [ "$status" -eq 1 ]
    [[ "$output" == *"not a list of releases"* ]]
    # A full page: the release without a set may be on the next one.
    # shellcheck disable=SC2046 # one word per tag
    write_releases $(seq -f 'v9.9.%g' 100)
    published
    [ "$status" -eq 1 ]
    [[ "$output" == *"there may be more"* ]]
}

@test "published: a published tag that is not a version is named, not silently passed over" {
    write_index '"v9.9.8"'
    write_releases v9.9.8 nightly-1
    published
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"not a version"*"nightly-1"* ]]
}

@test "add: a capture is stored unchanged and indexed in version order" {
    needs_posix_stub
    capture_stub v9.10.0
    mkdir -p "$WORK/store"
    cp -R "$REPO_ROOT/tests/fixtures/releases/." "$WORK/store/"
    run "$PY" "$SCRIPT" add --root "$WORK/store" --from "$WORK/out" --version v9.10.0
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    diff -r "$WORK/out/v9.10.0" "$WORK/store/v9.10.0"
    [ "$(cat "$WORK/store/index.json")" = '{"schema": 1, "sets": ["v0.6.9", "v0.7.0", "v9.10.0"]}' ]
    "$PY" "$SCRIPT" verify --root "$WORK/store" --require v9.10.0

    capture_stub v9.9.0
    "$PY" "$SCRIPT" add --root "$WORK/store" --from "$WORK/out" --version v9.9.0
    grep -q '"v9.9.0", "v9.10.0"' "$WORK/store/index.json"
}

@test "add: a changed capture, a missing one and a set that is already stored leave the store as it was" {
    needs_posix_stub
    capture_stub v9.9.9
    mkdir -p "$WORK/store"
    cp -R "$REPO_ROOT/tests/fixtures/releases/." "$WORK/store/"
    cp -R "$WORK/store" "$WORK/before"
    echo " " >> "$WORK/out/v9.9.9/smatchet_config.json"
    run "$PY" "$SCRIPT" add --root "$WORK/store" --from "$WORK/out" --version v9.9.9
    [ "$status" -eq 1 ]
    [[ "$output" == *"was changed after capture"* ]]
    run "$PY" "$SCRIPT" add --root "$WORK/store" --from "$WORK/out" --version v9.9.8
    [ "$status" -eq 1 ]
    [[ "$output" == *"no manifest.json"* ]]
    run "$PY" "$SCRIPT" add --root "$WORK/store" --from "$WORK/store" --version v0.7.0
    [ "$status" -eq 1 ]
    [[ "$output" == *"already stored"* ]]
    diff -r "$WORK/before" "$WORK/store"
}

# capture-built-release.sh in a tree of its own, with a recorder in place of the capture script (which needs Windows).
built_release_tree() {
    TREE="$WORK/tree"
    mkdir -p "$TREE/scripts/publish" "$TREE/scripts/common" "$TREE/assets"
    cp "$REPO_ROOT/scripts/publish/capture-built-release.sh" "$TREE/scripts/publish/"
    cp "$REPO_ROOT/scripts/common/smatchet-cmake-common.sh" "$TREE/scripts/common/"
    cp "$REPO_ROOT/CMakeLists.txt" "$TREE/"
    cat > "$TREE/scripts/publish/capture-release-fixtures.py" <<'PY'
import os, sys
print("CALLED " + " ".join(sys.argv[1:]))
if sys.argv[1] == "capture":
    os.makedirs(sys.argv[sys.argv.index("--out") + 1])
    sys.exit(int(os.environ.get("CAPTURE_EXIT", "0")))
PY
    for name in Smatchet-x-windows-portable.zip Smatchet-x-windows-light-portable.zip Smatchet-x-windows-arm64-portable.zip; do
        echo "$name" > "$TREE/assets/$name"
    done
    (cd "$TREE/assets" && sha256sum -- *.zip > SHA256SUMS.txt)
}

built_release() { run bash "$TREE/scripts/publish/capture-built-release.sh" --assets "$TREE/assets" --scratch "$WORK/scratch" "$@"; }

@test "capture-built-release: captures the x64 zip under the sources' version, then verifies that set" {
    built_release_tree
    built_release
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" =~ CALLED\ capture\ --version\ (v[0-9.]+)\ --zip\ [^\ ]*/Smatchet-x-windows-portable\.zip\  ]]
    version="${BASH_REMATCH[1]}"
    [[ "$output" == *"CALLED verify --root $WORK/scratch/out --require $version"* ]]
    [ "$(cat "$WORK/scratch/out/index.json")" = "{\"schema\": 1, \"sets\": [\"$version\"]}" ]
}

@test "capture-built-release: assets without checksums, as a develop build leaves them, pass only when the caller says so" {
    built_release_tree
    rm "$TREE/assets/SHA256SUMS.txt"
    built_release
    [ "$status" -eq 1 ]
    [[ "$output" != *"CALLED"* ]]
    built_release --no-checksums
    [ "$status" -eq 0 ] || { echo "$output"; false; }
    [[ "$output" == *"CALLED verify"* ]]
    # Which caller says so: the develop lane, and never the release.
    grep -q 'capture-built-release.sh --assets out/x64-installer/assets .*--no-checksums$' "$REPO_ROOT/.github/workflows/build-and-test.yml"
    run grep -c -- '--no-checksums' "$REPO_ROOT/.github/workflows/release.yml"
    [ "$output" = "0" ]
}

@test "capture-built-release: a changed zip, no zip, two zips and a failed capture each fail" {
    built_release_tree
    CAPTURE_EXIT=1 built_release
    [ "$status" -eq 1 ]
    [[ "$output" != *"CALLED verify"* ]]
    rm -r "$WORK/scratch"

    echo two > "$TREE/assets/Smatchet-y-windows-portable.zip"
    built_release
    [ "$status" -eq 1 ]
    [[ "$output" == *"expected one"* && "$output" != *"CALLED"* ]]

    rm "$TREE/assets/Smatchet-y-windows-portable.zip"
    echo changed > "$TREE/assets/Smatchet-x-windows-portable.zip"
    built_release
    [ "$status" -eq 1 ]
    [[ "$output" != *"CALLED"* ]]

    rm "$TREE/assets/Smatchet-x-windows-portable.zip"
    (cd "$TREE/assets" && sha256sum -- *.zip > SHA256SUMS.txt)
    built_release
    [ "$status" -eq 1 ]
    [[ "$output" == *"expected one"* && "$output" != *"CALLED"* ]]
}
