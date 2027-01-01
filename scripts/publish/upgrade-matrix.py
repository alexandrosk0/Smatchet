#!/usr/bin/env python3
"""upgrade-matrix.py -- release gate R3: upgrade from each published release, with real data.

For each of the newest published releases the script runs one ROW on this machine:

    install the old release -> create data with the old build's own commands -> install the
    candidate over it -> check the data, replay the queued writes, check the layout ->
    uninstall and check what is gone and what is left.

One more row installs the newest published release over the candidate (a downgrade), checks
that nothing is destroyed, then installs the candidate again and replays the queue.

Two more rows per release go back to it after the upgrade. In the first the candidate has delivered
the old build's queue: the old build must send none of it again (#3454), deliver a create queued now
once and leave the candidate's cache as it was, and the candidate, installed once more, must send
nothing. In the second the old build queues changes after the way back, and the candidate, installed
again, must list them or report them in the older cache file, and send nothing twice (#3460).

The queued changes are two creates and one edit of a field of an existing issue.

The last row per release runs on Linear (lib/differential_linear.py). A create that 0.6.9 or 0.7.0 queued names no
account, so the candidate must keep it, say that it is held, and send nothing (#3421). One queued by a later release
names its account and must be sent once.

The script never builds. The caller hands it the candidate installer; the old installers are
downloaded with package-contents.py (digest-checked). Every build is driven through its local
command endpoint, as its own `cmd --spawn` drives it (one hidden instance per session). The
tracker is a recording stand-in on 127.0.0.1 (lib/recording_jira.py): no real tracker, token
or user data is involved. A release up to 0.7.0 saves the token it is handed in SMATCHET_TRACKER_TOKEN. A later
build uses it for that run only (#3600), so the script writes it in plain into that build's settings file, and the
build must encrypt it (saves_variable_token, store_token). Every build after that must find it in the settings
file, and the stand-in refuses a request without it.

It installs to the per-user install location and uses the default user-data directory, on
purpose: SMATCHET_USER_DATA would switch off the import of an old build's cache, which is one
of the upgrade paths under test. Both directories are wiped between rows, so the script
refuses to start without --disposable-machine.

Everything fails closed. A release that cannot be listed, downloaded or installed, a build
that cannot create the data, a session that does not exit 0 and a row that did not run are
failures. No flag skips a row or a check of a candidate that is about to be published
(--candidate-is-published, for the workflow that tries this script against a published installer, is
refused in a publishing run; see RELEASES_WITHOUT_ROLLBACK_FIX and
RELEASES_WITHOUT_LINEAR_ACCOUNT). --only-rows, for the tests of this script, does skip
rows, and a run that left one out never exits with 0. A difference between two versions
that is intended goes into EXPECTED_DIFFERENCES below, with its reason, in a reviewed change (the
comparisons made item by item read it; any other check is changed itself, in the same way). One difference
needs no entry: an older build cannot list a setting it never had (settings_known_to).

What each row asserts, and why: the plan `release-gate-r3-upgrade-matrix` under docs/plans/.

Usage:
  upgrade-matrix.py run --candidate-installer <setup.exe> --repo <owner/name> --work <dir>
                        --releases <n> --min-releases <m> --disposable-machine [--candidate-tag <tag>]
                        [--candidate-version <v>] [--baseline-tag <tag>] [--expect-latest]
                        [--candidate-is-published] [--only-rows <row,row>]

Exit: 0 every row passed · 1 a row failed or did not run · 2 bad usage · 3 the rows that ran passed, but
--only-rows left some out.
"""

import argparse
import contextlib
import importlib.util
import json
import os
import re
import secrets
import shutil
import sqlite3
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))


def _load(name, relative):
    """Imports a sibling script by path: the publish scripts have hyphenated file names."""
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, relative))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# Starting and driving a released build is R4's code (release fixtures); it is reused, not copied.
capture = _load("capture_release_fixtures", "capture-release-fixtures.py")
recording_jira = _load("recording_jira", os.path.join("lib", "recording_jira.py"))
differential_linear = _load("differential_linear", os.path.join("lib", "differential_linear.py"))

APP_ID_KEY = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\{6A63A3FA-86B2-4574-B0F6-7C8781B10C0F}_is1"
SILENT = ("/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART")
DB_NAME = capture.DB_NAME
FIXTURE_TOKEN = "upgrade-matrix-fixture-token"
FIXTURE_EMAIL = "fixture@example.invalid"
PROJECT_KEY = recording_jira.PROJECT_KEY


def _ports_from(base, span=1000):
    """Hands out base, base+1, ... (wrapping after `span`), skipping any port something listens on. For the
    tests only: several runs of the matrix side by side each get a range of their own, outside the range the
    system picks from, so a port one run has chosen and not yet bound cannot be taken by another."""
    following = [base]

    def pick():
        for _ in range(span):
            port = following[0]
            following[0] = base + (port + 1 - base) % span
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
                try:
                    probe.bind(("127.0.0.1", port))
                except OSError:
                    continue
            return port
        raise RuntimeError("upgrade-matrix: no free port in %d-%d" % (base, base + span - 1))
    return pick


if os.name != "nt" and os.environ.get("UPGRADE_MATRIX_PORT_BASE", "").isdigit():
    capture.free_port = recording_jira.free_port = _ports_from(int(os.environ["UPGRADE_MATRIX_PORT_BASE"]))
VIEW_NAME = "Upgrade matrix view"
VIEW_JQL = "project = %s ORDER BY created DESC" % PROJECT_KEY
CONTROL_SUMMARY = "Upgrade matrix control create"
# One plain, one with text outside ASCII: an encoding slip in a migration shows on the second.
PENDING_SUMMARIES = ("Upgrade matrix queued create one", "Upgrade matrix queued create two \u2014 \u00e9\u00f1\u00fc \u65e5\u672c")
# The queued field edit: another value for the first issue's summary. The second one is queued on the way back.
EDIT_FIELD = "summary"
EDIT_ISSUE = "%s-1" % PROJECT_KEY
EDIT_VALUE = "Upgrade matrix queued edit \u2014 \u00e9\u00f1\u00fc \u65e5\u672c"
ROLLBACK_EDIT_VALUE = "Upgrade matrix rollback edit \u2014 \u00e9\u00f1\u00fc \u65e5\u672c"
# What the build keeps for its Create issue window. A build before the two commands creates no draft.
DRAFT = {"summary": "Upgrade matrix kept draft \u2014 \u00e9\u00f1\u00fc \u65e5\u672c", "description": "First line\nSecond line, never sent."}
DRAFT_COMMANDS = frozenset(("draft.save", "draft.list"))
DRAFTS_FILE = "smatchet_drafts.json"
LUA_MARKER = "-- edited by the upgrade matrix"
LAYOUT_RESET_LOG = "resetting layout"
MAX_RELEASES = 10
UI_COMMANDS = frozenset(("view.list", "pane.list"))
CI_SECRET_NAME = re.compile(r"(TOKEN|SECRET|PASSWORD|CREDENTIAL|_KEY$)", re.IGNORECASE)
INSTALL_TIMEOUT_S = 900
# Waits that let a build finish something it does on a timer. Fixed on Windows; the bats cases, which run
# a stub that has no timers, shorten them.
SETTLE = 1.0 if os.name == "nt" else float(os.environ.get("UPGRADE_MATRIX_SETTLE", "1"))
VOLATILE_USER_DATA = re.compile(r"(\.lock$|^instance\.json$|\.log$|\.log\.\d+$)")

# Releases that shipped without Scripts/SmatchetHooks.lua, with the reason. For any other release a missing
# script is a failure: the "an upgrade keeps the user's edit" check must not drop out unseen.
# The installer of a release up to 0.6.9 carries the Lua scripts, replaces the ones it finds and writes them
# into its uninstall log. No later release can change that. (0.7.0's installer has the same rule and carries none.)
INSTALLER_OWNS_SCRIPTS_UP_TO = (0, 6, 9)
# That uninstall log outlives an upgrade, so the uninstaller of these published releases still removes the
# scripts it names, the user's edits included (#3449). Every later one must leave them. The entry counts only
# where the published release itself stands in as the candidate (removes_logged_scripts).
UNINSTALLER_REMOVES_LOGGED_SCRIPTS = ("v0.7.0",)
LUA_SCRIPT = re.compile(r"^Scripts/[^/]+\.lua$")
NO_HOOKS_SCRIPT = {"v0.7.0": "0.7.0's installer did not carry the Lua scripts"}

# Defects a PUBLISHED release is known to have, each with the issue that records it. A published build
# cannot be fixed, and the downgrade row has to run one, so its known way of ending is accepted, and only
# that: the exact exit code, only in a session that ran with the tracker out of reach, and never for a
# candidate that is about to be published (see known_exit_defect). Everything else such a build does is
# checked as for any build, including that its data is intact after it ended this way.
# #2282: with two panes and the tracker out of reach, both pane syncs are in flight at quit; these releases
# join only the focused pane's worker (fixed by #2286 and #2291, after 0.7.0). #2308, a task launched during
# the shutdown join, ends the same way and is fixed too.
STD_TERMINATE_ON_EXIT = 0xC0000409  # what abort() ends a Windows process with
KNOWN_EXIT_DEFECTS = {
    "v0.6.9": {"code": STD_TERMINATE_ON_EXIT, "issue": "#2282", "what": "the sync worker of a pane without focus is not joined when the app exits (std::terminate)"},
    "v0.7.0": {"code": STD_TERMINATE_ON_EXIT, "issue": "#2282", "what": "the sync worker of a pane without focus is not joined when the app exits (std::terminate)"},
}

# Published releases from before the fix of #3454 and #3460. One of them stands in as the candidate only in the
# workflow that tries this script (--candidate-is-published): what they do after a rollback is known, and is not
# what that run is about. A build that is about to be published is never excused.
RELEASES_WITHOUT_ROLLBACK_FIX = ("v0.6.9", "v0.7.0")

# Published releases that queue a change for Linear without naming the workspace and the user it was written with
# (#3421, ADR-0028). A newer build cannot know whose it is and holds it. One of them as the candidate holds nothing.
RELEASES_WITHOUT_LINEAR_ACCOUNT = ("v0.6.9", "v0.7.0")

# A release up to this one saves the token of SMATCHET_TRACKER_TOKEN with its settings. Every later build uses it for
# that run only (#3600). Said by version, not read from what a build did: an old release that lost the token, and a
# new build that stores the variable's again, must both fail.
VARIABLE_TOKEN_SAVED_UP_TO = (0, 7, 0)
# tracker type -> how the settings file holds its token: in plain (read by every release), encrypted, and its name.
STORED_TOKENS = {
    "Jira": {"plain": "token", "encrypted": "token_enc", "name": "tracker token", "short": "token"},
    "Linear": {"plain": "linear_api_key", "encrypted": "linear_api_key_enc", "name": "Linear API key", "short": "API key"},
}

# (check name, item) -> reason. A comparison leaves these items out. Each entry is a difference
# between versions that was looked at and found intended; nothing else may differ.
# The check name is the part after the row's "<from> -> <to>: " label.
EXPECTED_DIFFERENCES = {
    ("every setting keeps its value", "jqlQuery"):
        "stored, but overwritten at each start with the query of the active view, so it reads differently once "
        "the new pane has the focus at start. check_intact requires that rule instead; views and panes are compared.",
}


# Settings that not every release of the matrix has, with a value that is not the default: a build that lists one
# gets it. An older build must leave it in the settings file, and at its default a loss would not show.
SETTINGS_OF_NEWER_BUILDS = (("bareDurationIsHours", "true"),)  # after 0.7.0 (#3467)


def clean_environment():
    """The environment for everything the matrix starts that came out of a release: installers, uninstallers
    and builds. Nothing that could point a build at a real tracker or profile, and no CI credential."""
    return {name: value for name, value in os.environ.items()
            if not name.upper().startswith("SMATCHET_") and not CI_SECRET_NAME.search(name)}


def known_exit_defect(options, tag, is_candidate):
    """The known exit defect that may be accepted for the build of `tag`, or None. A candidate has none, unless
    the caller declared (and matrix_tags verified) that the candidate is itself a published release."""
    if is_candidate and not options.candidate_is_published:
        return None
    return KNOWN_EXIT_DEFECTS.get(tag)


def saves_variable_token(options, tag, is_candidate):
    """Whether the build of `tag` saves the token of SMATCHET_TRACKER_TOKEN. A candidate does not, unless the caller
    declared that it is itself a published release."""
    if is_candidate and not options.candidate_is_published:
        return False
    return _version_tuple(tag) <= VARIABLE_TOKEN_SAVED_UP_TO


def removes_logged_scripts(options):
    """True when the candidate is a published release whose uninstaller has #3449. Never for a new candidate."""
    return options.candidate_is_published and options.candidate_tag in UNINSTALLER_REMOVES_LOGGED_SCRIPTS


def _same_exit_code(code, known):
    # Off Windows (the bats cases) a process can only report the low byte of an exit code.
    return code == known or (os.name != "nt" and code == known & 0xFF)


class RowAborted(Exception):
    """The row cannot go on (an install failed, a build did not start). Already recorded as a failed check."""


class Row:
    """One row of the matrix: its checks, in order. A row passes when it ran to its end and no check failed."""

    def __init__(self, name, work):
        self.name = name
        self.work = work
        self.checks = []
        self.finished = False
        self.tracker = None  # the row's stand-in tracker
        # Set by store_token or check_token_saved to the tracker's mark at that moment: from then on no build of the
        # row is given the token.
        self.token_saved_at = None
        self.started = time.time()
        self.seconds = 0.0
        os.makedirs(work)

    def check(self, name, ok, detail=""):
        self.checks.append({"name": name, "ok": bool(ok), "detail": detail if not ok else ""})
        print("[%s] %s: %s%s" % (self.name, "ok" if ok else "FAIL", name, "" if ok or not detail else " -- " + detail))
        sys.stdout.flush()
        return bool(ok)

    def require(self, name, ok, detail=""):
        if not self.check(name, ok, detail):
            raise RowAborted(name)

    def equal(self, name, before, after, what="the old build's"):
        """`after` must equal `before`, item by item; EXPECTED_DIFFERENCES items are left out."""
        problems = []
        for key in sorted(set(before) | set(after), key=str):
            if (name.split(": ", 1)[-1], key) in EXPECTED_DIFFERENCES:
                continue
            if key not in after:
                problems.append("%s is gone (was %s)" % (key, _short(before[key])))
            elif key not in before:
                continue  # a newer build may add; what a user had must stay
            elif before[key] != after[key]:
                problems.append("%s changed from %s to %s" % (key, _short(before[key]), _short(after[key])))
        return self.check(name, not problems, "%s data differs: %s" % (what, "; ".join(problems)))

    @property
    def ok(self):
        return self.finished and bool(self.checks) and all(entry["ok"] for entry in self.checks)

    def report(self):
        return {"name": self.name, "ok": self.ok, "finished": self.finished, "seconds": round(self.seconds, 1),
                "checks": self.checks}


def _short(value):
    text = value if isinstance(value, str) else json.dumps(value, ensure_ascii=False, sort_keys=True)
    return text if len(text) <= 160 else text[:157] + "..."


# --------------------------------------------------------------------------- the machine


class Machine:
    """Where an installed Smatchet lives for the current user, and how it is installed and removed."""

    def __init__(self):
        local = os.environ.get("LOCALAPPDATA", "")
        roaming = os.environ.get("APPDATA", "")
        if not local or not roaming:
            raise SystemExit("upgrade-matrix: LOCALAPPDATA and APPDATA must be set (a Windows user profile)")
        self.install_dir = os.path.join(local, "Programs", "Smatchet")
        self.user_data = os.path.join(local, "Smatchet")
        self.exe = os.path.join(self.install_dir, "Smatchet.exe")
        self.uninstaller = os.path.join(self.install_dir, "unins000.exe")
        self.shortcut = os.path.join(roaming, "Microsoft", "Windows", "Start Menu", "Programs", "Smatchet.lnk")
        self.uninstaller_still_running = False  # set by uninstall(): its second phase outlived the wait
        self.uninstaller_exit_code = None  # set by uninstall(): what the registered uninstaller returned

    def uninstall_entry(self):
        """The per-user uninstall registration, or None. Off Windows (the bats cases) a JSON file stands in."""
        if os.name == "nt":
            import winreg
            try:
                with winreg.OpenKey(winreg.HKEY_CURRENT_USER, APP_ID_KEY) as key:
                    entry = {}
                    for name in ("UninstallString", "DisplayVersion"):
                        try:
                            entry[name] = str(winreg.QueryValueEx(key, name)[0])
                        except OSError:
                            entry[name] = ""
                    return entry
            except OSError:
                return None
        path = os.environ.get("UPGRADE_MATRIX_REGISTRY_FILE", "")
        if not path:
            raise SystemExit("upgrade-matrix: off Windows, UPGRADE_MATRIX_REGISTRY_FILE must name the stand-in registry")
        try:
            return capture.read_json(path)
        except (OSError, ValueError):
            return None

    def install(self, installer, log):
        """Runs an installer silently. Returns its exit code (0 is the only success)."""
        result = subprocess.run([installer] + list(SILENT) + ["/LOG=" + log], stdin=subprocess.DEVNULL,
                                env=clean_environment(), timeout=INSTALL_TIMEOUT_S, check=False)
        return result.returncode

    def uninstall(self, must_refuse=False):
        """Runs the registered uninstaller and waits until it is done. Returns False when none is registered.
        `must_refuse`: it is expected to stop and stay registered, so only the end of its process is waited for."""
        self.uninstaller_still_running, self.uninstaller_exit_code = False, None
        entry = self.uninstall_entry()
        if not entry or not entry.get("UninstallString", "").strip():
            return False
        result = subprocess.run([entry["UninstallString"].strip().strip('"')] + list(SILENT),
                                stdin=subprocess.DEVNULL, env=clean_environment(), timeout=INSTALL_TIMEOUT_S,
                                check=False)
        self.uninstaller_exit_code = result.returncode
        # Inno's uninstaller hands over to a temporary copy of itself and returns at once. The key goes first
        # and unins000.exe last, so both are waited for: a following install must not lose its uninstaller.
        deadline = time.time() + max(5.0, 120 * SETTLE)
        while True:
            registered, running = self.uninstall_entry() is not None, _second_phase_running()
            if not (registered and not must_refuse or running) or time.time() >= deadline:
                break
            time.sleep(1)
        # Still running at the deadline: said, not assumed done. A following install would race it. The loop's
        # own last answer is used: before the deadline a process list that could not be read is asked again.
        self.uninstaller_still_running = running
        return True

    def wipe(self):
        """Removes any installed Smatchet through its own uninstaller, then both directories and the shortcut.
        Returns what is left: a directory that could not be removed, a registration, or a Start Menu shortcut
        the uninstaller left behind (an uninstaller removes the directories only in part, by design, and its
        shortcut always). The shortcut is then removed, so one bad uninstall fails one row and not the rest."""
        try:
            self.uninstall()
        except OSError:
            pass  # a registration whose uninstaller is gone: reported below as a leftover
        for directory in (self.install_dir, self.user_data):
            for _ in range(10):
                shutil.rmtree(directory, ignore_errors=True)
                if not os.path.exists(directory):
                    break
                time.sleep(1)
        leftovers = [path for path in (self.install_dir, self.user_data, self.shortcut) if os.path.lexists(path)]
        try:
            os.remove(self.shortcut)
        except OSError:
            pass  # not there; or it cannot be removed, and the next wipe reports it again
        if self.uninstall_entry() is not None:
            leftovers.append("the uninstall registration")
        if not _second_phase_ended():
            leftovers.append("an uninstaller that is still running (or a process list that cannot be read)")
        return leftovers

    def installed_files(self):
        return set(_tree(self.install_dir))


def _second_phase_ended(tries=10):
    """True once no temporary uninstaller runs. Asked up to `tries` times: one unreadable process list counts
    as "still running" (below), and must not by itself stop the rows that follow."""
    for attempt in range(tries):
        if not _second_phase_running():
            return True
        if attempt + 1 < tries:
            time.sleep(SETTLE)
    return False


def _second_phase_running():
    """True while Inno's temporary uninstaller copy runs (it carries /SECONDPHASE= on its command line). Off
    Windows the stand-in uninstaller says so with a file beside its stand-in registry."""
    if os.name != "nt":
        return os.path.exists(os.environ.get("UPGRADE_MATRIX_REGISTRY_FILE", "") + ".second-phase")
    query = ("@(Get-CimInstance Win32_Process | Where-Object { $_.ProcessId -ne $PID -and "
             "$_.CommandLine -like '*/SECONDPHASE=*' }).Count")
    try:
        result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", query],
                                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=60, check=False)
    except (OSError, subprocess.TimeoutExpired):
        return True  # an unreadable process list counts as "still running": the caller times out, it does not race
    return result.stdout.decode("ascii", "replace").strip() != "0"


def _version_tuple(tag):
    """v0.6.9 -> (0, 6, 9). A tag that is not a plain version sorts after every release."""
    parts = tag.lstrip("v").split(".")
    return tuple(int(part) for part in parts) if all(part.isdigit() for part in parts) else (10 ** 9,)


def _tree(root, skip=None):
    """{relative path with forward slashes: sha256} of every file under root, without the base names `skip`
    matches. A directory or a file that cannot be read fails the row: a snapshot with a hole in it proves
    nothing about what was kept."""
    files = {}
    if not os.path.isdir(root):
        return files

    def unreadable(error):
        raise capture.CaptureError("cannot list %s: %s" % (getattr(error, "filename", None) or root, error))

    for directory, _, names in os.walk(root, onerror=unreadable):
        for name in names:
            if skip is not None and skip.search(name):
                continue
            path = os.path.join(directory, name)
            try:
                files[os.path.relpath(path, root).replace("\\", "/")] = capture.sha256_file(path)
            except OSError as error:
                raise capture.CaptureError("cannot read %s: %s" % (path, error))
    return files


# --------------------------------------------------------------------------- one build session


def _await_listening(instance, seconds=3.0):
    """Returns as soon as the build's endpoint accepts a connection, or after `seconds`. wait_ready() asks once
    and then sleeps half a second; a build that listens within milliseconds would cost that half second in
    every session. Nothing is decided here: wait_ready() still makes the first request and owns the errors."""
    deadline = time.time() + seconds
    while time.time() < deadline and instance.process.poll() is None:
        try:
            socket.create_connection(("127.0.0.1", instance.port), timeout=0.2).close()
            return
        except OSError:
            time.sleep(0.02)


class Session:
    """One hidden instance of the installed build, from start to a clean exit."""

    def __init__(self, row, machine, label, renderer):
        self.row = row
        self.label = label
        self.mark = row.tracker.mark()  # what the tracker receives after it comes from this build
        self.log_dir = os.path.join(row.work, label)
        os.makedirs(self.log_dir)
        self.debug_log = os.path.join(self.log_dir, "smatchet-debug.log")
        token = secrets.token_hex(16)
        env = clean_environment()
        env.update({
            "SMATCHET_MCP_SPAWN_TOKEN": token,
            "SMATCHET_UPDATE_CHECK": "0",
            "SMATCHET_DEBUG_LOG": self.debug_log,
        })
        if row.token_saved_at is None:
            # The only secret a build needs, and it is not one: the stand-in accepts this literal. The first build
            # of a row gets it this way (no command sets a token) until the settings file holds it. From then on
            # every build must find it there: the stand-in refuses a request without it.
            env["SMATCHET_TRACKER_TOKEN"] = FIXTURE_TOKEN
        if renderer:
            env["SMATCHET_RENDERER"] = renderer
        # The working directory of the Start Menu shortcut: the builds up to 0.7.0 keep their cache there.
        try:
            self.instance = capture.Instance(machine.exe, machine.install_dir, env, self.log_dir, token)
            _await_listening(self.instance)
            self.instance.wait_ready(120)
        except (capture.CaptureError, OSError) as error:
            self.close()
            row.require("%s: the build starts and answers" % label, False, str(error))
        # The endpoint answers before the first frame, and the view and pane commands are registered from
        # that frame. Nothing is read, and no command list is trusted, before they are there.
        deadline = time.time() + 120
        names = []
        while time.time() < deadline and not UI_COMMANDS.issubset(names):
            names = self._listed_tools()
            if UI_COMMANDS.issubset(names) or self.instance.process.poll() is not None:
                break
            time.sleep(0.5)
        if not UI_COMMANDS.issubset(names):
            self.close()
            row.require("%s: the build registers its view and pane commands" % label, False,
                        "missing: %s" % sorted(UI_COMMANDS - set(names)))

    def call(self, command, arguments=None, confirm=False, timeout=120):
        """Runs a command that must succeed; a failure ends the row."""
        arguments = dict(arguments or {})
        if confirm:
            arguments["__confirm"] = True
        try:
            return self.instance.call(command, arguments, required=True, record=True, timeout=timeout)
        except capture.CaptureError as error:
            self.row.require("%s: %s" % (self.label, command), False, str(error))
            return None

    def poll(self, command, arguments, accept, seconds, what, more=None):
        """Repeats a read-only command until `accept(data)` is true. A timeout ends the row; `more()` adds to
        what is then reported."""
        deadline = time.time() + seconds
        data = None
        while time.time() < deadline:
            data = self.instance.call(command, dict(arguments or {}), record=False)
            if data is not None and accept(data):
                return data
            if self.instance.process.poll() is not None:
                break
            time.sleep(SETTLE)  # one second on a runner
        self.row.require("%s: %s" % (self.label, what), False,
                         "not within %d s; the last answer was %s%s"
                         % (seconds, _short(data), "; " + more() if more else ""))
        return None

    def _listed_tools(self):
        """The build's own command list (GET /mcp/tools/list); empty when it cannot be read."""
        request = urllib.request.Request("http://127.0.0.1:%d/mcp/tools/list" % self.instance.port,
                                         headers={"X-Smatchet-Token": self.instance.token})
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        try:
            with opener.open(request, timeout=30) as response:
                body = json.loads(response.read().decode("utf-8", errors="replace"))
        except (OSError, ValueError):
            return []
        tools = body.get("tools") if isinstance(body, dict) else body
        if isinstance(body, dict) and isinstance(body.get("result"), dict):
            tools = body["result"].get("tools")
        if not isinstance(tools, list):
            return []
        return sorted(str(tool.get("name")) for tool in tools if isinstance(tool, dict))

    def tool_names(self):
        names = self._listed_tools()
        self.row.require("%s: the build lists its commands" % self.label, bool(names), "the list is empty or unreadable")
        return names

    def quit(self, known=None):
        """Asks the build to exit and requires exit code 0. `known` is a KNOWN_EXIT_DEFECTS entry the caller
        may accept for this session (a published build, the tracker out of reach), or None."""
        # The known defect is one of exiting. A build that was already gone when it was asked to quit died of
        # something else, whatever its exit code.
        alive_when_asked = self.instance.process.poll() is None
        try:
            self.instance.quit(90)
            self.row.check("%s: the build exits with code 0" % self.label, True)
        except capture.CaptureError as error:
            code = self.instance.process.poll()
            if known and alive_when_asked and code is not None and _same_exit_code(code, known["code"]):
                self.row.check("%s: the build exits with code 0, or as this published release is known to (%s)"
                               % (self.label, known["issue"]), True)
                print("[%s] note: %s ended with exit code %s, a known defect of that release: %s (%s)"
                      % (self.row.name, self.label, code, known["what"], known["issue"]))
            else:
                self.row.require("%s: the build exits with code 0" % self.label, False, str(error))
        finally:
            self.close()

    def close(self):
        instance = getattr(self, "instance", None)
        if instance is not None:
            instance.close()

    def log_text(self):
        try:
            with open(self.debug_log, "r", encoding="utf-8", errors="replace") as handle:
                return handle.read()
        except OSError:
            return ""


@contextlib.contextmanager
def session(row, machine, label, renderer):
    current = Session(row, machine, label, renderer)
    try:
        yield current
    finally:
        current.close()


# --------------------------------------------------------------------------- reading state


def read_state(current):
    """What the build itself reports: the user's view of their data."""
    tickets = {}
    for item in capture.items_of(current.call("tickets.list_active", {"limit": 200})):
        if isinstance(item, dict) and "id" in item:
            tickets[str(item["id"])] = {"summary": item.get("summary"), "status": item.get("status")}
    views = {}
    for item in capture.items_of(current.call("view.list", {"limit": 200})):
        if isinstance(item, dict) and "id" in item:
            views[str(item["id"])] = {"name": item.get("name"), "jql": item.get("jql"), "fields": item.get("fields")}
    pane_data = current.call("pane.list") or {}
    panes = {}
    for item in capture.items_of(pane_data):
        if isinstance(item, dict) and "id" in item:
            panes[str(item["id"])] = {"title": item.get("title"), "viewId": item.get("viewId")}
    pending = current.call("offline.list_pending", {"limit": 200}) or {}
    creates = {}
    for item in capture.items_of(pending.get("creates") if isinstance(pending, dict) else None):
        if isinstance(item, dict) and "id" in item:
            creates[str(item["id"])] = _payload(item.get("payload"))
    edits = listed_edits(pending)
    config = current.call("config.get") or {}
    drafts = listed_drafts(current)
    return {
        "version": str((current.call("app.version") or {}).get("version", "")),
        "tickets": tickets,
        "views": views,
        "panes": panes,
        "focused_pane": pane_data.get("focusedId") if isinstance(pane_data, dict) else None,
        "pending_creates": creates,
        "pending_field_edits": edits,
        "config": config if isinstance(config, dict) else {},
        "drafts": drafts,
    }


def listed_edits(pending):
    """The queued field edits in an answer of offline.list_pending: row id -> the issue and the field. The build
    does not list the value; the cache database and the request that is sent show that one."""
    items = capture.items_of(pending.get("fieldEdits") if isinstance(pending, dict) else None)
    return {str(item["id"]): {"issue": item.get("ticketId"), "field": item.get("fieldId")}
            for item in items if isinstance(item, dict) and "id" in item}


def listed_drafts(current):
    """The drafts the build says it keeps: where each belongs -> its size. The build never returns their text;
    read_drafts takes that from the file. Empty for a build that has no such command."""
    if "draft.list" not in current.tool_names():
        return {}
    # The build reads its drafts file on a worker and refuses the command until that is done.
    data = current.poll("draft.list", {"limit": 200}, lambda answer: isinstance(answer, dict), 60, "the build lists its drafts")
    return {"%s / %s" % (item.get("surface"), item.get("scope")): item.get("textBytes")
            for item in capture.items_of(data) if isinstance(item, dict)}


def read_drafts(machine):
    """The text of every draft in the drafts file, by where it belongs. Empty without a file or a readable one."""
    try:
        with open(os.path.join(machine.user_data, DRAFTS_FILE), "r", encoding="utf-8") as handle:
            rows = json.load(handle)["drafts"]
        return {"%s / %s" % (entry["surface"], entry["scope"]): entry["text"] for entry in rows}
    except (OSError, ValueError, KeyError, TypeError):
        return {}


def save_draft(current):
    """Has the build keep an unsent issue, when it can: the first releases cannot."""
    if "draft.save" not in current.tool_names():
        return
    saved = current.call("draft.save", DRAFT)
    current.row.require("%s: the build keeps a draft" % current.label, isinstance(saved, dict) and saved.get("saved") is True,
                        "it answered %s" % _short(saved))
    sizes = {field: len(text.encode("utf-8")) for field, text in DRAFT.items()}
    listed = listed_drafts(current)
    current.row.require("%s: the build lists the draft it keeps" % current.label,
                        all(listed.get("quickcreate.%s / popup" % field) == size for field, size in sizes.items()),
                        "it lists %s; the texts are %s bytes" % (_short(listed), sizes))


def _payload(value):
    """A queued payload as the build lists it: JSON text or already an object."""
    if isinstance(value, str):
        try:
            return json.loads(value)
        except ValueError:
            return value
    return value


def cache_databases(machine):
    """Every cache database on the machine, newest location first: the user-data directory (current builds),
    then the install directory (the working directory of the builds up to 0.7.0)."""
    return [path for path in (os.path.join(machine.user_data, DB_NAME), os.path.join(machine.install_dir, DB_NAME))
            if os.path.isfile(path)]


def read_database(path, scratch):
    """The queue and ticket rows of one cache database, read from a copy so the file itself is never touched."""
    found = {DB_NAME: ("matrix", path)}
    if os.path.isfile(path + "-wal"):
        found[DB_NAME + "-wal"] = ("matrix", path + "-wal")
    if os.path.exists(scratch):
        shutil.rmtree(scratch)
    copy = capture.copy_database_for_reading(found, scratch)
    connection = sqlite3.connect(copy)
    connection.row_factory = sqlite3.Row
    try:
        tables = [row[0] for row in connection.execute("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name")]
        result = {"path": path, "pending": {}, "dead": {}, "tickets": {}, "keys": set()}
        for table in tables:
            if not table.startswith("pending_"):
                continue
            rows = [dict(row) for row in connection.execute('SELECT * FROM "%s" ORDER BY rowid' % table)]
            result["keys"].update(str(row["backend_key"]) for row in rows if "backend_key" in row)
            result["dead" if table.endswith("_dead") else "pending"][table] = rows
        if "tickets_v2" in tables:
            for backend_key, ticket_id in connection.execute("SELECT backend_key, id FROM tickets_v2"):
                result["tickets"][str(ticket_id)] = str(backend_key)
        return result
    finally:
        connection.close()


# What identifies a queued row and what it will send. `attempts` and `last_error` move every time the
# backend is tried, and `backend_key` is re-keyed once by a current build; both are checked on their own.
ROW_IDENTITY_SKIP = ("attempts", "last_error", "backend_key", "claimed_by", "claimed_at", "state")


def pending_identity(database):
    rows = {}
    for table, entries in database["pending"].items():
        for entry in entries:
            rows["%s#%s" % (table, entry.get("id"))] = {k: v for k, v in entry.items() if k not in ROW_IDENTITY_SKIP}
    return rows


def only_known_columns(rows, before):
    """`rows` without the columns the same row does not have in `before`: a newer build may add one to a table."""
    return {key: {name: value for name, value in entry.items() if name in before[key]} if key in before else entry
            for key, entry in rows.items()}


def dead_count(database):
    return sum(len(entries) for entries in database["dead"].values())


def read_layout(machine):
    """The parts of the saved layout a reset would change: the schema stamp and which windows are docked."""
    stamp = None
    try:
        stamp = capture.read_json(os.path.join(machine.user_data, "smatchet_config.json")).get("layout_schema_version")
    except (OSError, ValueError):
        pass
    docked = set()
    window = None
    try:
        with open(os.path.join(machine.user_data, "imgui.ini"), "r", encoding="utf-8", errors="replace") as handle:
            for line in handle:
                line = line.strip()
                match = re.match(r"^\[Window\]\[(.*)\]$", line)
                if match:
                    window = match.group(1)
                elif line.startswith("["):
                    window = None
                elif window and line.startswith("DockId="):
                    docked.add(window)
    except OSError:
        pass
    return {"layout_schema_version": stamp, "docked": docked}


def user_data_files(machine, stable_only):
    return _tree(machine.user_data, VOLATILE_USER_DATA if stable_only else None)


# --------------------------------------------------------------------------- the steps of a row


def install_build(row, machine, installer, label, expect_version, expect_sha256=None):
    log = os.path.join(row.work, "install-%s.log" % re.sub(r"[^A-Za-z0-9.]+", "-", label))
    if expect_sha256:
        # Older installers and builds have run on this machine since the file was hashed; a changed file is
        # not the candidate, and nothing it shows may count for it.
        row.require("%s: the installer is the file the run began with" % label,
                    os.path.isfile(installer) and capture.sha256_file(installer) == expect_sha256,
                    "%s changed on disk during the run, or is gone" % os.path.basename(installer))
    try:
        code = machine.install(installer, log)
    except (OSError, subprocess.TimeoutExpired) as error:
        row.require("%s installs" % label, False, str(error))
    row.require("%s installs" % label, code == 0, "the installer exited with code %s (log: %s)" % (code, log))
    row.require("%s: Smatchet.exe and unins000.exe are installed" % label,
                os.path.isfile(machine.exe) and os.path.isfile(machine.uninstaller),
                "missing under %s" % machine.install_dir)
    entry = machine.uninstall_entry()
    row.require("%s: the uninstaller is registered for the user" % label,
                bool(entry and entry.get("UninstallString")), "no uninstall registration")
    if expect_version:
        row.check("%s: the registration names version %s" % (label, expect_version),
                  entry.get("DisplayVersion") == expect_version, "it names %r" % entry.get("DisplayVersion"))


def setup_session(row, machine, label, backend, renderer, expect_version, saves_token, needs_drafts=False):
    """Configures the tracker through the build's own config.set. Those keys need a restart, so the build quits.
    `saves_token`: see saves_variable_token. A build that does not save it is given a stored one here."""
    with session(row, machine, label + " setup", renderer) as current:
        version = str((current.call("app.version") or {}).get("version", ""))
        if expect_version:
            row.require("%s reports version %s" % (label, expect_version), version.lstrip("v") == expect_version,
                        "it reports %r" % version)
        draft_commands = [name for name in current.tool_names() if name.startswith("draft.") or name.startswith("drafts.")]
        row.check("%s: no draft command the data set leaves out" % label,
                  not draft_commands or set(draft_commands) == DRAFT_COMMANDS,
                  "this build has the draft commands %s and the data set uses %s; bring upgrade-matrix.py in step"
                  % (", ".join(draft_commands), ", ".join(sorted(DRAFT_COMMANDS))))
        if needs_drafts:
            row.check("%s: the build has the commands that keep a draft" % label, DRAFT_COMMANDS.issubset(draft_commands),
                      "without them no row carries a draft")
        for key, value in (("readOnlyMode", "false"), ("trackerType", "Jira"), ("domain", backend.url),
                           ("email", FIXTURE_EMAIL), ("logMinLevel", "debug")):
            current.call("config.set", {"key": key, "value": value}, confirm=True)
        listed = current.call("config.get") or {}
        for key, value in SETTINGS_OF_NEWER_BUILDS:
            if key in listed:
                current.call("config.set", {"key": key, "value": value}, confirm=True)
        current.quit()
    if not saves_token:
        settings = _read_settings(machine)
        row.require("%s keeps the token it was handed for one run out of its settings file" % label,
                    bool(settings) and not _has_token(settings),
                    "%s %s" % (SETTINGS_FILE, "has a token" if settings else "is missing or not readable"))
        store_token(row, machine, backend)
    return version


def wait_synced(current, backend, at_least=False):
    """Waits until the build lists exactly the stand-in's issues. With `at_least`, until it lists every issue
    the stand-in had when the wait began: for a session in which the build may itself create more."""
    wanted = backend.issue_keys()
    seconds = max(10, int(180 * SETTLE))
    if at_least:
        current.poll("tickets.list_active", {"limit": 200},
                     lambda data: set(wanted) <= set(str(item.get("id")) for item in capture.items_of(data)
                                                     if isinstance(item, dict)),
                     seconds, "the build syncs the tracker's issues")
    else:
        try:
            capture.wait_for_tickets(current.instance, wanted, seconds)
        except capture.CaptureError as error:
            current.row.require("%s: the build syncs the tracker's issues" % current.label, False, str(error))
    current.row.check("%s: the build syncs the tracker's issues" % current.label, True)
    if current.row.token_saved_at is None:
        return
    # A build that has lost its token sends nothing, so nothing is refused, and it lists the issues in its cache as
    # if it had just read them. Only an answered request shows that it still has the token.
    what = "the build reads the tracker with the token that was saved"
    current.poll("tickets.list_active", {"limit": 200}, lambda _: backend.accepted_since(current.mark) > 0, seconds, what,
                 more=lambda: "the tracker answered none of its requests, and refused %d"
                 % len(backend.refused_since(current.mark)))
    current.row.check("%s: %s" % (current.label, what), True)


def wait_replayed(current, backend, mark, count, edit=None):
    """Waits until the tracker received `count` creates since `mark`, and the queued edit to `edit` when there is
    one, AND the build lists an empty queue. The empty list alone proves nothing: a build also answers with it
    while its cache is still opening."""
    seconds = max(4, int(240 * SETTLE))
    current.poll("offline.list_pending", {"limit": 200},
                 lambda data: len(backend.creates_since(mark)) >= count and isinstance(data, dict)
                 and (edit is None or any(request["method"] == "PUT" for request in backend.other_writes_since(mark)))
                 and not capture.items_of(data.get("creates")) and not capture.items_of(data.get("fieldEdits")),
                 seconds, "the tracker receives %d queued create(s)%s and the queue is then empty"
                 % (count, " and the queued field edit" if edit is not None else ""),
                 more=lambda: "the tracker received %d; it answered %d request(s) of this session, and refused %d without "
                 "the user's token" % (len(backend.creates_since(mark)), backend.accepted_since(mark),
                                       len(backend.refused_since(mark))))


def wait_linear_creates(current, backend, mark):
    """Waits until Linear accepted both queued creates and the build lists none any more."""
    current.poll("offline.list_pending", {"limit": 200},
                 lambda data: len(backend.creates_since(mark)) >= len(PENDING_SUMMARIES)
                 and isinstance(data, dict) and not capture.items_of(data.get("creates")),
                 max(4, int(240 * SETTLE)), "Linear accepts the queued creates and the queue is then empty")


def queue_create(current, summary, project=PROJECT_KEY):
    data = current.call("ticket.create", {"projectKey": project, "summary": summary, "offline": True}, confirm=True)
    current.row.require("%s: the build queues %r" % (current.label, summary),
                        isinstance(data, dict) and data.get("queued") is True, "it answered %s" % _short(data))


def wait_fields_read(current, backend):
    """Waits until the tracker has answered this session's request for its field list, before the tracker is taken
    down for an edit. 0.6.9 and 0.7.0 forget the fields when that request fails, and then queue no edit. A build that
    does not ask in every session is not failed here: queue_edit requires the edit itself."""
    deadline = time.time() + max(2.0, 30 * SETTLE)
    while time.time() < deadline:
        if any(request["path"] == recording_jira.FIELDS_PATH and request["status"] == 200
               for request in backend.requests_since(current.mark)):
            time.sleep(SETTLE)  # answered is not yet stored
            return
        time.sleep(0.2)


def queue_edit(current, value):
    """Queues one field edit with the tracker out of reach. A current build queues it with ticket.set_field. 0.6.9
    and 0.7.0 only send with that command: it fails there, with nobody listening, and changes nothing. In those two
    only the grid queues an edit, and debug.grid.edit-burst commits one the way the grid does (later builds keep
    that command and queue nothing with it, so it cannot be the first choice)."""
    # The grid path needs the field's type: without it the build takes the edit for one it cannot queue.
    current.poll("fields.list_available", {"limit": 200},
                 lambda data: any(isinstance(item, dict) and item.get("id") == EDIT_FIELD
                                  for item in capture.items_of(data)),
                 max(4, int(60 * SETTLE)), "the build knows the tracker's fields")
    answer = current.instance.call("ticket.set_field", {"id": EDIT_ISSUE, "field": EDIT_FIELD, "value": value,
                                                        "__confirm": True}, required=False, record=True)
    if not isinstance(answer, dict) or answer.get("queued") is not True:
        current.call("debug.grid.edit-burst", {"count": 1, "field": EDIT_FIELD, "issue": EDIT_ISSUE, "value": value})
    wanted = [{"issue": EDIT_ISSUE, "field": EDIT_FIELD}]
    current.poll("offline.list_pending", {"limit": 200}, lambda data: list(listed_edits(data).values()) == wanted,
                 max(4, int(60 * SETTLE)), "the build queues the edit of %s" % EDIT_ISSUE)


def split_edits(writes, value):
    """(the accepted requests that set the edited field to `value` and nothing else, every other write)."""
    wanted = ("PUT", "%s/%s" % (recording_jira.CREATE_PATH, EDIT_ISSUE), {"fields": {EDIT_FIELD: value}}, 204)
    edits, others = [], []
    for request in writes:
        same = (request["method"], request["path"], request["body"], request["status"]) == wanted
        (edits if same else others).append(request)
    return edits, others


def _has_token(settings, tracker="Jira"):
    """Whether the settings hold a token, encrypted or in plain."""
    return any(settings.get(STORED_TOKENS[tracker][form]) for form in ("encrypted", "plain"))


def _read_settings(machine):
    """The settings file of the build; empty when it is missing or not a JSON object."""
    try:
        return capture.read_json_object(os.path.join(machine.user_data, SETTINGS_FILE))
    except (OSError, ValueError):
        return {}


def store_token(row, machine, backend, tracker="Jira"):
    """Gives a build that does not save the variable's token a stored one: in plain, the form every release reads and
    encrypts when it saves its settings. The other settings in the file stay. No build of the row is handed the
    token after this."""
    settings = dict(_read_settings(machine), **{STORED_TOKENS[tracker]["plain"]: FIXTURE_TOKEN})
    capture.write_json(os.path.join(machine.user_data, SETTINGS_FILE), settings)
    row.token_saved_at = backend.mark()


def check_token_saved(row, machine, label, backend, tracker="Jira"):
    """The build that made the data must have saved its tracker token itself, for the site it is used with. No later
    build of the row is given the token, so what they send shows whether they still have it. The value is never
    printed."""
    stored, settings = STORED_TOKENS[tracker], _read_settings(machine)
    row.require("%s saved the %s with its settings" % (label, stored["name"]), _has_token(settings, tracker),
                "%s has no %s; the rest of the row could not show that an upgrade keeps it" % (SETTINGS_FILE, stored["short"]))
    # Also what shows that the build saved the token store_token wrote: until then it is there in plain.
    row.require("%s saved the %s encrypted only" % (label, stored["name"]),
                bool(settings.get(stored["encrypted"])) and not settings.get(stored["plain"]),
                "%s holds it in plain" % SETTINGS_FILE)
    if tracker == "Jira":  # builds after 0.7.0 note the site a token was saved for, and do not use it for another
        row.require("%s saved the token for the site in use" % label,
                    settings.get("token_site", backend.url) == backend.url,
                    "it is saved for %r and the site is %s" % (settings.get("token_site"), backend.url))
    if row.token_saved_at is None:
        row.token_saved_at = backend.mark()


def check_token_kept(row, backend):
    """No build that had to find the token among its settings sent a request with a wrong one, or without. (One that
    sends no request at all is caught by wait_synced.) Read at the end of the row, however it ended."""
    if row.token_saved_at is None:
        return  # every build so far was handed the token
    refused = backend.refused_since(row.token_saved_at)
    row.check("no request was sent without the user's tracker token", not refused,
              "%d request(s) without it, the first: %s %s" % (len(refused), refused[0]["method"], refused[0]["path"])
              if refused else "")


def create_data(row, machine, label, backend, renderer):
    """Creates the data set with the installed build's own commands. Returns what the build then reports."""
    # 1. Sync, then queue the control create with the tracker out of reach.
    backend.up()
    with session(row, machine, label + " sync", renderer) as current:
        wait_synced(current, backend)
        backend.down()
        queue_create(current, CONTROL_SUMMARY)
        current.quit()
    check_token_saved(row, machine, label, backend)
    # 2. A build replays its queue right after it starts. The control create is the only row, so the request
    #    recorded here is what THIS build sends for a queued create: the reference for the replay check.
    backend.up()
    mark = backend.mark()
    with session(row, machine, label + " data", renderer) as current:
        wait_replayed(current, backend, mark, 1)
        control = backend.creates_since(mark)
        row.require("%s replays its own queued create" % label, len(control) == 1,
                    "the tracker received %d create request(s)" % len(control))
        wait_synced(current, backend)
        # A second pane first, then the view. A new view becomes the active one, and the pane with the focus
        # follows the active view; pane.new gives the new pane the focus. So the new pane ends on the new view
        # and `main` stays on the default one: two panes that differ, which a build that binds every pane to
        # one view at start cannot keep. (No pane.rename: a renamed tab is a label for the session only.)
        current.call("pane.new")
        panes = current.poll("pane.list", {}, lambda data: len(capture.items_of(data)) >= 2 and isinstance(data, dict)
                             and data.get("focusedId") not in (None, "", "main"), 60,
                             "the new pane is listed and has the focus")
        new_pane = str(panes.get("focusedId"))
        view = current.call("view.create", {"name": VIEW_NAME, "jql": VIEW_JQL, "triggerSync": False}) or {}
        view_id = str(view.get("id", ""))

        def bound(data):
            by_id = {str(item.get("id")): item for item in capture.items_of(data) if isinstance(item, dict)}
            return (by_id.get(new_pane, {}).get("viewId") == view_id and "main" in by_id
                    and by_id["main"].get("viewId") not in (None, "", view_id))

        # A build sometimes handles the new pane's focus only after the view was made, which puts that pane, and the
        # active view, back on the view the pane was opened with (#3525, seen with 0.6.9 and 0.7.0). Selecting the view
        # again is then enough. Two panes that differ are wanted here, not a check of that race.
        deadline = time.time() + max(1.0, 10 * SETTLE)
        while not bound(current.instance.call("pane.list", {}, record=False)):
            if time.time() >= deadline:
                print("[%s] note: %s: the new pane went back to its first view; the new view is selected again"
                      % (row.name, label))
                current.call("view.activate", {"id": view_id})
                break
            time.sleep(SETTLE)
        current.poll("pane.list", {}, bound, max(4, int(60 * SETTLE)), "the new pane shows the new view and `main` keeps another view")
        # 3. The writes an upgrade must not lose: queued with the tracker out of reach, so they stay queued.
        wait_fields_read(current, backend)
        backend.down()
        for summary in PENDING_SUMMARIES:
            queue_create(current, summary)
        queue_edit(current, EDIT_VALUE)
        save_draft(current)
        time.sleep(3 * SETTLE)  # a pane change is saved half a second after it happens
        state = read_state(current)
        current.quit()
    check_token_saved(row, machine, label + " data", backend)
    row.require("%s lists the queued creates" % label,
                sorted(_summary_of(payload) for payload in state["pending_creates"].values()) == sorted(PENDING_SUMMARIES),
                "it lists %s" % _short(state["pending_creates"]))
    row.require("%s lists the new view and pane" % label,
                any(view["name"] == VIEW_NAME for view in state["views"].values())
                and state["panes"].get(new_pane, {}).get("viewId") == view_id
                and len(set(pane["viewId"] for pane in state["panes"].values())) >= 2,
                "views %s, panes %s" % (_short(state["views"]), _short(state["panes"])))
    row.require("%s lists the tracker's issues" % label, sorted(state["tickets"]) == backend.issue_keys(),
                "it lists %s" % sorted(state["tickets"]))
    return state, control[0]


def _summary_of(payload):
    if isinstance(payload, dict):
        fields = payload.get("fields")
        if isinstance(fields, dict):
            return fields.get("summary")
    return None


def edit_hooks_script(row, machine, tag, label=None):
    """Appends a line to the Lua hooks script, as the app's Lua console does. Returns the path, or None for a
    release listed in NO_HOOKS_SCRIPT that indeed has none. `label` names a build that has no tag."""
    path = os.path.join(machine.install_dir, "Scripts", "SmatchetHooks.lua")
    if not os.path.isfile(path):
        row.check("%s ships Scripts/SmatchetHooks.lua, or is listed as a release without it" % (label or tag),
                  tag in NO_HOOKS_SCRIPT, "the script is missing and NO_HOOKS_SCRIPT does not name %s" % (tag or label))
        if tag in NO_HOOKS_SCRIPT:
            print("[%s] note: no Lua hooks script to edit (%s)" % (row.name, NO_HOOKS_SCRIPT[tag]))
        return None
    with open(path, "a", encoding="utf-8", newline="\n") as handle:
        handle.write("\n%s\n" % LUA_MARKER)
    return path


def snapshot_disk(row, machine, label):
    databases = [read_database(path, os.path.join(row.work, "db-read")) for path in cache_databases(machine)]
    row.require("%s wrote a cache database" % label, bool(databases),
                "none under %s or %s" % (machine.user_data, machine.install_dir))
    return {"databases": databases, "layout": read_layout(machine), "files": user_data_files(machine, True),
            "drafts": read_drafts(machine)}


def without_sent(state, disk, sent_summaries, edit_sent):
    """A build's reported state and disk snapshot, minus the queued creates whose summary is in `sent_summaries`,
    and minus the queued field edit when `edit_sent`."""
    sent = set(sent_summaries)
    state = dict(state, pending_creates={key: payload for key, payload in state["pending_creates"].items()
                                         if _summary_of(payload) not in sent})
    if edit_sent:
        state["pending_field_edits"] = {}
    databases = []
    for database in disk["databases"]:
        pending = {table: [entry for entry in entries if _summary_of(_payload(entry.get("payload"))) not in sent]
                   for table, entries in database["pending"].items() if not (edit_sent and table == "pending_field_edits")}
        databases.append(dict(database, pending=pending))
    return state, dict(disk, databases=databases)


def queue_database(disk):
    """The database that holds the queued rows (a build has one; after a downgrade two files exist)."""
    with_rows = [database for database in disk["databases"] if pending_identity(database)]
    return (with_rows or disk["databases"])[0]


def check_intact(row, label, before, before_disk, after, after_disk, log_text):
    """`after` is what the newer build reports with the tracker out of reach: only what the upgrade kept."""
    row.equal("%s: every ticket is listed with the same summary and status" % label, before["tickets"], after["tickets"])
    row.equal("%s: every view is listed with the same name, query and fields" % label, before["views"], after["views"])
    row.equal("%s: every pane is listed with the same title and view" % label, before["panes"], after["panes"])
    row.check("%s: the same pane has the focus" % label, before["focused_pane"] == after["focused_pane"],
              "was %r, is %r" % (before["focused_pane"], after["focused_pane"]))
    row.equal("%s: every setting keeps its value" % label, before["config"], after["config"])
    row.equal("%s: every draft is listed with the same size" % label, before["drafts"], after["drafts"])
    row.check("%s: every draft the old build lists was in its drafts file" % label,
              sorted(before["drafts"]) == sorted(before_disk["drafts"]),
              "listed: %s; in the file: %s" % (sorted(before["drafts"]), sorted(before_disk["drafts"])))
    row.equal("%s: every draft is in the drafts file with the same text" % label, before_disk["drafts"], after_disk["drafts"])
    focused_view = after["panes"].get(str(after["focused_pane"]), {}).get("viewId")
    wanted_query = after["views"].get(str(focused_view), {}).get("jql")
    row.check("%s: the stored query is the query of the focused pane's view" % label,
              wanted_query is not None and after["config"].get("jqlQuery") == wanted_query,
              "the setting is %r, the view's query is %r" % (after["config"].get("jqlQuery"), wanted_query))
    row.equal("%s: every queued create is listed with the same payload" % label,
              before["pending_creates"], after["pending_creates"])
    row.check("%s: no queued create was added" % label, len(after["pending_creates"]) == len(before["pending_creates"]),
              "%d before, %d now" % (len(before["pending_creates"]), len(after["pending_creates"])))
    row.check("%s: the queued field edit is listed, for the same issue and field" % label,
              before["pending_field_edits"] == after["pending_field_edits"],
              "was %s, is %s" % (_short(before["pending_field_edits"]), _short(after["pending_field_edits"])))

    old_db = queue_database(before_disk)
    new_db = queue_database(after_disk)
    row.equal("%s: every queued row is in the cache database, unchanged" % label,
              pending_identity(old_db), only_known_columns(pending_identity(new_db), pending_identity(old_db)))
    row.check("%s: no queued row was given up as dead" % label, dead_count(new_db) == dead_count(old_db),
              "%d dead row(s) before, %d now: %s" % (dead_count(old_db), dead_count(new_db), _short(new_db["dead"])))
    # No key at all is possible only where no row is expected (a downgrade after which the old build sent
    # them all); a missing row is caught by the comparison above.
    row.check("%s: every queued row is filed under one tracker key" % label,
              len(new_db["keys"]) == (1 if pending_identity(old_db) or new_db["keys"] else 0),
              "keys: %s" % sorted(new_db["keys"]))
    ticket_keys = set(new_db["tickets"].values())
    row.check("%s: the tickets are filed under the queue's tracker key" % label,
              bool(ticket_keys) and (ticket_keys == new_db["keys"] or not new_db["keys"] and len(ticket_keys) == 1),
              "tickets under %s, queue under %s" % (sorted(ticket_keys), sorted(new_db["keys"])))
    row.equal("%s: every cached ticket is still in the cache database" % label,
              {key: True for key in old_db["tickets"]}, {key: True for key in new_db["tickets"]})

    old_layout, new_layout = before_disk["layout"], after_disk["layout"]
    row.check("%s: the layout version stamp is unchanged" % label,
              old_layout["layout_schema_version"] is not None
              and old_layout["layout_schema_version"] == new_layout["layout_schema_version"],
              "was %r, is %r" % (old_layout["layout_schema_version"], new_layout["layout_schema_version"]))
    lost = sorted(old_layout["docked"] - new_layout["docked"])
    row.check("%s: every docked window is still docked" % label, bool(old_layout["docked"]) and not lost,
              "docked before: %d; no longer docked: %s" % (len(old_layout["docked"]), lost))
    row.check("%s: the build wrote its log" % label, bool(log_text.strip()),
              "the log is empty or missing, so it cannot show whether the layout was reset")
    row.check("%s: the build did not reset the layout" % label, LAYOUT_RESET_LOG not in log_text.lower(),
              "its log says the layout was reset")
    gone = sorted(set(before_disk["files"]) - set(after_disk["files"]))
    row.check("%s: no user-data file is gone" % label, not gone, "gone: %s" % gone)


def offline_session(row, machine, label, backend, renderer, expect_version, ticket_count, known=None):
    """Starts the installed build with the tracker out of reach and reads back what it kept. `known`: the
    exit defect accepted for this build, if it is a published one that has it."""
    backend.down()
    with session(row, machine, label + " offline", renderer) as current:
        # A build opens its cache in the background; give it time to list the rows before reading them. A
        # build that lost rows never lists them all: the wait ends and the comparison below reports it.
        deadline = time.time() + max(2.0, 45 * SETTLE)
        while time.time() < deadline:
            listed = capture.items_of(current.instance.call("tickets.list_active", {"limit": 200}, record=False))
            if len(listed) >= ticket_count:
                break
            time.sleep(1)
        state = read_state(current)
        if expect_version:
            row.check("%s reports version %s" % (label, expect_version), state["version"].lstrip("v") == expect_version,
                      "it reports %r" % state["version"])
        time.sleep(2 * SETTLE)
        current.quit(known)
        return state, current.log_text()


def replay_session(row, machine, label, backend, renderer, control, summaries, kept, edit=EDIT_VALUE):
    """Starts the installed build with the tracker in reach: the queue must replay, each row once, the creates as
    the control request with only the summary replaced. `edit`: the value of the queued field edit, None when none
    is queued. `kept`: what this build listed in its session before. Returns what it lists in this one, for the
    session after."""
    backend.up()
    mark = backend.mark()
    seen = [kept]
    with session(row, machine, label + " replay", renderer) as current:
        wait_replayed(current, backend, mark, len(summaries), edit)
        try:
            seen[0] = _rest_of_replay_session(row, label, current, backend, kept)
        finally:
            # Counted when the session is over, however it ended, so a second, wrong send at any moment of
            # it is seen. The stand-in records a request on its own thread: give the last one time to land.
            current.close()
            time.sleep(SETTLE)
            _check_replayed_creates(row, label, backend.creates_since(mark), control, summaries)
            edits, others = split_edits(backend.other_writes_since(mark), edit)
            if edit is not None:
                row.check("%s: the queued field edit is sent once, with the value that was queued" % label, len(edits) == 1,
                          "sent %d time(s)" % len(edits))
            _check_no_other_writes(row, label + ": the replay", others)
    return seen[0]


def _check_kept_since_quit(row, label, kept, state):
    """What a build lists is read while it runs, and a build saves its views, panes and settings as it quits.
    So each later session of the same build is compared with the one before: a quit that wrote the views file
    empty, or a setting back at its default, leaves every file in place and is seen only by the next start."""
    row.equal("%s: every view is still listed with the same name, query and fields" % label, kept["views"],
              state["views"], what="the last session's")
    row.equal("%s: every pane is still listed with the same title and view" % label, kept["panes"], state["panes"],
              what="the last session's")
    row.check("%s: the same pane still has the focus" % label, kept["focused_pane"] == state["focused_pane"],
              "was %r, is %r" % (kept["focused_pane"], state["focused_pane"]))
    row.equal("%s: every setting still keeps its value" % label, kept["config"], state["config"],
              what="the last session's")
    row.equal("%s: every draft is still listed with the same size" % label, kept["drafts"], state["drafts"],
              what="the last session's")


def second_start(row, machine, label, backend, renderer, kept):
    """The build starts once more, tracker in reach. A create that was delivered must stay delivered: none is
    listed as queued, and none is sent again. (A row put back at shutdown would become a duplicate issue on
    the user's next start.) `kept`: what this build listed in its session before. Returns the tickets it lists."""
    mark = backend.mark()
    with session(row, machine, label + " second start", renderer) as current:
        wait_synced(current, backend, at_least=True)  # not "exactly": a wrong resend adds issues, and is counted below
        time.sleep(8 * SETTLE)  # a replay comes with the first tick
        state = read_state(current)
        row.check("%s: after a second start no create is queued" % label, not state["pending_creates"],
                  "the build lists %s" % _short(state["pending_creates"]))
        row.check("%s: after a second start no field edit is queued" % label, not state["pending_field_edits"],
                  "the build lists %s" % _short(state["pending_field_edits"]))
        shown = (state["tickets"].get(EDIT_ISSUE) or {}).get("summary")
        row.check("%s: after a second start the edited issue is listed with the new summary" % label, shown == EDIT_VALUE,
                  "%s is listed as %s" % (EDIT_ISSUE, _short(shown)))
        _check_kept_since_quit(row, label + ": after the replay session quit", kept, state)
        current.quit()
    time.sleep(SETTLE)
    again = [recording_jira.summary_of(request) for request in backend.creates_since(mark)]
    row.check("%s: a second start sends no create again" % label, not again,
              "%d create request(s) received: %s" % (len(again), _short(again)))
    _check_no_other_writes(row, label + ": a second start", backend.other_writes_since(mark))
    return state["tickets"]


LAYOUT_FILES = ("smatchet_views.json", "smatchet_panes.json")
SETTINGS_FILE = "smatchet_config.json"
# A build encrypts each secret again whenever it saves its settings (ConfigManager_Secrets.cpp), so these
# values differ from save to save with nothing lost. Every other saved setting must stay as it was.
ENCRYPTED_SETTING = re.compile(r"_enc$")


def cached_tickets(row, cache_path):
    """(ticket id -> its cached summary and status, the backend keys they are under), as the cache database at
    `cache_path` holds them right now (tickets_v2 and ticket_field_values_v2, LocalCacheManager_Tickets.cpp).
    Empty without the file or the tables: a cache that cannot show a ticket holds none."""
    if not os.path.isfile(cache_path):
        return {}, []
    scratch = os.path.join(row.work, "db-read")
    if os.path.exists(scratch):
        shutil.rmtree(scratch)
    found = {DB_NAME: ("matrix", cache_path)}
    if os.path.isfile(cache_path + "-wal"):
        found[DB_NAME + "-wal"] = ("matrix", cache_path + "-wal")
    connection = sqlite3.connect(capture.copy_database_for_reading(found, scratch))
    try:
        tables = {name for (name,) in connection.execute("SELECT name FROM sqlite_master WHERE type='table'")}
        if "tickets_v2" not in tables:
            return {}, []
        keys = [key for (key,) in connection.execute("SELECT DISTINCT backend_key FROM tickets_v2 ORDER BY 1")]
        tickets = {str(ticket_id): {"summary": None, "status": None}
                   for (ticket_id,) in connection.execute("SELECT id FROM tickets_v2")}
        if "ticket_field_values_v2" in tables:
            for ticket_id, key, value in connection.execute(
                    "SELECT f.ticket_id, f.field_key, f.field_value FROM ticket_field_values_v2 f JOIN tickets_v2 t "
                    "ON t.backend_key = f.backend_key AND t.id = f.ticket_id "
                    "WHERE f.field_key IN ('summary', 'status')"):
                tickets[str(ticket_id)][key] = value
        return tickets, keys
    finally:
        connection.close()


def saved_layout_files(machine):
    """The bytes of the files a build saves its views, panes and settings in, and the texts of its drafts, as
    they are on disk right now."""
    saved = {DRAFTS_FILE: read_drafts(machine)}
    for name in LAYOUT_FILES + (SETTINGS_FILE,):
        try:
            with open(os.path.join(machine.user_data, name), "rb") as handle:
                saved[name] = handle.read()
        except OSError:
            saved[name] = None
    return saved


def _settings_object(raw):
    """The settings file as key -> value; None when the bytes are not a JSON object."""
    try:
        settings = json.loads(raw.decode("utf-8")) if raw is not None else None
    except ValueError:
        return None
    return settings if isinstance(settings, dict) else None


def _saved_settings(raw):
    """_settings_object without the secrets it encrypts anew at each save."""
    settings = _settings_object(raw)
    if settings is None:
        return None
    return {key: value for key, value in settings.items() if not ENCRYPTED_SETTING.search(key)}


def check_last_quit(row, machine, label, saved_before, cache_path, listed, keys_before):
    """The last session of a row has no session after it to show what its quit saved, so the disk is read
    instead. In that session nothing was changed and nothing was queued: the view and pane files must be the
    bytes they were before it started, every saved setting but the encrypted secrets must have its value, the
    cache must hold the tickets the session listed, and the build's cache database (`cache_path`; an older build's own file
    may still lie beside it) must hold no queued row: a delivered create put back at this quit would be sent
    again on the user's next start."""
    saved_after = saved_layout_files(machine)
    for name in LAYOUT_FILES:
        before, after = saved_before[name], saved_after[name]
        if before is not None and before != after:  # kept for the report's artifact: the detail below is short
            with open(os.path.join(row.work, "%s-before-the-last-session-%s" % (re.sub(r"\W+", "-", label), name)),
                      "wb") as handle:
                handle.write(before)
        row.check("%s: the last quit left %s as it was" % (label, name), before is not None and before == after,
                  "no such file before the session" if before is None else "gone" if after is None else
                  "%d bytes before, %d after; it now starts %s" % (len(before), len(after), _short(
                      after.decode("utf-8", errors="replace"))))
    row.equal("%s: the last quit left every draft in the drafts file with the same text" % label,
              saved_before[DRAFTS_FILE], saved_after[DRAFTS_FILE], what="the last session's")
    settings_before = _saved_settings(saved_before[SETTINGS_FILE])
    settings_after = _saved_settings(saved_after[SETTINGS_FILE])
    row.check("%s: the settings file was readable before the last session" % label, settings_before is not None,
              "%s was missing or not a JSON object" % SETTINGS_FILE)
    if settings_before is not None:
        if settings_after is None:
            row.check("%s: the last quit left every saved setting as it was" % label, False,
                      "%s is gone or no longer a JSON object" % SETTINGS_FILE)
        else:
            row.equal("%s: the last quit left every saved setting as it was" % label, settings_before, settings_after,
                      what="the last session's")
            row.check("%s: the last quit left the tracker token in the settings file" % label,
                      _has_token(_settings_object(saved_after[SETTINGS_FILE])), "%s has no token" % SETTINGS_FILE)
    # The tickets a build can show with the tracker out of reach are its cache. `listed`: what the last
    # session listed, with the tracker in reach. The quit must leave at least those on disk, under the same key.
    row.check("%s: the last session listed tickets" % label, bool(listed), "it listed none")
    cached, keys = cached_tickets(row, cache_path)
    row.equal("%s: the last quit left every listed ticket in the cache, with its summary and status" % label,
              listed, cached, what="the last session's")
    # A build reads its cache by the key of the account it is set up for (LocalCacheManager_Tickets.cpp), so
    # rows moved to another key are rows it can no longer show. `keys_before`: the key before this session.
    # (A cache left with no ticket at all is reported above, once.) One key before: a build re-keys a cache file
    # once (LocalCacheManager_CacheIdentity.cpp); a later change of the key format would need this looked at again.
    row.check("%s: before the last session the cached tickets were under one key" % label, len(keys_before) == 1,
              "they were under %s" % keys_before)
    row.check("%s: after the last quit the cached tickets are under the key they were under" % label,
              set(keys) <= set(keys_before), "they are under %s, and were under %s" % (keys, keys_before))
    disk = snapshot_disk(row, machine, label)
    caches = [database for database in disk["databases"] if database["path"] == cache_path]
    queued = sorted(str(key) for database in caches for key in pending_identity(database))
    row.check("%s: the last quit left no row queued" % label, bool(caches) and not queued,
              "%d row(s) in the cache: %s" % (len(queued), _short(queued)) if caches else "%s is gone" % cache_path)


def _check_no_other_writes(row, label, writes):
    """`writes`: what the tracker received beyond the creates and the field edit that were queued. Nothing else may
    be written: another edit, a delete or a refused create against the stand-in would be a change to the user's
    tracker against the real one."""
    row.check("%s writes nothing to the tracker but what was queued" % label, not writes,
              "%d other request(s): %s" % (len(writes), _short(
                  ["%s %s -> %s" % (request["method"], request["path"], request["status"]) for request in writes])))


def _rest_of_replay_session(row, label, current, backend, kept):
    time.sleep(8 * SETTLE)  # a second, wrong replay would come with the next tick (5 s after a success)
    dry = current.call("offline.prune_dead", {"__dry_run": True}, confirm=True) or {}
    would = dry.get("wouldDo") if isinstance(dry.get("wouldDo"), dict) else dry
    row.check("%s: no queued row was given up as dead" % label,
              would.get("deadCreates") == 0 and would.get("deadFieldEdits") == 0, "the build reports %s" % _short(dry))
    wait_synced(current, backend)
    state = read_state(current)
    _check_kept_since_quit(row, label + ": after the offline session quit", kept, state)
    current.quit()
    return state


def _check_replayed_creates(row, label, sent, control, summaries):
    row.check("%s: each queued create is sent once" % label, len(sent) == len(summaries),
              "%d queued, %d create request(s) received" % (len(summaries), len(sent)))
    row.check("%s: the creates are sent in the order they were queued" % label,
              [recording_jira.summary_of(request) for request in sent] == list(summaries),
              "sent: %s" % _short([recording_jira.summary_of(request) for request in sent]))
    wanted = recording_jira.comparable(control)
    different = [_short(recording_jira.comparable(request)) for request in sent
                 if recording_jira.comparable(request) != wanted]
    row.check("%s: each replayed request equals the one the old build sends" % label, not different,
              "the old build sent %s; the replay sent %s" % (_short(wanted), "; ".join(different)))


@contextlib.contextmanager
def held_exclusively(path):
    """Keeps `path` open so that no other process can open it, as a program that is writing the file may."""
    if os.name != "nt":
        import fcntl
        with open(path, "rb") as handle:  # the stub's uninstaller asks for the same lock
            fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
            yield
        return
    import ctypes
    from ctypes import wintypes
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID, wintypes.DWORD,
                                     wintypes.DWORD, wintypes.HANDLE]
    kernel32.CreateFileW.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    generic_read, share_nothing, open_existing = 0x80000000, 0, 3
    sharing_violation = 32
    for attempt in range(10):  # a virus scanner or the indexer may have the file open for a moment
        handle = kernel32.CreateFileW(path, generic_read, share_nothing, None, open_existing, 0, None)
        if handle != wintypes.HANDLE(-1).value:
            break
        error = ctypes.get_last_error()
        if error != sharing_violation or attempt == 9:
            raise ctypes.WinError(error)
        time.sleep(0.5)
    try:
        yield
    finally:
        kernel32.CloseHandle(handle)


def check_refused_uninstall(row, machine, label, script):
    """The uninstaller cannot protect a script another program holds. It must then stop before it removes
    anything and say that it failed; the user can close the program and uninstall again."""
    before = _tree(machine.install_dir)
    with held_exclusively(script):
        row.require("%s: the uninstaller runs while a script is held" % label, machine.uninstall(must_refuse=True),
                    "no uninstaller is registered")
    row.check("%s: an uninstall that cannot protect a script exits with an error" % label,
              machine.uninstaller_exit_code not in (None, 0), "it exited with code %s" % machine.uninstaller_exit_code)
    row.check("%s: the refused uninstall ended" % label, not machine.uninstaller_still_running, "it is still running")
    after = _tree(machine.install_dir)
    changed = sorted(name for name in set(before) | set(after) if before.get(name) != after.get(name))
    row.check("%s: the refused uninstall removed and changed nothing" % label, not changed,
              "gone or changed: %s" % changed[:20])
    row.require("%s: Smatchet can still be uninstalled after the refusal" % label,
                machine.uninstall_entry() is not None and os.path.isfile(machine.uninstaller),
                "the registration or unins000.exe is gone")


def uninstall_and_check(row, machine, label, installer_files, removable_scripts=frozenset()):
    """Runs the registered uninstaller. It must remove the program and leave the user's data."""
    data_before = user_data_files(machine, False)
    install_before = _tree(machine.install_dir)
    own_before = {name: digest for name, digest in install_before.items() if name not in installer_files}
    row.require("%s: the uninstaller runs" % label, machine.uninstall(), "no uninstaller is registered")
    row.check("%s: the uninstaller exits with code 0" % label, machine.uninstaller_exit_code == 0,
              "it exited with code %s" % machine.uninstaller_exit_code)
    row.check("%s: the uninstaller ended" % label, not machine.uninstaller_still_running,
              "its second phase was still running when the wait for it ran out")
    row.check("%s: the uninstall registration is gone" % label, machine.uninstall_entry() is None, "it is still there")
    row.check("%s: Smatchet.exe and unins000.exe are gone" % label,
              not os.path.exists(machine.exe) and not os.path.exists(machine.uninstaller), "still on disk")
    row.check("%s: the Start Menu shortcut is gone" % label, not os.path.exists(machine.shortcut), machine.shortcut)
    install_after = _tree(machine.install_dir)
    # The Lua scripts are the user's to edit, and the installer leaves them on purpose (SmatchetStandalone.iss).
    left = sorted(name for name in install_after if name in installer_files and not LUA_SCRIPT.match(name))
    row.check("%s: no installed program file is left" % label, not left, "left: %s" % left[:20])
    row.equal("%s: files the app wrote beside the program are left untouched" % label, own_before,
              {name: digest for name, digest in install_after.items() if name in own_before}, what="the user's")
    scripts_before = {name: digest for name, digest in install_before.items() if LUA_SCRIPT.match(name)}
    scripts_after = {name: digest for name, digest in install_after.items() if LUA_SCRIPT.match(name)}
    # Empty for a new candidate: it must leave every script, whichever release installed it.
    gone = sorted(name for name in scripts_before if name not in scripts_after and name in removable_scripts)
    if gone:
        print("[%s] note: %s: the uninstaller removed %s, a known defect of that published release (#3449)"
              % (row.name, label, gone))
    scripts_before = {name: digest for name, digest in scripts_before.items() if name not in gone}
    row.equal("%s: the Lua scripts are left untouched" % label, scripts_before, scripts_after, what="the user's")
    data_after = user_data_files(machine, False)
    row.equal("%s: every user-data file is left untouched" % label, data_before, data_after, what="the user's")
    row.check("%s: the user-data directory holds data" % label, bool(data_before), "it was empty before the uninstall")


# --------------------------------------------------------------------------- rows


def upgrade_row(row, machine, options, old_tag, old_installer):
    old_version = old_tag.lstrip("v")
    backend = row.tracker = recording_jira.RecordingJira(os.path.join(row.work, "tracker-requests.jsonl"))
    try:
        left = machine.wipe()
        row.require("the machine is clean before the row", not left, "a previous install left: %s" % ", ".join(left))
        install_build(row, machine, old_installer, old_tag, old_version)
        installer_files = machine.installed_files()
        logged_scripts = (set(name for name in installer_files if LUA_SCRIPT.match(name))
                          if _version_tuple(old_tag) <= INSTALLER_OWNS_SCRIPTS_UP_TO else set())
        old_exe = capture.sha256_file(machine.exe)
        setup_session(row, machine, old_tag, backend, options.renderer, old_version,
                      saves_variable_token(options, old_tag, False))
        before, control = create_data(row, machine, old_tag, backend, options.renderer)
        options.settings_of[old_tag] = frozenset(before["config"])
        hooks = edit_hooks_script(row, machine, old_tag)
        hooks_hash = capture.sha256_file(hooks) if hooks else None
        before_disk = snapshot_disk(row, machine, old_tag)

        # What the candidate's installer adds is what is new after it ran; a file a build wrote beside the
        # program (the old builds' cache) was there before and stays the user's.
        present = machine.installed_files()
        install_build(row, machine, options.candidate_installer, "the candidate", options.candidate_version,
                      options.candidate_sha256)
        installer_files |= machine.installed_files() - present
        row.check("the candidate replaced Smatchet.exe", capture.sha256_file(machine.exe) != old_exe,
                  "the exe is the old one")
        if hooks:
            with open(hooks, "r", encoding="utf-8", errors="replace") as handle:
                row.check("the upgrade kept the user's edit to Scripts/SmatchetHooks.lua", LUA_MARKER in handle.read(),
                          "the installer replaced the file")
            row.check("the upgrade left Scripts/SmatchetHooks.lua as the user had it",
                      capture.sha256_file(hooks) == hooks_hash, "the installer changed the file around the edit")
            hooks_hash = capture.sha256_file(hooks)  # the later check is about the sessions, not the installer

        label = "%s -> candidate" % old_tag
        after, log_text = offline_session(row, machine, "candidate", backend, options.renderer, options.candidate_version,
                                          len(before["tickets"]),
                                          known_exit_defect(options, options.candidate_tag, True))
        after_disk = snapshot_disk(row, machine, "the candidate")
        check_intact(row, label, before, before_disk, after, after_disk, log_text)
        replayed = replay_session(row, machine, "candidate", backend, options.renderer, control, PENDING_SUMMARIES, after)
        saved, cache_path = saved_layout_files(machine), queue_database(after_disk)["path"]
        keys = cached_tickets(row, cache_path)[1]
        listed = second_start(row, machine, "candidate", backend, options.renderer, replayed)
        check_last_quit(row, machine, "candidate", saved, cache_path, listed, keys)
        if hooks:  # three sessions of the candidate have run since the upgrade
            row.check("the candidate left Scripts/SmatchetHooks.lua as the user had it",
                      os.path.isfile(hooks) and capture.sha256_file(hooks) == hooks_hash,
                      "the file changed while the candidate ran")
        if removes_logged_scripts(options):
            print("[%s] note: %s has the uninstaller of #3449; its protection of the scripts is not checked"
                  % (row.name, options.candidate_tag))
            uninstall_and_check(row, machine, label, installer_files, logged_scripts)
        else:
            check_refused_uninstall(row, machine, label,
                                    os.path.join(machine.install_dir, "Scripts", "SmatchetHooks.lua"))
            uninstall_and_check(row, machine, label, installer_files)
        row.finished = True
    finally:
        backend.close()
        check_token_kept(row, backend)
        _keep_evidence(row, machine)


def check_settings_file(row, label, before, after):
    """Every setting the candidate had saved is still in the settings file after the older build's sessions, those
    the older build does not have included. By name only: the older build may write its own settings. The value of
    the candidate's settings is compared once the candidate is back."""
    gone = sorted(set(before or {}) - set(after or {}))
    row.check("%s: every setting the candidate saved is still in the settings file" % label, bool(before) and not gone,
              "gone: %s" % ", ".join(gone) if before else "the candidate left no readable settings file")


def settings_known_to(row, options, old_tag, settings):
    """`settings` of the candidate without those the older build does not have: it cannot list them. Which ones it
    has is what it listed itself, on its own data, in its upgrade row; when that row did not get so far, nothing is
    left out. That the older build keeps them is what check_settings_file and the comparison after the candidate
    is back are for."""
    known = options.settings_of.get(old_tag)
    if not known:
        return settings
    newer = sorted(set(settings) - known)
    if newer:
        print("[%s] note: %s does not have the candidate's setting(s) %s" % (row.name, old_tag, ", ".join(newer)))
    return {key: value for key, value in settings.items() if key in known}


def downgrade_row(row, machine, options, old_tag, old_installer):
    """The candidate creates the data, the newest published release is installed over it, then the candidate
    again. The old build must run, show what it can read, and destroy nothing."""
    old_version = old_tag.lstrip("v")
    backend = row.tracker = recording_jira.RecordingJira(os.path.join(row.work, "tracker-requests.jsonl"))
    try:
        left = machine.wipe()
        row.require("the machine is clean before the row", not left, "a previous install left: %s" % ", ".join(left))
        install_build(row, machine, options.candidate_installer, "the candidate", options.candidate_version,
                      options.candidate_sha256)
        setup_session(row, machine, "candidate", backend, options.renderer, options.candidate_version,
                      saves_variable_token(options, options.candidate_tag, True),
                      needs_drafts=not options.candidate_is_published)
        before, control = create_data(row, machine, "candidate", backend, options.renderer)
        hooks = edit_hooks_script(row, machine, options.candidate_tag, "the candidate")
        hooks_hash = capture.sha256_file(hooks) if hooks else None
        before_disk = snapshot_disk(row, machine, "the candidate")
        queue_before = queue_database(before_disk)
        saved_before = _saved_settings(saved_layout_files(machine)[SETTINGS_FILE])

        install_build(row, machine, old_installer, "%s over the candidate" % old_tag, old_version)
        label = "candidate -> %s" % old_tag
        old_state, _ = offline_session(row, machine, old_tag, backend, options.renderer, old_version, 0,
                                       known_exit_defect(options, old_tag, False))
        row.equal("%s: every view is listed with the same name, query and fields" % label, before["views"], old_state["views"],
                  what="the candidate's")
        row.equal("%s: every pane is listed with the same title and view" % label, before["panes"], old_state["panes"],
                  what="the candidate's")
        row.equal("%s: every setting keeps its value" % label, settings_known_to(row, options, old_tag, before["config"]),
                  old_state["config"], what="the candidate's")
        backend.up()
        # Marked before the build starts: a build replays what it finds right after it starts. A build that
        # keeps its cache elsewhere does not see the candidate's queue and sends nothing. One that shares the
        # cache file may send the queue, which is as right as leaving it: each create must then be sent once,
        # unchanged, and only the rest may still be queued.
        mark = backend.mark()
        with session(row, machine, old_tag + " online", options.renderer) as current:
            wait_synced(current, backend, at_least=True)
            time.sleep(12 * SETTLE)  # a replay, if this build does one, starts with its first frame
            current.quit()
        time.sleep(SETTLE)  # the stand-in records a request on its own thread
        edits_by_old, others = split_edits(backend.other_writes_since(mark), EDIT_VALUE)
        _check_no_other_writes(row, "%s: the old build's online session" % label, others)
        row.check("%s: the old build did not send the candidate's queued field edit twice" % label, len(edits_by_old) <= 1,
                  "sent %d times" % len(edits_by_old))
        sent_by_old = backend.creates_since(mark)
        already_sent = [recording_jira.summary_of(request) for request in sent_by_old]
        wanted = recording_jira.comparable(control)
        different = [_short(recording_jira.comparable(request)) for request in sent_by_old
                     if recording_jira.comparable(request) != wanted]
        row.check("%s: a create the old build sends equals the one the candidate sends" % label, not different,
                  "the candidate sent %s; the old build sent %s" % (_short(wanted), "; ".join(different)))
        row.check("%s: the old build sends only creates that were queued" % label,
                  all(summary in PENDING_SUMMARIES for summary in already_sent), "sent: %s" % _short(already_sent))
        row.check("%s: the old build sent none of the candidate's queued creates twice" % label,
                  len(already_sent) == len(set(already_sent)), "sent: %s" % _short(already_sent))
        # From here on the expectation is the candidate's data without the changes the old build delivered.
        expected, expected_disk = without_sent(before, before_disk, already_sent, bool(edits_by_old))
        queue_expected = queue_database(expected_disk)

        # A build that sends the edit reads its issues at the same moment, so its cache may still hold the summary from
        # before the edit. The candidate must then list that one while offline, and the new one after the next sync
        # (second_start). Only the tracker's own first summary is excused.
        first_summary = recording_jira.SEED_ISSUES[0][0]
        cached_by_old = cached_tickets(row, queue_before["path"])[0].get(EDIT_ISSUE) or {}
        if edits_by_old and cached_by_old.get("summary") == first_summary and EDIT_ISSUE in expected["tickets"]:
            print("[%s] note: %s sent the queued edit after it had read its issues; the next sync must show it"
                  % (row.name, old_tag))
            edited = dict(expected["tickets"][EDIT_ISSUE], summary=first_summary)
            expected = dict(expected, tickets=dict(expected["tickets"], **{EDIT_ISSUE: edited}))

        mid_disk = snapshot_disk(row, machine, old_tag)
        survivors = [database for database in mid_disk["databases"] if database["path"] == queue_before["path"]]
        row.require("%s: the candidate's cache database is still there" % label, bool(survivors),
                    "%s is gone" % queue_before["path"])
        row.equal("%s: every queued row the old build did not send is in the candidate's cache database, unchanged"
                  % label, pending_identity(queue_expected), pending_identity(survivors[0]), what="the candidate's")
        row.check("%s: no queued row was added to the candidate's cache database" % label,
                  len(pending_identity(survivors[0])) == len(pending_identity(queue_expected)),
                  "%d expected, %d there" % (len(pending_identity(queue_expected)), len(pending_identity(survivors[0]))))
        row.check("%s: no queued row was given up as dead" % label, dead_count(survivors[0]) == dead_count(queue_before),
                  "%d dead row(s) before, %d now" % (dead_count(queue_before), dead_count(survivors[0])))
        row.equal("%s: every draft is in the drafts file with the same text" % label, before_disk["drafts"], mid_disk["drafts"],
                  what="the candidate's")
        gone = sorted(set(before_disk["files"]) - set(mid_disk["files"]))
        row.check("%s: no user-data file is gone" % label, not gone, "gone: %s" % gone)
        check_settings_file(row, label, saved_before, _saved_settings(saved_layout_files(machine)[SETTINGS_FILE]))

        if hooks:
            hooks_hash = _hooks_after_old_build(row, label, hooks, hooks_hash, old_tag)
        install_build(row, machine, options.candidate_installer, "the candidate again", options.candidate_version,
                      options.candidate_sha256)
        label = "candidate -> %s -> candidate" % old_tag
        if hooks and hooks_hash:
            row.check("%s: the candidate's installer left Scripts/SmatchetHooks.lua as it found it" % label,
                      os.path.isfile(hooks) and capture.sha256_file(hooks) == hooks_hash,
                      "the installer changed or removed the file")
            hooks_hash = capture.sha256_file(hooks) if os.path.isfile(hooks) else None
        after, log_text = offline_session(row, machine, "candidate again", backend, options.renderer,
                                          options.candidate_version, len(before["tickets"]),
                                          known_exit_defect(options, options.candidate_tag, True))
        after_disk = snapshot_disk(row, machine, "the candidate")
        remaining = tuple(summary for summary in PENDING_SUMMARIES if summary not in already_sent)
        check_intact(row, label, expected, expected_disk, after, after_disk, log_text)
        replayed = replay_session(row, machine, "candidate again", backend, options.renderer, control, remaining, after,
                                  None if edits_by_old else EDIT_VALUE)
        saved, keys = saved_layout_files(machine), cached_tickets(row, queue_before["path"])[1]
        listed = second_start(row, machine, "candidate again", backend, options.renderer, replayed)
        check_last_quit(row, machine, "candidate again", saved, queue_before["path"], listed, keys)
        if hooks and hooks_hash:  # three sessions of the candidate have run since it was installed again
            row.check("%s: the candidate left Scripts/SmatchetHooks.lua as it found it" % label,
                      os.path.isfile(hooks) and capture.sha256_file(hooks) == hooks_hash,
                      "the file changed while the candidate ran")
        row.finished = True
    finally:
        backend.close()
        check_token_kept(row, backend)
        _keep_evidence(row, machine)


ROLLBACK_SUMMARIES = ("Upgrade matrix rollback create one", "Upgrade matrix rollback create two \u2014 \u00e9\u00f1\u00fc \u65e5\u672c")


def _require_version(row, current, label, version):
    """A rollback row is about the old build: it must not pass on what another exe did."""
    reported = str((current.call("app.version") or {}).get("version", ""))
    row.require("%s reports version %s" % (label, version), reported.lstrip("v") == version, "it reports %r" % reported)


def rollback_delivered_row(row, machine, options, old_tag, old_installer):
    """The old build queues changes offline, the candidate delivers them, and the user goes back to the old
    build and starts it with the tracker in reach: the tracker must get none of them a second time (#3454). The old
    build still works as a build: a create queued now is delivered, once. It leaves the candidate's cache as it
    was, and the candidate installed once more, as the next update does, sends nothing."""
    old_version = old_tag.lstrip("v")
    backend = row.tracker = recording_jira.RecordingJira(os.path.join(row.work, "tracker-requests.jsonl"))
    try:
        left = machine.wipe()
        row.require("the machine is clean before the row", not left, "a previous install left: %s" % ", ".join(left))
        install_build(row, machine, old_installer, old_tag, old_version)
        setup_session(row, machine, old_tag, backend, options.renderer, old_version,
                      saves_variable_token(options, old_tag, False))
        before, control = create_data(row, machine, old_tag, backend, options.renderer)
        install_build(row, machine, options.candidate_installer, "the candidate", options.candidate_version,
                      options.candidate_sha256)
        after, _ = offline_session(row, machine, "candidate", backend, options.renderer, options.candidate_version,
                                   len(before["tickets"]), known_exit_defect(options, options.candidate_tag, True))
        # Checks that each queued create reached the tracker once: what follows must add none.
        replay_session(row, machine, "candidate", backend, options.renderer, control, PENDING_SUMMARIES, after)
        newer = queue_database(snapshot_disk(row, machine, "the candidate"))

        install_build(row, machine, old_installer, "%s again" % old_tag, old_version)
        label = "%s -> candidate -> %s" % (old_tag, old_tag)
        mark = backend.mark()  # before the start: a build replays its queue with its first tick
        with session(row, machine, old_tag + " again online", options.renderer) as current:
            _require_version(row, current, old_tag + " again", old_version)
            wait_synced(current, backend, at_least=True)
            time.sleep(12 * SETTLE)
            again = [recording_jira.summary_of(request) for request in backend.creates_since(mark)]
            row.check("%s: the old build sends no create the candidate had delivered" % label, not again,
                      "%d create request(s) received a second time: %s" % (len(again), _short(again)))
            _check_no_other_writes(row, "%s: the old build's online session" % label, backend.other_writes_since(mark))
            # Queued as a user on the way back would, and in reach again before the build quits.
            mark = backend.mark()
            backend.down()
            queue_create(current, ROLLBACK_SUMMARIES[0])
            backend.up()
            current.quit()
        with session(row, machine, old_tag + " again replay", options.renderer) as current:
            wait_replayed(current, backend, mark, 1)
            time.sleep(8 * SETTLE)  # a second, wrong replay would come with the next tick
            current.quit()
        time.sleep(SETTLE)  # the stand-in records a request on its own thread
        sent = backend.creates_since(mark)
        row.check("%s: a create queued in the old build now is sent once, as before the update" % label,
                  [recording_jira.summary_of(request) for request in sent] == [ROLLBACK_SUMMARIES[0]]
                  and recording_jira.comparable(sent[0]) == recording_jira.comparable(control),
                  "sent: %s" % _short([request["body"] for request in sent]))
        _check_no_other_writes(row, "%s: the old build's replay" % label, backend.other_writes_since(mark))
        # Compared by what it holds, not by its bytes: a later release may keep its cache in the same file.
        kept = [database for database in snapshot_disk(row, machine, old_tag)["databases"]
                if database["path"] == newer["path"]]
        lost = sorted(set(newer["tickets"]) - set(kept[0]["tickets"])) if kept else sorted(newer["tickets"])
        row.check("%s: the candidate's cache holds what the candidate left in it" % label,
                  bool(kept) and not lost and pending_identity(kept[0]) == pending_identity(newer)
                  and dead_count(kept[0]) == dead_count(newer),
                  "tickets gone: %s; queued rows: %s; dead rows: %d before, %d now"
                  % (lost, _short(pending_identity(kept[0])), dead_count(newer), dead_count(kept[0])) if kept
                  else "%s is gone" % newer["path"])

        install_build(row, machine, options.candidate_installer, "the candidate once more", options.candidate_version,
                      options.candidate_sha256)
        label = "%s -> candidate -> %s -> candidate" % (old_tag, old_tag)
        mark = backend.mark()
        with session(row, machine, "candidate once more online", options.renderer) as current:
            wait_synced(current, backend, at_least=True)
            time.sleep(12 * SETTLE)
            current.quit()
        time.sleep(SETTLE)
        again = [recording_jira.summary_of(request) for request in backend.creates_since(mark)]
        row.check("%s: the candidate sends no create again" % label, not again,
                  "%d create request(s) received: %s" % (len(again), _short(again)))
        _check_no_other_writes(row, "%s: the candidate's online session" % label, backend.other_writes_since(mark))
        row.finished = True
    finally:
        backend.close()
        check_token_kept(row, backend)
        _keep_evidence(row, machine)


def _comparable(text):
    return text.replace("\\", "/").lower()


def name_in_log(path):
    """How the log of a build after 0.7.0 names `path`, as _comparable text: [user] stands for the folder below `Users`
    or `home`, which is the user's name (#3612). The name itself in the log is a defect, so it is not accepted.
    A profile folder elsewhere (D:/profiles/<name>/AppData) is hidden in the log too and not known here: the row fails."""
    return re.sub(r"(/(?:users|home)/)[^/]+(?=/)", r"\1[user]", _comparable(path))


def older_caches_in_log(log_text):
    """What a log says of older cache files: each file as the log spells it, and the number of changes it counts
    there. Nothing else of the line, for a failure that is printed in a public job log."""
    found = re.findall(r"older cache '([^'\n]*)'(?:[^\n]*?\bholds (-?\d+) queued change)?", log_text)
    return "; ".join("%s: %s" % (name, count or "no count") for name, count in found) or "nothing"


def rollback_queued_row(row, machine, options, old_tag, old_installer):
    """The user upgrades, goes back to the old build, queues creates and a field edit there offline, and installs
    the candidate again: it must list those changes, or say where they are (#3460)."""
    old_version = old_tag.lstrip("v")
    backend = row.tracker = recording_jira.RecordingJira(os.path.join(row.work, "tracker-requests.jsonl"))
    try:
        left = machine.wipe()
        row.require("the machine is clean before the row", not left, "a previous install left: %s" % ", ".join(left))
        install_build(row, machine, old_installer, old_tag, old_version)
        setup_session(row, machine, old_tag, backend, options.renderer, old_version,
                      saves_variable_token(options, old_tag, False))
        with session(row, machine, old_tag + " sync", options.renderer) as current:
            wait_synced(current, backend)
            current.quit()
        check_token_saved(row, machine, old_tag, backend)
        install_build(row, machine, options.candidate_installer, "the candidate", options.candidate_version,
                      options.candidate_sha256)
        with session(row, machine, "candidate sync", options.renderer) as current:
            wait_synced(current, backend)
            current.quit()

        install_build(row, machine, old_installer, "%s again" % old_tag, old_version)
        with session(row, machine, old_tag + " again", options.renderer) as current:
            _require_version(row, current, old_tag + " again", old_version)
            wait_synced(current, backend)
            wait_fields_read(current, backend)
            backend.down()
            for summary in ROLLBACK_SUMMARIES:
                queue_create(current, summary)
            queue_edit(current, ROLLBACK_EDIT_VALUE)
            state = read_state(current)
            current.quit(known_exit_defect(options, old_tag, False))
        row.require("%s again lists the creates it queued" % old_tag,
                    sorted(_summary_of(payload) for payload in state["pending_creates"].values())
                    == sorted(ROLLBACK_SUMMARIES), "it lists %s" % _short(state["pending_creates"]))
        disk = snapshot_disk(row, machine, old_tag + " again")
        older = queue_database(disk)["path"]

        install_build(row, machine, options.candidate_installer, "the candidate again", options.candidate_version,
                      options.candidate_sha256)
        label = "%s -> candidate -> %s -> candidate" % (old_tag, old_tag)
        after, log_text = offline_session(row, machine, "candidate again", backend, options.renderer,
                                          options.candidate_version, len(state["tickets"]),
                                          known_exit_defect(options, options.candidate_tag, True))
        listed = [_summary_of(payload) for payload in after["pending_creates"].values()]
        # No command reports the notice Preferences shows for another cache file. The log line written together
        # with it (LocalCacheManager::FindOlderQueues) is what a build can be held to here: it must name the file
        # and count every change queued there. A line that only mentions the file says nothing to the user.
        name = name_in_log(older)  # no row of this kind reads the log of a build up to 0.7.0
        counted = re.compile(r"\blevel=(info|warn|error)\b.*\bholds %d queued change" % (len(ROLLBACK_SUMMARIES) + 1))
        said = [line.strip() for line in log_text.splitlines()
                if name in _comparable(line) and counted.search(line)]
        edits = list(after["pending_field_edits"].values())
        found = (all(listed.count(summary) == 1 for summary in ROLLBACK_SUMMARIES)
                 and edits == list(state["pending_field_edits"].values()))
        print("[%s] note: the candidate lists %s and %d field edit(s); its log reports the changes in the older cache "
              "file (%s) in %d line(s): %s" % (row.name, _short(listed), len(edits), older, len(said), _short(said)))
        row.check("%s: the changes queued during the rollback are listed, or the user is told of the older cache file"
                  % label, found or bool(said), "queued in %s; the candidate lists %s and %d field edit(s), and its log "
                  "does not report them (it says of older cache files: %s)"
                  % (older, _short(listed), len(edits), older_caches_in_log(log_text)))
        mark = backend.mark()
        backend.up()
        with session(row, machine, "candidate again online", options.renderer) as current:
            wait_synced(current, backend, at_least=True)
            time.sleep(12 * SETTLE)
            current.quit()
        time.sleep(SETTLE)
        sent = [recording_jira.summary_of(request) for request in backend.creates_since(mark)]
        row.check("%s: the candidate sends each create it listed once, and no other" % label,
                  sorted(sent) == sorted(listed), "it listed %s and sent %s" % (_short(listed), _short(sent)))
        sent_edits, others = split_edits(backend.other_writes_since(mark), ROLLBACK_EDIT_VALUE)
        row.check("%s: the candidate sends the field edit once if it listed it, and not otherwise" % label,
                  len(sent_edits) == len(edits), "it listed %d and sent %d" % (len(edits), len(sent_edits)))
        _check_no_other_writes(row, "%s: the candidate's online session" % label, others)
        row.finished = True
    finally:
        backend.close()
        check_token_kept(row, backend)
        _keep_evidence(row, machine)


def _linear_requests(backend, mark, root):
    """The requests since `mark` whose GraphQL document asks for the field or operation `root`, whatever the
    stand-in answered: the real tracker might accept a write it refused."""
    found = []
    for request in backend.requests_since(mark):
        document = str((request["body"] if isinstance(request["body"], dict) else {}).get("query"))
        if re.search(r"\b%s\b" % root, document):
            found.append(request)
    return found


def _wait_linear_account(current, backend):
    """Waits until a build that has no account in its settings yet has asked whose API key it uses. Before the answer
    it can neither name an account in what it queues nor compare one, so what it holds then proves nothing."""
    deadline = time.time() + max(4.0, 60 * SETTLE)
    while time.time() < deadline and not _linear_requests(backend, current.mark, "viewer"):
        time.sleep(0.2)
    current.row.require("%s: the build asks Linear whose API key it uses" % current.label,
                        bool(_linear_requests(backend, current.mark, "viewer")), "no request asked for the viewer")


def linear_row(row, machine, options, old_tag, old_installer):
    """The old build queues two creates for Linear offline and the candidate is installed over it. A release that
    names no account in a queued change leaves rows the candidate must keep, hold and report as held, with nothing
    sent. The creates of a later release must be sent, once and in order. No field edit: 0.6.9 and 0.7.0 look the
    issue up first, fail with the tracker out of reach, and queue none for Linear."""
    old_version = old_tag.lstrip("v")
    names_account = old_tag not in RELEASES_WITHOUT_LINEAR_ACCOUNT
    team = differential_linear.TEAM
    backend = row.tracker = differential_linear.DifferentialLinear(
        os.path.join(row.work, "tracker-requests.jsonl"), recording_jira.free_port(), FIXTURE_TOKEN)
    try:
        left = machine.wipe()
        row.require("the machine is clean before the row", not left, "a previous install left: %s" % ", ".join(left))
        install_build(row, machine, old_installer, old_tag, old_version)
        # config.set takes no Linear key, so the build starts with a settings file that holds them.
        os.makedirs(machine.user_data, exist_ok=True)
        settings = {"read_only_mode": False, "tracker_type": "Linear", "linear_base_url": backend.address,
                    "linear_team_key": team["key"], "linear_team_id": team["id"], "log_min_level": "debug"}
        saves_key = saves_variable_token(options, old_tag, False)
        if not saves_key:  # a later release takes a key without this list for one an older version had saved
            settings["linear_accounts"] = []
        capture.write_json(os.path.join(machine.user_data, SETTINGS_FILE), settings)
        if not saves_key:
            store_token(row, machine, backend, "Linear")
        with session(row, machine, old_tag + " Linear", options.renderer) as current:
            _require_version(row, current, old_tag, old_version)
            wait_synced(current, backend)
            if names_account:
                _wait_linear_account(current, backend)
                time.sleep(4 * SETTLE)  # answered is not yet stored
            backend.down()
            for summary in PENDING_SUMMARIES:
                queue_create(current, summary, team["key"])
            before = read_state(current)
            current.quit(known_exit_defect(options, old_tag, False))
        row.require("%s lists the creates it queued for Linear" % old_tag,
                    sorted(_summary_of(payload) for payload in before["pending_creates"].values())
                    == sorted(PENDING_SUMMARIES), "it lists %s" % _short(before["pending_creates"]))
        check_token_saved(row, machine, old_tag, backend, "Linear")
        queued = pending_identity(queue_database(snapshot_disk(row, machine, old_tag)))

        install_build(row, machine, options.candidate_installer, "the candidate", options.candidate_version,
                      options.candidate_sha256)
        label = "%s -> candidate, Linear" % old_tag
        known = known_exit_defect(options, options.candidate_tag, True)
        after, _ = offline_session(row, machine, "candidate", backend, options.renderer, options.candidate_version,
                                   len(before["tickets"]), known)
        row.equal("%s: every ticket is listed with the same summary and status" % label, before["tickets"], after["tickets"])

        def check_listed(when, listed):
            row.equal("%s: %s every queued create is listed unchanged" % (label, when), before["pending_creates"], listed)
            row.check("%s: %s no queued create was added to the list" % (label, when),
                      len(listed) == len(before["pending_creates"]), "it lists %s" % _short(listed))

        def check_kept(when):
            """No command and no listing shows a row the build set aside, so the cache database is read as well."""
            database = queue_database(snapshot_disk(row, machine, "the candidate"))
            row.equal("%s: %s every queued create is in the cache database, unchanged" % (label, when), queued,
                      only_known_columns(pending_identity(database), queued))
            row.check("%s: %s no queued row was added to the cache database" % (label, when),
                      len(pending_identity(database)) == len(queued), "%d before, %d now"
                      % (len(queued), len(pending_identity(database))))
            row.check("%s: %s no queued row was given up as dead" % (label, when), dead_count(database) == 0,
                      "%d dead row(s)" % dead_count(database))

        check_listed("in the offline session", after["pending_creates"])
        check_kept("after the offline session")
        mark = backend.mark()
        backend.up()
        with session(row, machine, "candidate online", options.renderer) as current:
            wait_synced(current, backend, at_least=True)
            if names_account:  # the old build may have saved the account, so the candidate need not ask for it
                wait_linear_creates(current, backend, mark)
            else:
                _wait_linear_account(current, backend)
                time.sleep(12 * SETTLE)  # a replay, if this build does a wrong one, comes with its first ticks
                asked = current.call("offline.replay_now", confirm=True) or {}
                row.check("%s: asked to send the queue, the candidate says the changes are held" % label,
                          asked.get("triggered") is False and asked.get("reason") == "held-rows" and bool(asked.get("message")),
                          "it answered %s" % _short(asked))
                time.sleep(4 * SETTLE)
                check_listed("with the tracker in reach", read_state(current)["pending_creates"])
            current.quit()
        time.sleep(SETTLE)  # the stand-in records a request on its own thread
        sent = _linear_requests(backend, mark, "mutation")
        if names_account:
            # What Linear accepted, and no more attempts than that: it answers a refusal with status 200 too.
            titles = [request["body"]["variables"]["input"].get("title") for request in backend.creates_since(mark)]
            row.check("%s: each queued create is accepted by Linear once, in order, and nothing else is sent" % label,
                      titles == list(PENDING_SUMMARIES) and len(sent) == len(titles),
                      "Linear accepted %s of %d write(s)" % (_short(titles), len(sent)))
            dead = dead_count(queue_database(snapshot_disk(row, machine, "the candidate")))
            row.check("%s: after the online session no queued row was given up as dead" % label, dead == 0,
                      "%d dead row(s)" % dead)
        else:
            row.check("%s: nothing is sent to Linear" % label, not sent, "%d request(s): %s"
                      % (len(sent), _short([request["body"] for request in sent])))
            check_kept("after the online session")
        row.finished = True
    finally:
        backend.close()
        check_token_kept(row, backend)
        _keep_evidence(row, machine)


def _hooks_after_old_build(row, label, hooks, edited_hash, old_tag):
    """The user's edit to the candidate's hooks script, after the old installer and two sessions of the old
    build. Returns the hash the candidate's own installer must then leave alone, or None when the file is
    gone. An installer up to 0.6.9 replaces the scripts by design of that release, which no candidate can
    change: that is said, not failed. Any later release must leave the file as the user had it."""
    now = capture.sha256_file(hooks) if os.path.isfile(hooks) else None
    if _version_tuple(old_tag) <= INSTALLER_OWNS_SCRIPTS_UP_TO:
        if now != edited_hash:
            print("[%s] note: %s replaced or removed Scripts/SmatchetHooks.lua; an installer up to 0.6.9 does"
                  % (row.name, old_tag))
    else:
        row.check("%s: Scripts/SmatchetHooks.lua is as the user had it" % label, now == edited_hash,
                  "the old installer or the old build %s the file" % ("changed" if now else "removed"))
    return now


def _keep_evidence(row, machine):
    """Copies what a person needs to read a failed row: the config, layout and view files as the last build left
    them. The cache is left out (it is large, and its queue rows are in the report)."""
    target = os.path.join(row.work, "user-data-at-end")
    try:
        os.makedirs(target, exist_ok=True)
        for name in ("smatchet_config.json", "smatchet_views.json", "smatchet_panes.json", "imgui.ini"):
            source = os.path.join(machine.user_data, name)
            if os.path.isfile(source):
                shutil.copyfile(source, os.path.join(target, name))
    except OSError as error:
        print("[%s] could not keep the user-data files: %s" % (row.name, error))


# --------------------------------------------------------------------------- the matrix


def run_tool(arguments, what):
    """Runs package-contents.py; its output is the answer. A failure ends the run: nothing can be assumed."""
    result = subprocess.run([sys.executable, os.path.join(HERE, "package-contents.py")] + arguments,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    if result.returncode != 0:
        raise SystemExit("upgrade-matrix: %s: %s" % (what, result.stderr.decode("utf-8", "replace").strip()[:600]))
    return result.stdout.decode("utf-8", "replace")


def fetch_installer(repo, tag, destination):
    run_tool(["fetch", "--repo", repo, "--tag", tag, "--dest", destination, "--skip", "portable", "--skip", "light"],
             "cannot download the installer of %s" % tag)
    found = [name for name in os.listdir(destination) if name.endswith("-setup.exe")]
    if len(found) != 1:
        raise SystemExit("upgrade-matrix: %s: expected one installer under %s, found %s" % (tag, destination, found))
    installer = os.path.join(destination, found[0])
    os.chmod(installer, 0o755)  # a download is not executable off Windows; on Windows this changes nothing
    return installer


def matrix_tags(options):
    tags = [line.strip() for line in run_tool(
        ["releases", "--repo", options.repo, "--count", str(options.releases), "--candidate-tag", options.candidate_tag],
        "cannot list the published releases").splitlines() if line.strip()]
    if not tags:
        raise SystemExit("upgrade-matrix: no published release to upgrade from")
    print("upgrade-matrix: %d release(s) asked for, %d found, at least %d required"
          % (options.releases, len(tags), options.min_releases))
    # The floor is the caller's committed count of releases that exist. A list that came back shorter (a
    # release unpublished, an answer cut short) must not pass as the whole matrix.
    if len(tags) < options.min_releases:
        raise SystemExit("upgrade-matrix: only %d published release(s) to upgrade from (%s); at least %d are required"
                         % (len(tags), ", ".join(tags), options.min_releases))
    if options.candidate_is_published:
        # Only a workflow that tests the script itself passes this (a published installer stands in for the
        # candidate). It is checked, not believed: a release that is still a draft is not in this list.
        published = [line.strip() for line in run_tool(
            ["releases", "--repo", options.repo, "--count", "100"], "cannot list the published releases").splitlines()]
        if options.candidate_tag not in published:
            raise SystemExit("upgrade-matrix: --candidate-is-published, but %r is not a published release"
                             % options.candidate_tag)
    baseline = options.baseline_tag or run_tool(["baseline"], "cannot read the baseline release").strip()
    # The baseline is a committed, reviewed name of a published release. If the list from the API does not
    # hold it, the list is cut short or wrong, and a shorter matrix must not pass for the whole one.
    if options.expect_latest and tags[0] != baseline:
        raise SystemExit("upgrade-matrix: the newest published release is %s, but the approved-changes baseline is %s"
                         % (tags[0], baseline))
    if baseline not in tags:
        raise SystemExit("upgrade-matrix: the baseline release %s is not among the releases to upgrade from (%s)"
                         % (baseline, ", ".join(tags)))
    return tags


def selected_rows(plan, only_rows):
    """`plan` without the rows --only-rows does not name, for the tests of this script: a case about one defect
    needs only the rows that must catch it. Such a run never ends with success (run() returns 3)."""
    wanted = [part.strip() for part in only_rows.split(",")]
    known = [row_id for row_id, _, _, _ in plan]
    unknown = [part for part in wanted if part not in known]
    if unknown:
        raise SystemExit("upgrade-matrix: --only-rows names %r; the rows of this run are %s"
                         % (", ".join(unknown), ", ".join(known)))
    for row_id, _, body, tag in plan:
        if body is downgrade_row and row_id in wanted and "upgrade-" + tag not in wanted:
            # Alone it fails without any defect: which settings the release has is read in its upgrade row.
            raise SystemExit("upgrade-matrix: --only-rows: %s needs upgrade-%s" % (row_id, tag))
    return [entry for entry in plan if entry[0] in wanted]


def run(options):
    if not options.disposable_machine:
        print("upgrade-matrix: this installs and removes Smatchet for the current user and DELETES its user data. "
              "Pass --disposable-machine on a machine where that is acceptable (a CI runner).", file=sys.stderr)
        return 2
    if not 1 <= options.releases <= MAX_RELEASES:
        print("upgrade-matrix: --releases must be between 1 and %d" % MAX_RELEASES, file=sys.stderr)
        return 2
    if options.candidate_is_published and (options.expect_latest or not options.candidate_tag):
        print("upgrade-matrix: --candidate-is-published needs --candidate-tag and cannot be combined with "
              "--expect-latest (a publishing run tests an unpublished candidate)", file=sys.stderr)
        return 2
    if not 1 <= options.min_releases <= options.releases:
        print("upgrade-matrix: --min-releases must be between 1 and --releases", file=sys.stderr)
        return 2
    if not os.path.isfile(options.candidate_installer):
        print("upgrade-matrix: no candidate installer at %s" % options.candidate_installer, file=sys.stderr)
        return 1
    options.candidate_installer = os.path.abspath(options.candidate_installer)
    options.candidate_sha256 = capture.sha256_file(options.candidate_installer)
    print("upgrade-matrix: candidate installer %s sha256 %s"
          % (os.path.basename(options.candidate_installer), options.candidate_sha256))
    work = os.path.abspath(options.work)
    if os.path.exists(work) and os.listdir(work):
        print("upgrade-matrix: --work must be an empty or missing directory: %s" % work, file=sys.stderr)
        return 2
    os.makedirs(work, exist_ok=True)

    machine = Machine()
    options.settings_of = {}  # tag -> the settings that release lists on its own data (its upgrade row runs first)
    tags = matrix_tags(options)
    print("upgrade-matrix: upgrading from %s; downgrading to %s" % (", ".join(tags), tags[0]))
    installers = {tag: fetch_installer(options.repo, tag, os.path.join(work, "installers", tag)) for tag in tags}

    plan = [("upgrade-" + tag, "upgrade from %s" % tag, upgrade_row, tag) for tag in tags]
    plan.append(("downgrade-" + tags[0], "downgrade to %s" % tags[0], downgrade_row, tags[0]))
    without_fix = options.candidate_is_published and options.candidate_tag in RELEASES_WITHOUT_ROLLBACK_FIX
    if without_fix:
        print("upgrade-matrix: note: no rollback rows: %s was published before the fix of #3454 and #3460"
              % options.candidate_tag)
    for tag in () if without_fix else tags:
        plan.append(("delivered-" + tag, "back to %s after the upgrade delivered its queue" % tag,
                     rollback_delivered_row, tag))
        plan.append(("queued-" + tag, "back to %s, queue there, upgrade again" % tag, rollback_queued_row, tag))
    without_account = options.candidate_is_published and options.candidate_tag in RELEASES_WITHOUT_LINEAR_ACCOUNT
    if without_account:
        print("upgrade-matrix: note: no Linear rows: %s was published before #3421 was fixed" % options.candidate_tag)
    for tag in () if without_account else tags:
        plan.append(("linear-" + tag, "Linear: upgrade from %s with a queue" % tag, linear_row, tag))
    whole = len(plan)
    if options.only_rows is not None:
        plan = selected_rows(plan, options.only_rows)
    partial = len(plan) < whole
    rows = []
    for index, (_, name, body, tag) in enumerate(plan):
        row = Row(name, os.path.join(work, "row-%d-%s" % (index + 1, re.sub(r"[^A-Za-z0-9.]+", "-", name))))
        rows.append(row)
        try:
            body(row, machine, options, tag, installers[tag])
        except RowAborted:
            pass
        except Exception as error:  # a bug in this script or an unreadable file: the row did not run to its end
            row.check("the row ran to its end", False, "%s: %s" % (type(error).__name__, error))
        row.seconds = time.time() - row.started
    try:
        leftovers = machine.wipe()
    except (OSError, subprocess.TimeoutExpired) as error:
        leftovers = ["%s: %s" % (type(error).__name__, error)]

    try:
        same_candidate = capture.sha256_file(options.candidate_installer) == options.candidate_sha256
    except OSError:
        same_candidate = False
    passed = bool(rows) and all(row.ok for row in rows) and not leftovers and same_candidate
    report = {"candidate_installer": os.path.basename(options.candidate_installer),
              "candidate_sha256": options.candidate_sha256, "candidate_unchanged": same_candidate, "releases": tags,
              "leftovers": leftovers, "rows": [row.report() for row in rows],
              "partial": partial, "ok": passed and not partial}
    capture.write_json(os.path.join(work, "upgrade-matrix-report.json"), report)
    print("")
    for row in rows:
        failed = [entry for entry in row.checks if not entry["ok"]]
        print("%s  %s  (%d checks, %.0f s)%s" % ("PASS" if row.ok else "FAIL", row.name, len(row.checks), row.seconds,
                                                 "" if row.finished else "  -- did not run to its end"))
        for entry in failed:
            print("      %s -- %s" % (entry["name"], entry["detail"]))
    if not same_candidate:
        print("upgrade-matrix: the candidate installer changed on disk during the run, or cannot be read; the rows "
              "above do not speak for the file that was handed in.", file=sys.stderr)
    if leftovers:
        print("upgrade-matrix: could not clean up after the last row: %s" % ", ".join(leftovers), file=sys.stderr)
    if not passed:
        print("upgrade-matrix: FAILED. The candidate is not fit to publish: an upgrade from a published release "
              "loses or changes data, a row could not run, or the installer is not the file that was handed in. "
              "Fix the cause; do not publish the draft.", file=sys.stderr)
        return 1
    if partial:
        print("upgrade-matrix: PARTIAL (%d of %d rows). The rows that ran passed; that says nothing of a candidate, so "
              "this is not a success. --only-rows is for the tests of this script." % (len(rows), whole), file=sys.stderr)
        return 3
    print("upgrade-matrix: OK (%d rows)" % len(rows))
    return 0


def main(argv):
    # A Windows runner's piped stdout is cp1252 and strict; a check name or a detail holds ticket text.
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8", errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="mode")
    commands.required = True
    runner = commands.add_parser("run", help="run the matrix on this machine")
    runner.add_argument("--candidate-installer", required=True, help="the setup.exe about to be published")
    runner.add_argument("--repo", required=True, help="owner/name the published releases are downloaded from")
    runner.add_argument("--work", required=True, help="empty scratch directory for logs, downloads and the report")
    runner.add_argument("--releases", required=True, type=int, help="how many published releases to upgrade from")
    runner.add_argument("--min-releases", required=True, type=int,
                        help="fewer published releases than this is a failure (how many are known to exist, up to --releases)")
    runner.add_argument("--disposable-machine", action="store_true",
                        help="required: the run deletes the current user's Smatchet install and user data")
    runner.add_argument("--candidate-tag", default="", help="tag being released; left out of the published list")
    runner.add_argument("--candidate-version", default="", help="version the candidate must report (tag without v)")
    runner.add_argument("--baseline-tag", default="",
                        help="release that must be in the matrix (default: the approved-changes baseline)")
    runner.add_argument("--expect-latest", action="store_true",
                        help="the baseline must be the newest published release (a publishing run)")
    runner.add_argument("--candidate-is-published", action="store_true",
                        help="the candidate is the published release --candidate-tag, standing in for a new build "
                             "(testing this script); the known defects of that release then apply to it")
    runner.add_argument("--only-rows", default=None,
                        help="tests of this script only: run just these rows (comma-separated, e.g. upgrade-v0.7.0); a "
                             "run that leaves a row out never succeeds: it exits with 3 when its rows pass")
    runner.add_argument("--renderer", default="dx12", help="SMATCHET_RENDERER for every build ('' to leave unset)")
    runner.set_defaults(handler=run)
    try:
        options = parser.parse_args(argv)
    except SystemExit as error:
        return 2 if error.code not in (0, None) else 0
    return options.handler(options)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
