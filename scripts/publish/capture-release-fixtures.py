#!/usr/bin/env python3
"""Capture, and verify, the release fixture sets under tests/fixtures/releases/.

A fixture set is the user data one published Smatchet build wrote: its config,
cache database, views, panes, field-catalog cache and layout files, plus a
manifest.json that says how the set was made and what that build reported about
its own data. tests/Core/ReleaseFixturesCompat.test.cpp opens every stored set
with the current code (release gate R4, docs/audits/TESTING_INFRA_AUDIT.md).

    capture  Run a released executable against an empty, isolated user-data
             directory, drive it through its own command line, and copy what it
             wrote into <out>/<version>/. Windows only (a release is a Windows
             build). A captured file is never rewritten: the privacy scan fails
             the capture instead.
    verify   Check every stored set against its manifest and the index. Runs
             anywhere; needs no executable.

Standard library only. Layout and manifest: tests/fixtures/releases/README.md.
"""

import argparse
import datetime
import hashlib
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import time
import urllib.request
import zipfile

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


def scan_set(set_dir, names, needles):
    hits = []
    for name in names:
        with open(os.path.join(set_dir, name), "rb") as handle:
            for kind, label in scan_bytes(handle.read(), needles):
                hits.append({"file": name, "kind": kind, "what": label})
    return hits


# --------------------------------------------------------------------------- capture


def obtain_asset(args, work):
    """Returns (zip_path_or_None, asset_record). --exe skips the download and the zip."""
    if args.exe:
        return None, {"name": os.path.basename(args.exe), "source": "local-exe", "sha256": sha256_file(args.exe)}
    if args.zip:
        zip_path = args.zip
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


def extract_zip(zip_path, destination):
    """Extracts a release zip, refusing any member that would land outside the destination."""
    root = os.path.realpath(destination)
    with zipfile.ZipFile(zip_path) as archive:
        for member in archive.infolist():
            target = os.path.realpath(os.path.join(root, member.filename))
            if target != root and not target.startswith(root + os.sep):
                raise CaptureError("zip member escapes the extraction directory: %r" % member.filename)
        archive.extractall(root)


def find_exe(app_dir):
    for name in ("Smatchet.exe", "Smatchet"):
        candidate = os.path.join(app_dir, name)
        if os.path.isfile(candidate):
            return candidate
    raise CaptureError("no Smatchet.exe at the top of the release zip")


def child_env(user_data, fixture, renderer):
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(SCRUBBED_ENV_PREFIXES)}
    env["SMATCHET_USER_DATA"] = user_data
    env["SMATCHET_TEST_LINEAR_BACKEND_FIXTURE"] = fixture
    env["SMATCHET_SPAWN_READY_MS"] = "30000"
    if renderer:
        env["SMATCHET_RENDERER"] = renderer
    return env


def stop_own_instances(exe):
    """Stops instances of the extracted executable only (matched by full path), never another Smatchet."""
    if os.name != "nt":
        return
    script = (
        "Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $env:CAPTURE_EXE } "
        "| Stop-Process -Force -ErrorAction SilentlyContinue"
    )
    env = dict(os.environ)
    env["CAPTURE_EXE"] = exe
    subprocess.run(
        ["powershell", "-NoProfile", "-NonInteractive", "-Command", script],
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        timeout=60,
        check=False,
    )


def own_instances_running(exe):
    if os.name != "nt":
        return False
    script = "@(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $env:CAPTURE_EXE }).Count"
    env = dict(os.environ)
    env["CAPTURE_EXE"] = exe
    done = subprocess.run(
        ["powershell", "-NoProfile", "-NonInteractive", "-Command", script],
        env=env,
        capture_output=True,
        text=True,
        timeout=60,
        check=False,
    )
    return done.stdout.strip() not in ("", "0")


def wait_for_exit(exe, seconds):
    """A --spawn child flushes its config and closes the cache as it exits; the files are final only after that."""
    deadline = time.time() + seconds
    while time.time() < deadline:
        if not own_instances_running(exe):
            return True
        time.sleep(0.5)
    return False


def parse_envelope(text):
    """The CLI prints one JSON envelope on stdout; a build may print other lines before it."""
    text = text.strip()
    if not text:
        return None
    try:
        return json.loads(text)
    except ValueError:
        pass
    for line in reversed(text.splitlines()):
        line = line.strip()
        if line.startswith("{"):
            try:
                return json.loads(line)
            except ValueError:
                continue
    return None


class Runner:
    """Runs CLI steps against one executable and records each one."""

    def __init__(self, exe, cwd, env, log_dir):
        self.exe = exe
        self.cwd = cwd
        self.env = env
        self.log_dir = log_dir
        self.steps = []

    def step(self, command, args=(), required=False, timeout=180):
        argv = [self.exe, "cmd", command] + list(args) + ["--spawn", "--yes", "--timeout=120000"]
        shown = ["Smatchet.exe"] + argv[1:]
        index = len(self.steps) + 1
        out_path = os.path.join(self.log_dir, "%02d-%s.out.txt" % (index, command))
        err_path = os.path.join(self.log_dir, "%02d-%s.err.txt" % (index, command))
        print("capture: step %d: %s" % (index, " ".join(shown)))
        timed_out = False
        exit_code = None
        # Files, not pipes: a --spawn child inherits the handles and can hold a pipe open past the parent's exit.
        with open(out_path, "wb") as out, open(err_path, "wb") as err:
            try:
                done = subprocess.run(
                    argv, cwd=self.cwd, env=self.env, stdin=subprocess.DEVNULL, stdout=out, stderr=err, timeout=timeout
                )
                exit_code = done.returncode
            except subprocess.TimeoutExpired:
                timed_out = True
        exited = wait_for_exit(self.exe, 30)
        if not exited:
            stop_own_instances(self.exe)
        with open(out_path, "r", encoding="utf-8", errors="replace") as handle:
            stdout = handle.read()
        envelope = parse_envelope(stdout)
        ok = bool(exit_code == 0 and isinstance(envelope, dict) and envelope.get("ok") is True)
        record = {
            "command": command,
            "argv": shown[1:],
            "exit_code": exit_code,
            "timed_out": timed_out,
            "child_exited_cleanly": exited,
            "ok": ok,
            "required": required,
        }
        self.steps.append(record)
        print("capture:   exit=%s ok=%s timed_out=%s child_exited=%s" % (exit_code, ok, timed_out, exited))
        if required and not ok:
            raise CaptureError("required step %r failed (exit %s); see %s" % (command, exit_code, out_path))
        return envelope.get("data") if ok else None


def items_of(data):
    """A paginated command answers {items:[...]}; older shapes answer a bare list."""
    if isinstance(data, list):
        return data
    if isinstance(data, dict):
        for key in ("items", "tickets", "views", "panes"):
            if isinstance(data.get(key), list):
                return data[key]
    return []


def run_steps(runner, expected_version):
    """Drives the released build. Returns what the build itself reported."""
    reported = {}

    data = runner.step("app.version", required=True)
    reported["app_version"] = (data or {}).get("version")
    if expected_version and str(reported["app_version"]).lstrip("v") != expected_version.lstrip("v"):
        raise CaptureError("the executable reports version %r, not %r" % (reported["app_version"], expected_version))

    data = runner.step("config.path", required=True)
    reported["config_path"] = data

    # The fixture backend serves the issues in the capture input; a sync writes them to the cache database.
    runner.step("sync.incremental")
    runner.step("sync.full")
    data = runner.step("tickets.list_active", ["--limit=200"], required=True)
    reported["tickets"] = [
        {"id": item.get("id"), "summary": item.get("summary")} for item in items_of(data) if isinstance(item, dict)
    ]

    # A create queued offline is a pending_creates row: the data a user would lose first.
    runner.step("ticket.create", ["--projectKey=FIX", "--summary=Release fixture queued create", "--offline=true"])
    data = runner.step("offline.list_pending")
    reported["offline_pending"] = data

    runner.step("view.create", ["--name=Release fixture view", "--triggerSync=false"])
    data = runner.step("view.list")
    reported["views"] = [
        {"id": item.get("id"), "name": item.get("name")} for item in items_of(data) if isinstance(item, dict)
    ]

    runner.step("config.set", ["--key=logMinLevel", "--value=debug"])
    data = runner.step("config.get", ["--key=logMinLevel"])
    reported["config_logMinLevel"] = data

    data = runner.step("fields.list_available", ["--limit=500"])
    reported["field_count"] = len(items_of(data))
    data = runner.step("pane.list")
    reported["pane_count"] = len(items_of(data))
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
    """Reads a COPY of the captured database (never the captured file) for the manifest's expectations."""
    summary = {"tables": {}, "user_version": None, "backend_keys": [], "ticket_ids": []}
    connection = sqlite3.connect("file:%s?mode=ro" % path.replace("\\", "/"), uri=True)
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
            summary["ticket_ids"] = [{"backend_key": row[0], "id": row[1]} for row in rows]
        if "pending_creates" in summary["tables"]:
            summary["pending_creates"] = [
                {"id": row[0], "backend_key": row[1], "payload": row[2]}
                for row in connection.execute("SELECT id, backend_key, payload FROM pending_creates ORDER BY id")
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
    try:
        value = read_json(config_path).get("layout_schema_version")
    except (ValueError, OSError):
        return None
    return value if isinstance(value, int) else None


def capture(args):
    if os.name != "nt" and not args.exe:
        raise CaptureError("capture runs a released Windows executable; run it on Windows (or pass --exe for a test)")
    if not VERSION_RE.match(args.version):
        raise CaptureError("--version must look like v1.2.3")
    work = os.path.abspath(args.work)
    if os.path.exists(work) and os.listdir(work):
        raise CaptureError("--work must be an empty or missing directory: %s" % work)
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
    # The build reads its input from a copy, so its path never names the checkout.
    fixture_copy = os.path.join(work, "linear-backend.json")
    shutil.copyfile(fixture, fixture_copy)

    zip_path, asset = obtain_asset(args, work)
    if zip_path:
        extract_zip(zip_path, app_dir)
        exe = find_exe(app_dir)
    else:
        exe = os.path.abspath(args.exe)

    runner = Runner(exe, cwd, child_env(user_data, fixture_copy, args.renderer), logs)
    failure = None
    reported = {}
    try:
        reported = run_steps(runner, args.version)
    except CaptureError as error:
        failure = error
    finally:
        stop_own_instances(exe)
        wait_for_exit(exe, 15)

    listings = {"user_data": list_tree(user_data), "cwd": list_tree(cwd)}
    diagnostics = {"steps": runner.steps, "reported": reported, "listings": listings}
    write_json(os.path.join(work, "diagnostics.json"), diagnostics)
    if failure:
        raise failure

    found = locate_captured((("user-data", user_data), ("cwd", cwd), ("app-dir", app_dir)))
    missing = [name for name in REQUIRED_NAMES if name not in found]
    if missing:
        raise CaptureError("the build wrote no %s (see %s)" % (", ".join(missing), os.path.join(work, "diagnostics.json")))

    database = describe_database(copy_database_for_reading(found, os.path.join(work, "db-read")))
    if not database["ticket_ids"]:
        raise CaptureError("the captured database holds no ticket; the sync did not reach the cache")

    os.makedirs(set_dir)
    files = []
    for name in CAPTURED_NAMES:
        if name not in found:
            continue
        label, source = found[name]
        target = os.path.join(set_dir, name)
        shutil.copyfile(source, target)
        files.append({"name": name, "size": os.path.getsize(target), "sha256": sha256_file(target), "found_in": label})

    total = sum(entry["size"] for entry in files)
    if total > MAX_SET_BYTES:
        raise CaptureError("the set is %d bytes; the cap is %d" % (total, MAX_SET_BYTES))

    needles = machine_needles((("work-dir", work),))
    hits = scan_set(set_dir, [entry["name"] for entry in files], needles)
    write_json(os.path.join(work, "privacy-scan.json"), hits)
    if hits:
        shutil.rmtree(set_dir)
        raise CaptureError("the privacy scan found machine or credential data: %s" % json.dumps(hits))

    kept = {entry["name"] for entry in files}
    manifest = {
        "schema": MANIFEST_SCHEMA,
        "version": args.version,
        "asset": asset,
        "captured": {
            "at": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "by": args.captured_by or "manual",
            "runner": args.runner or "",
            "script": "scripts/publish/capture-release-fixtures.py",
            "input": "tests/fixtures/releases/_capture-input/" + os.path.basename(fixture),
            "input_sha256": sha256_file(fixture),
        },
        "steps": runner.steps,
        "files": files,
        "not_kept": [entry["path"] for entry in listings["user_data"] if entry["path"] not in kept],
        "reported": {
            "app_version": reported.get("app_version"),
            "tickets": reported.get("tickets"),
            "views": reported.get("views"),
            "field_count": reported.get("field_count"),
            "pane_count": reported.get("pane_count"),
        },
        "expect": {
            "user_version": database["user_version"],
            "tables": database["tables"],
            "backend_keys": database["backend_keys"],
            "tickets": database["ticket_ids"],
            "pending_creates": database.get("pending_creates", []),
            "layout_schema_version": layout_schema_version(os.path.join(set_dir, "smatchet_config.json")),
        },
    }
    write_json(os.path.join(set_dir, "manifest.json"), manifest)
    print("capture: wrote %s (%d files, %d bytes)" % (set_dir, len(files), total))
    return 0


# --------------------------------------------------------------------------- verify


def verify_set(root, version, problems):
    set_dir = os.path.join(root, version)
    manifest_path = os.path.join(set_dir, "manifest.json")
    if not os.path.isfile(manifest_path):
        problems.append("%s: no manifest.json" % version)
        return
    try:
        manifest = read_json(manifest_path)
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
    for hit in scan_set(set_dir, present + ["manifest.json"], machine_needles(())):
        problems.append("%s: %s holds %s data (%s)" % (version, hit["file"], hit["kind"], hit["what"]))
    if sum(os.path.getsize(os.path.join(set_dir, name)) for name in present) > MAX_SET_BYTES:
        problems.append("%s: the set is over %d bytes" % (version, MAX_SET_BYTES))
    expect = manifest.get("expect") or {}
    if not expect.get("tickets"):
        problems.append("%s: the manifest expects no ticket" % version)


def verify(args):
    root = os.path.abspath(args.root)
    problems = []
    index_path = os.path.join(root, "index.json")
    if not os.path.isfile(index_path):
        raise CaptureError("no index.json under %s" % root)
    index = read_json(index_path)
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
            print("verify: %s" % problem, file=sys.stderr)
        return 1
    print("verify: %d set(s) match their manifests: %s" % (len(indexed), ", ".join(indexed)))
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="mode", required=True)

    cap = commands.add_parser("capture", help="capture one release's fixture set (Windows)")
    cap.add_argument("--version", required=True, help="release tag, e.g. v0.7.0")
    cap.add_argument("--out", required=True, help="directory that receives <version>/")
    cap.add_argument("--work", required=True, help="empty scratch directory (neutral path; it is scanned for)")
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

    args = parser.parse_args(argv)
    try:
        return args.handler(args)
    except CaptureError as error:
        print("%s: %s" % (args.mode, error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
