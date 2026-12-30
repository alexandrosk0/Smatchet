"""differential_plane.py -- the Plane stand-in of release gate R5 (scripts/publish/differential-run.py).

One workspace with one project, DIF, and three work items, served over the REST routes the client
sends (frozen in tests/contracts/requests-plane.snap). Everything it holds is fixed, synthetic data: two
builds that send the same requests get the same answers.

`expand`, `fields` and `sequence_id__in` are honoured: the client reads an id and an expanded object on
different paths. Lists come whole, in one page. A written value is taken as it is, where Plane refuses a state
or a person that is not an id: the write is recorded either way, and is what is compared. A route it does not
know gets 404 and is recorded like the rest, so a route a newer build starts to need shows as a difference.

Standard library only.
"""

import os
import re
import sys
import urllib.parse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import recording_jira  # noqa: E402

WORKSPACE, PROJECT = "fixture-workspace", "DIF"
PROJECT_ID = "11111111-aaaa-4bbb-8ccc-000000000001"
USER = {"id": "33333333-aaaa-4bbb-8ccc-000000000001", "display_name": "fixture-user", "first_name": "Fixture",
        "last_name": "User", "email": "fixture@example.invalid"}
ROOT = "/api/v1/workspaces/%s" % WORKSPACE
PROJECT_ROOT = "%s/projects/%s" % (ROOT, PROJECT_ID)
COMPARED_HEADERS = ("content-type", "accept", "user-agent")
FIXED_TIME = "2026-01-01T00:00:00.000000Z"
ITEM = re.compile(r"^%s/work-items/([^/]+)(/[a-z-]+)?$" % re.escape(PROJECT_ROOT))
STATES = tuple({"id": "44444444-aaaa-4bbb-8ccc-00000000000%d" % (at + 1), "name": name, "group": group,
                "project": PROJECT_ID, "sequence": (at + 1) * 1000, "default": at == 0}
               for at, (name, group) in enumerate((("Todo", "unstarted"), ("In Progress", "started"), ("Done", "completed"))))
LABELS = tuple({"id": "55555555-aaaa-4bbb-8ccc-00000000000%d" % (at + 1), "name": name, "project": PROJECT_ID}
               for at, name in enumerate(("bug", "enhancement")))
CYCLE = {"id": "66666666-aaaa-4bbb-8ccc-000000000001", "name": "Cycle one", "project": PROJECT_ID}
SEEDS = (
    {"name": "Differential issue one", "state": STATES[0]["id"], "priority": "high", "labels": [LABELS[0]["id"]],
     "assignees": [USER["id"]]},
    {"name": "Differential issue two", "state": STATES[1]["id"]},
    {"name": "Differential issue three \u2014 \u00e9\u00f1\u00fc \u65e5\u672c", "state": STATES[2]["id"],
     "labels": [label["id"] for label in LABELS]},
)
WRITABLE = ("name", "state", "priority", "labels", "assignees", "description_html", "parent", "start_date", "target_date")


def page(results):
    return {"results": results, "count": len(results), "total_results": len(results), "next_page_results": False,
            "prev_page_results": False, "next_cursor": "100:1:0", "prev_cursor": "100:-1:1"}


def one_of(rows, wanted):
    return next((row for row in rows if row["id"] == wanted), wanted)


class DifferentialPlane(recording_jira.RecordingTracker):
    create_path = PROJECT_ROOT + "/work-items/"
    credential_header = "X-Api-Key"

    def __init__(self, log_path, port, token):
        super().__init__(log_path, token, port, COMPARED_HEADERS)
        self._notes = 0

    def _seed(self):
        for seed in SEEDS:
            self._add(seed)

    def _add(self, body):
        number = len(self._issues) + 1
        item = {"id": "22222222-aaaa-4bbb-8ccc-%012d" % number, "sequence_id": number, "project": PROJECT_ID,
                "workspace": WORKSPACE, "name": "", "state": STATES[0]["id"], "priority": "none", "labels": [],
                "assignees": [], "parent": None, "description_html": "<p></p>", "start_date": None, "target_date": None,
                "created_at": FIXED_TIME, "writes": 0, "created_by": USER["id"]}
        self._issues.append(item)
        self._change(item, body)
        return item

    @staticmethod
    def _change(item, body):
        item.update({name: body[name] for name in WRITABLE if name in body})

    def issue_keys(self):
        with self._lock:
            return sorted("%s-%d" % (PROJECT, item["sequence_id"]) for item in self._issues)

    @staticmethod
    def _shown(item, query):
        shown = dict(item, description_stripped=re.sub(r"<[^>]*>", "", item["description_html"] or ""),
                     updated_at=recording_jira.moved_on(FIXED_TIME, item["writes"]))
        del shown["writes"]
        expand = {name for value in query.get("expand", []) for name in value.split(",")}
        if "state" in expand:
            shown["state"] = one_of(STATES, item["state"])
        if "labels" in expand:
            shown["labels"] = [one_of(LABELS, label) for label in item["labels"] or []]
        if "assignees" in expand:
            shown["assignees"] = [one_of((USER,), person) for person in item["assignees"] or []]
            # v0.6.9 and v0.7.0 read the name from here only. Without it they store the id when the issues arrive before
            # the member list, which is chance (2 runs in 5). The current client reads this member before the expanded
            # user, so a fault in reading the user does not show here: drop it once v0.7.0 is no longer the old build.
            shown["assignee_details"] = shown["assignees"]
        fields = {name for value in query.get("fields", []) for name in value.split(",") if name}
        return {name: shown[name] for name in shown if name in fields} if fields else shown

    @staticmethod
    def _is_search(method, path, body):
        return method == "GET" and path == PROJECT_ROOT + "/work-items"

    def _answer(self, method, path, query, body):
        with self._lock:
            return self._rest_answer(method, path, query, body if isinstance(body, dict) else {})

    def _rest_answer(self, method, path, query, body):
        if method == "GET":
            fixed = {
                "/api/v1/users/me": USER,
                ROOT + "/projects": page([{"id": PROJECT_ID, "identifier": PROJECT, "name": "Differential"}]),
                PROJECT_ROOT + "/states": page(list(STATES)),
                PROJECT_ROOT + "/labels": page(list(LABELS)),
                PROJECT_ROOT + "/cycles": page([CYCLE]),
                PROJECT_ROOT + "/members": [USER],
                PROJECT_ROOT + "/work-item-types": [],
            }
            if path in fixed:
                return 200, fixed[path]
            if path == PROJECT_ROOT + "/work-items":
                numbers = {number for value in query.get("sequence_id__in", []) for number in value.split(",")}
                return 200, page([self._shown(item, query) for item in self._issues
                                  if not numbers or str(item["sequence_id"]) in numbers])
            by_key = re.match(r"^%s/work-items/%s-(\d+)$" % (re.escape(ROOT), PROJECT), path)
            if by_key and 1 <= int(by_key.group(1)) <= len(self._issues):
                return 200, self._shown(self._issues[int(by_key.group(1)) - 1], query)
        if method == "POST" and path == PROJECT_ROOT + "/work-items":
            if not isinstance(body.get("name"), str) or not body["name"]:
                return 400, {"name": ["This field is required."]}
            return 201, self._shown(self._add(body), {})
        if method == "POST" and path == "%s/cycles/%s/cycle-issues" % (PROJECT_ROOT, CYCLE["id"]):
            return 200, []
        match = ITEM.match(path)
        item = next((item for item in self._issues if match and item["id"] == urllib.parse.unquote(match.group(1))), None)
        if item is None:
            return 404, {"detail": "Not found."}
        part = match.group(2) or ""
        if part == "" and method == "GET":
            return 200, self._shown(item, query)
        if part == "" and method == "PATCH":
            self._change(item, body)
            item["writes"] += 1
            return 200, self._shown(item, {})
        if part in ("/comments", "/activities") and method == "GET":
            return 200, page([])
        if part == "/comments" and method == "POST":
            self._notes += 1
            item["writes"] += 1
            return 201, {"id": "77777777-aaaa-4bbb-8ccc-%012d" % self._notes, "comment_html": body.get("comment_html"),
                         "actor": USER["id"], "created_at": FIXED_TIME, "updated_at": FIXED_TIME}
        return 404, {"detail": "Not found."}
