#!/usr/bin/env python3
"""Capture, and verify, the release fixture sets under tests/fixtures/releases/.

A fixture set is the user data one published Smatchet build wrote: its config,
cache database, views, panes, field-catalog cache and layout files, plus a
manifest.json that says how the set was made and what that build reported about
its own data. tests/Core/ReleaseFixturesCompat.test.cpp opens every stored set
with the current code (release gate R4, docs/audits/TESTING_INFRA_AUDIT.md).

    capture  Run a released executable against an isolated user-data directory
             that holds only the seed config, drive it through its own command line, and copy what it
             wrote into <out>/<version>/. Windows only (a release is a Windows
             build). One instance is held open (`--ephemeral --mcp-port N`, as
             the build's own `cmd --spawn` starts one) and driven through its
             local command endpoint, then asked to quit. A captured file is never rewritten: the privacy scan fails
             the capture instead.
    verify   Check every stored set against its manifest and the index. Runs
             anywhere; needs no executable.
    published
             Refuse when a published release has no stored set.
    add      Verify a captured set, copy it into the store unchanged and list
             it in the index.

release.yml runs `capture` on the packages it built, `published` before it
builds anything, and `add` once the release is public.

Standard library only. Layout and manifest: tests/fixtures/releases/README.md.
"""

import argparse
import datetime
import hashlib
import json
import os
import re
import secrets
import shutil
import socket
import sqlite3
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import zipfile
import zlib

MANIFEST_SCHEMA = 1
INDEX_SCHEMA = 1
MAX_SET_BYTES = 2 * 1024 * 1024
MAX_ASSET_BYTES = 64 * 1024 * 1024
VERSION_RE = re.compile(r"^v\d+\.\d+\.\d+$")
REPO_RE = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+$")

# The files a set may hold, by the name the app gives them. Anything else a build
# leaves in its user-data directory (logs, instance.json with a pid and a port,
# lock files) is listed in the manifest and not kept.
DB_NAME = "Smatchet_LocalCache.sqlite"
CAPTURED_NAMES = (
    "smatchet_config.json",
    "smatchet_views.json",
    "smatchet_panes.json",
    "smatchet_drafts.json",
    "smatchet_field_catalog_cache.json",
    "imgui.ini",
    DB_NAME,
    DB_NAME + "-wal",
)
REQUIRED_NAMES = ("smatchet_config.json", DB_NAME)

# Environment the released build must not inherit: anything that points it at a
# real tracker, a credential, another profile or another database.
SCRUBBED_ENV_PREFIXES = ("SMATCHET_",)

# Shapes of a credential. A hit fails the capture and the verify.
TOKEN_PATTERNS = (
    ("github-token", re.compile(rb"gh[pousr]_[A-Za-z0-9]{20,}")),
    ("github-pat", re.compile(rb"github_pat_[A-Za-z0-9_]{20,}")),
    ("linear-key", re.compile(rb"lin_api_[A-Za-z0-9]{20,}")),
    ("slack-token", re.compile(rb"xox[abprs]-[A-Za-z0-9-]{10,}")),
    ("bearer", re.compile(rb"Bearer\s+[A-Za-z0-9._~+/-]{20,}")),
    ("basic-auth-url", re.compile(rb"https?://[^/\s:@\"]+:[^/\s:@\"]+@")),
    ("private-key", re.compile(rb"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
    ("atlassian-token", re.compile(rb"ATATT[A-Za-z0-9_=-]{20,}")),
    ("api-key", re.compile(rb"\bsk-[A-Za-z0-9_-]{20,}")),
    ("jwt", re.compile(rb"\beyJ[A-Za-z0-9_-]{10,}\.eyJ[A-Za-z0-9_-]{10,}\.[A-Za-z0-9_-]{10,}")),
)


class CaptureError(Exception):
    """A capture or verify failure with a message for the operator."""


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 16), b""):
            digest.update(chunk)
    return digest.hexdigest()


def read_json(path):
    with open(path, "r", encoding="utf-8-sig") as handle:
        return json.load(handle)


def read_json_object(path):
    """`read_json` for a file whose top level must be an object; anything else is a ValueError, as bad JSON is."""
    value = read_json(path)
    if not isinstance(value, dict):
        raise ValueError("the top level is not a JSON object")
    return value


def write_json(path, value):
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        json.dump(value, handle, indent=2, sort_keys=True)
        handle.write("\n")


# --------------------------------------------------------------------------- privacy


def machine_needles(extra_paths):
    """Strings that would tie a captured file to the machine or account that made it."""
    needles = []
    for name in ("USERNAME", "USER", "LOGNAME", "COMPUTERNAME", "HOSTNAME", "USERDOMAIN"):
        value = os.environ.get(name, "")
        # A short or generic value ("user", "pc") would match ordinary words.
        if len(value) >= 5:
            needles.append((name.lower(), value))
    for name in ("USERPROFILE", "HOME", "LOCALAPPDATA", "APPDATA", "TEMP", "TMP", "RUNNER_TEMP", "GITHUB_WORKSPACE"):
        value = os.environ.get(name, "")
        if len(value) >= 5:
            needles.append((name.lower() + "-path", value))
    for label, value in extra_paths:
        if len(value) >= 5:
            needles.append((label, value))
    return needles


def strings_of(value):
    """Every string in a JSON value, keys included."""
    if isinstance(value, str):
        yield value
    elif isinstance(value, dict):
        for key, item in value.items():
            yield str(key)
            for text in strings_of(item):
                yield text
    elif isinstance(value, list):
        for item in value:
            for text in strings_of(item):
                yield text


def needle_encodings(value):
    """The byte forms a path or name can take in a JSON, INI or SQLite file."""
    forms = set()
    for text in (value, value.replace("\\", "/"), value.replace("\\", "\\\\"), value.replace("/", "\\")):
        lowered = text.lower()
        forms.add(lowered.encode("utf-8"))
        forms.add(lowered.encode("utf-16-le"))
    return forms


def scan_bytes(data, needles):
    """Returns a list of (kind, label) hits in one file's bytes."""
    hits = []
    lowered = data.lower()
    for label, value in needles:
        if any(form in lowered for form in needle_encodings(value)):
            hits.append(("machine", label))
    for label, pattern in TOKEN_PATTERNS:
        if pattern.search(data):
            hits.append(("credential", label))
    return hits


def scan_value(value, needles):
    """Hits in a JSON value: in its serialized bytes, and in each string as it reads once decoded.

    A serialized string hides what its escapes spell ("Bearer\\n<token>" has no whitespace for a pattern to meet).
    """
    hits = set(scan_bytes(json.dumps(value).encode("utf-8"), needles))
    for text in strings_of(value):
        hits.update(scan_bytes(text.encode("utf-8"), needles))
    return sorted(hits)


def withheld_if_private(value, credentials_only=False):
    """`value` as text, or a note naming what it matched: for anything this script prints or keeps outside the set.

    `value` is a string or a decoded JSON value. `credentials_only` is for this script's own messages, which name
    local paths on purpose.
    """
    hits = scan_value(value, () if credentials_only else machine_needles(()))
    if hits:
        return "<withheld: matched %s>" % ", ".join(sorted({label for _, label in hits}))
    return value if isinstance(value, str) else json.dumps(value)


def scan_file_bytes(data, needles):
    """Hits in one stored file: in its bytes, and, when the file is JSON, in each string as it reads once decoded
    (the bytes of "Bearer\\n<token>" hold an escape where a pattern expects whitespace)."""
    hits = set(scan_bytes(data, needles))
    try:
        value = json.loads(data.decode("utf-8-sig"))
    except (ValueError, RecursionError):
        return sorted(hits)
    for text in strings_of(value):
        hits.update(scan_bytes(text.encode("utf-8"), needles))
    return sorted(hits)


def scan_set(set_dir, names, needles):
    hits = []
    for name in names:
        with open(os.path.join(set_dir, name), "rb") as handle:
            for kind, label in scan_file_bytes(handle.read(), needles):
                hits.append({"file": name, "kind": kind, "what": label})
    return hits


# --------------------------------------------------------------------------- capture


def obtain_asset(args, work):
    """Returns (zip_path_or_None, asset_record). --exe skips the download and the zip."""
    if args.exe:
        return None, {"name": os.path.basename(args.exe), "source": "local-exe", "sha256": sha256_file(args.exe)}
    if args.zip:
        # Hashed and extracted from a copy in the scratch directory, so the digest recorded is of the bytes extracted
        # whatever happens to the caller's file meanwhile.
        # In a directory of its own: the caller chooses the file name, and the scratch directory holds the capture's
        # own files.
        asset_dir = os.path.join(work, "asset")
        os.makedirs(asset_dir)
        zip_path = os.path.join(asset_dir, os.path.basename(args.zip))
        shutil.copyfile(args.zip, zip_path)
        source = "local-zip"
    else:
        if not REPO_RE.match(args.repo or ""):
            raise CaptureError("--repo owner/name (or GITHUB_REPOSITORY) is required to download a release")
        name = "Smatchet-%s-windows-portable.zip" % args.version
        url = "https://github.com/%s/releases/download/%s/%s" % (args.repo, args.version, name)
        zip_path = os.path.join(work, name)
        print("capture: downloading %s" % url)
        request = urllib.request.Request(url, headers={"User-Agent": "release-fixtures-capture"})
        with urllib.request.urlopen(request, timeout=120) as response, open(zip_path, "wb") as out:
            total = 0
            for chunk in iter(lambda: response.read(1 << 16), b""):
                total += len(chunk)
                if total > MAX_ASSET_BYTES:
                    raise CaptureError("the release asset is larger than %d bytes" % MAX_ASSET_BYTES)
                out.write(chunk)
        source = url
    return zip_path, {
        "name": os.path.basename(zip_path),
        "source": source,
        "sha256": sha256_file(zip_path),
        "size": os.path.getsize(zip_path),
    }


def log_text(text):
    """A message as it may be printed: on a hosted runner, whose log is public, with the full check; on a person's
    machine with credentials withheld only, because a message names local paths on purpose."""
    hosted = os.environ.get("GITHUB_ACTIONS", "") == "true"
    return withheld_if_private(text, credentials_only=not hosted)


def extract_zip(zip_path, destination):
    """Extracts a release zip, refusing any member that would land outside the destination."""
    root = os.path.realpath(destination)
    with zipfile.ZipFile(zip_path) as archive:
        for member in archive.infolist():
            target = os.path.realpath(os.path.join(root, member.filename))
            if target != root and not target.startswith(root + os.sep):
                raise CaptureError("zip member escapes the extraction directory: %s" % withheld_if_private(member.filename))
        try:
            archive.extractall(root)
        except (zipfile.BadZipFile, RuntimeError, NotImplementedError, zlib.error, EOFError) as error:
            # An encrypted, unsupported or damaged member; the library's message quotes the member's name.
            raise CaptureError("the release zip could not be extracted (%s)" % type(error).__name__) from None


def find_exe(app_dir):
    for name in ("Smatchet.exe", "Smatchet"):
        candidate = os.path.join(app_dir, name)
        if os.path.isfile(candidate):
            return candidate
    raise CaptureError("no Smatchet.exe at the top of the release zip")


SEED_CONFIG = '{"read_only_mode": false}'


def child_env(user_data, fixture, renderer, token, profile):
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(SCRUBBED_ENV_PREFIXES)}
    # The build saves default paths under the user's profile into its config. It is given a profile inside the
    # work directory, so those paths name the capture's own scratch tree and not an account on the machine.
    local = os.path.join(profile, "AppData", "Local")
    roaming = os.path.join(profile, "AppData", "Roaming")
    for directory in (local, roaming):
        os.makedirs(directory, exist_ok=True)
    env.update({"USERPROFILE": profile, "HOME": profile, "LOCALAPPDATA": local, "APPDATA": roaming,
                "USERNAME": "fixture"})
    drive, tail = os.path.splitdrive(profile)
    if drive:
        env.update({"HOMEDRIVE": drive, "HOMEPATH": tail})
    env["SMATCHET_USER_DATA"] = user_data
    env["SMATCHET_TEST_LINEAR_BACKEND_FIXTURE"] = fixture
    # The fixture hook serves Linear data; a new profile defaults to another tracker, and the cache namespace
    # follows the configured one. Naming the tracker keeps the rows under the key the fixture belongs to.
    env["SMATCHET_TRACKER_TYPE"] = "Linear"
    # The instance adopts this as its command-endpoint token, exactly as a `--spawn` child does.
    env["SMATCHET_MCP_SPAWN_TOKEN"] = token
    if renderer:
        env["SMATCHET_RENDERER"] = renderer
    return env


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def unwrap_result(body):
    """The command endpoint answers either the command envelope itself or an MCP result whose first content item
    holds the envelope as text."""
    value = body
    if isinstance(value, dict) and isinstance(value.get("result"), dict):
        value = value["result"]
    if isinstance(value, dict) and isinstance(value.get("content"), list) and value["content"]:
        first = value["content"][0]
        if isinstance(first, dict) and isinstance(first.get("text"), str):
            try:
                return json.loads(first["text"])
            except ValueError:
                return {"ok": not value.get("isError", False), "data": first["text"]}
    return value


def error_code(envelope):
    error = envelope.get("error") if isinstance(envelope, dict) else None
    return error.get("code") if isinstance(error, dict) else None


class Instance:
    """One running released build, driven through its own local command endpoint (the one its command line and
    `--spawn` use). Held open for the whole capture: a sync is asynchronous, and an instance that quits right after
    it was asked to sync drops the rows it had not applied yet."""

    def __init__(self, exe, cwd, env, log_dir, token):
        self.exe = exe
        self.token = token
        self.log_dir = log_dir
        self.port = free_port()
        self.steps = []
        self._out = open(os.path.join(log_dir, "instance.out.txt"), "wb")
        self._err = open(os.path.join(log_dir, "instance.err.txt"), "wb")
        print("capture: starting %s --ephemeral --mcp-port %d" % (log_text(os.path.basename(exe)), self.port))
        # --mcp-port takes its value as a separate argument.
        self.process = subprocess.Popen(
            [exe, "--ephemeral", "--mcp-port", str(self.port)],
            cwd=cwd,
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=self._out,
            stderr=self._err,
        )

    def post(self, command, arguments, timeout):
        body = json.dumps({"name": command, "arguments": arguments}).encode("utf-8")
        request = urllib.request.Request(
            "http://127.0.0.1:%d/mcp/tools/call" % self.port,
            data=body,
            headers={"Content-Type": "application/json", "X-Smatchet-Token": self.token},
        )
        # No proxy: the endpoint is on this machine.
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        with opener.open(request, timeout=timeout) as response:
            return json.loads(response.read().decode("utf-8", errors="replace"))

    def wait_ready(self, seconds):
        deadline = time.time() + seconds
        last = "no answer"
        while time.time() < deadline:
            if self.process.poll() is not None:
                raise CaptureError("the build exited (code %s) before its command endpoint came up" % self.process.returncode)
            try:
                self.post("app.version", {}, 5)
                return
            except urllib.error.HTTPError as error:
                if error.code == 401:
                    raise CaptureError("the build refused the capture's endpoint token (HTTP 401)")
                last = "HTTP %d" % error.code
            except (OSError, ValueError) as error:
                last = str(error)
            time.sleep(0.5)
        raise CaptureError("the build's command endpoint did not come up in %d s (%s)" % (seconds, last))

    def call(self, command, arguments=None, required=False, record=True, timeout=120, confirm_if_asked=False):
        """`confirm_if_asked`: whether a build wants this command confirmed depends on the build. It is sent plain, and
        once more with the confirmation when the build answers that it needs one; the step records what was accepted."""
        arguments = dict(arguments or {})
        ok = False
        data = None
        error_text = None
        try:
            envelope = unwrap_result(self.post(command, arguments, timeout))
            if confirm_if_asked and error_code(envelope) == "confirm-required":
                arguments["__confirm"] = True
                envelope = unwrap_result(self.post(command, arguments, timeout))
            ok = isinstance(envelope, dict) and envelope.get("ok") is True
            if ok:
                data = envelope.get("data")
            else:
                error_text = withheld_if_private(envelope.get("error") if isinstance(envelope, dict) else envelope)[:400]
        except urllib.error.HTTPError as error:
            error_text = "HTTP %d" % error.code
        except (OSError, ValueError) as error:
            error_text = str(error)[:400]
        # The build's own words go to the job log, the diagnostics file and the error below; none is the set, so
        # the set's scan never sees them.
        if error_text:
            error_text = withheld_if_private(error_text)
        if record:
            step = {"command": command, "arguments": arguments, "ok": ok, "required": required}
            if error_text:
                step["error"] = error_text
            self.steps.append(step)
            print("capture: %s %s -> %s" % (command, json.dumps(arguments), "ok" if ok else "FAILED: %s" % error_text))
        if required and not ok:
            raise CaptureError("required step %r failed: %s" % (command, error_text))
        return data

    def quit(self, seconds):
        """Asks the build to shut down and waits for it: it saves its config and closes the cache as it exits, so
        the files are final only after a clean exit."""
        self.call("app.quit", {"__confirm": True}, record=False, timeout=10)
        try:
            code = self.process.wait(timeout=seconds)
        except subprocess.TimeoutExpired:
            raise CaptureError("the build did not exit within %d s of app.quit; its files are not final" % seconds)
        self.steps.append({"command": "app.quit", "arguments": {"__confirm": True}, "ok": code == 0, "required": True,
                           "exit_code": code})
        if code != 0:
            raise CaptureError("the build exited with code %s" % code)

    def close(self):
        """Stops the process this object started, if it is still running. Never another Smatchet."""
        if self.process.poll() is None:
            self.process.kill()
            try:
                self.process.wait(timeout=30)
            except subprocess.TimeoutExpired:
                pass
        self._out.close()
        self._err.close()


def items_of(data):
    """A paginated command answers {items:[...]}; older shapes answer a bare list."""
    if isinstance(data, list):
        return data
    if isinstance(data, dict):
        for key in ("items", "tickets", "views", "panes"):
            if isinstance(data.get(key), list):
                return data[key]
    return []


# How long a new profile gets to list the capture input's issues. The variable is for the tests.
TICKET_WAIT_S = int(os.environ.get("SMATCHET_CAPTURE_TICKET_WAIT_S", "120"))


def input_issue_ids(fixture):
    document = read_json_object(fixture)
    nodes = (document.get("data") or {}).get("issues", {}).get("nodes") or document.get("nodes") or []
    return sorted(node["identifier"] for node in nodes if isinstance(node, dict) and "identifier" in node)


def wait_for_tickets(instance, wanted, seconds):
    """A new profile syncs on its own shortly after start; one explicit request covers a build that does not. Polls
    until the build lists every issue of the capture input."""
    deadline = time.time() + seconds
    asked = False
    listed = []
    started = time.time()
    while time.time() < deadline:
        data = instance.call("tickets.list_active", {"limit": 200}, record=False)
        listed = [item for item in items_of(data) if isinstance(item, dict)]
        if sorted(str(item.get("id")) for item in listed) == wanted:
            instance.steps.append({"command": "tickets.list_active", "arguments": {"limit": 200}, "ok": True,
                                   "required": True, "waited_s": round(time.time() - started, 1)})
            return [{"id": item.get("id"), "summary": item.get("summary")} for item in listed]
        if not asked and time.time() - started > 10:
            instance.call("sync.incremental")
            asked = True
        time.sleep(1)
    raise CaptureError("the build listed %s, not the capture input's %s, within %d s"
                       % (withheld_if_private(sorted(str(item.get("id")) for item in listed)), withheld_if_private(wanted), seconds))


def run_steps(instance, expected_version, wanted_ids):
    """Drives the released build. Returns what the build itself reported."""
    reported = {}
    instance.wait_ready(90)

    data = instance.call("app.version", required=True)
    reported["app_version"] = (data or {}).get("version")
    if str(reported["app_version"]).lstrip("v") != expected_version.lstrip("v"):
        raise CaptureError("the executable reports version %s, not %r"
                           % (withheld_if_private(reported["app_version"]), expected_version))
    reported["config_path"] = instance.call("config.path")

    # The fixture backend serves the issues in the capture input; the sync writes them to the cache database.
    reported["tickets"] = wait_for_tickets(instance, wanted_ids, TICKET_WAIT_S)

    instance.call("view.create", {"name": "Release fixture view", "triggerSync": False}, required=True)
    reported["views"] = [
        {"id": item.get("id"), "name": item.get("name")}
        for item in items_of(instance.call("view.list", required=True))
        if isinstance(item, dict)
    ]
    instance.call("config.set", {"key": "logMinLevel", "value": "debug"}, required=True, confirm_if_asked=True)
    reported["field_count"] = len(items_of(instance.call("fields.list_available", {"limit": 500})))
    reported["pane_count"] = len(items_of(instance.call("pane.list")))

    # Last, and right before the exit: a create queued offline is the data a user would lose first. The fixture
    # backend cannot create an issue, so a build left running retries the row and archives it as dead after a few
    # attempts; the capture keeps whichever of the two tables the build left it in, and requires one of them.
    # ticket.create is a destructive command: the endpoint refuses it without the explicit confirmation.
    instance.call("ticket.create",
                  {"projectKey": "FIX", "summary": "Release fixture queued create", "offline": True,
                   "__confirm": True}, required=True)
    reported["offline_pending"] = instance.call("offline.list_pending")
    instance.quit(60)
    return reported


def list_tree(root):
    entries = []
    for directory, _, files in os.walk(root):
        for name in sorted(files):
            path = os.path.join(directory, name)
            entries.append({"path": os.path.relpath(path, root).replace("\\", "/"), "size": os.path.getsize(path)})
    return sorted(entries, key=lambda entry: entry["path"])


def locate_captured(search_roots):
    """Finds each capturable file. An older build may keep its database beside the working directory, not in the
    user-data directory; the first root that holds a name wins and the manifest says which."""
    found = {}
    for label, root in search_roots:
        if not os.path.isdir(root):
            continue
        for name in CAPTURED_NAMES:
            path = os.path.join(root, name)
            if name not in found and os.path.isfile(path) and os.path.getsize(path) > 0:
                found[name] = (label, path)
    return found


def describe_database(path):
    """Reads a COPY of a captured database (never the captured file) for the manifest's expectations."""
    summary = {"tables": {}, "user_version": None, "backend_keys": [], "tickets": [], "pending_creates": [],
               "pending_creates_dead": []}
    connection = sqlite3.connect("file:%s?mode=ro" % urllib.request.pathname2url(os.path.abspath(path)), uri=True)
    try:
        summary["user_version"] = connection.execute("PRAGMA user_version").fetchone()[0]
        names = [row[0] for row in connection.execute("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name")]
        for name in names:
            if name.startswith("sqlite_"):
                continue
            count = connection.execute('SELECT COUNT(*) FROM "%s"' % name.replace('"', '""')).fetchone()[0]
            summary["tables"][name] = count
        if "tickets_v2" in summary["tables"]:
            rows = connection.execute("SELECT backend_key, id FROM tickets_v2 ORDER BY backend_key, id").fetchall()
            summary["backend_keys"] = sorted({row[0] for row in rows})
            for backend_key, ticket_id in rows:
                found = connection.execute(
                    "SELECT field_value FROM ticket_field_values_v2 WHERE backend_key = ? AND ticket_id = ? "
                    "AND field_key = 'summary'", (backend_key, ticket_id)).fetchone()
                summary["tickets"].append(
                    {"backend_key": backend_key, "id": ticket_id, "summary": found[0] if found else None})
        for table in ("pending_creates", "pending_creates_dead"):
            if table in summary["tables"]:
                summary[table] = [
                    {"backend_key": row[0], "payload": row[1]}
                    for row in connection.execute("SELECT backend_key, payload FROM %s ORDER BY rowid" % table)
                ]
    finally:
        connection.close()
    return summary


def copy_database_for_reading(found, scratch):
    """Copies the database and its WAL to a scratch directory so reading it cannot touch the captured bytes."""
    os.makedirs(scratch, exist_ok=True)
    target = os.path.join(scratch, DB_NAME)
    shutil.copyfile(found[DB_NAME][1], target)
    if DB_NAME + "-wal" in found:
        shutil.copyfile(found[DB_NAME + "-wal"][1], target + "-wal")
    return target


def layout_schema_version(config_path):
    """The config's layout version, or None when a well-formed config names none. A config that is not a JSON object
    is an error: recording None for it would let a damaged config pass as one without a layout version."""
    try:
        value = read_json_object(config_path).get("layout_schema_version")
    except ValueError as error:
        raise CaptureError("smatchet_config.json is not a JSON object (%s)" % error)
    return value if isinstance(value, int) else None


def capture(args):
    if os.name != "nt" and not args.exe:
        raise CaptureError("capture runs a released Windows executable; run it on Windows (or pass --exe for a test)")
    if not VERSION_RE.match(args.version):
        raise CaptureError("--version must look like v1.2.3")
    work = os.path.abspath(args.work)
    if os.path.exists(work) and os.listdir(work):
        raise CaptureError("--work must be an empty or missing directory: %s" % work)
    # The build records paths under the work directory, so the directory ends up in the set. A component that is
    # the account or machine name is refused here whatever its length; the scan's needles skip short names.
    names = {os.environ.get(key, "").lower()
             for key in ("USERNAME", "USER", "LOGNAME", "COMPUTERNAME", "HOSTNAME", "USERDOMAIN")} - {""}
    parts = [part.lower() for part in re.split(r"[\\/]+", work) if part]
    named = sorted(names.intersection(parts))
    if named:
        raise CaptureError("--work is recorded in the set and must not name an account or machine (%s): %s"
                           % (", ".join(named), work))
    fixture = os.path.abspath(args.input)
    if not os.path.isfile(fixture):
        raise CaptureError("capture input not found: %s" % fixture)
    set_dir = os.path.join(os.path.abspath(args.out), args.version)
    if os.path.exists(set_dir):
        raise CaptureError("the set already exists and is never overwritten: %s" % set_dir)

    app_dir = os.path.join(work, "app")
    user_data = os.path.join(work, "ud")
    cwd = os.path.join(work, "cwd")
    logs = os.path.join(work, "logs")
    for directory in (app_dir, user_data, cwd, logs):
        os.makedirs(directory)
    # A profile with no config file is read-only (the first-run default), and the queue refuses a create in that
    # mode. The capture starts from the one setting a configured user has turned off; the build rewrites the file
    # with its own keys when a setting is saved. Recorded in the manifest as `captured.seed_config`.
    with open(os.path.join(user_data, "smatchet_config.json"), "w", encoding="utf-8", newline="\n") as handle:
        handle.write(SEED_CONFIG)
    # The build reads its input from a copy, so its path never names the checkout.
    fixture_copy = os.path.join(work, "linear-backend.json")
    shutil.copyfile(fixture, fixture_copy)

    zip_path, asset = obtain_asset(args, work)
    if zip_path:
        extract_zip(zip_path, app_dir)
        exe = find_exe(app_dir)
    else:
        exe = os.path.abspath(args.exe)

    # The expected ids and the recorded digest come from the copy the build reads, not from a path someone may save
    # to while the capture runs.
    wanted_ids = input_issue_ids(fixture_copy)
    if not wanted_ids:
        raise CaptureError("the capture input holds no issue: %s" % fixture)
    token = secrets.token_hex(16)
    instance = Instance(exe, cwd, child_env(user_data, fixture_copy, args.renderer, token, os.path.join(work, "profile")), logs, token)
    failure = None
    reported = {}
    try:
        reported = run_steps(instance, args.version, wanted_ids)
    except CaptureError as error:
        failure = error
    finally:
        instance.close()

    listings = {"user_data": list_tree(user_data), "cwd": list_tree(cwd)}
    # The diagnostics are uploaded whether or not the capture succeeds, so they pass the same scan as the set;
    # a match leaves a file that says what matched and nothing else.
    diagnostics = {"steps": instance.steps, "reported": reported, "listings": listings}
    diagnostics_hits = scan_value(diagnostics, machine_needles(()))
    if diagnostics_hits:
        diagnostics = {"withheld": sorted({label for _, label in diagnostics_hits})}
    write_json(os.path.join(work, "diagnostics.json"), diagnostics)
    if failure:
        raise failure

    found = locate_captured((("user-data", user_data), ("cwd", cwd), ("app-dir", app_dir)))
    missing = [name for name in REQUIRED_NAMES if name not in found]
    if missing:
        raise CaptureError("the build wrote no %s (see %s)" % (", ".join(missing), os.path.join(work, "diagnostics.json")))

    database = describe_database(copy_database_for_reading(found, os.path.join(work, "db-read")))
    stored_ids = sorted(row["id"] for row in database["tickets"])
    if stored_ids != wanted_ids:
        raise CaptureError("the captured database holds tickets %s, not the capture input's %s"
                           % (withheld_if_private(stored_ids), withheld_if_private(wanted_ids)))
    if len(database["backend_keys"]) != 1:
        raise CaptureError("the tickets are stored under %s, not one backend key" % withheld_if_private(database["backend_keys"]))
    if not database["pending_creates"] and not database["pending_creates_dead"]:
        raise CaptureError("the captured database holds no queued create, live or dead")

    # The set is built in the scratch directory and moved into --out only after every check has passed, so a
    # refused set never sits where an upload or a commit would pick it up.
    staging = os.path.join(work, "set")
    os.makedirs(staging)
    files = []
    for name in CAPTURED_NAMES:
        if name not in found:
            continue
        label, source = found[name]
        target = os.path.join(staging, name)
        shutil.copyfile(source, target)
        files.append({"name": name, "size": os.path.getsize(target), "sha256": sha256_file(target), "found_in": label})

    total = sum(entry["size"] for entry in files)
    if total > MAX_SET_BYTES:
        raise CaptureError("the set is %d bytes; the cap is %d" % (total, MAX_SET_BYTES))

    # The work directory itself is not a needle: the build records paths under it (its database, its profile), and
    # a scratch path says nothing about a person. A work directory under a real profile still fails, on the user
    # name and profile needles it contains.
    hits = scan_set(staging, [entry["name"] for entry in files], machine_needles(()))
    write_json(os.path.join(work, "privacy-scan.json"), hits)
    if hits:
        raise CaptureError("the privacy scan found machine or credential data: %s" % json.dumps(hits))

    kept = {entry["name"] for entry in files}
    manifest = {
        "schema": MANIFEST_SCHEMA,
        "version": args.version,
        "asset": asset,
        "captured": {
            "at": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "by": args.captured_by or "manual",
            "image": args.runner or "",
            "script": "scripts/publish/capture-release-fixtures.py",
            "input": "tests/fixtures/releases/_capture-input/" + os.path.basename(fixture),
            "input_sha256": sha256_file(fixture_copy),
            "seed_config": SEED_CONFIG,
        },
        "steps": instance.steps,
        "files": files,
        "not_kept": [entry["path"] for entry in listings["user_data"] if entry["path"] not in kept],
        "reported": {
            "app_version": reported.get("app_version"),
            "tickets": reported.get("tickets"),
            "views": reported.get("views"),
            "field_count": reported.get("field_count"),
            "pane_count": reported.get("pane_count"),
        },
        "expect": expectations(database, os.path.join(staging, "smatchet_config.json")),
    }
    write_json(os.path.join(staging, "manifest.json"), manifest)
    # The manifest quotes the build's own error text for a failed optional step, so its strings are scanned like a
    # captured file: decoded, because JSON escaping would hide a Windows path from the byte scan. The download URL
    # is left out; it names the repository owner by design.
    public = dict(manifest, asset=dict(asset, source=""))
    manifest_hits = scan_bytes("\n".join(strings_of(public)).encode("utf-8"), machine_needles(()))
    if manifest_hits:
        raise CaptureError("the manifest would hold machine or credential data: %s" % json.dumps(manifest_hits))
    # Creating the directory is the claim on the version: it fails if another capture published first, where a
    # move would put this set inside the other one.
    os.makedirs(os.path.dirname(set_dir), exist_ok=True)
    try:
        os.mkdir(set_dir)
    except FileExistsError:
        raise CaptureError("the set already exists and is never overwritten: %s" % set_dir)
    try:
        for name in sorted(os.listdir(staging)):
            shutil.move(os.path.join(staging, name), os.path.join(set_dir, name))
    except BaseException:
        # The directory is this run's own claim; a half-filled one would read as a published set and block a retry.
        try:
            shutil.rmtree(set_dir)
        except OSError as cleanup_error:
            print("capture: the half-published set could not be removed and must be deleted by hand: %s (%s)"
                  % (log_text(set_dir), type(cleanup_error).__name__), file=sys.stderr)
        raise
    os.rmdir(staging)
    print("capture: wrote %s (%d files, %d bytes)" % (log_text(set_dir), len(files), total))
    return 0


def expectations(database, config_path):
    """What the compatibility test must find in the set, derived from the captured bytes."""
    return {
        "user_version": database["user_version"],
        "tables": database["tables"],
        "backend_keys": database["backend_keys"],
        "tickets": database["tickets"],
        "pending_creates": database["pending_creates"],
        "pending_creates_dead": database["pending_creates_dead"],
        "layout_schema_version": layout_schema_version(config_path),
    }


# --------------------------------------------------------------------------- verify


def verify_set(root, version, problems):
    set_dir = os.path.join(root, version)
    manifest_path = os.path.join(set_dir, "manifest.json")
    if not os.path.isfile(manifest_path):
        problems.append("%s: no manifest.json" % version)
        return
    try:
        manifest = read_json_object(manifest_path)
    except ValueError as error:
        problems.append("%s: manifest.json is not JSON (%s)" % (version, error))
        return
    if manifest.get("schema") != MANIFEST_SCHEMA:
        problems.append("%s: manifest schema is %r, expected %d" % (version, manifest.get("schema"), MANIFEST_SCHEMA))
    if manifest.get("version") != version:
        problems.append("%s: manifest names version %r" % (version, manifest.get("version")))
    listed = {}
    for entry in manifest.get("files") or []:
        if isinstance(entry, dict) and isinstance(entry.get("name"), str):
            listed[entry["name"]] = entry
    for name in REQUIRED_NAMES:
        if name not in listed:
            problems.append("%s: the manifest lists no %s" % (version, name))
    on_disk = sorted(name for name in os.listdir(set_dir) if name != "manifest.json")
    for name in on_disk:
        if name not in listed:
            problems.append("%s: %s is not in the manifest" % (version, name))
    for name, entry in sorted(listed.items()):
        if name not in CAPTURED_NAMES:
            problems.append("%s: %s is not a file a set may hold" % (version, name))
            continue
        path = os.path.join(set_dir, name)
        if not os.path.isfile(path):
            problems.append("%s: %s is listed but missing" % (version, name))
            continue
        if os.path.getsize(path) != entry.get("size"):
            problems.append("%s: %s size differs from the manifest" % (version, name))
        if sha256_file(path) != entry.get("sha256"):
            problems.append("%s: %s was changed after capture (sha256 differs)" % (version, name))
    present = [name for name in on_disk if name in listed and os.path.isfile(os.path.join(set_dir, name))]
    # Credential shapes only: the names and paths of the machine that CAPTURED the set were checked there, and this
    # machine's own would only match by accident.
    for hit in scan_set(set_dir, present + ["manifest.json"], ()):
        problems.append("%s: %s holds %s data (%s)" % (version, hit["file"], hit["kind"], hit["what"]))
    if sum(os.path.getsize(os.path.join(set_dir, name)) for name in present) > MAX_SET_BYTES:
        problems.append("%s: the set is over %d bytes" % (version, MAX_SET_BYTES))
    verify_expectations(set_dir, version, manifest, present, problems)


def verify_expectations(set_dir, version, manifest, present, problems):
    """The manifest's expectations must be what the captured bytes hold: an edited `expect` (a dropped ticket or
    queued create) would otherwise make the compatibility test assert less than the release wrote."""
    expect = manifest.get("expect")
    if not isinstance(expect, dict) or not expect.get("tickets"):
        problems.append("%s: the manifest expects no ticket" % version)
        return
    if DB_NAME not in present or "smatchet_config.json" not in present:
        return
    with tempfile.TemporaryDirectory(prefix="release-fixture-verify-") as scratch:
        found = {name: ("set", os.path.join(set_dir, name)) for name in present}
        try:
            database = describe_database(copy_database_for_reading(found, scratch))
        except sqlite3.Error as error:
            problems.append("%s: the database cannot be read (%s)" % (version, error))
            return
    try:
        actual = expectations(database, os.path.join(set_dir, "smatchet_config.json"))
    except CaptureError as error:
        problems.append("%s: %s" % (version, error))
        return
    for key in sorted(actual):
        if expect.get(key) != actual[key]:
            problems.append("%s: manifest expect.%s does not match the captured files" % (version, key))
    if not actual["pending_creates"] and not actual["pending_creates_dead"]:
        problems.append("%s: the database holds no queued create" % version)


def verify(args):
    root = os.path.abspath(args.root)
    problems = []
    index_path = os.path.join(root, "index.json")
    if not os.path.isfile(index_path):
        raise CaptureError("no index.json under %s" % root)
    index = read_json_object(index_path)
    if index.get("schema") != INDEX_SCHEMA:
        problems.append("index.json schema is %r, expected %d" % (index.get("schema"), INDEX_SCHEMA))
    indexed = index.get("sets")
    if not isinstance(indexed, list) or not all(isinstance(name, str) for name in indexed):
        raise CaptureError("index.json has no 'sets' list of strings")
    if not indexed:
        problems.append("index.json names no set")
    if len(set(indexed)) != len(indexed):
        problems.append("index.json names a set twice")
    for name in indexed:
        if not VERSION_RE.match(name):
            problems.append("index.json: %r is not a version" % name)
    directories = sorted(
        name for name in os.listdir(root) if os.path.isdir(os.path.join(root, name)) and not name.startswith("_")
    )
    for name in directories:
        if name not in indexed:
            problems.append("%s is on disk but not in index.json" % name)
    for name in indexed:
        if name not in directories:
            problems.append("%s is in index.json but not on disk" % name)
    for name in args.require or []:
        if name not in indexed:
            problems.append("required set %s is not in index.json" % name)
    for name in indexed:
        if name in directories and VERSION_RE.match(name):
            verify_set(root, name, problems)
    if problems:
        for problem in problems:
            # A problem can quote a value read from a set (a manifest's version, a parser's message).
            print("verify: %s" % log_text(problem), file=sys.stderr)
        return 1
    print("verify: %d set(s) match their manifests: %s" % (len(indexed), ", ".join(indexed)))
    return 0


# --------------------------------------------------------------------------- store


# What release.yml asks the API for, which is also the most one answer holds.
RELEASES_PER_PAGE = 100


def version_key(version):
    return [int(part) for part in version.lstrip("v").split(".")]


def read_index(root):
    index = read_json_object(os.path.join(root, "index.json"))
    sets = index.get("sets")
    if index.get("schema") != INDEX_SCHEMA or not isinstance(sets, list) or not all(
            isinstance(name, str) and VERSION_RE.match(name) for name in sets):
        raise CaptureError("index.json is not a schema %d list of versions" % INDEX_SCHEMA)
    return sets


def published(args):
    """Every published release must have a set, or its data format is never tested again. `--releases` is the GitHub
    API's answer to `releases?per_page=100`; anything that is not such a list fails."""
    releases = read_json(args.releases)
    if not isinstance(releases, list) or not all(
            isinstance(entry, dict) and isinstance(entry.get("tag_name"), str) and isinstance(entry.get("draft"), bool)
            for entry in releases):
        raise CaptureError("%s is not a list of releases" % args.releases)
    if len(releases) >= RELEASES_PER_PAGE:
        raise CaptureError("%s holds a full page of %d releases, so there may be more: read every page"
                           % (args.releases, RELEASES_PER_PAGE))
    tags = [entry["tag_name"] for entry in releases if not entry["draft"]]
    skipped = sorted(tag for tag in tags if not VERSION_RE.match(tag))
    if skipped:
        print("published: not a version, so no fixture set is asked for: %s" % log_text(", ".join(skipped)))
    versions = sorted((tag for tag in tags if VERSION_RE.match(tag)), key=version_key)
    if not versions:
        raise CaptureError("%s names no published release" % args.releases)
    stored = read_index(args.root)
    missing = [version for version in versions if version not in stored and version != args.except_version]
    for version in missing:
        print("published: %s is published but has no fixture set in the commit being checked. Its release run pushed the "
              "branch release-fixtures/%s: open a pull request from it and merge it. Without that branch, follow "
              "tests/fixtures/releases/README.md, 'Adding the set for a new release'." % (version, version), file=sys.stderr)
    if missing:
        return 1
    print("published: every published release has a fixture set: %s"
          % ", ".join(version for version in versions if version != args.except_version))
    return 0


def add(args):
    """Copies a verified set into the store and lists it in the index. The copied bytes are verified again before the
    index names them, and a failure leaves the store as it was."""
    if not VERSION_RE.match(args.version):
        raise CaptureError("--version must look like v1.2.3")
    stored = read_index(args.root)
    target = os.path.join(args.root, args.version)
    if args.version in stored or os.path.exists(target):
        raise CaptureError("%s is already stored; a set is never replaced" % args.version)
    problems = []
    verify_set(args.source, args.version, problems)
    if not problems:
        try:
            shutil.copytree(os.path.join(args.source, args.version), target)
            verify_set(args.root, args.version, problems)
        except BaseException:
            shutil.rmtree(target, ignore_errors=True)
            raise
        if problems:
            shutil.rmtree(target, ignore_errors=True)
    if problems:
        for problem in problems:
            print("add: %s" % log_text(problem), file=sys.stderr)
        return 1
    index = {"schema": INDEX_SCHEMA, "sets": sorted(stored + [args.version], key=version_key)}
    index_path = os.path.join(args.root, "index.json")
    with open(index_path + ".new", "w", encoding="utf-8", newline="\n") as handle:
        handle.write(json.dumps(index) + "\n")
    os.replace(index_path + ".new", index_path)
    print("add: stored %s" % args.version)
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="mode", required=True)

    cap = commands.add_parser("capture", help="capture one release's fixture set (Windows)")
    cap.add_argument("--version", required=True, help="release tag, e.g. v0.7.0")
    cap.add_argument("--out", required=True, help="directory that receives <version>/")
    cap.add_argument("--work", required=True, help="empty scratch directory; its path is recorded in the set, so it must not name a person, machine or client")
    cap.add_argument("--input", required=True, help="Linear fixture JSON the released build loads")
    cap.add_argument("--repo", default=os.environ.get("GITHUB_REPOSITORY", ""), help="owner/name to download from")
    cap.add_argument("--zip", help="a portable zip already on disk, instead of downloading")
    cap.add_argument("--exe", help="an executable already on disk (tests; not a release capture)")
    cap.add_argument("--renderer", default="dx12", help="SMATCHET_RENDERER for the build ('' to leave unset)")
    cap.add_argument("--captured-by", default="", help="who or what ran the capture (a workflow run URL)")
    cap.add_argument("--runner", default="", help="runner image name and version")
    cap.set_defaults(handler=capture)

    ver = commands.add_parser("verify", help="check every stored set against its manifest")
    ver.add_argument("--root", required=True, help="tests/fixtures/releases")
    ver.add_argument("--require", action="append", help="a set that must exist (repeatable)")
    ver.set_defaults(handler=verify)

    pub = commands.add_parser("published", help="refuse when a published release has no stored set")
    pub.add_argument("--root", required=True, help="tests/fixtures/releases")
    pub.add_argument("--releases", required=True, help="JSON file: the GitHub API's list of releases")
    pub.add_argument("--except", dest="except_version", default="", help="the release being made, which has no set yet")
    pub.set_defaults(handler=published)

    store = commands.add_parser("add", help="store a captured set and list it in the index")
    store.add_argument("--root", required=True, help="tests/fixtures/releases")
    store.add_argument("--from", dest="source", required=True, help="the directory `capture --out` wrote to")
    store.add_argument("--version", required=True, help="release tag, e.g. v0.7.0")
    store.set_defaults(handler=add)

    args = parser.parse_args(argv)
    try:
        return args.handler(args)
    except (CaptureError, OSError, zipfile.BadZipFile, ValueError, sqlite3.Error) as error:
        # A file or network error takes the same path as the script's own: a traceback would print its path raw.
        # A message names local paths on purpose, so on a person's machine only credentials are withheld. A hosted
        # run's log is public: there the whole message passes the full check, as a backstop for the values the
        # raise sites already filter.
        print("%s: %s" % (args.mode, log_text(str(error))), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
