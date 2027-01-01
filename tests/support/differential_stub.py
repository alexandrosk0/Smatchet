#!/usr/bin/env python3
"""differential_stub.py -- a stand-in installer, app and uninstaller for tests/bats/release_differential.bats.

scripts/publish/differential-run.py drives two real Smatchet builds on Windows. The bats cases run
it on any machine against this stub, which behaves like a build in the ways the run depends on:

  install    puts an "app" in $LOCALAPPDATA/Programs/Smatchet and registers an uninstaller (a JSON
             file standing in for the registry).
  app        `--ephemeral --mcp-port N`: serves the command endpoint (tools/call, tools/list,
             JSON-RPC), syncs from and writes to the tracker over real HTTP, queues a create it
             cannot send and replays it at the next start, and keeps a config file and a SQLite
             cache in the user-data directory. `cmd <name> ...`: the command-line client, which
             prints the envelope and maps it to an exit code; `scenario.run` writes a PNG.
  uninstall  removes what the installer put there.

Every version behaves the same, with timestamps, a fresh "encrypted" token and an instance file
that differ from run to run: two versions compare equal only because the run's normalisation
rules work. DIFF_STUB_FAULT names ONE deliberate difference or defect (see FAULTS) that only
the build of DIFF_STUB_FAULT_VERSION (default 1.0.0, the candidate of the bats cases) has.
Each bats case sets one and asserts that the run reports it.
"""

import base64
import hashlib
import json
import os
import re
import sqlite3
import sys
import threading
import time
import urllib.parse
import urllib.request
from http.server import BaseHTTPRequestHandler, HTTPServer

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "scripts", "publish", "lib"))
import differential  # noqa: E402  (its PNG writer)

FAULTS = (
    "answer-changed", "answer-key-added", "command-added", "command-removed", "command-unclassified", "param-added",
    "request-body-changed", "request-extra-write", "request-header-changed", "request-extra-read", "request-read-storm",
    "db-value-changed", "db-row-lost", "db-schema-changed", "queue-error-set", "queue-not-tried", "file-setting-changed",
    "file-added", "secret-in-clear", "stale-time", "image-changed", "image-size-changed", "image-unstable", "image-noise",
    "exit-nonzero", "exit-crash", "step-fails", "no-start", "install-fails", "cli-exit-changed", "cli-output-changed",
    "tool-schema-changed", "rpc-changed", "write-not-sent", "replay-reordered", "scenario-removed",
    "dock-changed", "cli-warning", "tool-summary-schema", "lua-binding-removed", "lua-refused", "lua-length-wrong",
    "lua-no-length", "lua-length-changes", "never-quiet", "lua-lookup-removed", "lua-listed-now-by-lookup", "request-head",
    "nested-file-changed", "github-body-changed", "github-read-changed", "github-write-not-sent", "github-value-changed",
    "plane-body-changed", "plane-read-changed", "plane-write-not-sent", "plane-value-changed",
    "linear-body-changed", "linear-read-changed", "linear-write-not-sent", "linear-value-changed",
    "image-first-differs",
    "grid-commands-added", "stray-request", "lists-before-the-sync",
)
FAULT = os.environ.get("DIFF_STUB_FAULT", "")
assert FAULT == "" or FAULT in FAULTS, FAULT
FAULT_VERSION = os.environ.get("DIFF_STUB_FAULT_VERSION", "1.0.0")
# A defect both builds have: the run must fail on it although nothing differs.
BOTH = os.environ.get("DIFF_STUB_BOTH", "")
assert BOTH in ("", "step-fails"), BOTH
DB = "Smatchet_LocalCache.sqlite"
LOCAL = os.environ["LOCALAPPDATA"]
INSTALL_DIR = os.path.join(LOCAL, "Programs", "Smatchet")
USER_DATA = os.environ.get("SMATCHET_USER_DATA") or os.path.join(LOCAL, "Smatchet")
REGISTRY = os.environ["UPGRADE_MATRIX_REGISTRY_FILE"]
SHORTCUT = os.path.join(os.environ["APPDATA"], "Microsoft", "Windows", "Start Menu", "Programs", "Smatchet.lnk")
LEAKED = sorted(name for name in os.environ if name in ("GH_TOKEN", "GITHUB_TOKEN", "ACTIONS_RUNTIME_TOKEN"))
SCENARIOS = ("code-syntax-coloring", "dock-gap-sentinel", "idle")
EXIT_CODES = {"unknown-command": 2, "missing-required-arg": 3, "validation-error": 3, "handler-error": 4,
              "confirm-required": 5, "forbidden": 5, "not-connected": 6, "dry-run-unsupported": 9}


class Refused(Exception):
    def __init__(self, code, message=""):
        Exception.__init__(self, message or code)
        self.code = code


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


def now_text():
    return time.strftime("%Y-%m-%dT%H:%M:%S", time.gmtime()) + ".000Z"


# --------------------------------------------------------------------------- installer and uninstaller


def install(version):
    if FAULT == "install-fails" and version == FAULT_VERSION:
        return 3
    launcher = "#!/bin/sh\nexec '%s' '%s' %%s \"$@\"\n" % (sys.executable, os.path.abspath(__file__))
    write(os.path.join(INSTALL_DIR, "Smatchet.exe"), launcher % ("app --version " + version), executable=True)
    write(os.path.join(INSTALL_DIR, "unins000.exe"), launcher % "uninstall", executable=True)
    write(os.path.join(INSTALL_DIR, "payload.dll"), "payload of %s\n" % version)
    write(REGISTRY, json.dumps({"UninstallString": '"%s"' % os.path.join(INSTALL_DIR, "unins000.exe"),
                                "DisplayVersion": version}))
    write(SHORTCUT, "shortcut\n")
    return 0


def uninstall():
    for path in [os.path.join(INSTALL_DIR, name) for name in ("Smatchet.exe", "unins000.exe", "payload.dll")] + [SHORTCUT, REGISTRY]:
        try:
            os.remove(path)
        except OSError:
            pass
    return 0


# --------------------------------------------------------------------------- the app

# name -> (destructive, supports dry-run, required parameters)
COMMANDS = {
    "app.quit": (True, False, ()),
    "app.set_readonly": (True, True, ("on",)),
    "app.version": (False, False, ()),
    "cache.recreate": (True, True, ()),
    "debug.lua_eval": (True, False, ("code",)),
    "offline.prune_dead": (True, True, ()),
    "commands.list": (False, False, ()),
    "commands.search": (False, False, ("query",)),
    "config.get": (False, False, ()),
    "config.set": (True, True, ("key", "value")),
    "offline.list_pending": (False, False, ()),
    "pane.list": (False, False, ()),
    "scenario.list": (False, False, ()),
    "scenario.run": (True, True, ("name",)),
    "sync.incremental": (False, True, ()),
    "ticket.create": (True, True, ("projectKey", "summary")),
    "tickets.get": (False, False, ("id",)),
    "tickets.list_active": (False, False, ()),
    "view.current": (False, False, ()),
}
SETTINGS = {"readOnlyMode": "read_only_mode", "trackerType": "tracker_type", "domain": "domain", "email": "email",
            "logMinLevel": "log_min_level"}


class App:
    def __init__(self, version, port=0):
        self.version = version
        self.faulty = FAULT_VERSION in (version, "all")
        self.late = False
        self.fault = FAULT if self.faulty else ""
        self.port = port
        self.token = os.environ.get("SMATCHET_MCP_SPAWN_TOKEN", "")
        os.makedirs(USER_DATA, exist_ok=True)
        self.config_path = os.path.join(USER_DATA, "smatchet_config.json")
        self.config = read_json(self.config_path, {})
        self.config.setdefault("read_only_mode", True)
        # What differs from run to run in a real build, and must not count as a difference: a token
        # encrypted for this user and this moment, and the time of the last start.
        blob = "AQAAANCMnd8BFdERjHoAwE/Cl+sBAAAA" + base64.b64encode(os.urandom(48)).decode("ascii")
        self.config["token_enc"] = blob
        if self.fault == "secret-in-clear":
            del self.config["token_enc"]
            self.config["token"] = os.environ.get("SMATCHET_TRACKER_TOKEN", "")
        self.config["last_started"] = "2020-02-02T02:02:02.000Z" if self.fault == "stale-time" else now_text()
        if self.fault == "file-setting-changed":
            self.config["grid_row_height"] = 30
        self.commands = dict(COMMANDS)
        if self.fault == "command-added":
            self.commands["sync.tracker_status"] = (False, False, ())
        if self.fault == "grid-commands-added":
            for name in ("pane.new", "pane.close", "pane.reopen", "grid.column.move_left", "grid.column.move_right",
                         "grid.column.narrow", "grid.column.widen", "view.save_active", "view.save_as_new"):
                self.commands[name] = (False, False, ())
        self.pane_drawn_at = 0.0  # a pane draws its grid, and so has columns, a moment after it is opened
        if self.fault == "command-removed":
            del self.commands["commands.search"]
        if self.fault == "command-unclassified":
            self.commands["zz.not_in_the_script"] = (False, False, ())
        self.db = sqlite3.connect(os.path.join(USER_DATA, DB), check_same_thread=False)
        self.db.executescript(
            "CREATE TABLE IF NOT EXISTS tickets_v2 (backend_key TEXT NOT NULL, id TEXT NOT NULL, summary TEXT, "
            "status TEXT, fetched_at TEXT, PRIMARY KEY(backend_key, id));"
            "CREATE TABLE IF NOT EXISTS pending_creates (id INTEGER PRIMARY KEY AUTOINCREMENT, payload TEXT NOT NULL, "
            "backend_key TEXT NOT NULL, attempts INTEGER NOT NULL DEFAULT 0, last_error TEXT, claimed_at TEXT);")
        if self.fault == "db-schema-changed":
            self.db.execute("CREATE TABLE IF NOT EXISTS added_by_the_candidate (id INTEGER PRIMARY KEY)")
        self.db.execute("PRAGMA user_version = 1")
        self.db.commit()
        self.save()
        if self.fault == "file-added":
            write(os.path.join(USER_DATA, "added_by_the_candidate.json"), "{}\n")
        self.lock = threading.Lock()
        self.started_with_queue = bool(self.db.execute("SELECT COUNT(*) FROM pending_creates").fetchone()[0])
        self.replay()
        self.sync()

    def save(self):
        write(self.config_path, json.dumps(self.config, indent=1))
        write(os.path.join(USER_DATA, "imgui.ini"),
              "[Window][Main]\nPos=0,0\nSize=1920,1009\n\n[Docking][Data]\n"
              "DockNode  ID=0x00000001 Pos=0,0 Size=1920,1009 Split=X\n"
              "DockNode  ID=0x00000002 Parent=0x00000001 SizeRef=%d,1009\n"
              "DockNode  ID=0x00000003 Parent=0x00000001 SizeRef=1220,1009\n"
              % (200 if self.fault == "dock-changed" else 700))
        os.makedirs(os.path.join(USER_DATA, "layouts"), exist_ok=True)
        write(os.path.join(USER_DATA, "layouts", "default.json"),
              json.dumps({"columns": 4 if self.fault == "nested-file-changed" else 3}))
        write(os.path.join(USER_DATA, "instance.json"), json.dumps({"pid": os.getpid(), "port": self.port}))

    # ----------------------------------------------------------------- the tracker

    @property
    def github(self):
        return self.config.get("tracker_type") == "GitHub"

    @property
    def plane(self):
        return self.config.get("tracker_type") == "Plane"

    @property
    def linear(self):
        return self.config.get("tracker_type") == "Linear"

    @property
    def backend(self):
        return self.config.get("tracker_type", "Jira")

    def http(self, method, path, body=None):
        domain = self.config.get({"Jira": "domain", "GitHub": "github_base_url", "Plane": "plane_url",
                                  "Linear": "linear_base_url"}.get(
            self.config.get("tracker_type"), ""))
        if not domain:
            raise OSError("no tracker configured")
        token = os.environ.get("SMATCHET_TRACKER_TOKEN", "")
        credentials = "%s:%s" % (self.config.get("email", ""), token)
        headers = {"Authorization": "Bearer " + token if self.github
                   else "Basic " + base64.b64encode(credentials.encode()).decode(),
                   "Content-Type": "application/json", "Accept": "application/json", "User-Agent": "Smatchet"}
        if self.plane:
            del headers["Authorization"]
            headers["X-API-Key"] = token
        if self.linear:
            headers["Authorization"] = token
        if self.fault == "request-header-changed":
            headers["Accept"] = "*/*"
        request = urllib.request.Request(domain + path, data=None if body is None else json.dumps(body).encode("utf-8"),
                                         method=method, headers=headers)
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        with opener.open(request, timeout=5) as response:
            text = response.read().decode("utf-8")
            return json.loads(text) if text else None

    def github_sync(self):
        document = "query($q: String!) { search(query: $q, type: ISSUE) { nodes { number title state } } }"
        if self.fault == "github-read-changed":
            document = document.replace("state", "state body")
        repository = "%s/%s" % (self.config["github_owner"], self.config["github_repo"])
        try:
            answer = self.http("POST", "/graphql", {"query": document, "variables": {"q": "repo:%s is:issue" % repository}})
        except (OSError, ValueError):
            return False
        self.db.execute("DELETE FROM tickets_v2")
        for issue in answer["data"]["search"]["nodes"]:
            title = issue["title"] + (" (as the candidate stores it)" if self.fault == "github-value-changed" else "")
            self.db.execute("INSERT INTO tickets_v2 VALUES ('GitHub', ?, ?, ?, ?)",
                            ("%s#%d" % (repository, issue["number"]), title, issue["state"].lower(), now_text()))
        self.db.commit()
        return True

    def plane_project(self):
        """The project the workspace lists: its route and its identifier."""
        workspace = "/api/v1/workspaces/" + self.config["plane_workspace_slug"]
        project = self.http("GET", workspace + "/projects/?per_page=100")["results"][0]
        return "%s/projects/%s" % (workspace, project["id"]), project["identifier"]

    def plane_sync(self):
        expand = "assignees,labels,state" + (",parent" if self.fault == "plane-read-changed" else "")
        try:
            route, identifier = self.plane_project()
            items = self.http("GET", "%s/work-items/?per_page=100&expand=%s" % (route, urllib.parse.quote(expand)))["results"]
        except (OSError, ValueError):
            return False
        self.db.execute("DELETE FROM tickets_v2")
        for item in items:
            name = item["name"] + (" (as the candidate stores it)" if self.fault == "plane-value-changed" else "")
            self.db.execute("INSERT INTO tickets_v2 VALUES ('Plane', ?, ?, ?, ?)",
                            ("%s-%d" % (identifier, item["sequence_id"]), name, item["state"]["name"], now_text()))
        self.db.commit()
        return True

    def linear_sync(self):
        document = "query($filter: IssueFilter) { issues(filter: $filter) { nodes { identifier title state { name } } } }"
        if self.fault == "linear-read-changed":
            document = document.replace("title", "title url")
        team = {"team": {"key": {"eq": self.config["linear_team_key"]}}}
        try:
            answer = self.http("POST", "", {"query": document, "variables": {"filter": team}})
        except (OSError, ValueError):
            return False
        self.db.execute("DELETE FROM tickets_v2")
        for issue in answer["data"]["issues"]["nodes"]:
            title = issue["title"] + (" (as the candidate stores it)" if self.fault == "linear-value-changed" else "")
            self.db.execute("INSERT INTO tickets_v2 VALUES ('Linear', ?, ?, ?, ?)",
                            (issue["identifier"], title, issue["state"]["name"], now_text()))
        self.db.commit()
        return True

    def sync(self):
        if self.github:
            return self.github_sync()
        if self.plane:
            return self.plane_sync()
        if self.linear:
            return self.linear_sync()
        try:
            asked = time.time()
            found = self.http("GET", "/rest/api/3/search/jql?jql=" + urllib.parse.quote("project = UPG"))
            # A race: once an answer comes late, this start keeps what it listed before.
            self.late = self.late or time.time() - asked > 0.5
            if self.fault == "lists-before-the-sync" and self.late:
                return True
            if self.fault == "request-extra-read":
                self.http("GET", "/rest/api/3/myself")
            if self.fault == "stray-request":  # as another program on the machine would send one
                try:
                    urllib.request.build_opener(urllib.request.ProxyHandler({})).open(
                        urllib.request.Request(self.config["domain"] + "/rest/api/3/myself", method="DELETE",
                                               headers={"Authorization": "Basic b3RoZXI="}), timeout=5).close()
                except OSError:
                    pass
            if self.fault == "request-head":
                try:
                    self.http("HEAD", "/rest/api/3/myself")
                except (OSError, ValueError):
                    pass
            if self.fault == "request-read-storm":
                for _ in range(12):
                    self.http("GET", "/rest/api/3/search/jql?jql=" + urllib.parse.quote("project = UPG"))
        except (OSError, ValueError):
            return False
        self.db.execute("DELETE FROM tickets_v2")
        for issue in found["issues"]:
            summary = issue["fields"]["summary"]
            if self.fault == "db-value-changed" and issue["key"] == "UPG-2":
                summary += " (as the candidate stores it)"
            if self.fault == "db-row-lost" and issue["key"] == "UPG-3":
                continue
            self.db.execute("INSERT INTO tickets_v2 VALUES ('Jira', ?, ?, ?, ?)",
                            (issue["key"], summary, issue["fields"]["status"]["name"], now_text()))
        self.db.commit()
        return True

    def send_create(self, payload):
        if self.github:
            body = {"title": payload["summary"]}
            if self.fault == "github-body-changed":
                body["labels"] = ["added-by-the-candidate"]
            created = self.http("POST", "/repos/%s/issues" % payload["projectKey"], body)
            return {"key": "%s#%d" % (payload["projectKey"], created["number"])}
        if self.plane:
            route, identifier = self.plane_project()
            body = {"name": payload["summary"]}
            if self.fault == "plane-body-changed":
                body["priority"] = "urgent"
            created = self.http("POST", route + "/work-items/", body)
            return {"key": "%s-%d" % (identifier, created["sequence_id"])}
        if self.linear:
            given = {"teamId": self.config["linear_team_id"], "title": payload["summary"]}
            if self.fault == "linear-body-changed":
                given["priority"] = 1
            document = "mutation($input: IssueCreateInput!) { issueCreate(input: $input) { success issue { identifier } } }"
            created = self.http("POST", "", {"query": document, "variables": {"input": given}})
            return {"key": created["data"]["issueCreate"]["issue"]["identifier"]}
        body = {"fields": {"issuetype": {"name": "Task"}, "project": {"key": payload["projectKey"]},
                           "summary": payload["summary"]}}
        if self.fault == "request-body-changed":
            body["fields"]["labels"] = ["added-by-the-candidate"]
        created = self.http("POST", "/rest/api/3/issue", body)
        if self.fault == "request-extra-write":
            try:  # a write nobody asked for; the stand-in answers it, and records it
                self.http("PUT", "/rest/api/3/issue/UPG-1", {"fields": {"summary": "changed by the candidate"}})
            except (OSError, ValueError):
                pass
        return created

    def replay(self):
        rows = self.db.execute("SELECT id, payload FROM pending_creates ORDER BY id").fetchall()
        if self.fault == "replay-reordered":
            rows.reverse()
        for row_id, payload in rows:
            try:
                self.send_create(json.loads(payload))
            except (OSError, ValueError) as error:
                self.db.execute("UPDATE pending_creates SET attempts = attempts + 1, last_error = ? WHERE id = ?",
                                (str(error), row_id))
                continue
            self.db.execute("DELETE FROM pending_creates WHERE id = ?", (row_id,))
        self.db.commit()

    # ----------------------------------------------------------------- commands

    def listed(self):
        items = []
        for name in sorted(self.commands):
            destructive, dry_run, required = self.commands[name]
            params = [{"name": parameter, "type": "string", "required": True} for parameter in required]
            if self.fault == "param-added" and name == "tickets.get":
                params.append({"name": "expand", "type": "string", "required": False})
            items.append({"name": name, "category": name.split(".")[0], "summary": "prose of %s: %s" % (self.version, name),
                          "destructive": destructive, "idempotent": not destructive, "dryRunSupported": dry_run,
                          "asyncCompletes": False, "params": params, "aliases": []})
        return items

    def tools(self):
        tools = []
        for item in self.listed():
            properties = {parameter["name"]: {"type": "string"} for parameter in item["params"]}
            if self.fault == "tool-schema-changed" and item["name"] == "tickets.get":
                properties["id"] = {"type": "integer"}
            if self.fault == "tool-summary-schema" and item["name"] == "ticket.create":
                properties["summary"] = {"type": "integer"}  # a PARAMETER called summary, not a describing text
            tools.append({"name": item["name"], "description": item["summary"],
                          "inputSchema": {"type": "object", "properties": properties,
                                          "required": [parameter["name"] for parameter in item["params"] if parameter["required"]]}})
        tools.append({"name": "run_lua", "description": "runs Lua",
                      "inputSchema": {"type": "object", "properties": {"mode": {"type": "string"}, "code": {"type": "string"}}}})
        return tools

    def tickets(self):
        rows = self.db.execute("SELECT id, summary, status, fetched_at FROM tickets_v2 ORDER BY id").fetchall()
        return [{"id": row[0], "summary": row[1], "status": row[2], "fetchedAt": row[3]} for row in rows]

    def run(self, name, args):
        """Returns the command's data, or raises Refused(code)."""
        if name == "run_lua":  # a tool of the endpoint, not a command: it is not in commands.list
            return self.lua(str(args.get("code", "")))
        if name not in self.commands:
            raise Refused("unknown-command")
        destructive, dry_run, required = self.commands[name]
        for parameter in required:
            if parameter not in args:
                raise Refused("missing-required-arg", "missing %s" % parameter)
        if args.get("__dry_run"):
            if not dry_run:
                raise Refused("dry-run-unsupported")
            return {"dryRun": True, "wouldRun": name}
        if destructive and not args.get("__confirm"):
            raise Refused("confirm-required")
        return getattr(self, "do_" + name.replace(".", "_"))(args)

    def do_app_quit(self, args):
        return {"quitting": True}

    def do_app_set_readonly(self, args):
        self.config["read_only_mode"] = bool(args["on"])
        self.save()
        return {"readOnly": self.config["read_only_mode"]}

    def do_app_version(self, args):
        if BOTH == "step-fails" or self.fault == "step-fails":
            raise Refused("handler-error", "the version cannot be read")
        data = {"version": self.version, "build": "stub", "startedAt": now_text(), "uptimeMs": int(time.time() * 1000)}
        commit = hashlib.sha1(("stub " + self.version).encode("utf-8")).hexdigest()
        data["git"] = {"sha": commit, "shaShort": commit[:12], "branch": "v" + self.version, "shallow": False}
        if self.fault == "answer-changed":
            data["build"] = "stub-changed"
        if self.fault == "answer-key-added":
            data["channel"] = "stable"
        return data

    def do_cache_recreate(self, args):
        return {"recreated": True}

    def do_offline_prune_dead(self, args):
        return {"pruned": 0}

    # Longer than one slice of the walk, with names of several bytes a character in the first slice, as a sol
    # state has them. `error` is reached by lookup only, the way a sandbox offers it.
    LUA_GLOBALS = dict([("print", "function"), ("smatchet", "table"), ("smatchet.get_active_tickets", "function"),
                        ("smatchet.get_ticket", "function"), ("sol.\u2622\u2622", "userdata"), ("a,b=c", "number"),
                        ("string", "table"), ("string.sub", "function"), ("tracker", "table"),
                        ("tracker.get_type", "function")]
                       + [("zz_filler_%02d" % index, "function") for index in range(60)])
    LUA_BY_LOOKUP = {"error": "function"}

    @staticmethod
    def lua_escaped(name):
        return "".join(chr(byte) if chr(byte).isalnum() and byte < 128 or byte == 0x5F else "%%%02X" % byte
                       for byte in name.encode("utf-8"))

    def lua(self, code):
        """What the stub knows of Lua: the walk of the globals (cut by bytes, the way Lua cuts), one failing call."""
        if self.fault == "lua-refused":
            raise Refused("forbidden", "Lua over the endpoint is off")
        walk = re.search(r"pairs\(_G\).*, (\d+), (\d+)\)$", code, re.DOTALL)
        if walk:
            names = dict(self.LUA_GLOBALS)
            probed = re.search(r"string\.gmatch\('([A-Za-z0-9_ ]+)'", code)
            for name in (probed.group(1).split() if probed else ()):
                if name in self.LUA_BY_LOOKUP and not (self.fault == "lua-lookup-removed" and name == "error"):
                    names[name] = self.LUA_BY_LOOKUP[name] + ("*" if "h[n] = '*'" in code else "")
            if self.fault == "lua-listed-now-by-lookup" and probed and "print" in probed.group(1).split():
                names["print"] += "*"
            if self.fault == "lua-binding-removed":
                del names["smatchet.get_ticket"]
            escaped = "string.format('%%%02X'" in code
            pairs = []
            for name, kind in names.items():
                top, dot, member = name.partition(".") if name.split(".")[0] in names and "." in name else (name, "", "")
                shown = (self.lua_escaped(top) + dot + self.lua_escaped(member)) if escaped else name
                pairs.append(shown + "=" + kind)
            listing = ",".join(sorted(pairs)).encode("utf-8")
            piece = listing[int(walk.group(1)) - 1:int(walk.group(2))].decode("utf-8", errors="replace")
            stated = len(listing) + (5 if self.fault == "lua-length-wrong" else 0)
            if self.fault == "lua-length-changes":
                stated += int(walk.group(1)) // 700
            return ("%d:%s" % (stated, piece)) if "return #s .. ':'" in code and self.fault != "lua-no-length" else piece
        if "undefined_differential_function" in code:
            raise Refused("handler-error", "attempt to call a nil value")
        return "stub"

    def do_debug_lua_eval(self, args):
        return {"result": self.lua(args["code"])}

    def do_commands_list(self, args):
        return {"items": self.listed(), "total": len(self.commands), "hasMore": False}

    def do_commands_search(self, args):
        return {"items": [name for name in sorted(self.commands) if str(args["query"]) in name]}

    def do_config_get(self, args):
        if "key" in args:
            return {"key": args["key"], "value": self.config.get(SETTINGS.get(args["key"], args["key"]))}
        return dict(self.config)

    def do_config_set(self, args):
        if args["key"] not in SETTINGS:
            raise Refused("validation-error", "no such key")
        value = args["value"]
        self.config[SETTINGS[args["key"]]] = (value == "true") if args["key"] == "readOnlyMode" else value
        self.save()
        return {"key": args["key"], "restartRequired": True}

    def do_offline_list_pending(self, args):
        rows = self.db.execute("SELECT id, attempts, payload FROM pending_creates ORDER BY id").fetchall()
        return {"creates": {"items": [{"id": row[0], "attempts": row[1], "payload": json.loads(row[2])} for row in rows],
                            "total": len(rows)}, "fieldEdits": {"items": [], "total": 0}}

    def do_pane_list(self, args):
        return {"items": [{"id": "main", "title": "Main", "viewId": "default_view", "focused": True}]}

    def do_scenario_list(self, args):
        return {"items": [{"name": name} for name in SCENARIOS
                          if not (self.fault == "scenario-removed" and name == "dock-gap-sentinel")]}

    def do_scenario_run(self, args):
        if args["name"] not in SCENARIOS:
            raise Refused("validation-error", "no such scenario")
        # The token field in Preferences is drawn before the picture is taken, and what is drawn first decides where
        # later characters lie in the font texture: a real build's picture changes with the token (#3528).
        if re.search("[0-9a-f]{32}$", os.environ.get("SMATCHET_TRACKER_TOKEN", "")):
            raise Refused("validation-error", "a screenshot was started with this run's own token")
        path = args.get("screenshotPath")
        if path:
            self.draw(args["name"], path)
        return {"name": args["name"], "frames": 20, "meanFrameMs": (os.getpid() % 7) + 1.5}

    def do_sync_incremental(self, args):
        return {"started": self.sync()}

    def do_ticket_create(self, args):
        if self.config.get("read_only_mode"):
            raise Refused("backend-error", "Create failed: Read-only mode is enabled in Preferences.")
        payload = {"projectKey": args["projectKey"], "summary": args["summary"]}
        if not args.get("offline"):
            try:
                if self.fault != {"GitHub": "github-write-not-sent", "Plane": "plane-write-not-sent",
                                   "Linear": "linear-write-not-sent"}.get(
                        self.backend, "write-not-sent"):
                    created = self.send_create(payload)
                    self.sync()
                    return {"queued": False, "id": created["key"]}
                return {"queued": False, "id": "UPG-4"}
            except (OSError, ValueError):
                pass
        error = "left by the candidate" if self.fault == "queue-error-set" else None
        self.db.execute("INSERT INTO pending_creates (payload, backend_key, last_error, claimed_at) VALUES (?, ?, ?, ?)",
                        (json.dumps(payload), self.backend, error, now_text()))
        self.db.commit()
        # The app looks at its queue at once when the first issue is put in it, and seconds later after that.
        if (self.fault != "queue-not-tried"
                and self.db.execute("SELECT COUNT(*) FROM pending_creates").fetchone()[0] == 1):
            self.replay()
        return {"queued": True}

    def do_tickets_get(self, args):
        for ticket in self.tickets():
            if ticket["id"] == args["id"]:
                return ticket
        raise Refused("not-found")

    # The new commands answer as the app does: a column goes by its key and only once the pane has drawn it
    # (GestureKeyCommands.cpp), and a view without an unsaved change is not saved (AppViewCommands.cpp).
    def do_pane_new(self, args):
        self.pane_drawn_at = time.time() + 0.02  # shorter than a settled step waits at the bats cases' speed
        return {"requested": True}

    do_pane_reopen = do_pane_new

    def do_pane_close(self, args):
        return {"requested": True}

    def do_grid_column_move_left(self, args):
        drawn = ("id", "field:summary", "field:status") if time.time() >= self.pane_drawn_at else ()
        if args.get("column") not in drawn:
            raise Refused("validation-error", "The focused grid pane draws no column \"%s\"." % args.get("column"))
        return {"requested": True}

    do_grid_column_move_right = do_grid_column_narrow = do_grid_column_widen = do_grid_column_move_left

    def do_view_save_active(self, args):
        raise Refused("handler-error", "The active view has no unsaved query change.")

    do_view_save_as_new = do_view_save_active

    def do_tickets_list_active(self, args):
        return {"items": self.tickets()}

    def do_view_current(self, args):
        return {"id": "default_view", "name": "Default View", "jql": "project = UPG"}

    def do_sync_tracker_status(self, args):
        return {"reachable": True}

    def do_zz_not_in_the_script(self, args):
        return {}

    # ----------------------------------------------------------------- a screenshot

    def draw(self, scenario, path):
        width, height = (48, 40) if self.fault == "image-size-changed" else (64, 40)
        pixels = bytearray()
        for y in range(height):
            for x in range(width):
                shade = (x * 3 + y * 5 + len(scenario) * 11) % 200
                pixels += bytes((shade, shade // 2, 200 - shade, 255))

        def paint(x, y, colour):
            pixels[(y * width + x) * 4:(y * width + x) * 4 + 3] = bytes(colour)

        if self.fault == "image-changed" and scenario == "dock-gap-sentinel":
            for y in range(10, 14):
                for x in range(20, 30):
                    paint(x, y, (255, 0, 255))
        if self.fault == "image-first-differs" and path.endswith("-1.png"):  # one capture in three is another picture
            for y in range(0, height // 2):
                for x in range(width):
                    paint(x, y, (0, 0, 0))
        if self.fault == "image-noise":  # a few pixels that differ from capture to capture
            for index in range(3):
                paint(5 + index, 5, tuple(os.urandom(3)))
        if self.fault == "image-unstable":  # most of the picture differs from capture to capture
            for y in range(0, height, 2):
                for x in range(width):
                    paint(x, y, tuple(os.urandom(3)))
        os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
        with open(path, "wb") as handle:
            handle.write(differential.encode_png(width, height, bytes(pixels)))

    def envelope(self, name, args):
        with self.lock:
            try:
                return {"ok": True, "command": name, "data": self.run(name, args)}
            except Refused as refused:
                return {"ok": False, "command": name, "error": {"code": refused.code, "message": str(refused)}}


# --------------------------------------------------------------------------- the endpoint


def keep_reading(app):
    """The never-quiet fault: a build that asks the tracker something all the time, for as long as it runs."""
    while True:
        try:
            app.http("GET", "/rest/api/3/myself")
        except (OSError, ValueError):
            pass
        time.sleep(0.002)


def serve(app):
    # Only in the session under test, the one that starts with queued creates: in the others every settled step
    # would wait out its whole limit.
    if app.fault == "never-quiet" and app.started_with_queue:
        for _ in range(3):
            threading.Thread(target=keep_reading, args=(app,), daemon=True).start()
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
            if self.authorised():
                self.reply(200, {"tools": app.tools()})

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if not self.authorised():
                return
            if self.path == "/mcp/messages":
                self.reply(200, self.rpc(body))
                return
            envelope = app.envelope(body["name"], body.get("arguments") or {})
            self.reply(200, {"content": [{"type": "text", "text": json.dumps(envelope)}]})
            if body["name"] == "app.quit" and envelope["ok"]:
                threading.Thread(target=self.server.shutdown).start()

        def rpc(self, body):
            method, params = body.get("method"), body.get("params") or {}
            answer = {"jsonrpc": "2.0", "id": body.get("id")}
            if method == "initialize":
                answer["result"] = {"protocolVersion": "2025-01-01" if app.fault == "rpc-changed" else "2024-11-05",
                                    "serverInfo": {"name": "Smatchet", "version": app.version}, "capabilities": {"tools": {}}}
            elif method == "tools/list":
                answer["result"] = {"tools": app.tools()}
            elif method == "resources/list":
                answer["result"] = {"resources": [{"uri": "smatchet://commands", "name": "commands"}]}
            elif method == "resources/read":
                answer["result"] = {"contents": [{"uri": params.get("uri"), "text": json.dumps(app.listed())}]}
            elif method == "tools/call":
                envelope = app.envelope(params.get("name"), params.get("arguments") or {})
                answer["result"] = {"content": [{"type": "text", "text": json.dumps(envelope)}], "isError": not envelope["ok"]}
            else:
                answer["error"] = {"code": -32601, "message": "Method not found"}
            return answer

    HTTPServer(("127.0.0.1", app.port), Handler).serve_forever()
    app.db.close()
    if app.fault == "exit-crash":
        return 0xC0000409 & 0xFF
    return 3 if app.fault == "exit-nonzero" else 0


# --------------------------------------------------------------------------- the command-line client


def command_line(version, argv):
    if "--help" in argv:
        print("usage: Smatchet.exe cmd <name> [--key=value ...] [--spawn] [--yes] [--dry-run] [--pretty]")
        return 0
    name, args, pretty = argv[0], {}, False
    for item in argv[1:]:
        if item == "--yes":
            args["__confirm"] = True
        elif item == "--dry-run":
            args["__dry_run"] = True
        elif item == "--pretty":
            pretty = True
        elif item.startswith("--mcp-port=") or item == "--spawn":
            continue
        elif item.startswith("--") and "=" in item:
            key, _, value = item[2:].partition("=")
            args[key] = value
    # What a real client prints while it starts an instance: a port and a log path that differ every time.
    sys.stderr.write("[spawn] launching ephemeral instance on port %d ...\n[spawn] child stdout/stderr \u2192 %s\n"
                     "[spawn] waiting for MCP ready (up to 30 s) ...\n[spawn] sending app.quit ...\n"
                     % (20000 + os.getpid() % 999, os.path.join(USER_DATA, "spawn-%d.log" % os.getpid())))
    app = App(version)
    if app.fault == "cli-warning":
        sys.stderr.write("[spawn] WARN: ephemeral instance is still shutting down after 10 s\n")
    envelope = app.envelope(name, args)
    app.db.close()
    if app.fault == "cli-output-changed" and name == "commands.search":
        envelope["data"]["note"] = "added by the candidate"
    print(json.dumps(envelope, indent=2 if pretty else None))
    if envelope["ok"]:
        return 0
    code = EXIT_CODES.get(envelope["error"]["code"], 4)
    return 4 if app.fault == "cli-exit-changed" and code == 5 else code


def main(argv):
    role = argv[0]
    if LEAKED:
        sys.stderr.write("stub %s: started with a CI credential in its environment: %s\n" % (role, ", ".join(LEAKED)))
        return 9
    if role == "install":
        return install(argv[argv.index("--version") + 1])
    if role == "uninstall":
        return uninstall()
    if role == "app":
        version = argv[argv.index("--version") + 1]
        rest = argv[3:]
        if rest and rest[0] == "cmd":
            return command_line(version, rest[1:])
        assert "--ephemeral" in rest, argv
        if FAULT == "no-start" and version == FAULT_VERSION:
            return 7
        return serve(App(version, int(rest[rest.index("--mcp-port") + 1])))
    raise SystemExit("unknown role %r" % role)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
