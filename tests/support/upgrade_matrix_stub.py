#!/usr/bin/env python3
"""upgrade_matrix_stub.py -- a stand-in installer, app and uninstaller for tests/bats/release_upgrade_matrix.bats.

scripts/publish/upgrade-matrix.py drives real Smatchet installers and builds on Windows. The bats
cases run it on any machine against this stub, which behaves like the builds in the ways the
matrix depends on:

  install    copies an "app" into $LOCALAPPDATA/Programs/Smatchet, registers an uninstaller
             (a JSON file standing in for the registry), keeps a list of what it installed.
  app        `--ephemeral --mcp-port N`: serves the command endpoint, syncs from and replays
             its queue to the tracker over real HTTP, and keeps config, views, panes, layout
             and a SQLite cache. A version below 1.0 is an OLD build: its cache sits in the
             working directory under the tracker key "Jira". From 1.0 on it is a CURRENT
             build: the cache is in the user-data directory, an old cache beside the exe is
             imported once, and the rows are re-keyed to "Jira@site". The queue it took is
             moved to the failed list of the old cache, and a queue an old build adds there
             later is named in the log. Only a current build has the draft commands and reads
             or writes the drafts file. A field edit is queued by ticket.set_field in a current
             build, and by debug.grid.edit-burst in an old one, as in the real ones.
             An old build saves the token of SMATCHET_TRACKER_TOKEN with its settings; a current one
             uses it for that run only (#3600). Both read a token stored in plain (`token`) and
             encrypt it at their next save.
  uninstall  removes what the installers listed, and nothing else. A current uninstaller leaves every Lua
             script, listed or not, and refuses to start while another process holds one.

STUB_FAULT names one deliberate defect (see FAULTS); each bats weakening case sets one and
asserts that the matrix reports it. The faults hit current builds unless they say otherwise.
"""

import base64
import fcntl
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
import threading
import urllib.error
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, HTTPServer

FAULTS = (
    "draft-command-unknown", "draft-commands-gone", "draft-save-only", "draft-not-kept", "draft-lost", "draft-changed", "draft-lost-at-last-quit",
    "old-empties-drafts",
    "lose-ticket", "lose-queued", "change-payload", "dead-on-import", "split-keys", "replay-differs",
    "replay-twice", "reset-layout", "lose-view", "lose-config", "exit-nonzero",
    "install-fails", "uninstall-deletes-user-data", "uninstall-leaves-exe", "old-destroys-queue",
    "no-queue", "hooks-overwritten", "install-noop", "replay-reversed", "uninstall-leaves-shortcut",
    "uninstall-leaves-registration", "uninstall-deletes-legacy-cache", "stamp-changed", "focus-changed",
    "add-queued", "lose-user-file", "old-drops-view", "old-deletes-cache", "old-sends-queue-changed", "no-log",
    "uninstall-deletes-scripts", "uninstall-deletes-logged-scripts", "uninstall-ignores-held-script", "refused-uninstall-removes", "refused-uninstall-unregisters", "refused-uninstall-never-ends", "dangling-user-file", "rebind-panes", "stale-query", "replay-again-at-quit", "requeue-at-quit", "replay-also-edits", "edit-at-second-start", "views-emptied-at-offline-quit", "views-emptied-at-replay-quit", "panes-rebound-at-offline-quit", "views-emptied-at-last-quit", "panes-rebound-at-last-quit", "requeue-at-last-quit", "old-edits-online", "settings-reset-at-offline-quit", "settings-reset-at-replay-quit", "settings-reset-at-last-quit", "tickets-dropped-at-last-quit", "ticket-fields-dropped-at-last-quit", "second-key-at-last-quit", "rekeyed-at-last-quit", "uninstall-ends-late", "uninstall-never-ends", "uninstall-exits-nonzero", "old-installer-resets-hooks", "hooks-rewritten-around-edit", "hooks-rewritten-at-start", "known-exit-crash", "candidate-exit-crash", "old-exit-other", "old-exit-crash-online", "old-dies-idle-offline",
    "no-edit-queue", "lose-edit", "change-edit", "edit-not-sent", "edit-sent-twice", "edit-differs", "edit-requeued-at-quit", "edit-held-at-quit", "edit-not-shown",
    "older-edit-stays", "old-sends-newer-edit-twice", "old-syncs-before-it-sends", "older-edit-not-counted", "older-edit-sent-unlisted",
    "old-rollback-create-twice", "old-empties-newer-cache", "resends-after-rollback", "edits-after-rollback",
    "older-queue-stays", "older-queue-not-told", "older-queue-unreadable", "older-queue-other-file", "user-folder-in-log",
    "old-forgets-setting", "old-drops-newer-setting",
    "token-lost", "token-lost-at-replay-quit", "token-not-saved", "token-of-other-site", "old-loses-token",
    "old-pane-goes-back", "pane-never-follows",
    "linear-create-sent", "linear-create-sent-when-asked", "linear-not-said", "linear-create-lost-at-quit",
    "linear-create-lost-at-offline-quit", "linear-create-doubled-at-quit", "linear-create-unlisted-online", "linear-account-not-asked",
    "linear-known-create-held", "linear-known-create-refused", "linear-known-create-dead", "linear-known-create-also-edits", "linear-known-create-sent-twice",
    "token-garbled", "token-site-lost-at-replay-quit", "token-lost-at-last-quit",
    "token-of-variable-saved", "token-left-plain", "token-lost-at-sync-quit",
)
FAULT = os.environ.get("STUB_FAULT", "")
assert FAULT == "" or FAULT in FAULTS, FAULT
DB = "Smatchet_LocalCache.sqlite"
DRAFTS = "smatchet_drafts.json"
LOCAL = os.environ["LOCALAPPDATA"]
INSTALL_DIR = os.path.join(LOCAL, "Programs", "Smatchet")
USER_DATA = os.path.join(LOCAL, "Smatchet")
REGISTRY = os.environ["UPGRADE_MATRIX_REGISTRY_FILE"]
SHORTCUT = os.path.join(os.environ["APPDATA"], "Microsoft", "Windows", "Start Menu", "Programs", "Smatchet.lnk")
INSTALLED_LIST = os.path.join(INSTALL_DIR, "unins000.dat")
PROGRAM_FILES = ("Smatchet.exe", "unins000.exe", "payload.dll", "resources/font.ttf")
HOOKS = "Scripts/SmatchetHooks.lua"
# The matrix must start nothing that came out of a release with a CI credential in its environment.
LEAKED = sorted(name for name in os.environ if name in ("GH_TOKEN", "GITHUB_TOKEN", "ACTIONS_RUNTIME_TOKEN"))


def is_current(version):
    return int(version.split(".")[0]) >= 1


def write(path, text, executable=False):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    if executable:
        os.chmod(path, 0o755)


def read_json(path, default):
    try:
        with open(path, encoding="utf-8") as handle:
            return json.load(handle)
    except (OSError, ValueError):
        return default


# --------------------------------------------------------------------------- installer and uninstaller


def sealed(token):
    """A saved token as a real build writes it: a new value at each save, and never the token in plain."""
    pad = os.urandom(32)
    raw = token.encode("utf-8").ljust(32, b"\0")
    return (pad + bytes(a ^ b for a, b in zip(raw, pad))).hex() if token else ""


def unsealed(text):
    raw = bytes.fromhex(text)
    return bytes(a ^ b for a, b in zip(raw[:32], raw[32:])).rstrip(b"\0").decode("utf-8")


def install(version):
    if FAULT == "install-fails" and version == os.environ.get("STUB_FAULT_VERSION", version):
        return 3
    if FAULT == "install-noop" and is_current(version) and os.path.exists(os.path.join(INSTALL_DIR, "Smatchet.exe")):
        return 0  # reports success and installs nothing
    me = os.path.abspath(__file__)
    launcher = "#!/bin/sh\nexec '%s' '%s' %%s \"$@\"\n" % (sys.executable, me)
    write(os.path.join(INSTALL_DIR, "Smatchet.exe"), launcher % ("app --version " + version), executable=True)
    write(os.path.join(INSTALL_DIR, "unins000.exe"), launcher % ("uninstall --version " + version), executable=True)
    write(os.path.join(INSTALL_DIR, "payload.dll"), "payload of %s\n" % version)
    write(os.path.join(INSTALL_DIR, "resources", "font.ttf"), "font\n")
    listed = set(read_json(INSTALLED_LIST, []))
    listed.update(PROGRAM_FILES)
    hooks = os.path.join(INSTALL_DIR, HOOKS)
    if is_current(version):
        if FAULT == "hooks-overwritten" or not os.path.exists(hooks):  # a current installer never replaces or uninstalls the user's scripts
            write(hooks, "-- hooks\n")
        elif FAULT == "hooks-rewritten-around-edit":  # keeps the user's lines, replaces what was around them
            with open(hooks, "r", encoding="utf-8") as handle:
                kept = handle.read().split("\n", 1)[-1]
            write(hooks, "-- hooks of %s\n%s" % (version, kept))
        extras = os.path.join(INSTALL_DIR, "Scripts", "SmatchetExtras.lua")  # a script no older installer shipped
        if not os.path.exists(extras):
            write(extras, "-- extras\n")
    elif version.startswith("0.7."):
        if FAULT == "old-installer-resets-hooks" and os.path.exists(hooks):
            write(hooks, "-- hooks\n")
        # otherwise: 0.7.0 shipped without its Lua scripts, and leaves the ones it finds
    else:
        write(hooks, "-- hooks\n")  # an older installer overwrites them and lists them for removal
        listed.add(HOOKS)
    write(INSTALLED_LIST, json.dumps(sorted(listed)))
    write(REGISTRY, json.dumps({"UninstallString": '"%s"' % os.path.join(INSTALL_DIR, "unins000.exe"),
                                "DisplayVersion": version}))
    write(SHORTCUT, "shortcut\n")
    return 0


def hold_scripts():
    """Opens every Lua script for the uninstaller's own use; None when another process holds one."""
    held = []
    scripts = os.path.join(INSTALL_DIR, "Scripts")
    for name in sorted(os.listdir(scripts)) if os.path.isdir(scripts) else []:
        if not name.endswith(".lua"):
            continue
        held.append(open(os.path.join(scripts, name), "rb"))
        try:
            fcntl.flock(held[-1], fcntl.LOCK_SH | fcntl.LOCK_NB)
        except OSError:
            return None
    return held


def uninstall(version):
    listed = read_json(INSTALLED_LIST, [])
    if is_current(version):
        if FAULT != "uninstall-ignores-held-script" and hold_scripts() is None:
            if FAULT == "refused-uninstall-removes":  # it stops, but only after it has begun
                os.remove(os.path.join(INSTALL_DIR, "payload.dll"))
            if FAULT == "refused-uninstall-unregisters":  # a real uninstaller removes the registration first
                os.remove(REGISTRY)
            if FAULT == "refused-uninstall-never-ends":
                write(REGISTRY + ".second-phase", "running\n")
            return 1
        if FAULT != "uninstall-deletes-logged-scripts":
            listed = [name for name in listed if not name.endswith(".lua")]
    for name in listed:
        if FAULT == "uninstall-leaves-exe" and name == "Smatchet.exe":
            continue
        try:
            os.remove(os.path.join(INSTALL_DIR, name))
        except OSError:
            pass
    for path in (INSTALLED_LIST, SHORTCUT, REGISTRY):
        if (FAULT, path) in (("uninstall-leaves-shortcut", SHORTCUT), ("uninstall-leaves-registration", REGISTRY)):
            continue
        try:
            os.remove(path)
        except OSError:
            pass
    if FAULT in ("uninstall-never-ends", "uninstall-ends-late"):  # all removed, the second phase is still there
        write(REGISTRY + ".second-phase", "running\n")
    if FAULT == "uninstall-ends-late":  # ...and ends on its own, after this process has returned
        subprocess.Popen([sys.executable, "-c", "import os, sys, time; time.sleep(1.5); os.remove(sys.argv[1])",
                          REGISTRY + ".second-phase"], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL, start_new_session=True)
    if FAULT == "uninstall-deletes-scripts":
        shutil.rmtree(os.path.join(INSTALL_DIR, "Scripts"), ignore_errors=True)
    if FAULT == "uninstall-deletes-user-data":
        shutil.rmtree(USER_DATA, ignore_errors=True)
    if FAULT == "uninstall-deletes-legacy-cache":
        try:
            os.remove(os.path.join(INSTALL_DIR, DB))
        except OSError:
            pass
    for directory, _, _ in sorted(os.walk(INSTALL_DIR), reverse=True):
        try:
            os.rmdir(directory)
        except OSError:
            pass
    return 3 if FAULT == "uninstall-exits-nonzero" else 0  # all removed, and it says it failed


# --------------------------------------------------------------------------- the app


class App:
    def __init__(self, version, port):
        self.version = version
        self.current = is_current(version)
        self.port = port
        self.token = os.environ["SMATCHET_MCP_SPAWN_TOKEN"]
        self.log_path = os.environ.get("SMATCHET_DEBUG_LOG", "")
        os.makedirs(USER_DATA, exist_ok=True)
        if self.current and FAULT == "hooks-rewritten-at-start":
            write(os.path.join(INSTALL_DIR, HOOKS), "-- hooks\n")
        self.config_path = os.path.join(USER_DATA, "smatchet_config.json")
        self.config = read_json(self.config_path, {})
        given = os.environ.get("SMATCHET_TRACKER_TOKEN", "")  # wins over the saved token
        self.kind = self.config.get("tracker_type", "Jira")
        self.secret = "linear_api_key_enc" if self.kind == "Linear" else "token_enc"
        plain = self.config.pop(self.secret[:-len("_enc")], "")  # read only where no encrypted one is stored
        if self.current and self.kind == "Linear" and plain and "linear_accounts" not in self.config:
            raise SystemExit("stub: a real build would take this profile for one an older release had written")
        stored = unsealed(self.config.get(self.secret, "")) or plain
        self.tracker_token = given or stored
        # What a save stores instead of the token in use: a current build keeps the variable's out of the file.
        self.kept_token = stored if given and self.current and FAULT != "token-of-variable-saved" else None
        self.token_site = None if given else self.config.get("token_site")  # None: the site in use
        self.config.setdefault("read_only_mode", True)
        self.config.setdefault("layout_schema_version", 10)
        if self.current:  # a setting no older build has; one that finds it in the file leaves it there
            self.config.setdefault("bare_duration_is_hours", False)
        elif FAULT == "old-drops-newer-setting":
            self.config.pop("bare_duration_is_hours", None)
        self.views = read_json(os.path.join(USER_DATA, "smatchet_views.json"),
                               [{"id": "default_view", "name": "Default View", "jql": "assignee=currentUser()",
                                 "fields": ["summary", "status"]}])
        self.panes = read_json(os.path.join(USER_DATA, "smatchet_panes.json"),
                               {"focused": "main", "panes": [{"id": "main", "title": "Main", "viewId": "default_view"}]})
        self.drafts_path = os.path.join(USER_DATA, DRAFTS)
        self.key = "Jira"
        if self.current and self.config.get("domain"):
            self.key = "Jira@" + urllib.parse.urlsplit(self.config["domain"]).hostname
        if self.kind == "Linear":
            self.key = "Linear@127.0.0.1/" + self.config["linear_team_id"] if self.current else "Linear"
        self.db_path = os.path.join(USER_DATA if self.current else os.getcwd(), DB)
        self.open_cache()
        self.log("Logger file sink: %s" % self.log_path)
        if not self.current:
            write(os.path.join(USER_DATA, "smatchet_field_catalog_cache.json"), "{}\n")
        self.apply_faults_on_start()
        self.save()
        # Like a build whose cache opens in the background: until the first ticket list, or the second look at
        # the queue, the queue reads as empty and nothing has been replayed yet.
        self.opening = 2
        # In a running window the query is the focused pane's view's, as it was when the build started.
        focused_view = next((p["viewId"] for p in self.panes["panes"] if p["id"] == self.panes["focused"]), "")
        self.session_jql = next((v["jql"] for v in self.views if v["id"] == focused_view), "")
        if FAULT == "stale-query" and self.current and len(self.panes["panes"]) > 1:
            self.session_jql = "assignee=currentUser()"
        self.fields_read = False
        self.edited = None  # (issue, payload) of the last field edit this session sent
        self.started_offline = None  # whether the tracker was out of reach when the build first tried it

    def log(self, text):
        if self.log_path and not (FAULT == "no-log" and self.current):
            if self.current and FAULT != "user-folder-in-log":  # a build after 0.7.0 leaves the user's folder name out of its log (#3612)
                text = re.sub(r"(/home/)[^/]+", r"\1[user]", text)
            with open(self.log_path, "a", encoding="utf-8") as handle:
                handle.write(text + "\n")

    def open_cache(self):
        legacy = os.path.join(INSTALL_DIR, DB)
        imported = False
        if self.current and not os.path.exists(self.db_path) and os.path.exists(legacy):
            shutil.copyfile(legacy, self.db_path)  # the one-time import of an old build's cache
            imported = True
        if self.current and os.path.exists(legacy):
            older = sqlite3.connect(legacy)
            if imported and FAULT != "older-queue-stays":  # or the old build, started again, sends them too
                older.execute("INSERT INTO pending_creates_dead (original_id, payload, backend_key, terminal_reason) "
                              "SELECT id, payload, backend_key, 'moved' FROM pending_creates")
                older.execute("DELETE FROM pending_creates")
                if FAULT != "older-edit-stays":
                    older.execute("DELETE FROM pending_field_edits")
                older.commit()
            waiting = older.execute("SELECT COUNT(*) FROM pending_creates").fetchone()[0]
            if FAULT != "older-edit-not-counted":
                waiting += older.execute("SELECT COUNT(*) FROM pending_field_edits").fetchone()[0]
            older.close()
            if FAULT == "older-queue-unreadable" and not imported:  # names the file, and says nothing of the queue
                self.log("t=1 level=warn the older cache '%s' cannot be looked at now" % legacy)
            elif waiting and not imported and FAULT != "older-queue-not-told":
                named = legacy.replace("Programs", "Elsewhere") if FAULT == "older-queue-other-file" else legacy
                self.log("t=1 level=info the older cache '%s' holds %d queued change(s) nobody took over"
                         % (named, waiting))
        self.db = sqlite3.connect(self.db_path, check_same_thread=False)
        self.db.executescript(
            "CREATE TABLE IF NOT EXISTS tickets_v2 (backend_key TEXT NOT NULL, id TEXT NOT NULL, "
            "PRIMARY KEY(backend_key, id));"
            "CREATE TABLE IF NOT EXISTS ticket_field_values_v2 (backend_key TEXT NOT NULL, ticket_id TEXT NOT NULL, "
            "field_key TEXT NOT NULL, field_value TEXT, PRIMARY KEY(backend_key, ticket_id, field_key));"
            "CREATE TABLE IF NOT EXISTS pending_creates (id INTEGER PRIMARY KEY AUTOINCREMENT, payload TEXT NOT NULL, "
            "backend_key TEXT NOT NULL, attempts INTEGER NOT NULL DEFAULT 0, last_error TEXT, created_at TEXT);"
            "CREATE TABLE IF NOT EXISTS pending_creates_dead (dead_id INTEGER PRIMARY KEY AUTOINCREMENT, original_id "
            "INTEGER, payload TEXT, backend_key TEXT, terminal_reason TEXT);"
            "CREATE TABLE IF NOT EXISTS pending_field_edits (id INTEGER PRIMARY KEY AUTOINCREMENT, issue_key TEXT NOT NULL, "
            "field_id TEXT NOT NULL, fields_payload_json TEXT NOT NULL, backend_key TEXT NOT NULL, attempts INTEGER NOT "
            "NULL DEFAULT 0, last_error TEXT, created_at TEXT);")
        columns = [row[1] for row in self.db.execute("PRAGMA table_info(pending_field_edits)")]
        if self.current and "queued_account" not in columns:  # as #3409: no older build has the column
            self.db.execute("ALTER TABLE pending_field_edits ADD COLUMN queued_account TEXT NOT NULL DEFAULT ''")
        if self.current and self.key != "Jira":
            self.db.execute("UPDATE tickets_v2 SET backend_key = ? WHERE backend_key = ?", (self.key, self.kind))
            self.db.execute("UPDATE ticket_field_values_v2 SET backend_key = ? WHERE backend_key = ?", (self.key, self.kind))
            only_first = " AND id = (SELECT MIN(id) FROM pending_creates)" if FAULT == "split-keys" else ""
            self.db.execute("UPDATE pending_creates SET backend_key = ? WHERE backend_key = ?" + only_first,
                            (self.key, self.kind))
            self.db.execute("UPDATE pending_field_edits SET backend_key = ? WHERE backend_key = ?", (self.key, self.kind))
        if imported:
            if FAULT == "lose-edit":
                self.db.execute("DELETE FROM pending_field_edits")
            if FAULT == "change-edit":
                self.db.execute("UPDATE pending_field_edits SET fields_payload_json = replace(fields_payload_json, 'queued', 'lost')")
            first = self.db.execute("SELECT id FROM pending_creates ORDER BY id LIMIT 1").fetchone()
            if FAULT == "lose-ticket":
                self.db.execute("DELETE FROM tickets_v2 WHERE id = (SELECT MIN(id) FROM tickets_v2)")
            if first and FAULT == "lose-queued":
                self.db.execute("DELETE FROM pending_creates WHERE id = ?", first)
            if first and FAULT == "change-payload":
                self.db.execute("UPDATE pending_creates SET payload = replace(payload, 'Task', 'Bug') WHERE id = ?", first)
            if first and FAULT == "add-queued":
                self.db.execute("INSERT INTO pending_creates (payload, backend_key, created_at) "
                                "SELECT payload, backend_key, created_at FROM pending_creates WHERE id = ?", first)
            if first and FAULT == "dead-on-import":
                self.db.execute("INSERT INTO pending_creates_dead (original_id, payload, backend_key, terminal_reason) "
                                "SELECT id, payload, backend_key, 'max_attempts' FROM pending_creates WHERE id = ?", first)
                self.db.execute("DELETE FROM pending_creates WHERE id = ?", first)
        self.db.commit()

    def drafts(self):
        return read_json(self.drafts_path, {"drafts": []})["drafts"]

    def save_drafts(self, rows):
        write(self.drafts_path, json.dumps({"version": 1, "drafts": rows}, ensure_ascii=False))

    def apply_faults_on_start(self):
        # A build that cannot read the token another version saved. (Only a candidate's own data has a drafts file.)
        if not os.environ.get("SMATCHET_TRACKER_TOKEN") and (
                FAULT == "token-lost" and self.current
                or FAULT == "old-loses-token" and not self.current and os.path.exists(self.drafts_path)):
            self.tracker_token = ""
        if FAULT == "token-garbled" and self.current and not os.environ.get("SMATCHET_TRACKER_TOKEN"):
            self.tracker_token = "garbled"
        if not self.current:
            if FAULT == "old-empties-drafts" and os.path.exists(self.drafts_path):
                self.save_drafts([])
            if FAULT == "old-destroys-queue":
                newer = os.path.join(USER_DATA, DB)
                if os.path.exists(newer):  # an old build "repairing" a cache it does not understand
                    other = sqlite3.connect(newer)
                    other.execute("DELETE FROM pending_creates")
                    other.commit()
                    other.close()
            newer = os.path.join(USER_DATA, DB)
            if FAULT == "old-empties-newer-cache" and os.path.exists(newer):
                other = sqlite3.connect(newer)
                other.execute("DELETE FROM tickets_v2")
                other.commit()
                other.close()
            if FAULT == "old-sends-newer-edit-twice" and os.path.exists(newer):
                other = sqlite3.connect(newer)
                for issue, payload in other.execute("SELECT issue_key, fields_payload_json FROM pending_field_edits").fetchall():
                    try:
                        for _ in range(2):
                            self.http("PUT", "/rest/api/3/issue/" + issue, {"fields": json.loads(payload)})
                    except (OSError, ValueError):
                        continue
                    other.execute("DELETE FROM pending_field_edits")
                other.commit()
                other.close()
            if FAULT == "old-drops-view" and os.path.exists(newer):
                self.views = self.views[:1]
            if FAULT == "old-deletes-cache" and os.path.exists(newer):
                os.remove(newer)
            if FAULT == "old-sends-queue-changed" and os.path.exists(newer):
                other = sqlite3.connect(newer)  # an old build that finds the newer queue and sends it its own way
                for row_id, payload in other.execute("SELECT id, payload FROM pending_creates ORDER BY id").fetchall():
                    draft = json.loads(payload)
                    try:
                        self.http("POST", "/rest/api/3/issue", {"fields": {
                            "issuetype": {"name": "Bug"}, "project": {"key": draft["projectKey"]},
                            "summary": draft["fields"]["summary"]}})
                    except (OSError, ValueError):
                        continue
                    other.execute("DELETE FROM pending_creates WHERE id = ?", (row_id,))
                other.commit()
                other.close()
            return
        if FAULT == "reset-layout" and len(self.panes["panes"]) > 1:
            self.log("SmatchetUI: LayoutSchemaVersion 9 < 10 — resetting layout to VS shell default.")
            self.panes = {"focused": "main", "panes": self.panes["panes"][:1]}
        if FAULT == "stamp-changed" and self.config.get("domain"):
            self.config["layout_schema_version"] = 11
        if FAULT == "focus-changed" and len(self.panes["panes"]) > 1:
            self.panes["focused"] = "main"
        if FAULT == "dangling-user-file" and self.current:
            link = os.path.join(USER_DATA, "unreadable.json")  # a file that is listed and cannot be read
            if not os.path.lexists(link):
                os.symlink(os.path.join(USER_DATA, "no-such-file"), link)
        if FAULT == "lose-user-file":
            try:
                os.remove(os.path.join(USER_DATA, "smatchet_field_catalog_cache.json"))
            except OSError:
                pass
        if FAULT == "rebind-panes" and len(self.panes["panes"]) > 1:
            # Binds every pane to the view of the pane with the focus.
            focused = next(p for p in self.panes["panes"] if p["id"] == self.panes["focused"])
            for pane in self.panes["panes"]:
                pane["viewId"], pane["title"] = focused["viewId"], focused["title"]
        if FAULT == "draft-lost" and self.drafts():
            self.save_drafts([row for row in self.drafts() if row["surface"] != "quickcreate.summary"])
        if FAULT == "draft-changed" and self.drafts():  # the size stays, so only the file shows it
            self.save_drafts([dict(row, text=row["text"].replace("line", "LINE")) for row in self.drafts()])
        if FAULT == "lose-view":
            self.views = self.views[:1]
        if FAULT == "lose-config" and self.config.get("domain"):
            self.config["log_min_level"] = "info"

    def with_token(self, config):
        """`config` as it is written: with the token, encrypted anew. Without one, its keys are left out."""
        token = self.tracker_token if self.kept_token is None else self.kept_token
        written = dict(config, **{self.secret: sealed(token)})
        if not token:
            del written[self.secret]
            written.pop("token_site", None)
            return written
        if self.current and self.kind == "Jira":  # no build up to 0.7.0 notes the site
            written["token_site"] = ("http://other.invalid" if FAULT == "token-of-other-site"
                                     else self.token_site or config.get("domain", ""))
        if FAULT == "token-not-saved":
            del written[self.secret]
        if FAULT == "token-left-plain" and self.current:  # it works with the token and never encrypts it
            del written[self.secret]
            written[self.secret[:-len("_enc")]] = token
        return written

    def save(self):
        write(self.config_path, json.dumps(self.with_token(self.config), indent=1))
        write(os.path.join(USER_DATA, "smatchet_views.json"), json.dumps(self.views, indent=1))
        write(os.path.join(USER_DATA, "smatchet_panes.json"), json.dumps(self.panes, indent=1))
        lines = ["[Window][Log]", "Pos=0,0", "DockId=0x0000000A,1", ""]
        for pane in self.panes["panes"]:
            lines += ["[Window][%s###pane_%s]" % (pane["title"], pane["id"]), "Pos=0,0", "DockId=0x00000002,0", ""]
        lines += ["[Docking][Data]", "DockSpace ID=0x08BD597D", ""]
        write(os.path.join(USER_DATA, "imgui.ini"), "\n".join(lines))
        write(os.path.join(USER_DATA, "instance.json"), json.dumps({"pid": os.getpid(), "port": self.port}))

    def http(self, method, path, body=None):
        domain = self.config.get("domain")
        if not domain or self.config.get("tracker_type") != "Jira":
            raise OSError("no tracker configured")
        if not self.tracker_token or self.current and self.token_site not in (None, domain):
            raise OSError("no token for this site")  # as a real build: it sends nothing at all
        credentials = "%s:%s" % (self.config.get("email", ""), self.tracker_token)
        request = urllib.request.Request(
            domain + path, data=None if body is None else json.dumps(body).encode("utf-8"), method=method,
            headers={"Authorization": "Basic " + base64.b64encode(credentials.encode()).decode(),
                     "Content-Type": "application/json", "Accept": "application/json"})
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        with opener.open(request, timeout=5) as response:
            answer = response.read()  # an accepted edit is answered with nothing (204)
            return json.loads(answer.decode("utf-8")) if answer else None

    def linear(self, document, **variables):
        """One GraphQL request to the Linear stand-in, with the documents a real build sends cut to what it reads."""
        if not self.tracker_token:
            raise OSError("no API key")
        request = urllib.request.Request(
            self.config["linear_base_url"], method="POST",
            data=json.dumps({"query": document, "variables": variables}).encode("utf-8"),
            headers={"Authorization": self.tracker_token, "Content-Type": "application/json"})
        with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(request, timeout=5) as response:
            return json.loads(response.read().decode("utf-8"))["data"]

    def find_linear_issues(self):
        if self.current and not self.fields_read and FAULT != "linear-account-not-asked":  # once in each session: whose key
            self.linear("query { viewer { id } organization { id } }")
            self.fields_read = True
        nodes = self.linear("query($filter: IssueFilter) { issues(filter: $filter) { nodes { id } } }", filter={})["issues"]["nodes"]
        return {"issues": [{"key": node["identifier"], "fields": {"summary": node["title"], "status": node["state"]}}
                           for node in nodes]}

    def send_linear_creates(self, asked=False):
        """A create that names its account goes out. One that names none (an older build queued it) is held."""
        if not self.current:
            return
        rows = self.db.execute("SELECT id, payload FROM pending_creates ORDER BY id").fetchall()
        for row_id, payload in rows:
            draft = json.loads(payload)
            known = "queuedAccount" in draft
            if FAULT == "linear-known-create-held" if known else not (
                    FAULT == "linear-create-sent" or asked and FAULT == "linear-create-sent-when-asked"):
                continue
            try:
                for _ in range(2 if FAULT == "linear-known-create-sent-twice" else 1):
                    team = {} if FAULT == "linear-known-create-refused" else {"teamId": self.config["linear_team_id"]}
                    self.linear("mutation($input: IssueCreateInput!) { issueCreate(input: $input) { success } }",
                                input=dict(team, title=draft["fields"]["summary"]))
                if FAULT == "linear-known-create-also-edits":
                    self.linear("mutation($id: String!, $input: IssueUpdateInput!) { issueUpdate(id: $id, input: $input) "
                                "{ success } }", id="DIF-1", input={"priority": 1})
            except (OSError, ValueError):
                continue
            if FAULT in ("linear-known-create-refused", "linear-known-create-dead"):
                self.db.execute("INSERT INTO pending_creates_dead (original_id, payload, backend_key, terminal_reason) "
                                "SELECT id, payload, backend_key, 'failed' FROM pending_creates WHERE id = ?", (row_id,))
            self.db.execute("DELETE FROM pending_creates WHERE id = ?", (row_id,))
        self.db.commit()

    def sync(self):
        try:
            if self.kind == "Linear":
                found = self.find_linear_issues()
            else:
                found = self.http("GET", "/rest/api/3/search/jql?jql=" + urllib.parse.quote(self.config.get("jql", "")))
            if self.kind == "Jira" and not self.fields_read:  # once in each session, as a real build
                self.http("GET", "/rest/api/3/field")
                self.fields_read = True
        except (OSError, ValueError):
            if self.started_offline is None:
                self.started_offline = bool(self.config.get("domain") or self.kind == "Linear")
            return False
        if self.started_offline is None:
            self.started_offline = False
        self.db.execute("DELETE FROM tickets_v2 WHERE backend_key = ?", (self.key,))
        self.db.execute("DELETE FROM ticket_field_values_v2 WHERE backend_key = ?", (self.key,))
        for issue in found["issues"]:
            self.db.execute("INSERT INTO tickets_v2 VALUES (?, ?)", (self.key, issue["key"]))
            for field, value in (("summary", issue["fields"]["summary"]), ("status", issue["fields"]["status"]["name"])):
                if self.current and FAULT == "edit-not-shown" and value.startswith("Upgrade matrix queued edit"):
                    value = "the summary before the edit"
                self.db.execute("INSERT INTO ticket_field_values_v2 VALUES (?, ?, ?, ?)",
                                (self.key, issue["key"], field, value))
        self.db.commit()
        return True

    def replay(self):
        if self.kind == "Linear":
            self.send_linear_creates()
            return
        rows = self.db.execute("SELECT id, payload FROM pending_creates WHERE backend_key = ? ORDER BY id",
                               (self.key,)).fetchall()
        if self.current and FAULT == "replay-reversed":
            rows.reverse()
        for row_id, payload in rows:
            draft = json.loads(payload)
            body = {"fields": {"issuetype": {"name": draft["issueTypeName"]}, "project": {"key": draft["projectKey"]},
                               "summary": draft["fields"]["summary"]}}
            if self.current and FAULT == "replay-differs":
                body["fields"]["labels"] = ["added-by-the-new-build"]
            try:
                rolled_back = not self.current and os.path.exists(os.path.join(USER_DATA, DB))
                for _ in range(2 if self.current and FAULT == "replay-twice"
                               or rolled_back and FAULT == "old-rollback-create-twice" else 1):
                    self.http("POST", "/rest/api/3/issue", body)
                self.last_sent = body
            except (OSError, ValueError) as error:
                self.db.execute("UPDATE pending_creates SET attempts = attempts + 1, last_error = ? WHERE id = ?",
                                (str(error), row_id))
                continue
            self.db.execute("DELETE FROM pending_creates WHERE id = ?", (row_id,))
            self.delivered = getattr(self, "delivered", []) + [payload]
        self.db.commit()
        self.replay_edits()
        downgraded = not self.current and os.path.exists(os.path.join(USER_DATA, DB))  # a newer build's cache is there
        if FAULT == "old-edits-online" and downgraded or \
                self.current and (FAULT == "replay-also-edits" and rows or FAULT == "edit-at-second-start" and not rows):
            try:  # a write nobody queued; the stand-in answers 404, a real tracker might not
                self.http("PUT", "/rest/api/3/issue/UM-1", {"fields": {"summary": "changed by the new build"}})
            except (OSError, ValueError):
                pass

    def replay_edits(self):
        rows = self.db.execute("SELECT id, issue_key, fields_payload_json FROM pending_field_edits WHERE backend_key = ? "
                               "AND last_error IS NOT 'held' ORDER BY id", (self.key,)).fetchall()
        if self.current and FAULT == "older-edit-sent-unlisted" and not rows and os.path.exists(os.path.join(INSTALL_DIR, DB)):
            older = sqlite3.connect(os.path.join(INSTALL_DIR, DB))  # sends what it only said it had seen there
            rows = [(-1, issue, payload) for issue, payload in
                    older.execute("SELECT issue_key, fields_payload_json FROM pending_field_edits").fetchall()]
            older.close()
        for row_id, issue, payload in rows:
            fields = json.loads(payload)
            if self.current and FAULT == "edit-differs":
                fields["labels"] = ["added-by-the-new-build"]
            try:
                if not (self.current and FAULT == "edit-not-sent"):
                    for _ in range(2 if self.current and FAULT == "edit-sent-twice" else 1):
                        self.http("PUT", "/rest/api/3/issue/" + issue, {"fields": fields})
            except urllib.error.HTTPError:
                pass  # refused by the tracker: a real build gives such a row up
            except (OSError, ValueError) as error:
                self.db.execute("UPDATE pending_field_edits SET attempts = attempts + 1, last_error = ? WHERE id = ?",
                                (str(error), row_id))
                continue
            self.db.execute("DELETE FROM pending_field_edits WHERE id = ?", (row_id,))
            self.edited = (issue, payload)
        self.db.commit()
        # The candidate installed once more after a way back: both kinds of delivered changes, sent again.
        after_rollback = self.current and self.db.execute(
            "SELECT COUNT(*) FROM ticket_field_values_v2 WHERE field_value = 'Upgrade matrix queued create one'").fetchone()[0] \
            and os.path.exists(os.path.join(INSTALL_DIR, DB)) and self.old_build_ran_after()
        try:
            if after_rollback and FAULT == "resends-after-rollback":
                self.http("POST", "/rest/api/3/issue", {"fields": {"issuetype": {"name": "Task"}, "project": {"key": "UPG"},
                                                                   "summary": "Upgrade matrix queued create one"}})
            if after_rollback and FAULT == "edits-after-rollback":
                self.http("PUT", "/rest/api/3/issue/UPG-1", {"fields": {"summary": "Upgrade matrix queued edit"}})
        except (OSError, ValueError):
            pass

    @staticmethod
    def old_build_ran_after():
        """Whether an old build ran on this machine after a current one: its cache lists the candidate's creates."""
        older = sqlite3.connect(os.path.join(INSTALL_DIR, DB))
        found = older.execute("SELECT COUNT(*) FROM ticket_field_values_v2 WHERE field_value = "
                              "'Upgrade matrix queued create one'").fetchone()[0]
        older.close()
        return bool(found)

    def opened(self, looks=2):
        """Ends the opening window (see __init__) once it has been looked at often enough; True when it is over."""
        if self.opening:
            self.opening = max(0, self.opening - looks)
            if not self.opening:
                if FAULT == "old-syncs-before-it-sends" and self.version == "0.6.9" and self.db.execute(
                        "SELECT COUNT(*) FROM pending_field_edits").fetchone()[0]:
                    self.synced_early = self.sync()  # no defect: both start at once, and the search was answered first
                self.replay()
        return not self.opening

    def tickets(self):
        self.opened()
        if not getattr(self, "synced_early", False):
            self.sync()
        field = ("(SELECT field_value FROM ticket_field_values_v2 f WHERE f.backend_key = t.backend_key "
                 "AND f.ticket_id = t.id AND f.field_key = '%s')")
        rows = self.db.execute("SELECT id, %s, %s FROM tickets_v2 t WHERE backend_key = ? ORDER BY id"
                               % (field % "summary", field % "status"), (self.key,)).fetchall()
        return {"items": [{"id": r[0], "summary": r[1], "status": r[2]} for r in rows]}

    def pending(self):
        rows, edits = [], []
        if self.opened(looks=1):
            edits = self.db.execute("SELECT id, attempts, issue_key, field_id FROM pending_field_edits WHERE backend_key = ? "
                                    "ORDER BY id", (self.key,)).fetchall()
            rows = self.db.execute("SELECT id, attempts, payload FROM pending_creates WHERE backend_key = ? "
                                   "ORDER BY id", (self.key,)).fetchall()
        if FAULT == "linear-create-unlisted-online" and self.current and self.started_offline is False:
            rows = []  # they stay in the cache database, and the user cannot see them
        rows = [(r[0], r[1], json.dumps({key: value for key, value in json.loads(r[2]).items() if key != "queuedAccount"},
                                        ensure_ascii=False)) for r in rows]  # no listing shows the account
        return {"creates": {"items": [{"id": r[0], "attempts": r[1], "payload": r[2]} for r in rows], "total": len(rows)},
                "fieldEdits": {"items": [{"id": r[0], "attempts": r[1], "ticketId": r[2], "fieldId": r[3]} for r in edits],
                               "total": len(edits)}}

    def queue_edit(self, issue, field, value):
        if FAULT == "no-edit-queue":
            return 0
        cursor = self.db.execute(
            "INSERT INTO pending_field_edits (issue_key, field_id, fields_payload_json, backend_key, created_at) "
            "VALUES (?, ?, ?, ?, '2026-01-01 00:00:00')",
            (issue, field, json.dumps({field: value}, ensure_ascii=False), self.key))
        self.db.execute("UPDATE ticket_field_values_v2 SET field_value = ? WHERE backend_key = ? AND ticket_id = ? AND "
                        "field_key = ?", (value, self.key, issue, field))  # shown at once, as in the grid
        self.db.commit()
        return cursor.lastrowid

    def activate(self, view):
        """Makes `view` the active one; the pane with the focus follows it."""
        for pane in self.panes["panes"]:
            if pane["id"] == self.panes["focused"]:
                pane["viewId"], pane["title"] = view["id"], view["name"]

    def run(self, name, args):
        """Returns the command's data, or raises ValueError(code) for a refusal."""
        if name == "app.version":
            if FAULT == "old-dies-idle-offline" and self.started_offline and self.version in ("0.6.9", "0.7.0") \
                    and os.path.exists(os.path.join(USER_DATA, DB)):
                # The last thing the matrix reads. The build then dies by itself, with the code of the known
                # exit defect, before anyone asks it to quit: once the answer is written (see do_POST), so the
                # matrix always gets its answer first.
                self.dies_after_reply = True
            return {"version": self.version}
        if name == "config.get":
            reported = {"readOnlyMode": self.config["read_only_mode"], "trackerType": self.config.get("tracker_type", "Jira"),
                        "domain": self.config.get("domain", ""), "email": self.config.get("email", ""),
                        "jqlQuery": self.session_jql, "logMinLevel": self.config.get("log_min_level", "info")}
            if self.current:
                reported["bareDurationIsHours"] = self.config["bare_duration_is_hours"]
            elif FAULT == "old-forgets-setting" and "bare_duration_is_hours" in self.config:  # after a newer build
                del reported["logMinLevel"]
            return reported
        if name == "config.set":
            keys = {"readOnlyMode": "read_only_mode", "trackerType": "tracker_type", "domain": "domain", "email": "email",
                    "jqlQuery": "jql", "logMinLevel": "log_min_level"}
            if self.current:
                keys["bareDurationIsHours"] = "bare_duration_is_hours"
            value = args["value"]
            self.config[keys[args["key"]]] = {"true": True, "false": False}.get(value, value)
            self.save()
            return {"written": True}
        if name == "tickets.list_active":
            return self.tickets()
        if name == "sync.incremental":
            return {"triggered": True}
        if name == "view.create":
            view = {"id": args["name"].lower().replace(" ", "_"), "name": args["name"], "jql": args.get("jql", ""),
                    "fields": ["summary", "status"]}
            self.views.append(view)
            if not (FAULT == "old-pane-goes-back" and not self.current or FAULT == "pane-never-follows"):
                self.activate(view)
            self.save()
            return dict(view, created=True)
        if name == "view.activate":
            if FAULT != "pane-never-follows":
                self.activate(next(v for v in self.views if v["id"] == args["id"]))
            self.save()
            return {"activated": args["id"]}
        if name == "view.list":
            return {"items": self.views}
        if name == "pane.new":
            pane_id = "pane_%d" % (len(self.panes["panes"]) + 1)
            # A new pane copies the pane with the focus; a `view` argument without a backend is ignored.
            focused = next(p for p in self.panes["panes"] if p["id"] == self.panes["focused"])
            self.panes["panes"].append({"id": pane_id, "title": focused["title"], "viewId": focused["viewId"]})
            self.panes["focused"] = pane_id
            self.save()
            return {"requested": True}
        if name == "pane.rename":
            for pane in self.panes["panes"]:
                if pane["id"] == args["id"]:
                    pane["title"] = args["title"]
            self.save()
            return {"id": args["id"], "title": args["title"]}
        if name == "pane.list":
            return {"items": [dict(p, focused=p["id"] == self.panes["focused"]) for p in self.panes["panes"]],
                    "focusedId": self.panes["focused"]}
        if name == "ticket.create":
            if args.get("__confirm") is not True:
                raise ValueError("confirm-required")
            if self.config["read_only_mode"] or FAULT == "no-queue":
                raise ValueError("Failed to queue offline create.")
            payload = {"attachments": [], "fields": {"summary": args["summary"]}, "issueTypeId": "",
                       "issueTypeName": "Task", "parentKey": "", "projectKey": args["projectKey"]}
            if self.current and self.kind == "Linear":
                payload["queuedAccount"] = "a:fixture"
            cursor = self.db.execute(
                "INSERT INTO pending_creates (payload, backend_key, created_at) VALUES (?, ?, '2026-01-01 00:00:00')",
                (json.dumps(payload, ensure_ascii=False), self.key))
            self.db.commit()
            return {"queued": True, "offlineId": cursor.lastrowid}
        if name == "fields.list_available":
            return {"items": [{"id": "summary", "name": "Summary", "type": "string"}]}
        if name == "ticket.set_field":
            if args.get("__confirm") is not True:
                raise ValueError("confirm-required")
            if not self.current:  # it only sends, and the matrix calls it with nobody listening
                self.http("PUT", "/rest/api/3/issue/" + args["id"], {"fields": {args["field"]: args["value"]}})
                return {"ok": True}
            row_id = self.queue_edit(args["id"], args["field"], args["value"])
            return {"ok": True, "queued": True, "offlineId": row_id} if row_id else {"ok": True}
        if name == "debug.grid.edit-burst":
            if not self.current:  # a current build measures only, and queues nothing
                self.queue_edit(args["issue"], args["field"], args["value"])
            return {"iterations": args["count"]}
        if name == "offline.list_pending":
            return self.pending()
        if name == "offline.replay_now" and self.current:
            self.send_linear_creates(asked=True)
            if FAULT == "linear-not-said":
                return {"triggered": False, "reason": "nothing-queued", "message": "Nothing is queued."}
            return {"triggered": False, "reason": "held-rows", "message": "The queued changes belong to another account."}
        if name == "draft.save" and self.current:
            if self.drafts():
                raise ValueError("handler-error")
            if FAULT != "draft-not-kept":
                self.save_drafts([{"surface": "quickcreate." + field, "scope": "popup", "text": args[field], "updated": 1}
                                  for field in ("description", "summary")] +
                                 [{"surface": "quickcreate.saved_by_command", "scope": "popup", "text": "1", "updated": 1}])
            return {"saved": True}
        if name == "draft.list" and self.current:
            return {"items": [{"surface": row["surface"], "scope": row["scope"], "updatedUnixMs": row["updated"],
                               "textBytes": len(row["text"].encode("utf-8"))} for row in self.drafts()]}
        if name == "offline.prune_dead":
            dead = self.db.execute("SELECT COUNT(*) FROM pending_creates_dead").fetchone()[0]
            return {"wouldDo": {"deadCreates": dead, "deadFieldEdits": 0}}
        if name == "app.quit":
            if self.kind == "Linear" and self.current:
                if FAULT == ("linear-create-lost-at-offline-quit" if self.started_offline else "linear-create-lost-at-quit"):
                    self.db.execute("DELETE FROM pending_creates")
                if FAULT == "linear-create-doubled-at-quit" and not self.started_offline:
                    self.db.execute("INSERT INTO pending_creates (payload, backend_key, created_at) "
                                    "SELECT payload, backend_key, created_at FROM pending_creates")
                self.db.commit()
            # The session after the replay: the queued creates are tickets by now and this session sent nothing.
            settled = self.current and not getattr(self, "delivered", None) and self.db.execute(
                "SELECT COUNT(*) FROM ticket_field_values_v2 WHERE field_key = 'summary' AND field_value LIKE "
                "'Upgrade matrix queued create%'").fetchone()[0]
            # A build that writes its views file empty as it goes: every file stays, the next start lists none.
            if self.current and self.config.get("domain") and (
                    FAULT == "views-emptied-at-offline-quit" and self.started_offline
                    or FAULT == "views-emptied-at-replay-quit" and getattr(self, "delivered", None)):
                write(os.path.join(USER_DATA, "smatchet_views.json"), "[]")
            if self.current and len(self.panes["panes"]) > 1 and (
                    FAULT == "panes-rebound-at-offline-quit" and self.started_offline
                    or FAULT == "panes-rebound-at-last-quit" and settled):
                # Saves every pane on the first pane's view, and the focus on the first pane, as it goes.
                first = self.panes["panes"][0]
                rebound = [dict(pane, viewId=first["viewId"], title=first["title"]) for pane in self.panes["panes"]]
                write(os.path.join(USER_DATA, "smatchet_panes.json"),
                      json.dumps({"focused": first["id"], "panes": rebound}, indent=1))
            if self.current and self.config.get("domain"):
                if FAULT == "token-lost-at-replay-quit" and getattr(self, "delivered", None):
                    self.tracker_token = ""
                if FAULT == "token-site-lost-at-replay-quit" and getattr(self, "delivered", None):
                    self.token_site = "http://other.invalid"
                if FAULT == "token-lost-at-sync-quit" and self.kept_token is None and self.started_offline is False:
                    self.tracker_token = ""
                # A real build encrypts its secrets again at each save: the value differs, the secret does not.
                saved = self.with_token(self.config)
                if FAULT == "token-lost-at-last-quit" and settled:
                    del saved[self.secret]  # and no other setting
                # A build that saves a setting back at its default as it goes; the next start reads the default.
                if (FAULT == "settings-reset-at-offline-quit" and self.started_offline
                        or FAULT == "settings-reset-at-replay-quit" and getattr(self, "delivered", None)
                        or FAULT == "settings-reset-at-last-quit" and settled):
                    saved["log_min_level"] = "info"
                write(self.config_path, json.dumps(saved, indent=1))
            if settled and FAULT == "tickets-dropped-at-last-quit":  # the cache file stays, its tickets do not
                self.db.execute("DELETE FROM tickets_v2")
                self.db.commit()
            if settled and FAULT == "second-key-at-last-quit":  # every ticket stays, and one is under a stale key too
                self.db.execute("INSERT INTO tickets_v2 SELECT 'Jira@stale', id FROM tickets_v2 LIMIT 1")
                self.db.commit()
            if settled and FAULT == "rekeyed-at-last-quit":  # every row stays, under a key this build does not read
                self.db.execute("UPDATE tickets_v2 SET backend_key = 'Jira@stale'")
                self.db.execute("UPDATE ticket_field_values_v2 SET backend_key = 'Jira@stale'")
                self.db.commit()
            if settled and FAULT == "ticket-fields-dropped-at-last-quit":  # the ids stay; nothing to show for them
                self.db.execute("DELETE FROM ticket_field_values_v2")
                self.db.commit()
            if settled and FAULT == "draft-lost-at-last-quit":
                self.save_drafts([])
            if settled and FAULT == "views-emptied-at-last-quit":
                write(os.path.join(USER_DATA, "smatchet_views.json"), "[]")
            if settled and FAULT == "requeue-at-last-quit":
                self.db.execute("INSERT INTO pending_creates (payload, backend_key) VALUES (?, ?)",
                                (json.dumps({"issueTypeName": "Task", "projectKey": "UPG",
                                             "fields": {"summary": "Upgrade matrix queued create one"}}), self.key))
                self.db.commit()
            if self.current and FAULT == "requeue-at-quit":  # puts the delivered rows back as the build goes
                for payload in getattr(self, "delivered", []):
                    self.db.execute("INSERT INTO pending_creates (payload, backend_key) VALUES (?, ?)", (payload, self.key))
                self.db.commit()
            if self.current and FAULT in ("edit-requeued-at-quit", "edit-held-at-quit") and self.edited:
                issue, payload = self.edited
                self.db.execute("INSERT INTO pending_field_edits (issue_key, field_id, fields_payload_json, backend_key, "
                                "last_error) VALUES (?, 'summary', ?, ?, ?)",
                                (issue, payload, self.key, "held" if FAULT == "edit-held-at-quit" else None))
                self.db.commit()
            if self.current and FAULT == "replay-again-at-quit" and getattr(self, "last_sent", None):
                try:  # a second send of a delivered create, as late as a build can make one
                    self.http("POST", "/rest/api/3/issue", self.last_sent)
                except (OSError, ValueError):
                    pass
            return {"requested": True}
        raise ValueError("unknown-command")


def serve(app):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def reply(self, status, value):
            payload = json.dumps(value).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        def authorised(self):
            if self.headers.get("X-Smatchet-Token") == app.token:
                return True
            self.reply(401, {})
            return False

        def do_GET(self):
            if not self.authorised():
                return
            names = ["app.version", "config.get", "config.set", "tickets.list_active", "view.activate", "view.create", "view.list",
                     "pane.new", "pane.list", "pane.rename", "ticket.create", "offline.list_pending", "app.quit"]
            if app.current and FAULT != "draft-commands-gone":
                names += ["draft.save"] if FAULT == "draft-save-only" else ["draft.save", "draft.list"]
            if FAULT == "draft-command-unknown":
                names.append("draft.discard")
            self.reply(200, {"tools": [{"name": name} for name in names]})

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if not self.authorised():
                return
            try:
                envelope = {"ok": True, "command": body["name"], "data": app.run(body["name"], body.get("arguments") or {})}
            except (ValueError, OSError) as error:  # OSError: a command that sends, with the tracker out of reach
                envelope = {"ok": False, "command": body["name"], "error": {"code": "handler-error", "message": str(error)}}
            self.reply(200, {"content": [{"type": "text", "text": json.dumps(envelope)}]})
            if getattr(app, "dies_after_reply", False):
                self.wfile.flush()
                os._exit(0xC0000409 & 0xFF)
            if body["name"] == "app.quit" and envelope["ok"]:
                threading.Thread(target=self.server.shutdown).start()

    HTTPServer(("127.0.0.1", app.port), Handler).serve_forever()
    app.db.close()
    published_with_defect = app.version in ("0.6.9", "0.7.0")
    if FAULT == "old-exit-crash-online" and published_with_defect and app.started_offline is False \
            and os.path.exists(os.path.join(USER_DATA, DB)):
        return 0xC0000409 & 0xFF  # the same code, in a session the known defect does not cover
    if app.started_offline:
        # 0.6.9 and 0.7.0 can end in std::terminate when they quit while the tracker is out of reach.
        if (FAULT == "known-exit-crash" and published_with_defect) or (FAULT == "candidate-exit-crash" and app.current):
            return 0xC0000409 & 0xFF
        if FAULT == "old-exit-other" and published_with_defect:
            return 5
    return 3 if FAULT == "exit-nonzero" and app.current and app.config.get("domain") else 0


def main(argv):
    role = argv[0]
    if LEAKED:
        sys.stderr.write("stub %s: started with a CI credential in its environment: %s\n" % (role, ", ".join(LEAKED)))
        return 9
    if role == "install":
        return install(argv[argv.index("--version") + 1])
    if role == "uninstall":
        return uninstall(argv[argv.index("--version") + 1])
    if role == "app":
        version = argv[argv.index("--version") + 1]
        assert "--ephemeral" in argv, argv
        return serve(App(version, int(argv[argv.index("--mcp-port") + 1])))
    raise SystemExit("unknown role %r" % role)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
