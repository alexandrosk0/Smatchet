"""differential_jira.py -- the Jira stand-in of release gate R5 (scripts/publish/differential-run.py).

recording_jira.RecordingJira answers what a build asks for on its own and accepts creates and an
edit of the summary; that is all release gate R3 needs. R5 also sends comments, worklogs and
transitions, so this subclass answers those routes and edits itself, serves a larger field
catalog, and keeps the compared request headers. Everything it holds is fixed, synthetic data: two builds
that send the same requests get the same answers.

Standard library only.
"""

import importlib.util
import os
import re

_spec = importlib.util.spec_from_file_location("recording_jira", os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                                              "recording_jira.py"))
recording_jira = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(recording_jira)

COMPARED_HEADERS = ("content-type", "accept", "user-agent")
ISSUE = re.compile(r"^/rest/api/3/issue/([A-Za-z][A-Za-z0-9_]*-\d+)(/[a-z]+)?$")
TRANSITIONS = (("11", "To Do"), ("21", "In Progress"), ("31", "Done"))
FIELDS = [
    {"id": "summary", "key": "summary", "name": "Summary", "custom": False, "schema": {"type": "string", "system": "summary"}},
    {"id": "status", "key": "status", "name": "Status", "custom": False, "schema": {"type": "status", "system": "status"}},
    {"id": "issuetype", "key": "issuetype", "name": "Issue Type", "custom": False,
     "schema": {"type": "issuetype", "system": "issuetype"}},
    {"id": "created", "key": "created", "name": "Created", "custom": False, "schema": {"type": "datetime", "system": "created"}},
    {"id": "updated", "key": "updated", "name": "Updated", "custom": False, "schema": {"type": "datetime", "system": "updated"}},
]


class DifferentialJira(recording_jira.RecordingJira):
    def __init__(self, log_path, port, token):
        super().__init__(log_path, token=token, port=port, record_headers=COMPARED_HEADERS)
        self._notes = 0
        self._writes = {}

    def _issue(self, key):
        with self._lock:
            for issue in self._issues:
                if issue["key"] == key.upper():
                    return issue
        return None

    def _written(self, issue):
        """Called with the lock held, for each accepted write to an issue."""
        self._writes[issue["key"]] = self._writes.get(issue["key"], 0) + 1
        issue["fields"]["updated"] = recording_jira.moved_on(issue["fields"]["created"], self._writes[issue["key"]])

    def _answer(self, method, path, query, body):
        if method == "GET" and path == "/rest/api/3/field":
            return 200, FIELDS
        if method == "GET" and path == "/rest/api/3/user/search":
            return 200, [{"accountId": "fixture-account-1", "accountType": "atlassian", "active": True,
                          "displayName": "Fixture User", "emailAddress": "fixture@example.invalid"}]
        match = ISSUE.match(path)
        if not match:
            return super()._answer(method, path, query, body)
        issue, part = self._issue(match.group(1)), match.group(2) or ""
        if issue is None:
            return 404, {"errorMessages": ["Issue does not exist or you do not have permission to see it."], "errors": {}}
        fields = body.get("fields") if isinstance(body, dict) and isinstance(body.get("fields"), dict) else {}
        if method == "PUT" and part == "":
            with self._lock:
                if isinstance(fields.get("summary"), str):
                    issue["fields"]["summary"] = fields["summary"]
                self._written(issue)
            return 204, None
        if method == "GET" and part == "/transitions":
            return 200, {"transitions": [{"id": number, "name": name, "to": {"id": number, "name": name}}
                                         for number, name in TRANSITIONS]}
        if method == "POST" and part == "/transitions":
            wanted = str((body.get("transition") or {}).get("id")) if isinstance(body, dict) else ""
            names = dict(TRANSITIONS)
            if wanted not in names:
                return 400, {"errorMessages": ["The transition is not valid for this issue."], "errors": {}}
            with self._lock:
                issue["fields"]["status"] = {"id": wanted, "name": names[wanted]}
                self._written(issue)
            return 204, None
        if method == "POST" and part in ("/comment", "/worklog"):
            with self._lock:
                self._notes += 1
                self._written(issue)
                number = 20000 + self._notes
            return 201, {"id": str(number), "self": "%s%s/%s" % (self.url, path, number)}
        if method == "GET" and part == "/votes":
            return 200, {"votes": 0, "hasVoted": False, "voters": []}
        if method == "GET" and part == "/watchers":
            return 200, {"watchCount": 0, "isWatching": False, "watchers": []}
        if method == "GET" and part == "/editmeta":
            return 200, {"fields": {"summary": {"required": True, "name": "Summary", "key": "summary",
                                                "schema": {"type": "string", "system": "summary"}, "operations": ["set"]}}}
        return super()._answer(method, path, query, body)
