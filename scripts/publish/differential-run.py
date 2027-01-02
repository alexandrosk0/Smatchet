#!/usr/bin/env python3
"""differential-run.py -- release gate R5: the previous release and the candidate, driven by one script.

`run` installs two builds on this machine, one after the other at the same paths, and sends
both the same steps: the candidate's own command list expanded by lib/differential_script.py
(every command over the local command endpoint, the JSON-RPC envelope, the Lua bindings, the
command-line client, the screenshot scenarios), against a recording Jira stand-in on
127.0.0.1 (lib/differential_jira.py), and a shorter set of reads, writes and an offline queue
against a GitHub, a Plane and a Linear one (lib/differential_github.py, differential_plane.py,
differential_linear.py). Each build leaves a RECORD: its surface, its answers, the requests it
sent, its cache database and settings files after each session, its screenshots. The two records are compared (lib/differential.py) and every difference must be
named by one entry of the approved-changes file, which is reviewed with the release. An
entry that names nothing fails too.

The order on the machine: the candidate is installed once to read its surface (the script is
generated from it), then the old build runs the script, then the candidate does. A step for
a command the old build does not list is sent to the candidate alone, in a last session,
after its record is complete: the one difference to approve is the new command itself.
With --repeat-candidate the candidate then runs the script once more, and every place where it
differs from itself is reported: a race, which another run would show as a change.

Trackers: Jira, GitHub, Plane and Linear. The interface, the command line and the pictures run with
Jira only, and the report says so.

Nothing is built here. The old installer is downloaded with package-contents.py
(digest-checked). No real tracker, token or user data is involved. The run wipes the current
user's Smatchet install and user data, so it refuses to start without --disposable-machine.

Everything fails closed: a build that does not install or start, a session that does not
exit 0, a candidate step that does not come to what the script expects, a command the script
does not classify, a stream that cannot be read, an unstable screenshot, an unreadable
approved-changes file. There is no flag that skips a step or a stream. `--draft` (the
installer lane of build-and-test.yml, never release.yml) still runs and reports everything
and exits 0 when the only things wrong are the approved-changes file and a candidate that
differs from itself: it is how the entries for the next release are written before the tag.

Usage:
  differential-run.py run --candidate-installer <setup.exe> --repo <owner/name> --work <dir>
                          --approved <file> --disposable-machine [--candidate-tag <tag>]
                          [--candidate-version <v>] [--old-tag <tag>] [--expect-latest]
                          [--candidate-is-published] [--draft] [--repeat-candidate]
                          [--renderer dx12]
  differential-run.py compare --old <record dir> --new <record dir> --approved <file>
                          [--report <dir>] [--candidate-is-published] [--draft]
  differential-run.py coverage --commands-snap <file> --lua-snap <file>
  differential-run.py proposed --log <job log> --out <file>
  differential-run.py annotate (--log <job log> | --entries <file>) --rules <file> [--previous <approved file>]
                          [--read <checksum>] --out <approved file>

Exit: 0 no unapproved difference, no stale entry · 1 otherwise, or a build could not be driven · 2 bad usage.
`annotate`: 0 written, every entry completed · 1 some have no entry, or the new ones are not read yet · 2 an input is wrong.
"""

import argparse
import base64
import binascii
import gzip
import hashlib
import importlib.util
import io
import json
import os
import re
import secrets
import shutil
import sqlite3
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "lib"))

import differential  # noqa: E402
import differential_github  # noqa: E402
import differential_jira  # noqa: E402
import differential_linear  # noqa: E402
import differential_plane  # noqa: E402
import differential_rules  # noqa: E402
import differential_script as script  # noqa: E402


def _load(name, relative):
    """Imports a sibling script by path: the publish scripts have hyphenated file names."""
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, relative))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# Installing, wiping and starting a build is release gate R3's code; it is reused, not copied.
matrix = _load("upgrade_matrix", "upgrade-matrix.py")
capture = matrix.capture
recording_jira = matrix.recording_jira  # its free_port is the one the tests pin to a range

TRACKERS = "Jira, GitHub, Plane and Linear"
# New for every run: both builds of the run send it, and no other program can, a second run on this machine included.
FIXTURE_TOKEN = "differential-run-fixture-token-" + secrets.token_hex(16)
# What a screenshot is drawn with instead. A picture depends on the token's length: Preferences draws the token field
# first, and the characters drawn first decide where later ones lie in the font texture, which moves the rounding of
# their edges. The approved entries were measured with this value. A screenshot has no tracker address, so it sends nothing.
SCREENSHOT_TOKEN = "differential-run-fixture-token"
DB_NAME = capture.DB_NAME
ON_WINDOWS = os.name == "nt"
# Waits that let a build finish something it does on a timer; the bats cases, whose stub has no timers, shorten them.
SETTLE = 1.0 if ON_WINDOWS else float(os.environ.get("DIFFERENTIAL_SETTLE", "1"))
REPLAY_QUIET_SECONDS, REPLAY_LIMIT_SECONDS = 3.0, 60.0
# The endpoint allows a burst of 20 calls and then 5 a second; the script stays under that.
PACE_S = 0.22 if ON_WINDOWS else float(os.environ.get("DIFFERENTIAL_PACE", "0"))
CALL_TIMEOUT_S = 90
START_TIMEOUT_S = 120
QUIT_TIMEOUT_S = 90
CLI_TIMEOUT_S = 180
SCREENSHOT_TIMEOUT_S = 240
RATE_LIMIT_RETRIES = 20
MAX_TABLE_ROWS = 20000
MAX_FILE_BYTES = 8 * 1024 * 1024
MAX_OUTPUT_BYTES = 1024 * 1024
# Settings a profile starts with, the same for both builds: writes allowed, no call to github.com for the
# update check (v0.6.9 reads no environment variable for it), Lua over the local endpoint.
# The ticket-change monitor is off: it asks the tracker "what changed in the last N minutes" on a timer of its
# own, with N from the time since the last poll, so its requests depend on how long a session took.
SEED_CONFIG = {"read_only_mode": False, "update_check_enabled": False, "mcp_allow_lua_execution": True,
               "ticket_change_monitor_enabled": False}
# What the GitHub sessions start with instead of a `setup` session: `config.set` takes no GitHub key.
# The sidebar of the Views window has its smallest width: a wider one is cut to that, and saved, whenever a frame draws
# the window narrow, which depends on the frame.
SEED_GITHUB = {"tracker_type": "GitHub", "github_owner": differential_github.OWNER, "github_repo": differential_github.REPO,
               "views_sidebar_width": 180.0}
SEED_PLANE = {"tracker_type": "Plane", "plane_workspace_slug": differential_plane.WORKSPACE, "views_sidebar_width": 180.0}
SEED_LINEAR = {"tracker_type": "Linear", "linear_team_key": differential_linear.TEAM["key"],
               "linear_team_id": differential_linear.TEAM["id"], "views_sidebar_width": 180.0}
# The trackers besides Jira: the stand-in, its log, the setting that holds its address, the other settings, the sessions.
OWN_PROFILES = (
    (differential_github.DifferentialGitHub, "github-requests.jsonl", "github_base_url", SEED_GITHUB, script.GITHUB_SESSIONS),
    (differential_plane.DifferentialPlane, "plane-requests.jsonl", "plane_url", SEED_PLANE, script.PLANE_SESSIONS),
    (differential_linear.DifferentialLinear, "linear-requests.jsonl", "linear_base_url", SEED_LINEAR, script.LINEAR_SESSIONS),
)
CONFIG_NAME = "smatchet_config.json"
# How long the first search of a replay session is held back when the candidate is driven a second time. A race of about
# one run in ten passed a dozen plain runs and showed in the first held one.
HOLD_SEARCH = 4 * SETTLE
AGAIN = "again"  # the directory of the candidate's second record
# Files whose presence is timing (a lock, the instance file, a rotated log, SQLite's journal): not named.
VOLATILE_NAME = re.compile(r"(\.lock$|^instance\.json$|\.log\.\d+$|\.sqlite-(wal|shm)$)")
# Named, never read: a log is the run's own text, and these directories hold what the build writes about
# the run (timings, the images the screenshot stream compares, crash and bug reports).
NAMED_ONLY = re.compile(r"(\.log$|\.png$|\.dmp$)")
NAMED_ONLY_DIRECTORIES = ("perf", "screenshots", "bug_reports", "logs", "crashes")
# The words that describe a command are not a contract (tests/contracts/README.md) and are not compared.
# Only in what lists or describes commands: a ticket's summary and description are data.
PROSE_KEYS = ("summary", "description", "helpText")
PROSE_COMMANDS = ("commands.", "scenario.list", "automation.list-globals")


class DriveError(Exception):
    """This build cannot be driven any further. Recorded as a failure of the run."""


# What ends a drive: a step of the harness, a record that cannot be read, a file, an uninstaller that hangs, a stand-in
# that cannot listen again.
DRIVE_FAILURES = (DriveError, capture.CaptureError, differential.RecordError, OSError, subprocess.TimeoutExpired,
                  RuntimeError)


def say(text):
    print(text)
    sys.stdout.flush()


def without_prose(value):
    """Drops the describing TEXT under the prose keys. A member of that name that is not text stays: a
    parameter called `summary` is an object in a schema's `properties`, and it is part of the contract."""
    if isinstance(value, dict):
        return {key: without_prose(item) for key, item in value.items()
                if not (key in PROSE_KEYS and (isinstance(item, str) or item is None))}
    if isinstance(value, list):
        return [without_prose(item) for item in value]
    return value


def kept(command, answer):
    """An answer as the record keeps it: secrets replaced, and the prose of a command listing left out."""
    if isinstance(command, str) and command.startswith(PROSE_COMMANDS):
        answer = without_prose(answer)
    return differential.secret_settings(answer)


# --------------------------------------------------------------------------- one build on the machine


class Build:
    def __init__(self, role, tag, installer, version, published):
        self.role = role  # "old" or "new"
        self.tag = tag
        self.installer = installer
        self.version = version  # what it must report, or "" when the caller named none
        self.commit = self.ref = ""  # likewise: the commit and the ref it must say it was built from
        self.published = published
        self.sha256 = capture.sha256_file(installer)
        self.known_exit = matrix.KNOWN_EXIT_DEFECTS.get(tag) if published else None


class Driver:
    """Drives one installed build through the script and fills its record."""

    def __init__(self, options, machine, build, ports, work):
        self.options = options
        self.machine = machine
        self.build = build
        self.ports = ports
        self.work = work
        self.instance = None
        self.tracker = None
        self.failures = []
        self.notes = []
        self.steps = []
        self.requests = {}
        self.database = {}
        self.files = {}
        self.images = {}
        self.surface = {}
        self.latest = {}
        self.counters = {}
        self.session = ""
        self.last_post = 0.0
        self.reported_version = ""
        self.installed = set()
        self.hold_searches = False
        os.makedirs(os.path.join(work, "images"), exist_ok=True)

    # ----------------------------------------------------------------- failures

    def fail(self, text):
        self.failures.append(text)
        say("[%s] FAIL: %s" % (self.build.role, text))

    # ----------------------------------------------------------------- install

    def install(self):
        left = self.machine.wipe()
        if left:
            raise DriveError("the machine is not clean before %s is installed: %s" % (self.build.tag, ", ".join(left)))
        if capture.sha256_file(self.build.installer) != self.build.sha256:
            raise DriveError("the installer of %s changed on disk during the run" % self.build.tag)
        log = os.path.join(self.work, "install.log")
        try:
            code = self.machine.install(self.build.installer, log)
        except (OSError, subprocess.TimeoutExpired) as error:
            raise DriveError("the installer of %s did not run: %s" % (self.build.tag, error))
        if code != 0 or not os.path.isfile(self.machine.exe):
            raise DriveError("the installer of %s exited with code %s (log: %s)" % (self.build.tag, code, log))
        self.installed = self.machine.installed_files()
        os.makedirs(self.machine.user_data, exist_ok=True)
        capture.write_json(os.path.join(self.machine.user_data, CONFIG_NAME), SEED_CONFIG)

    # ----------------------------------------------------------------- sessions

    def environment(self):
        env = matrix.clean_environment()
        env.update({"SMATCHET_TRACKER_TOKEN": FIXTURE_TOKEN, "SMATCHET_UPDATE_CHECK": "0"})
        if self.options.renderer:
            env["SMATCHET_RENDERER"] = self.options.renderer
        return env

    def screenshot_environment(self, profile):
        env = self.environment()
        env.update({"SMATCHET_USER_DATA": profile, "SMATCHET_TRACKER_TOKEN": SCREENSHOT_TOKEN})
        return env

    def start(self, name):
        """Starts the hidden instance of a session. Returns False (and records the failure) when it does not come up."""
        self.session = name
        self.latest = {}
        log_dir = os.path.join(self.work, "session-%s" % name)
        os.makedirs(log_dir)
        token = secrets.token_hex(16)
        env = self.environment()
        env.update({"SMATCHET_MCP_SPAWN_TOKEN": token, "SMATCHET_DEBUG_LOG": os.path.join(log_dir, "smatchet-debug.log")})
        previous, capture.free_port = capture.free_port, lambda: self.ports["endpoint"]
        try:
            self.instance = capture.Instance(self.machine.exe, self.machine.install_dir, env, log_dir, token)
        except OSError as error:
            self.fail("session %s: the build did not start: %s" % (name, error))
            self.instance = None
            return False
        finally:
            capture.free_port = previous
        try:
            matrix._await_listening(self.instance)
            self.instance.wait_ready(START_TIMEOUT_S)
            # The endpoint answers before the first frame, and the view and pane commands are registered from that frame.
            deadline = time.time() + START_TIMEOUT_S
            while time.time() < deadline:
                answer = self.post("pane.list", {})
                if differential.outcome_of(answer) == "ok" or self.instance.process.poll() is not None:
                    break
                time.sleep(0.5 * SETTLE)
            else:
                raise capture.CaptureError("the build did not register its pane commands in %d s" % START_TIMEOUT_S)
        except capture.CaptureError as error:
            self.fail("session %s: %s" % (name, error))
            self.stop()
            return False
        return True

    def stop(self):
        if self.instance is not None:
            self.instance.close()
            self.instance = None

    def quit(self):
        """Asks the build to exit. Its exit code is a step like any other; only 0 is expected, but for the
        known exit defect of a PUBLISHED build (upgrade-matrix.py, KNOWN_EXIT_DEFECTS), which is said aloud."""
        if self.instance is None:
            return
        alive = self.instance.process.poll() is None
        self.post("app.quit", {"__confirm": True}, timeout=10)
        try:
            code = self.instance.process.wait(timeout=QUIT_TIMEOUT_S)
        except subprocess.TimeoutExpired:
            code = None
        expect = "exit 0"
        known = self.build.known_exit
        if known and alive and code is not None and matrix._same_exit_code(code, known["code"]):
            expect = "exit %s" % code
            self.notes.append("session %s of %s ended with exit code %s, a known defect of that published release (%s)"
                              % (self.session, self.build.tag, code, known["issue"]))
        self.steps.append({"id": "exit", "session": self.session, "command": None, "class": "call", "arguments": {},
                           "expect": expect,
                           "answer": {"exit_code": code} if code is not None else {differential.NO_ANSWER_KEY: "did not exit"}})
        self.stop()

    # ----------------------------------------------------------------- one call

    def post(self, command, arguments, timeout=CALL_TIMEOUT_S):
        """One call over the command endpoint. Returns the envelope, or {no_answer: why}. Never raises."""
        if self.instance is None or self.instance.process.poll() is not None:
            return {differential.NO_ANSWER_KEY: "the build is not running"}
        for _ in range(RATE_LIMIT_RETRIES):
            wait = self.last_post + PACE_S - time.time()
            if wait > 0:
                time.sleep(wait)
            self.last_post = time.time()
            try:
                envelope = capture.unwrap_result(self.instance.post(command, arguments, timeout))
            except urllib.error.HTTPError as error:
                return {differential.NO_ANSWER_KEY: "HTTP %d" % error.code}
            except (OSError, ValueError) as error:
                return {differential.NO_ANSWER_KEY: type(error).__name__}
            error = envelope.get("error") if isinstance(envelope, dict) else None
            if isinstance(error, dict) and error.get("code") == "rate-limited":
                details = error.get("details") if isinstance(error.get("details"), dict) else {}
                retry_ms = details.get("retry_after_ms")
                time.sleep(min(5.0, max(0.2, (retry_ms if isinstance(retry_ms, (int, float)) else 500) / 1000.0)))
                continue
            return envelope if isinstance(envelope, dict) else {differential.NO_ANSWER_KEY: "not an envelope"}
        return {differential.NO_ANSWER_KEY: "rate-limited %d times in a row" % RATE_LIMIT_RETRIES}

    def data(self, command, arguments=None):
        answer = self.post(command, dict(arguments or {}))
        return answer.get("data") if differential.outcome_of(answer) == "ok" else None

    def resolve(self, value):
        """An argument as it is sent: {"$from": command, "path": [...]} from this build's latest answer to that
        command in this session, {"$tracker": "url"} the stand-in's address."""
        if isinstance(value, dict) and "$tracker" in value:
            return self.tracker.url
        if isinstance(value, dict) and "$from" in value:
            found = self.latest.get(value["$from"])
            for part in value.get("path", []):
                found = found.get(part) if isinstance(found, dict) else None
            if found is None:
                raise KeyError("%s has not answered %s yet" % (value["$from"], "/".join(value.get("path", []))))
            return found
        if isinstance(value, dict):
            return {key: self.resolve(item) for key, item in value.items()}
        if isinstance(value, list):
            return [self.resolve(item) for item in value]
        return value

    def next_id(self, name):
        key = (self.session, name)
        self.counters[key] = self.counters.get(key, 0) + 1
        return "%s#%d" % (name, self.counters[key])

    def send(self, spec, into=None):
        """Sends one step of the script and records its answer."""
        command = spec["command"]
        entry = {"id": self.next_id(command), "session": self.session, "command": command, "class": spec["class"],
                 "arguments": dict(spec["arguments"], **({"__confirm": True} if spec["confirm"] else {})),
                 "expect": spec["expect"]}
        if spec.get("refusal"):
            entry["refusal"] = spec["refusal"]
        if spec.get("shape") and spec["class"] != "shape":
            entry["shape"] = True
        if spec.get("timings"):
            entry["timings"] = list(spec["timings"])
        if spec.get("timed_flags"):
            entry["timed_flags"] = list(spec["timed_flags"])
        listed = self.surface.get("commands", {}).get(command, {})
        if spec["class"] == "unconfirmed" and listed.get("destructive") is not True:
            # Sent without confirmation, a command that is NOT destructive here would simply run.
            entry["answer"] = {differential.NO_ANSWER_KEY: differential.NOT_SENT_NOT_DESTRUCTIVE}
        else:
            try:
                arguments = self.resolve(spec["arguments"])
            except KeyError as error:
                entry["answer"] = {differential.NO_ANSWER_KEY: "not sent: %s" % error.args[0]}
            else:
                if spec["confirm"]:
                    arguments["__confirm"] = True
                if spec["class"] == "dry-run":
                    arguments["__dry_run"] = True
                answer = self.post(command, arguments)
                if differential.outcome_of(answer) == "ok":
                    self.latest[command] = answer.get("data")
                entry["answer"] = kept(command, answer)
        (self.steps if into is None else into).append(entry)
        if spec["settle"]:
            self.settle()
        return entry

    def settle(self, quiet=1.5, limit=30.0):
        """Waits until the build has sent the tracker nothing for `quiet` seconds: a write is asynchronous, and
        the next step must not overtake it. Bounded. Returns whether the build went quiet within `limit` seconds
        (when it did not, that is noted here, and the caller decides what it means)."""
        quiet, limit = quiet * SETTLE, max(2.0, limit * SETTLE)
        since = time.time()
        deadline, seen = since + limit, self.tracker.request_count()
        while time.time() < deadline:
            time.sleep(min(0.25, quiet))
            now = self.tracker.request_count()
            if now != seen or self.tracker.holding():
                seen, since = now, time.time()
            elif time.time() - since >= quiet:
                return True
        self.notes.append("session %s of %s: the build was still sending requests after %d s" % (self.session, self.build.tag, limit))
        return False

    # ----------------------------------------------------------------- waits on state

    def wait_until(self, what, accept, seconds):
        deadline = time.time() + max(2.0, seconds * SETTLE)
        while time.time() < deadline:
            if accept():
                return True
            if self.instance is None or self.instance.process.poll() is not None:
                break
            time.sleep(SETTLE)
        self.fail("session %s: %s, not within %d s" % (self.session, what, seconds))
        return False

    def after_replay(self):
        """Waits, each step bounded, for the result of the replay: the creates delivered and the queue empty, then
        the build quiet, so that the sync at start is over before the session's own sync reads the new issues back
        (the script sends one first: lib/differential_script.py). A build that never goes quiet fails by name."""
        if not self.wait_until("the tracker receives the two queued creates and the queue is then empty",
                               lambda: len(self.tracker.creates_since(0)) >= self.creates_before_queue + 2
                               and not capture.items_of((self.data("offline.list_pending", {"limit": 200}) or {}).get("creates")),
                               240):
            return
        if not self.settle(quiet=REPLAY_QUIET_SECONDS, limit=REPLAY_LIMIT_SECONDS):
            self.fail("session %s of %s: sync did not go idle within %d s of the queue being empty"
                      % (self.session, self.build.tag, REPLAY_LIMIT_SECONDS))

    def wait_synced(self):
        wanted = set(self.tracker.issue_keys())
        return self.wait_until("the build lists the tracker's issues",
                               lambda: wanted <= set(str(item.get("id")) for item in capture.items_of(
                                   self.data("tickets.list_active", {"limit": 200})) if isinstance(item, dict)), 180)

    # ----------------------------------------------------------------- the surface

    def read_surface(self):
        commands, offset = {}, 0
        while True:
            page = self.data("commands.list", {"full": True, "limit": 500, "offset": offset})
            items = capture.items_of(page)
            for item in items:
                if isinstance(item, dict) and isinstance(item.get("name"), str):
                    commands[item["name"]] = without_prose({key: value for key, value in item.items() if key != "name"})
            if not items or not isinstance(page, dict) or page.get("hasMore") is not True or offset > 5000:
                break
            offset += len(items)
        if not commands:
            raise DriveError("%s lists no commands" % self.build.tag)
        scenarios = {}
        for item in capture.items_of(self.data("scenario.list")):
            name = item.get("name") if isinstance(item, dict) else item
            if isinstance(name, str):
                scenarios[name] = True
        # What the installer put beside the program, by name, before the first start: a bundled script or
        # font that is no longer shipped is a change in what the release does.
        installed = {name.replace("\\", "/"): True for name in self.installed}
        self.surface = {"commands": commands, "tools": self.read_tools(), "scenarios": scenarios,
                        "lua_main": self.lua_walk("debug.lua_eval"), "lua_core": self.lua_walk("run_lua"),
                        "installed": installed}

    def read_tools(self):
        request = urllib.request.Request("http://127.0.0.1:%d/mcp/tools/list" % self.instance.port,
                                         headers={"X-Smatchet-Token": self.instance.token})
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        try:
            with opener.open(request, timeout=30) as response:
                body = json.loads(response.read(MAX_FILE_BYTES).decode("utf-8", errors="replace"))
        except (OSError, ValueError) as error:
            raise DriveError("%s: the tool list cannot be read: %s" % (self.build.tag, type(error).__name__))
        tools = body.get("tools") if isinstance(body, dict) else body
        if isinstance(body, dict) and isinstance(body.get("result"), dict):
            tools = body["result"].get("tools")
        if not isinstance(tools, list) or not tools:
            raise DriveError("%s lists no tools" % self.build.tag)
        return {str(tool.get("name")): without_prose(tool.get("inputSchema")) for tool in tools if isinstance(tool, dict)}

    def lua_walk(self, through):
        """name -> Lua type for every global of a Lua state and every member of its tables, or one entry that
        says why the state cannot be walked (a build that does not allow Lua over the endpoint)."""
        text, total = "", None
        for index in range(script.LUA_WALK_MAX_SLICES):
            code = script.lua_walk_code(index * script.LUA_WALK_SLICE + 1, (index + 1) * script.LUA_WALK_SLICE)
            if through == "run_lua":
                answer = self.post("run_lua", {"mode": "snippet", "code": code})
                piece = answer.get("data") if differential.outcome_of(answer) == "ok" else None
            else:
                answer = self.post("debug.lua_eval", {"code": code, "__confirm": True})
                data = answer.get("data") if differential.outcome_of(answer) == "ok" else None
                piece = data.get("result") if isinstance(data, dict) else None
            if not isinstance(piece, str):
                return {"<cannot be walked>": differential.outcome_of(answer)}
            # The build states the listing's length with every slice: a short slice alone does not end the walk.
            stated, colon, part = piece.partition(":")
            if not colon or not stated.isdigit() or (total is not None and int(stated) != total):
                raise DriveError("%s: the Lua walk through %s answered %r" % (self.build.tag, through, piece[:60]))
            total = int(stated)
            text += part
            if len(text) >= total or not part:
                break
        else:
            raise DriveError("%s: the Lua globals did not end after %d slices" % (self.build.tag, script.LUA_WALK_MAX_SLICES))
        if len(text) != total or not text.isascii():
            raise DriveError("%s: the Lua walk through %s gave %d of %d characters"
                             % (self.build.tag, through, len(text), total))
        try:
            names = script.lua_walk_names(text)
        except ValueError as error:
            raise DriveError("%s: the Lua walk through %s: %s" % (self.build.tag, through, error))
        return names or {"<cannot be walked>": "empty"}

    # ----------------------------------------------------------------- JSON-RPC and the command line

    def rpc(self, spec, into):
        entry = {"id": self.next_id("rpc " + spec["id"]), "session": self.session, "command": None, "class": spec["class"],
                 "arguments": {"method": spec["method"], "params": spec["params"]}, "expect": spec["expect"]}
        body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": spec["method"], "params": spec["params"]}).encode("utf-8")
        request = urllib.request.Request("http://127.0.0.1:%d/mcp/messages" % self.instance.port, data=body,
                                         headers={"Content-Type": "application/json", "X-Smatchet-Token": self.instance.token})
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        for _ in range(RATE_LIMIT_RETRIES):
            wait = self.last_post + PACE_S - time.time()
            if wait > 0:
                time.sleep(wait)
            self.last_post = time.time()
            try:
                with opener.open(request, timeout=CALL_TIMEOUT_S) as response:
                    answer = json.loads(response.read(MAX_FILE_BYTES).decode("utf-8", errors="replace"))
            except urllib.error.HTTPError as error:
                answer = {differential.NO_ANSWER_KEY: "HTTP %d" % error.code}
            except (OSError, ValueError) as error:
                answer = {differential.NO_ANSWER_KEY: type(error).__name__}
            error = answer.get("error") if isinstance(answer, dict) else None
            # The endpoint's rate limit is the driver's pace, not the build's behaviour: wait and send again.
            if not (isinstance(error, dict) and "rate" in str(error.get("message", "")).lower()):
                break
            time.sleep(1.0)
        else:
            answer = {differential.NO_ANSWER_KEY: "rate-limited %d times in a row" % RATE_LIMIT_RETRIES}
        if isinstance(answer, dict) and isinstance(answer.get("result"), dict):
            # A tool's result carries the command envelope as text: compared as JSON, member by member.
            content = answer["result"].get("content")
            if isinstance(content, list) and content and isinstance(content[0], dict) and isinstance(content[0].get("text"), str):
                try:
                    content[0]["text"] = json.loads(content[0]["text"])
                except ValueError:
                    pass
        called = spec["params"].get("name") if spec["method"] == "tools/call" else "commands."  # the rest lists commands
        entry["answer"] = kept(called, answer) if isinstance(answer, dict) else {
            differential.NO_ANSWER_KEY: "not a JSON-RPC answer"}
        into.append(entry)

    def run_process(self, arguments, timeout, env=None, raw=False):
        """Runs the installed exe to its end. Returns {exit_code, stdout, stderr} or {no_answer}. The output
        goes to files, not pipes: the client starts an instance that inherits its handles, and a pipe that
        instance still holds would keep a reader waiting after the client was stopped."""
        self.runs += 1
        out_path = os.path.join(self.work, "process-%d.out.txt" % self.runs)
        err_path = os.path.join(self.work, "process-%d.err.txt" % self.runs)
        try:
            with open(out_path, "wb") as out, open(err_path, "wb") as err:
                process = subprocess.Popen([self.machine.exe] + arguments, cwd=self.machine.install_dir,
                                           env=env or self.environment(), stdin=subprocess.DEVNULL, stdout=out, stderr=err)
                try:
                    code = process.wait(timeout=timeout)
                except subprocess.TimeoutExpired:
                    end_process_tree(process)
                    return {differential.NO_ANSWER_KEY: "did not end within %d s" % timeout}
        except OSError as error:
            return {differential.NO_ANSWER_KEY: type(error).__name__}

        def text(path):
            decoded = differential.read_bounded(path, MAX_OUTPUT_BYTES).decode("utf-8", errors="replace").replace("\r\n", "\n")
            if raw:
                return decoded
            try:
                return json.loads(decoded)
            except ValueError:
                return decoded

        try:
            return {"exit_code": code, "stdout": text(out_path), "stderr": text(err_path)}
        except (OSError, differential.RecordError) as error:
            return {differential.NO_ANSWER_KEY: "its output cannot be read: %s" % error}

    runs = 0

    def command_line(self):
        self.session = "cli"
        for spec in script.CLI:
            arguments = list(spec["arguments"])
            if "--spawn" in arguments:
                arguments.append("--mcp-port=%d" % self.ports["cli"])
            # --pretty is about the text itself: kept as printed, not parsed.
            answer = self.run_process(arguments, CLI_TIMEOUT_S, raw="--pretty" in arguments)
            entry = {"id": "cli " + spec["id"], "session": "cli", "command": None, "class": "call",
                     "arguments": {"argv": spec["arguments"]}, "expect": spec["expect"],
                     "answer": kept(spec["arguments"][1], answer)}
            if spec.get("layout"):
                entry["layout"] = "cli " + spec["layout"]
            self.steps.append(entry)

    def screenshots(self, scenarios):
        self.session = "screenshots"
        profile = os.path.join(os.path.dirname(self.work), "screenshot-profile")
        for scenario in scenarios:
            if scenario not in self.surface["scenarios"]:
                continue  # the surface stream says so; there is nothing to draw
            names = []

            def draw(number, scenario=scenario):
                remove_tree(profile)
                os.makedirs(profile)
                capture.write_json(os.path.join(profile, CONFIG_NAME), SEED_CONFIG)
                name = "%s-%d.png" % (scenario, number)
                target = os.path.join(self.work, "images", name)
                answer = self.run_process(["cmd", "scenario.run", "--name=%s" % scenario, "--frames=20", "--warmupFrames=16",
                                           "--screenshotPath=%s" % target, "--mcp-port=%d" % self.ports["cli"], "--spawn",
                                           "--yes"], SCREENSHOT_TIMEOUT_S, self.screenshot_environment(profile))
                if answer.get("exit_code") != 0 or not os.path.isfile(target) or os.path.getsize(target) == 0:
                    self.fail("screenshot %s, capture %d: %s" % (scenario, number, differential.short(answer, 300)))
                    return None
                return name

            for number in range(1, script.SCREENSHOT_CAPTURES + 1):
                name = draw(number)
                if name:
                    names.append(name)
            if len(names) == script.SCREENSHOT_CAPTURES:
                self.images[scenario] = self.settled(scenario, names, draw)
        remove_tree(profile)  # a build's own files are never kept, only what the record holds

    def settled(self, scenario, names, draw):
        """The two captures to compare. A published OLD build that draws a scenario two ways from one run to
        the next (a known flake of that release, not of the candidate) is drawn up to twice more, and the
        first two captures that agree are kept; the note says so. The candidate is never drawn again: a
        picture that flickers in the candidate alone is a change in behaviour."""
        if self.build.role != "old":
            return names
        try:
            paths = lambda pair: [os.path.join(self.work, "images", name) for name in pair]  # noqa: E731
            if differential.captures_agree(*paths(names)):
                return names
            drawn = list(names)
            for number in range(len(names) + 1, len(names) + 1 + script.SCREENSHOT_EXTRA_CAPTURES):
                name = draw(number)
                if not name:
                    break
                for earlier in drawn:
                    if differential.captures_agree(*paths([earlier, name])):
                        self.notes.append("screenshot %s: %s drew it differently from one run to the next; captures %s "
                                          "and %s agree and are the ones compared (%d drawn)"
                                          % (scenario, self.build.tag, earlier, name, len(drawn) + 1))
                        return [earlier, name]
                drawn.append(name)
        except differential.RecordError as error:
            self.fail("screenshot %s: %s" % (scenario, error))
        return names

    # ----------------------------------------------------------------- what is on disk after a session

    def snapshot(self):
        try:
            self.database[self.session] = read_cache(self.machine, os.path.join(self.work, "db-read-%s" % self.session))
            self.files[self.session] = read_files(self.machine, self.installed)
        except (differential.RecordError, capture.CaptureError, OSError, sqlite3.Error) as error:
            self.fail("session %s: what the build left on disk cannot be read: %s" % (self.session, error))

    def keep_requests(self, mark):
        time.sleep(0.5 * SETTLE)  # the stand-in records a request on its own thread
        received = self.tracker.requests_since(mark)
        # The stand-in answers 401 to a request without this run's credential, and to nothing else. Such a request is
        # no difference between the builds: it fails the run, and stays out of the record.
        refused = [request for request in received if request["status"] == 401]
        if refused:
            self.fail("session %s: the tracker stand-in received %d request(s) without this run's credential, the first: "
                      "%s %s. Another program on this machine sent them, the build lost its token, or it fetched a "
                      "priority icon, which it does without one; the record is not complete"
                      % (self.session, len(refused), refused[0]["method"], refused[0]["path"]))
        unanswered = [request for request in received if request.get("stand_in_fault")]
        if unanswered:
            self.fail("session %s: the tracker stand-in could not answer %d request(s), the first: %s %s (%s). That is a "
                      "fault of the stand-in" % (self.session, len(unanswered), unanswered[0]["method"],
                                                 unanswered[0]["path"], unanswered[0]["stand_in_fault"]))
        self.requests[self.session] = [
            {"method": request["method"], "path": request["path"], "query": split_query(request["query"]),
             "headers": request.get("headers"), "body": request["body"], "status": request["status"]}
            for request in received if request["status"] != 401]

    # ----------------------------------------------------------------- the script

    def steps_for(self, plan, session, part):
        return [spec for spec in plan[session][part]]

    def drive(self, plan, candidate_only):
        """Runs every session of `plan` (session -> {"head", "sweep", "tail"} lists of steps). The sets of
        OWN_PROFILES come first, each on an install of its own, and the others start from a clean one: no set can
        change what another finds. In the record they stand last, so a difference several sets show is listed at
        the Jira session."""
        for own_profile in OWN_PROFILES:
            self.drive_own_profile(*own_profile, plan=plan)
            self.install()
        own_profile_steps, self.steps = self.steps, []
        self.tracker = differential_jira.DifferentialJira(os.path.join(self.work, "tracker-requests.jsonl"),
                                                          self.ports["tracker"], FIXTURE_TOKEN)
        try:
            for name in script.SESSIONS:
                if self.recorded_session(name, plan) and name == "replay":
                    # The command-line client starts instances of its own on this profile: what they send
                    # and leave behind is recorded like a session's.
                    mark = self.tracker.mark()
                    self.command_line()
                    self.keep_requests(mark)
                    self.snapshot()
            if candidate_only:
                # After the record is complete: nothing these steps change can reach a compared stream.
                extra = []
                mark_new = self.tracker.mark()
                if self.start("new-commands"):
                    try:
                        for spec in candidate_only:
                            for lead in spec.get("lead") or []:
                                self.send(lead, into=extra)
                            self.send(spec, into=extra)
                    finally:
                        self.quit()
                        # No old build to compare with; what these steps sent the tracker is in the report.
                        self.session = "new-commands"
                        self.keep_requests(mark_new)
                        self.candidate_only_requests = self.requests.pop("new-commands")
                exit_step = self.steps.pop() if self.steps and self.steps[-1]["session"] == "new-commands" else None
                self.candidate_only = extra + ([exit_step] if exit_step else [])
        finally:
            self.stop()
            self.tracker.close()
        self.steps.extend(own_profile_steps)

    def drive_own_profile(self, stand_in, log_name, address_key, seed, sessions, plan):
        """One tracker's sessions, on a profile that starts with its settings."""
        self.tracker = stand_in(os.path.join(self.work, log_name), self.ports["tracker"], FIXTURE_TOKEN)
        capture.write_json(os.path.join(self.machine.user_data, CONFIG_NAME),
                           dict(SEED_CONFIG, **dict(seed, **{address_key: self.tracker.address})))
        try:
            for name in sessions:
                self.recorded_session(name, plan)
        finally:
            self.stop()
            self.tracker.close()

    def recorded_session(self, name, plan):
        """One session, and what it sent and left on disk. Returns False when the build did not start."""
        mark = self.tracker.mark()
        if name.endswith("replay"):
            self.tracker.up()
            if self.hold_searches:
                self.tracker.hold_next_search(HOLD_SEARCH)
        if not self.start(name):
            return False
        try:
            self.one_session(name, plan)
        finally:
            self.quit()
            self.keep_requests(mark)
            self.snapshot()
            self.tracker.up()
        return True

    def one_session(self, name, plan):
        if name == "setup":
            version = str((self.data("app.version") or {}).get("version", ""))
            self.reported_version = version.lstrip("v")
            if self.build.version and self.reported_version != self.build.version:
                self.fail("%s reports version %r, and was handed in as %s" % (self.build.tag, version, self.build.version))
            git = (self.data("app.version") or {}).get("git")
            git = git if isinstance(git, dict) else {}
            # What the caller knows the candidate was built from. No entry can approve another answer.
            for wanted, member, what in ((self.build.commit, "sha", "commit"), (self.build.ref, "branch", "ref")):
                if wanted and git.get(member) != wanted:
                    self.fail("%s reports that it was built from the %s %r, and this run was told %s"
                              % (self.build.tag, what, git.get(member), wanted))
            self.read_surface()
        elif not name.endswith("replay"):
            self.wait_synced()
        if name.endswith("queue") or (name in script.OWN_PROFILE_SESSIONS and not name.endswith("replay")):
            # The list comes from the cache, before the sync at start is through. A sync cut off by the outage below
            # also puts the queue off for longer than the session waits.
            self.settle()
        if name.endswith("queue"):
            self.tracker.down()
        if name.endswith("replay"):
            self.after_replay()
        queued = False
        for part in ("head", "sweep", "tail"):
            for spec in plan[name][part]:
                self.send(spec)
                if name.endswith("queue") and spec["command"] == "ticket.create" and not queued:
                    # A pass over the queue starts at once and the next one seconds later. Whether the second create
                    # is there in time for the first pass would be chance, so it is sent after that pass.
                    queued = True
                    self.wait_until("the first queued create is tried once", self.first_create_tried, 60)
                if name == "interface" and part != "tail":
                    for observed in script.OBSERVE:
                        self.steps.append({"id": self.next_id("then " + observed), "session": name, "command": observed,
                                           "class": "call", "arguments": {}, "expect": "ok",
                                           "answer": kept(observed, self.post(observed, {}))})
            if name == "reads" and part == "sweep":
                for spec in script.RPC:
                    self.rpc(spec, self.steps)
                for command in script.RPC_READS:
                    if command in self.surface["commands"]:
                        self.rpc({"id": "call " + command, "method": "tools/call", "class": "call", "expect": "ok",
                                  "params": {"name": command, "arguments": {}}}, self.steps)
        if name.endswith("writes"):
            self.creates_before_queue = len(self.tracker.creates_since(0))
        if name == "interface":
            time.sleep(2 * SETTLE)  # the window screenshot is written on a later frame; the files stream names it

    def first_create_tried(self):
        rows = capture.items_of((self.data("offline.list_pending", {"limit": 200}) or {}).get("creates"))
        return any(isinstance(row, dict) and isinstance(row.get("attempts"), int) and row["attempts"] > 0 for row in rows)

    creates_before_queue = 0
    candidate_only = ()
    candidate_only_requests = ()

    def record(self, window):
        return {"schema": differential.RECORD_SCHEMA,
                "meta": {"tag": self.build.tag, "version": self.reported_version or self.build.version, "role": self.build.role,
                         "installer_sha256": self.build.sha256, "window": window, "tracker": "Jira, GitHub, Plane, Linear",
                         "ports": dict(self.ports),
                         # What `key-hash` holds a stored hash against. The token is random and used for this run alone.
                         "api_key_sha256": hashlib.sha256(FIXTURE_TOKEN.encode("utf-8")).hexdigest(),
                         "failures": self.failures, "notes": self.notes},
                "surface": self.surface, "steps": self.steps, "candidate_only_steps": list(self.candidate_only),
                "candidate_only_requests": list(self.candidate_only_requests),
                "requests": self.requests, "database": self.database, "files": self.files, "images": self.images}


def end_process_tree(process):
    """Ends a process and what it started (the command-line client's instance), then waits, bounded."""
    if os.name == "nt":
        try:
            subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"], stdin=subprocess.DEVNULL,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=30, check=False)
        except (OSError, subprocess.TimeoutExpired):
            pass
    try:
        process.kill()
    except OSError:
        pass
    try:
        process.wait(timeout=30)
    except subprocess.TimeoutExpired:
        pass


def remove_tree(path, seconds=30.0):
    """Removes a directory a build has just let go of. On Windows a file stays locked for a moment after
    its process ends, so this retries, bounded; what still cannot be removed is a failure of the run."""
    deadline = time.time() + seconds
    while os.path.lexists(path):
        try:
            shutil.rmtree(path)
        except OSError as error:
            if time.time() >= deadline:
                raise DriveError("cannot remove %s: %s" % (path, error))
            time.sleep(0.5)


def split_query(text):
    import urllib.parse
    return {key: values for key, values in sorted(urllib.parse.parse_qs(text or "", keep_blank_values=True).items())}


# --------------------------------------------------------------------------- reading the disk


def read_cache(machine, scratch):
    """The cache database as a build left it: where it is, its format number, its schema and every row."""
    found = matrix.cache_databases(machine)
    if not found:
        return {"location": "<none>"}
    if len(found) > 1:
        raise differential.RecordError("two cache databases after one build ran: %s" % ", ".join(found))
    path = found[0]
    files = {DB_NAME: ("differential", path)}
    if os.path.isfile(path + "-wal"):
        files[DB_NAME + "-wal"] = ("differential", path + "-wal")
    if os.path.lexists(scratch):
        shutil.rmtree(scratch)
    connection = sqlite3.connect(capture.copy_database_for_reading(files, scratch))
    try:
        result = {"location": "user-data" if os.path.dirname(path) == machine.user_data else "install-dir",
                  "user_version": connection.execute("PRAGMA user_version").fetchone()[0], "schema": {}, "tables": {}}
        tables = []
        for kind, name, sql in connection.execute("SELECT type, name, sql FROM sqlite_master ORDER BY type, name"):
            if kind == "table":
                tables.append(name)
            if not name.startswith("sqlite_"):
                result["schema"]["%s %s" % (kind, name)] = " ".join((sql or "<automatic>").split())
        for table in tables:
            quoted = '"%s"' % table.replace('"', '""')
            columns = connection.execute("PRAGMA table_info(%s)" % quoted).fetchall()
            key = [column[1] for column in sorted((column for column in columns if column[5] > 0), key=lambda c: c[5])]
            names = [column[1] for column in columns]
            order = ", ".join('"%s"' % name.replace('"', '""') for name in (key or names))
            rows = connection.execute("SELECT * FROM %s ORDER BY %s LIMIT %d" % (quoted, order, MAX_TABLE_ROWS + 1)).fetchall()
            if len(rows) > MAX_TABLE_ROWS:
                raise differential.RecordError("table %s holds more than %d rows" % (table, MAX_TABLE_ROWS))
            result["tables"][table] = {"key": key or (["name"] if table == "sqlite_sequence" else []),
                                       "rows": [dict(zip(names, (_cell(value) for value in row))) for row in rows]}
        return result
    finally:
        connection.close()
        shutil.rmtree(scratch, ignore_errors=True)


def _cell(value):
    if isinstance(value, (bytes, bytearray, memoryview)):
        import hashlib
        raw = bytes(value)
        return {"blob_sha256": hashlib.sha256(raw).hexdigest(), "bytes": len(raw)}
    return value


def _names(root, skip=None):
    names = {}
    if not os.path.isdir(root):
        return names

    def unreadable(error):
        raise differential.RecordError("cannot list %s: %s" % (getattr(error, "filename", None) or root, error))

    for directory, _, files in os.walk(root, onerror=unreadable):
        for name in files:
            relative = os.path.relpath(os.path.join(directory, name), root).replace("\\", "/")
            if not VOLATILE_NAME.search(name) and (skip is None or relative not in skip):
                names[relative] = True
    return names


def read_ini(text):
    """imgui.ini as section -> key -> value."""
    sections, current, repeats = {}, None, {}
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("[") and line.endswith("]"):
            current = sections.setdefault(line, {})
        elif line and current is not None:
            key, _, value = line.partition("=")
            # [Docking][Data] holds one `DockNode ID=...` line per node: a repeated key is kept, numbered.
            count = repeats[(id(current), key)] = repeats.get((id(current), key), 0) + 1
            current[key if count == 1 else "%s #%d" % (key, count)] = value
    return sections


def read_files(machine, installed):
    """What the build left in its user-data directory, and the names of what it wrote beside the program.
    Secrets are replaced before anything is kept; logs, lock files and the cache (its own stream) are named only."""
    result = {"names": _names(machine.user_data), "beside-program": _names(machine.install_dir, installed), "json": {},
              "ini": {}, "other": {}}
    for name in sorted(result["names"]):
        path = os.path.join(machine.user_data, name)
        lower = name.lower()
        if NAMED_ONLY.search(lower) or name == DB_NAME or name.split("/")[0] in NAMED_ONLY_DIRECTORIES:
            continue  # named above; the cache is the database stream
        data = differential.read_bounded(path, MAX_FILE_BYTES)
        try:
            if lower.endswith(".json"):
                result["json"][name] = differential.secret_settings(json.loads(data.decode("utf-8")))
            elif lower.endswith(".jsonl"):
                result["json"][name] = [differential.secret_settings(json.loads(line))
                                        for line in data.decode("utf-8").splitlines() if line.strip()]
            elif lower.endswith(".ini"):
                result["ini"][name] = read_ini(data.decode("utf-8", errors="replace"))
            else:
                import hashlib
                result["other"][name] = {"sha256": hashlib.sha256(data).hexdigest(), "bytes": len(data)}
        except (ValueError, UnicodeDecodeError):
            import hashlib
            result["other"][name] = {"unreadable_as": lower.rsplit(".", 1)[-1], "bytes": len(data),
                                     "sha256": hashlib.sha256(data).hexdigest()}
    return result


# --------------------------------------------------------------------------- the plan


def build_plan(candidate_commands):
    """The steps for the commands the candidate lists, by session. A command the script does not classify is
    returned in the second value; the caller fails the run."""
    known = script.classified_commands()
    unclassified = sorted(name for name in candidate_commands if name not in known)
    plan = {name: {"head": [], "sweep": [], "tail": []} for name in script.SESSIONS + script.OWN_PROFILE_SESSIONS}
    for name in plan:
        plan[name]["head" if name == "interface" else "tail"] = [
            spec for spec in script.SEQUENCES.get(name, []) if spec["command"] in candidate_commands]
    plan["interface"]["tail"] = [spec for spec in script.SEQUENCES["interface-end"] if spec["command"] in candidate_commands]
    for name in sorted(script.SWEEP):
        if name in candidate_commands:
            plan[script.SWEEP[name]["session"]]["sweep"].extend(script.SWEEP[name]["steps"])
    return plan, unclassified


def split_plan(plan, old_commands):
    """(the steps both builds are sent, the steps only the candidate is sent because the old build lacks the command)."""
    common = {name: {part: [spec for spec in steps if spec["command"] in old_commands] for part, steps in parts.items()}
              for name, parts in plan.items()}
    only = [spec for name in script.SESSIONS for part in ("head", "sweep", "tail") for spec in plan[name][part]
            if spec["command"] not in old_commands]
    return common, only


def coverage_of(candidate, plan, only):
    """The numbers a report states: what exists in the candidate and what was driven."""
    commands = candidate["surface"]["commands"]
    sent = set(spec["command"] for parts in plan.values() for steps in parts.values() for spec in steps)
    sent |= set(name for name in script.DRIVER_COMMANDS if name in commands)
    excluded = {name: script.EXCLUDED[name] for name in sorted(commands) if name in script.EXCLUDED}
    lua = candidate["surface"].get("lua_main", {})
    smatchet_lua = sorted(name for name in lua if name.split(".")[0] not in script.LUA_STANDARD and "<" not in name)
    called = [name for name in smatchet_lua if name in script.LUA_BINDINGS]
    not_called = {}
    for name in smatchet_lua:
        if name in script.LUA_BINDINGS:
            continue
        reason = script.LUA_EXCLUDED.get(name) or script.LUA_EXCLUDED.get(name.split(".")[0])
        not_called[name] = reason or ("a table; its members are listed" if lua[name] == "table" else "NOT CLASSIFIED")
    scenarios = candidate["surface"]["scenarios"]
    return {
        "tracker": "%s; the interface, the command line and the pictures with Jira only" % TRACKERS,
        "commands": {"listed": len(commands), "sent": len(sent & set(commands)), "excluded": excluded,
                     "sent_to_the_candidate_only": sorted(set(spec["command"] for spec in only))},
        "tools": {"listed": len(candidate["surface"]["tools"]),
                  "called_over_the_endpoint": len(sent & set(candidate["surface"]["tools"])),
                  "called_over_json_rpc": len([name for name in script.RPC_READS if name in commands])},
        "lua": {"listed": len(smatchet_lua), "called": len(called), "not_called": not_called},
        "scenarios": {"listed": len(scenarios), "drawn": len(candidate["images"]),
                      "not_run": "every scenario that writes no image: its result is timings"},
        "steps": {"compared": len(candidate["steps"]), "candidate_only": len(candidate.get("candidate_only_steps") or [])},
    }


# --------------------------------------------------------------------------- verdict and report


MAX_SUMMARY_BYTES = 64 * 1024


def summarise(old_tag, new_tag, differences, unapproved, sometimes, unsteady):
    """A few lines for the job's summary page, where a reviewer of a release sees them without opening a log:
    the counts, and every entry that is allowed to match nothing, with whether it matched in this run."""
    path = os.environ.get("GITHUB_STEP_SUMMARY", "")
    if not path:
        return
    lines = ["### Differential run: %s -> %s" % (old_tag, new_tag), "",
             "%d difference(s), %d not approved, %d entr%s that may match nothing." % (
                 differences, unapproved, len(sometimes), "y" if len(sometimes) == 1 else "ies"), ""]
    for entry, count in sometimes:
        lines.append("- `%s` (%s, %s): **%s**. %s" % (" / ".join(entry["where"]), entry["kind"], entry["ref"],
                                                     "matched" if count else "matched nothing",
                                                     entry[differential.SOMETIMES_KEY]))
    if unsteady:
        lines += ["", "**The candidate, driven twice, differs from itself in %d place(s).** Each is chance and would read as "
                  "a change of the candidate in a later run:" % len(unsteady), ""]
        lines.extend("- `%s`" % text.replace("`", "'")[:400] for text in unsteady[:20])
    text = ("\n".join(lines) + "\n").encode("utf-8")[:MAX_SUMMARY_BYTES]
    try:
        with open(path, "ab") as handle:
            handle.write(text)
    except OSError as error:
        say("  note: the job summary could not be written (%s)" % error)


def drive_again(driver, plan):
    """The candidate's second record: the same steps, the first search of each replay session held back, and no pictures
    (each is drawn twice in the first run)."""
    driver.hold_searches = True
    begun = time.time()
    driver.install()
    driver.drive(plan, None)
    record = driver.record([begun, time.time()])
    record["meta"]["failures"] = list(driver.failures) + differential.floor_problems(record, None, 0)
    capture.write_json(os.path.join(driver.work, differential.RECORD_FILE), record)
    return differential.load_record(driver.work)


def self_differences(first, again):
    """What one build did differently when it was driven a second time, as text. Every such place is chance, and a
    later run would report it as a change of the candidate."""
    # The pictures are left out: a scenario is drawn twice within one run. That both records report one commit is what
    # `compare` calls a failure, and what is wanted here.
    differences, _ = differential.compare(dict(first, images={}), dict(again, images={}))
    return [differential.describe(item) for item in differences]


def verdict(old, new, approved_path, candidate_is_published, report_dir, draft, coverage=None, again=None, again_error=""):
    """Compares two loaded records, applies the approved-changes file, writes the report. Returns the exit code.
    `again`: the candidate's second record, when it was driven twice; `again_error`: why there is none, when it was tried."""
    harness, second_drive, changes, unsteady = [], [], [], None
    if again_error:
        second_drive.append("%s, driven again: %s" % (new["meta"]["tag"], again_error))
    for record in (old, new):
        harness.extend("%s: %s" % (record["meta"]["tag"], text) for text in record["meta"].get("failures") or [])
    harness.extend(differential.script_problems(new))
    extra = dict(new, steps=new.get("candidate_only_steps") or [])
    harness.extend(differential.script_problems(extra))
    old_failures, old_notes = differential.old_build_problems(old)
    harness.extend(old_failures)
    new_writes = [request for request in new.get("candidate_only_requests") or []
                  if isinstance(request, dict) and not differential.is_read(request)]
    if again is not None:
        unsteady = []
        second_drive.extend("%s, driven again: %s" % (again["meta"]["tag"], text) for text in
                            (again["meta"].get("failures") or []) + differential.script_problems(again))
        try:
            unsteady = self_differences(new, again)
        except differential.RecordError as error:
            second_drive.append("the candidate's second record: %s" % error)
    differences, notes = [], {}
    try:
        differences, notes = differential.compare(old, new, os.path.join(report_dir, "image-differences") if report_dir else None)
    except differential.RecordError as error:
        harness.append(str(error))
    harness.extend(notes.get("failures") or [])
    compared = not harness  # a failed second drive leaves the comparison of the two builds whole
    harness.extend(second_drive)
    unapproved, counts, entries, cases = differences, [], [], {}
    try:
        baseline, entries = differential.load_approved(approved_path)
        unapproved, problems, counts = differential.apply_approved(differences, baseline, entries, old["meta"]["tag"],
                                                                 candidate_is_published, notes.get("candidate_answers"),
                                                                 cases)
        changes.extend(problems)
    except differential.RecordError as error:
        changes.append(str(error))
    ok = not harness and not changes and not unapproved and not unsteady
    report = {
        "ok": ok, "old": old["meta"], "new": new["meta"], "coverage": coverage,
        "candidate_differs_from_itself": unsteady,
        "harness_failures": harness, "approved_changes_problems": changes,
        "differences": len(differences), "unapproved": [dict(item, text=differential.describe(item, entries)) for item in unapproved],
        "entries": [dict(entry, matched=count) for entry, count in zip(entries, counts)],
        "proposed_entries": [differential.proposed_entry(item) for item in unapproved],
        "limits": {"read_requests_counted_differently": notes.get("read_requests_counted_differently", 0),
                   "shape_only_steps": notes.get("shape_only_steps", []), "listing_steps": notes.get("listing_steps", []),
                   "timing_steps": notes.get("timing_steps", []), "layout_steps": notes.get("layout_steps", []),
                   "branches": notes.get("branches", []), "log_files": notes.get("log_files", []),
                   "toolchains": notes.get("toolchains", []),
                   "not_compared_new_command": notes.get("not_compared_new_command", []),
                   "images": notes.get("images", {}),
                   "old_build_steps_unlike_the_script": old_notes,
                   "writes_of_candidate_only_steps": new_writes},
    }
    drawn_as = [{"where": list(entry["where"]), "ref": entry["ref"], "drawn": drawn}
                for entry, drawn in ((entry, differential.matched_draw(entry, differences)) for entry in entries) if drawn]
    listed = (new.get("surface") or {}).get("commands") or {}
    refusal_only = [{"command": command, "driven": command in listed, "uncovered": uncovered}
                    for command, uncovered in script.refusal_only()]
    report["drawn_as"], report["refusal_only"] = drawn_as, refusal_only
    if report_dir:
        os.makedirs(report_dir, exist_ok=True)
        capture.write_json(os.path.join(report_dir, "differential-report.json"), report)
        capture.write_json(os.path.join(report_dir, "proposed-entries.json"), report["proposed_entries"])
    say("")
    say("differential-run: %s -> %s (%s): %d difference(s), %d approved by %d entr%s, %d not approved"
        % (old["meta"]["tag"], new["meta"]["tag"], TRACKERS, len(differences), len(differences) - len(unapproved), len(entries),
           "y" if len(entries) == 1 else "ies", len(unapproved)))
    for entry, count in zip(entries, counts):
        say("  entry %s (%s, %s): %d difference(s) -- %s" % (" / ".join(entry["where"]), entry["kind"], entry["ref"], count, entry["why"]))
    sometimes = [(entry, count) for entry, count in zip(entries, counts) if differential.SOMETIMES_KEY in entry]
    for index, (entry, count) in enumerate(zip(entries, counts)):
        if differential.SOMETIMES_KEY in entry:
            outcome = "matched" if count else "matched nothing" + (" (%s)" % cases[index] if index in cases else "")
            say("  SOMETIMES  %s (%s, %s): %s -- %s" % (" / ".join(entry["where"]), entry["kind"], entry["ref"], outcome,
                                                        entry[differential.SOMETIMES_KEY]))
    for item in drawn_as:
        say("  DRAWN AS  %s (%s): %s" % (" / ".join(item["where"]), item["ref"], item["drawn"]))
    for item in refusal_only:
        say("  REFUSAL ONLY  %s: %s; %s" % (item["command"], "driven to the refusal only" if item["driven"] else
                                            "not in the candidate; where it exists it is driven to the refusal only",
                                            item["uncovered"]))
    summarise(old["meta"]["tag"], new["meta"]["tag"], len(differences), len(unapproved), sometimes, unsteady)
    if unsteady is not None:
        say("  driven twice: the candidate differs from itself in %d place(s)" % len(unsteady))
    for text in unsteady or []:
        say("  DIFFERS FROM ITSELF  %s" % text)
    if unsteady and draft:
        say("::warning title=Differential run::The candidate, driven twice, differs from itself in %d place(s)" % len(unsteady))
    for item in unapproved:
        say("  NOT APPROVED  %s" % differential.describe(item, entries))
    for text in changes:
        say("  APPROVED-CHANGES FILE  %s" % text)
    for text in harness:
        say("  COULD NOT BE DRIVEN  %s" % text)
    if coverage:
        say("  coverage: %s" % json.dumps(coverage, sort_keys=True))
    sizes = sorted(set("%sx%s" % tuple(facts["new_size"]) for facts in (notes.get("images") or {}).values()
                       if isinstance(facts, dict) and isinstance(facts.get("new_size"), list) and len(facts["new_size"]) == 2))
    if sizes:
        say("  images: drawn at %s; the scenarios ask for a 1920x1009 window, and a smaller desktop clips both builds alike"
            % ", ".join(sizes))
    branches = notes.get("branches") or []
    if len(branches) == 2 and branches != [None, None]:
        say("  built from: the old build reports the branch %s, the candidate %s (printed, not compared)"
            % tuple(json.dumps(branch) for branch in branches))
    tools = notes.get("toolchains") or []
    if len(tools) == 2 and (tools[0] or tools[1]):
        say("  built with: the old build %s, the candidate %s (major.minor compared, the rest printed)"
            % tuple(json.dumps(tool, sort_keys=True) for tool in tools))
    logs = notes.get("log_files") or []
    if len(logs) == 2:
        say("  logs: %d per-process log file(s) from the old build, %d from the candidate (printed, not compared: "
            "Windows may give two processes one id)" % tuple(sum(count.values()) for count in logs))
    if notes.get("layout_steps"):
        say("  layout: %d pretty-printed answer(s) compared by layout, values left to the one-line form"
            % len(notes["layout_steps"]))
    for request in new_writes:
        say("  note: a step only the candidate has sent the tracker a write, with no old build to compare it with: %s %s"
            % (request.get("method"), request.get("path")))
    for note in old_notes + (old["meta"].get("notes") or []) + (new["meta"].get("notes") or []):
        say("  note: %s" % note)
    say("  limits: %d read request(s) sent a different number of times; %d step(s) compared by shape; %d step(s) with "
        "measured durations compared by type; %d listing step(s) compared in the surface stream"
        % (report["limits"]["read_requests_counted_differently"], len(report["limits"]["shape_only_steps"]),
           len(report["limits"]["timing_steps"]), len(report["limits"]["listing_steps"])))
    if ok:
        say("differential-run: OK")
        return 0
    if draft and compared and report["proposed_entries"]:
        print_proposed(report["proposed_entries"])
    if draft and not harness:
        if unapproved or changes:
            say("differential-run: DRAFT. The differences above are not approved; proposed-entries.json holds an entry for "
                "each, to be completed (kind, why, ref) and reviewed before the release.")
        else:
            say("differential-run: DRAFT. Nothing to approve; the candidate differs from itself, see above.")
        return 0
    print("differential-run: FAILED. The candidate does something the previous release does not, and no reviewed entry "
          "names it; or an entry names nothing; or a build could not be driven; or the "
          "candidate, driven twice, differs from itself. An intended change gets an entry in the "
          "approved-changes file, in a reviewed pull request. Anything else is a regression: fix it; do not publish.",
          file=sys.stderr)
    return 1


# --------------------------------------------------------------------------- the commands


PROPOSED_LINE = 3600  # characters of one printed piece: a log line stays well under what a log viewer cuts
PROPOSED_LIMIT = 3 * 1024 * 1024  # of the packed entries; a larger list is not printed
PROPOSED_HEAD = re.compile(r"differential-run: PROPOSED ENTRIES (\d+) entr(?:y|ies), (\d+) piece\(s\), sha256 ([0-9a-f]{64})")
PROPOSED_PIECE = re.compile(r"  PE (\d+)/(\d+) ([A-Za-z0-9+/=]+)\s*$")
PROPOSED_END = "differential-run: PROPOSED END"
PROPOSED_READ_LIMIT = 64 * 1024 * 1024  # of the unpacked entries: what a log may make this script hold
MAX_LOG_BYTES = 64 * 1024 * 1024


def print_proposed(entries, limit=PROPOSED_LIMIT):
    """Prints the entries to complete into the log, packed (gzip, base64): the log cuts a printed value at 200
    characters and an entry needs the whole one, and the log is all a reviewer has where the report's files
    cannot be fetched. `proposed --log` reads them back."""
    # ASCII with escapes, as the report's own file has it: a lone surrogate in a build's answer must not stop a draft.
    plain = json.dumps(entries, sort_keys=True, separators=(",", ":")).encode("ascii")
    packed = base64.b64encode(gzip.compress(plain, mtime=0)).decode("ascii")
    if len(packed) > limit:
        say("differential-run: PROPOSED ENTRIES not printed: %d entr%s pack to %d characters, over the %d a log is given; "
            "proposed-entries.json in the report holds them" % (len(entries), "y" if len(entries) == 1 else "ies", len(packed), limit))
        return
    pieces = [packed[start:start + PROPOSED_LINE] for start in range(0, len(packed), PROPOSED_LINE)]
    say("differential-run: PROPOSED ENTRIES %d entr%s, %d piece(s), sha256 %s (read back with: differential-run.py "
        "proposed --log <this log> --out <file>)" % (len(entries), "y" if len(entries) == 1 else "ies", len(pieces),
                                                     hashlib.sha256(plain).hexdigest()))
    for number, piece in enumerate(pieces, 1):
        say("  PE %d/%d %s" % (number, len(pieces), piece))
    say(PROPOSED_END)


def read_proposed(lines):
    """The entries one printed block holds. Raises ValueError unless the log holds exactly one block, whole and
    unchanged: every piece once and in order, the end line, the stated checksum and number of entries."""
    head, pieces, ended = None, [], False
    for line in lines:
        found = PROPOSED_HEAD.search(line)
        if found:
            if head is not None:
                raise ValueError("the log holds more than one block of proposed entries")
            head = (int(found.group(1)), int(found.group(2)), found.group(3))
            continue
        if head is None or ended:
            continue
        found = PROPOSED_PIECE.search(line)
        if found:
            if (int(found.group(1)), int(found.group(2))) != (len(pieces) + 1, head[1]):
                raise ValueError("piece %s/%s of the proposed entries stands where piece %d/%d belongs"
                                 % (found.group(1), found.group(2), len(pieces) + 1, head[1]))
            pieces.append(found.group(3))
        elif PROPOSED_END in line:
            ended = True
    if head is None:
        raise ValueError("the log holds no block of proposed entries (a draft run prints one when both builds were driven and a difference is not approved)")
    if not ended or len(pieces) != head[1]:
        raise ValueError("the block of proposed entries is cut off: %d of %d piece(s)%s"
                         % (len(pieces), head[1], "" if ended else ", no end line"))
    try:
        packed = base64.b64decode("".join(pieces), validate=True)
        with gzip.GzipFile(fileobj=io.BytesIO(packed)) as stream:
            plain = stream.read(PROPOSED_READ_LIMIT + 1)
    except (binascii.Error, OSError, EOFError, zlib.error) as error:
        raise ValueError("the block of proposed entries does not unpack: %s" % error)
    if len(plain) > PROPOSED_READ_LIMIT:
        raise ValueError("the proposed entries unpack to more than %d bytes" % PROPOSED_READ_LIMIT)
    if hashlib.sha256(plain).hexdigest() != head[2]:
        raise ValueError("the proposed entries do not have the checksum their first line states")
    try:
        entries = json.loads(plain.decode("utf-8"))
    except (ValueError, RecursionError) as error:
        raise ValueError("the proposed entries are not JSON: %s" % error)
    if not isinstance(entries, list) or len(entries) != head[0]:
        raise ValueError("the block states %d entries and holds another number" % head[0])
    return entries


def read_proposed_log(path):
    return read_proposed(differential.read_bounded(path, MAX_LOG_BYTES).decode("utf-8", errors="replace").splitlines())


def proposed(options):
    """Reads the proposed entries a draft run printed out of a saved log. Writes the file only when the block is whole."""
    try:
        entries = read_proposed_log(options.log)
    except (differential.RecordError, ValueError) as error:
        print("differential-run: %s" % error, file=sys.stderr)
        return 1
    try:
        capture.write_json(options.out, entries)
    except OSError as error:
        print("differential-run: cannot write %s: %s" % (options.out, error), file=sys.stderr)
        return 1
    say("differential-run: %d proposed entr%s written to %s; each needs kind, why and ref, and a review"
        % (len(entries), "y" if len(entries) == 1 else "ies", options.out))
    return 0


def annotate(options):
    """Completes proposed entries from a rules file. 0: each has its entry; 1: some have none, so the gate still stops on
    them, or the new ones were not read yet and nothing was written; 2: an input is wrong and nothing was written."""
    try:
        baseline, rules = differential_rules.load_rules(options.rules)
        proposals = (read_proposed_log(options.log) if options.log
                     else differential.read_json_file(options.entries, PROPOSED_READ_LIMIT))
        previous = []
        if options.previous:
            earlier_baseline, previous = differential.load_approved(options.previous)
            if earlier_baseline != baseline:
                raise differential.RecordError("%s is for %s and the rules are for %s" % (options.previous, earlier_baseline, baseline))
        result = differential_rules.annotate(proposals, rules, previous)
        read = not result.new or options.read == result.checksum
        differential_rules.write_approved(options.out, baseline, result.kept + [entry for _, entry, _, _ in result.new], read)
    except (differential.RecordError, ValueError) as error:
        print("differential-run: %s; nothing was written" % error, file=sys.stderr)
        return 2
    except RecursionError:
        print("differential-run: an input is nested too deep; nothing was written", file=sys.stderr)
        return 2
    except OSError as error:
        print("differential-run: cannot write %s: %s" % (options.out, error), file=sys.stderr)
        return 2
    for rule in rules:
        found = [(mark, line, differential_rules.parting(entry)) for by, entry, mark, line in result.new if by is rule]
        if found:
            say("%s (%s, %s), %d new: %s" % (rule.name, rule.kind, rule.ref, len(found), rule.why))
        for mark, line, parting in found:
            say("  %-7s  %s" % (mark, line))
            if parting:
                say("           %s" % parting)
    for entry in result.gone:
        say("  DROPPED from the previous list  %s" % differential_rules.line_of(entry))
    for reason, line in result.open:
        say("  %s  %s" % (reason, line))
    say("differential-run: %d proposed: %d new with a rule, %d without an entry, the others known; %d kept from the "
        "previous list" % (len(proposals), len(result.new), len(result.open), len(result.kept)))
    if not read:
        say("differential-run: NOTHING WRITTEN. Read the listing above, and for every new line: does the rule's reason explain this line? "
            "Then run again with --read %s" % result.checksum)
        return 1
    say("differential-run: written to %s" % options.out)
    return 1 if result.open else 0


def distinct_ports(free_port, tries=20):
    """One port per role, all different (a freed port can be handed out again at once), or None. Rule run-port
    names each by its role, so two roles on one port would fail the comparison after both builds were driven."""
    for _ in range(tries):
        ports = {role: free_port() for role in differential.PORT_ROLES}
        if len(set(ports.values())) == len(ports):
            return ports
    return None


def run(options):
    if not options.disposable_machine:
        print("differential-run: this installs and removes Smatchet for the current user and DELETES its user data. "
              "Pass --disposable-machine on a machine where that is acceptable (a CI runner).", file=sys.stderr)
        return 2
    if options.candidate_is_published and (options.expect_latest or not options.candidate_tag):
        print("differential-run: --candidate-is-published needs --candidate-tag and cannot be combined with "
              "--expect-latest (a publishing run tests an unpublished candidate)", file=sys.stderr)
        return 2
    if options.draft and options.expect_latest:
        print("differential-run: --draft reports; a publishing run (--expect-latest) decides", file=sys.stderr)
        return 2
    if not os.path.isfile(options.candidate_installer):
        print("differential-run: no candidate installer at %s" % options.candidate_installer, file=sys.stderr)
        return 1
    work = os.path.abspath(options.work)
    if os.path.exists(work) and os.listdir(work):
        print("differential-run: --work must be an empty or missing directory: %s" % work, file=sys.stderr)
        return 2
    os.makedirs(work, exist_ok=True)
    try:
        baseline, _ = differential.load_approved(options.approved)  # before twenty minutes of driving, not after
    except differential.RecordError as error:
        print("differential-run: %s" % error, file=sys.stderr)
        return 1
    problems = script.check_consistent()
    if problems:
        print("differential-run: the script contradicts itself: %s" % "; ".join(problems), file=sys.stderr)
        return 1

    published = [line.strip() for line in matrix.run_tool(
        ["releases", "--repo", options.repo, "--count", "100"] + (["--candidate-tag", options.candidate_tag]
                                                                  if options.candidate_tag and not options.candidate_is_published else []),
        "cannot list the published releases").splitlines() if line.strip()]
    if options.candidate_is_published:
        if options.candidate_tag not in published:
            raise SystemExit("differential-run: --candidate-is-published, but %r is not a published release" % options.candidate_tag)
        published = published[published.index(options.candidate_tag) + 1:]
    old_tag = options.old_tag or baseline
    if old_tag not in published:
        raise SystemExit("differential-run: %s is not a published release older than the candidate (%s)"
                         % (old_tag, ", ".join(published) or "none"))
    if options.expect_latest and published[0] != old_tag:
        raise SystemExit("differential-run: the newest published release is %s, but the approved-changes file is for %s"
                         % (published[0], old_tag))
    say("differential-run: %s (old) against %s (candidate); trackers: %s, stand-ins on 127.0.0.1"
        % (old_tag, options.candidate_tag or "the candidate", TRACKERS))

    machine = matrix.Machine()
    old_installer = matrix.fetch_installer(options.repo, old_tag, os.path.join(work, "installers", old_tag))
    ports = distinct_ports(recording_jira.free_port)
    if ports is None:
        print("differential-run: could not get three different free ports", file=sys.stderr)
        return 1
    old_build = Build("old", old_tag, old_installer, old_tag.lstrip("v"), True)
    if options.candidate_commit and not re.match(r"^[0-9a-f]{40}$", options.candidate_commit):
        print("differential-run: --candidate-commit must be a full commit id", file=sys.stderr)
        return 2
    new_build = Build("new", options.candidate_tag or "candidate", os.path.abspath(options.candidate_installer),
                      options.candidate_version, options.candidate_is_published)
    new_build.commit, new_build.ref = options.candidate_commit, options.candidate_ref
    say("differential-run: candidate installer sha256 %s" % new_build.sha256)
    if new_build.sha256 == old_build.sha256:
        print("differential-run: the candidate installer IS the installer of %s (same sha256); a build compared "
              "with itself shows nothing" % old_tag, file=sys.stderr)
        return 1
    if options.expect_latest and not (options.candidate_version and options.candidate_commit and options.candidate_ref):
        print("differential-run: a publishing run (--expect-latest) names the version the candidate must report "
              "(--candidate-version), and the commit and the ref it was built from (--candidate-commit, "
              "--candidate-ref)", file=sys.stderr)
        return 2

    started = time.time()
    records, plan, only, again, again_error = {}, None, [], None, ""
    try:
        # 1. The candidate's surface: the script is generated from it.
        probe = Driver(options, machine, new_build, ports, os.path.join(work, "surface"))
        probe.install()
        probe.tracker = differential_jira.DifferentialJira(os.path.join(probe.work, "tracker-requests.jsonl"),
                                                           ports["tracker"], FIXTURE_TOKEN)
        try:
            if not probe.start("surface"):
                raise DriveError("the candidate did not start")
            probe.read_surface()
            probe.quit()
        finally:
            probe.stop()
            probe.tracker.close()
        plan, unclassified = build_plan(probe.surface["commands"])
        if unclassified:
            raise DriveError("the candidate lists commands the script does not classify: %s. Add each to "
                             "scripts/publish/lib/differential_script.py (a step, or an exclusion with its reason)"
                             % ", ".join(unclassified))
        # 2. The old build, then 3. the candidate: the same steps, in the same order.
        common = None
        for build in (old_build, new_build):
            driver = Driver(options, machine, build, ports, os.path.join(work, build.role))
            begun = time.time()
            driver.install()
            if common is None:
                # The old build's own list decides which steps both are sent.
                driver.tracker = differential_jira.DifferentialJira(os.path.join(driver.work, "tracker-probe.jsonl"),
                                                                    ports["tracker"], FIXTURE_TOKEN)
                try:
                    if not driver.start("surface"):
                        raise DriveError("%s did not start" % build.tag)
                    driver.read_surface()
                    driver.quit()
                    driver.steps = []
                finally:
                    driver.stop()
                    driver.tracker.close()
                common, only = split_plan(plan, driver.surface["commands"])
                driver.install()  # a clean profile again: the candidate starts from one too
            driver.drive(common, only if build.role == "new" else None)
            driver.screenshots(script.SCREENSHOT_SCENARIOS)
            records[build.role] = driver.record([begun, time.time()])
            # What a record must hold to be worth comparing is checked here, where it was made: a stream
            # that is empty in both builds would otherwise compare equal.
            records[build.role]["meta"]["failures"] = list(driver.failures) + differential.floor_problems(
                records[build.role], script.SCREENSHOT_SCENARIOS, script.SCREENSHOT_CAPTURES)
            capture.write_json(os.path.join(driver.work, differential.RECORD_FILE), records[build.role])
            say("differential-run: %s driven in %.0f s" % (build.tag, time.time() - begun))
        if options.repeat_candidate:
            # 4. The candidate again. What goes wrong here fails the run, and must not lose the comparison of the two builds.
            try:
                begun = time.time()
                again = drive_again(Driver(options, machine, new_build, ports, os.path.join(work, AGAIN)), common)
                say("differential-run: %s driven again in %.0f s" % (new_build.tag, time.time() - begun))
            except DRIVE_FAILURES as error:
                again_error = "%s: %s" % (type(error).__name__, error)
    except DRIVE_FAILURES as error:
        print("differential-run: FAILED: %s: %s" % (type(error).__name__, error), file=sys.stderr)
        return 1
    finally:
        # Nothing of a build's own profile is left in the directory a workflow uploads.
        shutil.rmtree(os.path.join(work, "screenshot-profile"), ignore_errors=True)
        try:
            leftovers = machine.wipe()
        except (OSError, subprocess.TimeoutExpired) as error:
            leftovers = [str(error)]
        if leftovers:
            say("differential-run: could not clean up: %s" % ", ".join(leftovers))
    say("differential-run: %s driven in %.0f s" % (
        "both builds, the candidate twice," if options.repeat_candidate else "both builds", time.time() - started))
    old = differential.load_record(os.path.join(work, "old"))
    new = differential.load_record(os.path.join(work, "new"))
    return verdict(old, new, options.approved, options.candidate_is_published, work, options.draft,
                   coverage_of(new, common, only), again, again_error)


def compare(options):
    try:
        old, new = differential.load_record(options.old), differential.load_record(options.new)
    except differential.RecordError as error:
        print("differential-run: %s" % error, file=sys.stderr)
        return 1
    return verdict(old, new, options.approved, options.candidate_is_published, options.report, options.draft)


def coverage(options):
    """Compares the script with the frozen surfaces of the current tree (tests/contracts): every command and
    every Lua binding must be classified. Prints what each class holds and every exclusion."""
    problems = script.check_consistent()
    known = script.classified_commands()
    commands = _snapshot_names(options.commands_snap, ("command",))
    problems.extend("command %s is not classified" % name for name in commands if name not in known)
    members = _snapshot_names(options.lua_snap, ("member", "global"))
    tables = set(name.split(".")[0] for name in members if "." in name)
    for name in members:
        root = name.split(".")[0]
        if root in script.LUA_STANDARD or name in script.LUA_BINDINGS or name in script.LUA_EXCLUDED or root in script.LUA_EXCLUDED:
            continue
        if name in tables:
            continue  # a table: its members are the bindings
        problems.append("Lua binding %s is not classified" % name)
    classes = {}
    for _, entry in script.all_steps():
        classes[entry["class"]] = classes.get(entry["class"], 0) + 1
    sent = sorted(name for name in commands if known.get(name) == "sent")
    say("commands in %s: %d; sent: %d; excluded: %d" % (os.path.basename(options.commands_snap), len(commands), len(sent),
                                                        len(commands) - len(sent) - len([n for n in commands if n not in known])))
    say("steps by class: %s" % ", ".join("%s %d" % item for item in sorted(classes.items())))
    for name, reason in sorted(script.EXCLUDED.items()):
        say("excluded: %s -- %s%s" % (name, reason, "" if name in commands else " (not in the snapshot's build profile)"))
    lua_names = [name for name in members if name.split(".")[0] not in script.LUA_STANDARD and name not in tables]
    say("Lua bindings in %s: %d; called: %d" % (os.path.basename(options.lua_snap), len(lua_names),
                                                len([name for name in lua_names if name in script.LUA_BINDINGS])))
    for name, reason in sorted(script.LUA_EXCLUDED.items()):
        say("not called: %s -- %s" % (name, reason))
    say("screenshot scenarios: %d, each drawn %d times per build" % (len(script.SCREENSHOT_SCENARIOS), script.SCREENSHOT_CAPTURES))
    say("command-line runs: %d; JSON-RPC calls: %d" % (len(script.CLI), len(script.RPC) + len(script.RPC_READS)))
    for text in problems:
        print("differential-run: %s" % text, file=sys.stderr)
    return 1 if problems else 0


def _snapshot_names(path, kinds):
    names = []
    try:
        text = differential.read_bounded(path, MAX_FILE_BYTES).decode("utf-8")
    except (differential.RecordError, UnicodeDecodeError) as error:
        raise SystemExit("differential-run: %s" % error)
    for line in text.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[0] in kinds:
            names.append(parts[1])
    if not names:
        raise SystemExit("differential-run: %s holds no %s line" % (path, " or ".join(kinds)))
    return names


def main(argv):
    for stream in (sys.stdout, sys.stderr):
        # A log line is written when it happens: a CI log stamps it with the time it arrives.
        stream.reconfigure(encoding="utf-8", errors="backslashreplace", line_buffering=True)
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="mode")
    commands.required = True
    runner = commands.add_parser("run", help="drive two builds on this machine and compare them")
    runner.add_argument("--candidate-installer", required=True, help="the setup.exe about to be published")
    runner.add_argument("--repo", required=True, help="owner/name the old installer is downloaded from")
    runner.add_argument("--work", required=True, help="empty scratch directory for records, logs and the report")
    runner.add_argument("--approved", required=True, help="the approved-changes file")
    runner.add_argument("--disposable-machine", action="store_true",
                        help="required: the run deletes the current user's Smatchet install and user data")
    runner.add_argument("--candidate-tag", default="", help="tag being released; left out of the published list")
    runner.add_argument("--candidate-version", default="", help="version the candidate must report (tag without v)")
    runner.add_argument("--candidate-commit", default="", help="commit the candidate must report it was built from")
    runner.add_argument("--candidate-ref", default="", help="ref the candidate must report it was built from (the tag)")
    runner.add_argument("--old-tag", default="", help="release to compare with (default: the approved-changes baseline)")
    runner.add_argument("--expect-latest", action="store_true",
                        help="the old build must be the newest published release (a publishing run)")
    runner.add_argument("--candidate-is-published", action="store_true",
                        help="the candidate is the published release --candidate-tag (testing this script); only then "
                             "may an entry approve a regression, and that release's known exit defect is accepted")
    runner.add_argument("--draft", action="store_true",
                        help="report every difference and exit 0 unless a build could not be driven (never in release.yml)")
    runner.add_argument("--repeat-candidate", action="store_true",
                        help="drive the candidate a second time, with the first search of each replay session held back, and "
                             "report every place where it differs from itself (fails the run; with --draft, a warning)")
    runner.add_argument("--renderer", default="dx12", help="SMATCHET_RENDERER for every build ('' to leave unset)")
    runner.set_defaults(handler=run)
    comparer = commands.add_parser("compare", help="compare two records and apply the approved-changes file")
    comparer.add_argument("--old", required=True)
    comparer.add_argument("--new", required=True)
    comparer.add_argument("--approved", required=True)
    comparer.add_argument("--report", default="", help="directory for the report and the image differences")
    comparer.add_argument("--candidate-is-published", action="store_true")
    comparer.add_argument("--draft", action="store_true")
    comparer.set_defaults(handler=compare)
    cover = commands.add_parser("coverage", help="check the script against the frozen surfaces of the tree")
    cover.add_argument("--commands-snap", required=True)
    cover.add_argument("--lua-snap", required=True)
    cover.set_defaults(handler=coverage)
    reader = commands.add_parser("proposed", help="read the proposed entries a draft run printed out of a saved log")
    reader.add_argument("--log", required=True, help="the saved log of the job that ran the draft")
    reader.add_argument("--out", required=True, help="file to write the entries to")
    reader.set_defaults(handler=proposed)
    completer = commands.add_parser("annotate", help="complete proposed entries from the rules file")
    source = completer.add_mutually_exclusive_group(required=True)
    source.add_argument("--log", default="", help="the saved log of the job that ran the draft")
    source.add_argument("--entries", default="", help="proposed entries as a file")
    completer.add_argument("--rules", required=True, help="the rules file (differential-rules.json)")
    completer.add_argument("--previous", default="", help="the approved-changes file to add to (default: start empty)")
    completer.add_argument("--read", default="", help="the checksum of the listing of new entries, once it was read")
    completer.add_argument("--out", required=True, help="approved-changes file to write")
    completer.set_defaults(handler=annotate)
    try:
        options = parser.parse_args(argv)
    except SystemExit as error:
        return 2 if error.code not in (0, None) else 0
    return options.handler(options)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
