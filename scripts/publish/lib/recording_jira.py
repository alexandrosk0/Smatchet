"""recording_jira.py -- a Jira Cloud stand-in on 127.0.0.1 that records every request.

Used by scripts/publish/upgrade-matrix.py (release gate R3). A released Smatchet build is
pointed at it (`domain = http://127.0.0.1:<port>`; the builds accept plain http to a loopback
host) and talks to it over real HTTP, so what a build sends when it replays its offline queue
can be compared between versions. No real tracker, account or token is involved.

It answers what the Jira client asks for on its own (written from the client code, routes
under /rest/api/3): the reachability probe, the issue search, a field list of one field (the
summary, which a build must know to queue an edit of it), the other catalog lookups with empty
answers, issue creation, and an edit of the summary. Anything else gets 404 `{}` and is recorded
like the rest, so a route a newer build starts to need shows in the request log instead of
failing silently.

`down()` closes the listening socket: a request is then refused before it is sent, which is
what "offline" is for the builds (a 5xx answer to a create is treated as "may have been
applied" by current builds and would retire the queued row). `up()` listens again on the same
port, so the address a build saved in its config stays valid.

Standard library only. Not a test double for unit tests: tests/support has those.
"""

import base64
import json
import re
import socket
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, HTTPServer

PROJECT_KEY = "UPG"
CREATE_PATH = "/rest/api/3/issue"
READ_METHODS = ("GET", "HEAD", "OPTIONS")
SEARCH_PATH = "/rest/api/3/search/jql"
SEED_ISSUES = (
    ("Upgrade matrix issue one", "To Do"),
    ("Upgrade matrix issue two", "In Progress"),
    ("Upgrade matrix issue three \u2014 \u00e9\u00f1\u00fc \u65e5\u672c", "Done"),
)
FIELDS_PATH = "/rest/api/3/field"
SUMMARY_FIELD = {"id": "summary", "key": "summary", "name": "Summary", "custom": False,
                 "schema": {"type": "string", "system": "summary"}}
KEY_LIST = re.compile(r"\bkey\s+in\s*\(([^)]*)\)", re.IGNORECASE)
KEY_EQUALS = re.compile(r"\bkey\s*=\s*\"?([A-Za-z][A-Za-z0-9_]*-\d+)\"?", re.IGNORECASE)
PARENT_CLAUSE = re.compile(r"\bparent\s*(=|in\b)", re.IGNORECASE)


def summary_of(request):
    """The summary a recorded create request carries, or None."""
    body = request.get("body")
    if isinstance(body, dict) and isinstance(body.get("fields"), dict):
        return body["fields"].get("summary")
    return None


def comparable(request):
    """A recorded create request with its summary blanked: what two builds must agree on for the same queued row
    kind. Headers are left out; the stand-in already refuses a request without the right credentials."""
    body = json.loads(json.dumps(request.get("body")))
    if isinstance(body, dict) and isinstance(body.get("fields"), dict) and "summary" in body["fields"]:
        body["fields"]["summary"] = "<summary>"
    return {"method": request.get("method"), "path": request.get("path"), "body": body}


def free_port():
    """A port nobody listens on. Looked up by name when a stand-in is made, so the matrix's tests can give
    parallel runs separate ranges."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def moved_on(fixed, writes):
    """The fixed time `fixed` (at midnight), one second later for each of `writes`: a changed issue has a new
    `updated` time, and two builds that send the same writes get the same one."""
    return fixed.replace("T00:00:00", "T%02d:%02d:%02d" % (writes // 3600, writes // 60 % 60, writes % 60))


class RecordingTracker:
    """The server every stand-in shares: the switch, the request log, the credential check. A subclass holds the
    issues and answers: _seed(), _answer(), issue_keys(), and create_path, the route of an issue create."""

    create_path = ""
    credential_header = "Authorization"

    def __init__(self, log_path, authorization, port=None, record_headers=()):
        """`authorization`: the value a request must carry in `credential_header`; any other gets 401.
        `port`: listen there and not on a free port (release gate R5 gives two builds the same address).
        `record_headers`: lower-case names of request headers to keep with each recorded request; none by
        default, and never one that holds a credential (see _serve)."""
        self._lock = threading.Lock()
        self._log_path = log_path
        self._expected_auth = authorization
        self._held = 0
        self._holding = False
        self._requests = []
        self._issues = []
        self._seed()
        self._server = None
        self._thread = None
        # The port is picked once and kept: the builds save the address in their config.
        self.port = free_port() if port is None else int(port)
        self._record_headers = tuple(name.lower() for name in record_headers
                                     if name.lower() not in ("authorization", self.credential_header.lower()))
        self.url = "http://127.0.0.1:%d" % self.port
        self.up()

    @property
    def address(self):
        """What a build is given as the tracker's address."""
        return self.url

    @staticmethod
    def _is_search(method, path, body):
        """Whether a request asks for the list of issues."""
        raise NotImplementedError

    def hold_next_search(self, seconds):
        """The next request for the list of issues is answered that much later: what a build does in the meantime
        must not depend on how fast its tracker is."""
        with self._lock:
            self._held = seconds

    def _hold(self, method, path, body):
        with self._lock:
            seconds = self._held
            if not seconds or not self._is_search(method, path, body):
                return
            self._held = 0
            self._holding = True
        time.sleep(seconds)
        with self._lock:
            self._holding = False

    def holding(self):
        """Whether a search is being held back now: the build waits for its answer, and is not quiet."""
        with self._lock:
            return self._holding

    # ----------------------------------------------------------------- switch

    def up(self):
        if self._server is not None:
            return
        handler = self._handler_class()
        last_error = None
        for _ in range(50):
            try:
                server = HTTPServer(("127.0.0.1", self.port), handler)
                break
            except OSError as error:  # the port is still closing from the last down()
                last_error = error
                time.sleep(0.2)
        else:
            raise RuntimeError("recording_jira: cannot listen on 127.0.0.1:%d again: %s" % (self.port, last_error))
        self._server = server
        self._thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.1}, daemon=True)
        self._thread.start()

    def down(self):
        server, thread = self._server, self._thread
        self._server = None
        self._thread = None
        if server is not None:
            server.shutdown()
            server.server_close()
            thread.join(timeout=30)

    def close(self):
        self.down()

    # ----------------------------------------------------------------- what was recorded

    def mark(self):
        """A position in the request log; pass it to creates_since()."""
        with self._lock:
            return len(self._requests)

    def creates_since(self, mark):
        """The create requests the stand-in accepted since `mark`, in the order they arrived."""
        with self._lock:
            return [request for request in self._requests[mark:] if self._is_accepted_create(request)]

    def other_writes_since(self, mark):
        """Every request since `mark` that could change the tracker and is not an accepted create: any method
        but a read, whatever the stand-in answered. A real Jira the user is signed in to might accept it."""
        with self._lock:
            return [request for request in self._requests[mark:]
                    if request["method"] not in READ_METHODS and not self._is_accepted_create(request)]

    def refused_since(self, mark):
        """Copies of the requests since `mark` that did not carry the right credentials."""
        with self._lock:
            return [dict(request) for request in self._requests[mark:] if request["status"] == 401]

    def accepted_since(self, mark):
        """How many requests since `mark` carried the right credentials and were answered."""
        with self._lock:
            return sum(1 for request in self._requests[mark:] if request["status"] < 400)

    def requests_since(self, mark):
        """Copies of everything recorded since `mark`, in the order it arrived."""
        with self._lock:
            return [dict(request) for request in self._requests[mark:]]

    def request_count(self):
        with self._lock:
            return len(self._requests)

    # ----------------------------------------------------------------- internals

    def _seed(self):
        """Adds the issues the tracker starts with. Called before it listens."""

    def _answer(self, method, path, query, body):
        """Returns (status, JSON value)."""
        raise NotImplementedError

    def _is_accepted_create(self, request):
        return request["method"] == "POST" and request["path"] == self.create_path and request["status"] == 201

    def _record(self, entry):
        with self._lock:
            self._requests.append(entry)
            try:
                with open(self._log_path, "a", encoding="utf-8", newline="\n") as handle:
                    handle.write(json.dumps(entry, ensure_ascii=False, sort_keys=True) + "\n")
            except OSError:
                pass  # the log is evidence for a person; the checks read the list in memory

    def _handler_class(self):
        owner = self

        class Handler(BaseHTTPRequestHandler):
            # HTTP/1.0: one request per connection, so a build never keeps a connection that outlives down().
            protocol_version = "HTTP/1.0"
            # A client that connects and sends nothing must not hold down() (it joins the serving thread).
            timeout = 30

            def log_message(self, *args):
                pass

            def _serve(self, method):
                parsed = urllib.parse.urlsplit(self.path)
                query = urllib.parse.parse_qs(parsed.query, keep_blank_values=True)
                raw = b""
                length = int(self.headers.get("Content-Length") or 0)
                truncated, fault = False, None
                if length > 0:
                    try:
                        raw = self.rfile.read(length)
                    except OSError:  # the body stalled past the handler's timeout: recorded, as far as it came
                        truncated = True
                body = None
                if raw:
                    try:
                        body = json.loads(raw.decode("utf-8"))
                    except ValueError:
                        body = {"unparsed": raw.decode("utf-8", "replace")[:2000]}
                if self.headers.get(owner.credential_header) != owner._expected_auth:
                    status, answer = 401, {"errorMessages": ["The stand-in was not given its fixture credentials."]}
                else:
                    try:
                        owner._hold(method, parsed.path.rstrip("/") or "/", body)
                        status, answer = owner._answer(method, parsed.path.rstrip("/") or "/", query, body)
                    except Exception as error:  # noqa: BLE001 - a fault of the stand-in: the request must still be recorded
                        fault = type(error).__name__
                        status, answer = 500, {"errorMessages": ["The stand-in could not answer: %s." % fault]}
                entry = {"method": method, "path": parsed.path, "query": parsed.query, "body": body,
                         "status": status, "user_agent": self.headers.get("User-Agent", "")}
                if owner._record_headers:
                    # The credential itself is never kept: only whether it was the fixture's.
                    entry["headers"] = dict({name: self.headers.get(name) for name in owner._record_headers},
                                            authorization="<fixture credentials>" if status != 401 else "<other>")
                    if (status != 401 and owner.credential_header.lower() != "authorization"
                            and self.headers.get("Authorization") is not None):
                        entry["headers"]["authorization"] += ", and an Authorization header"
                if truncated:
                    entry["truncated"] = True
                if fault:
                    entry["stand_in_fault"] = fault
                owner._record(entry)
                payload = b"" if answer is None else json.dumps(answer).encode("utf-8")
                try:
                    self.send_response(status)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(payload)))
                    self.end_headers()
                    self.wfile.write(payload)
                except OSError:
                    pass  # the build gave up on the request; it is recorded all the same

            def do_GET(self):
                self._serve("GET")

            def do_POST(self):
                self._serve("POST")

            def do_PUT(self):
                self._serve("PUT")

            def do_DELETE(self):
                self._serve("DELETE")

            def do_PATCH(self):  # no client sends it today; unrecorded, it would pass as "no write"
                self._serve("PATCH")

            def __getattr__(self, name):
                # Any other method (HEAD, OPTIONS, one nobody thought of) is recorded and answered like the
                # rest. The base class would answer 501 and record nothing, and "sent nothing" would be wrong.
                if name.startswith("do_") and len(name) > 3:
                    return lambda: self._serve(name[3:])
                raise AttributeError(name)

        return Handler


class RecordingJira(RecordingTracker):
    create_path = CREATE_PATH

    def __init__(self, log_path, email="fixture@example.invalid", token="upgrade-matrix-fixture-token", port=None,
                 record_headers=()):
        self._email = email
        credentials = base64.b64encode(("%s:%s" % (email, token)).encode("utf-8")).decode("ascii")
        super().__init__(log_path, "Basic " + credentials, port, record_headers)

    def _seed(self):
        self._edits = {}  # issue key -> how often its summary was set
        for summary, status in SEED_ISSUES:
            self._add_issue(summary, status)

    def issue_keys(self):
        with self._lock:
            return sorted(issue["key"] for issue in self._issues)

    def _add_issue(self, summary, status="To Do"):
        number = len(self._issues) + 1
        issue = {
            "id": str(10000 + number),
            "key": "%s-%d" % (PROJECT_KEY, number),
            "fields": {
                "summary": summary,
                "status": {"id": "1", "name": status},
                "issuetype": {"id": "10001", "name": "Task"},
                # A fixed row version: a build that syncs by "what changed" sees these rows as unchanged.
                "created": "2026-01-01T00:00:00.000+0000",
                "updated": "2026-01-01T00:00:00.000+0000",
            },
        }
        self._issues.append(issue)
        return issue

    @staticmethod
    def _is_search(method, path, body):
        return path == SEARCH_PATH

    def _search(self, jql):
        with self._lock:
            issues = list(self._issues)
        if PARENT_CLAUSE.search(jql):
            return []  # "children of these rows": the seed issues have none
        listed = KEY_LIST.search(jql)
        if listed:
            wanted = {part.strip().strip("\"'").upper() for part in listed.group(1).split(",")}
            return [issue for issue in issues if issue["key"] in wanted]
        single = KEY_EQUALS.search(jql)
        if single:
            return [issue for issue in issues if issue["key"] == single.group(1).upper()]
        return issues

    def _edit(self, key, body):
        """An edit of the summary, and of nothing else. The issue's `updated` moves on, so a build that syncs by
        "what changed" reads the issue again."""
        fields = body.get("fields") if isinstance(body, dict) else None
        if not isinstance(fields, dict) or set(fields) != {"summary"} or not isinstance(fields["summary"], str):
            return 400, {"errorMessages": ["The stand-in accepts an edit of the summary only."], "errors": {}}
        with self._lock:
            for issue in self._issues:
                if issue["key"] == key:
                    self._edits[key] = self._edits.get(key, 0) + 1
                    issue["fields"]["summary"] = fields["summary"]
                    issue["fields"]["updated"] = moved_on(issue["fields"]["created"], self._edits[key])
                    return 204, None
        return 404, {}

    def _answer(self, method, path, query, body):
        """Returns (status, JSON value)."""
        if method == "PUT" and path.startswith(CREATE_PATH + "/"):
            return self._edit(path[len(CREATE_PATH) + 1:].upper(), body)
        if method == "GET":
            if path == "/rest/api/3/myself":
                return 200, {"accountId": "fixture-account", "displayName": "Fixture User", "emailAddress": self._email}
            if path == SEARCH_PATH:
                jql = (query.get("jql") or [""])[0]
                return 200, {"issues": self._search(jql), "isLast": True}
            if path == FIELDS_PATH:
                return 200, [SUMMARY_FIELD]
            if path == "/rest/api/3/users/search":
                return 200, []
            if path == "/rest/api/3/issue/createmeta":
                return 200, {"projects": []}
            if path == "/rest/api/3/project/%s" % PROJECT_KEY:
                return 200, {"id": "10000", "key": PROJECT_KEY, "name": "Upgrade matrix",
                             "issueTypes": [{"id": "10001", "name": "Task"}]}
            if path == "/rest/api/3/project/%s/component" % PROJECT_KEY:
                return 200, {"values": [], "isLast": True}
            if path.startswith(CREATE_PATH + "/"):
                key, _, part = path[len(CREATE_PATH) + 1:].partition("/")
                key = key.upper()
                with self._lock:
                    found = [issue for issue in self._issues if issue["key"] == key]
                if part == "editmeta" and found:
                    return 200, {"fields": {"summary": dict(SUMMARY_FIELD, required=True, operations=["set"])}}
                return (200, found[0]) if found and not part else (404, {})
        if method == "POST" and path == CREATE_PATH:
            summary = summary_of({"body": body})
            if not isinstance(summary, str) or not summary:
                return 400, {"errorMessages": [], "errors": {"summary": "You must specify a summary of the issue."}}
            with self._lock:
                issue = self._add_issue(summary)
            return 201, {"id": issue["id"], "key": issue["key"], "self": "%s%s/%s" % (self.url, CREATE_PATH, issue["id"])}
        return 404, {}
