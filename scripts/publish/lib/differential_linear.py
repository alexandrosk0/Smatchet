"""differential_linear.py -- the Linear stand-in of release gate R5 (scripts/publish/differential-run.py).

One team, DIF, with three issues, served over the GraphQL documents the client sends (frozen in
tests/contracts/requests-linear.snap). Everything it holds is fixed, synthetic data: two builds that send
the same requests get the same answers.

It reads a GraphQL document only as far as it must: which root field it asks for. It returns every member it
has, asked for or not. The issue filter is evaluated, because the client puts the whole view query there; every
issue counts as the user's own (`isMe`), as on the GitHub stand-in, so the default view lists them all. A
document or a filter it does not know gets an `errors` list and is recorded like the rest, so one a newer build
starts to need shows as a difference.

Standard library only.
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import recording_jira  # noqa: E402

GRAPHQL_PATH = "/graphql"
TEAM = {"id": "11111111-aaaa-4bbb-8ccc-000000000001", "key": "DIF", "name": "Differential"}
USER = {"id": "33333333-aaaa-4bbb-8ccc-000000000001", "name": "Fixture User", "displayName": "fixture-user",
        "email": "fixture@example.invalid", "url": "http://127.0.0.1/fixture-user", "isAssignable": True, "isMentionable": True}
ORGANIZATION = {"id": "88888888-aaaa-4bbb-8ccc-000000000001", "name": "Fixture", "urlKey": "fixture"}
COMPARED_HEADERS = ("content-type", "accept", "user-agent")
FIXED_TIME = "2026-01-01T00:00:00.000Z"
STATES = tuple({"id": "44444444-aaaa-4bbb-8ccc-00000000000%d" % (at + 1), "name": name, "type": kind}
               for at, (name, kind) in enumerate((("Todo", "unstarted"), ("In Progress", "started"), ("Done", "completed"))))
LABELS = tuple({"id": "55555555-aaaa-4bbb-8ccc-00000000000%d" % (at + 1), "name": name}
               for at, name in enumerate(("bug", "enhancement")))
PROJECT = {"id": "66666666-aaaa-4bbb-8ccc-000000000001", "name": "Project one"}
PRIORITIES = ("No priority", "Urgent", "High", "Medium", "Low")
SEEDS = (
    {"title": "Differential issue one", "stateId": STATES[0]["id"], "priority": 2, "labelIds": [LABELS[0]["id"]],
     "assigneeId": USER["id"]},
    {"title": "Differential issue two", "stateId": STATES[1]["id"], "projectId": PROJECT["id"]},
    {"title": "Differential issue three \u2014 \u00e9\u00f1\u00fc \u65e5\u672c", "stateId": STATES[2]["id"],
     "labelIds": [label["id"] for label in LABELS]},
)
WRITABLE = ("title", "description", "stateId", "priority", "labelIds", "assigneeId", "projectId")
COMPARISONS = {
    "eq": lambda value, wanted: value == wanted,
    "neq": lambda value, wanted: value != wanted,
    "in": lambda value, wanted: value in wanted,
    "nin": lambda value, wanted: value not in wanted,
    "gte": lambda value, wanted: value >= wanted,
    "gt": lambda value, wanted: value > wanted,
    "lte": lambda value, wanted: value <= wanted,
    "lt": lambda value, wanted: value < wanted,
    "eqIgnoreCase": lambda value, wanted: value.lower() == wanted.lower(),
    "containsIgnoreCase": lambda value, wanted: wanted.lower() in value.lower(),
}


class Refused(Exception):
    """An answer with an `errors` list."""


def connection(nodes):
    return {"nodes": list(nodes), "pageInfo": {"hasNextPage": False, "endCursor": None}}


def one_of(rows, wanted):
    return next((row for row in rows if row["id"] == wanted), None)


def matches(value, condition):
    """Whether `value` (an issue, a member of it, or a relation) meets one filter object of Linear's."""
    if not isinstance(condition, dict):
        raise Refused("The stand-in does not know this filter.")
    if isinstance(value, dict) and "nodes" in value:
        return any(matches(node, condition) for node in value["nodes"])
    for name, wanted in condition.items():
        if name == "and":
            met = all(matches(value, part) for part in wanted)
        elif name == "or":
            met = any(matches(value, part) for part in wanted)
        elif name == "null":
            met = (value is None) == bool(wanted)
        elif name == "isMe":
            met = True
        elif name in COMPARISONS:
            met = value is not None and COMPARISONS[name](value, wanted)
        elif value is None:
            met = False
        elif isinstance(value, dict) and name in value:
            met = matches(value[name], wanted)
        else:
            raise Refused("The stand-in does not know the filter `%s`." % name)
        if not met:
            return False
    return True


class DifferentialLinear(recording_jira.RecordingTracker):
    def __init__(self, log_path, port, token):
        super().__init__(log_path, token, port, COMPARED_HEADERS)
        self._notes = 0

    @property
    def address(self):
        return self.url + GRAPHQL_PATH

    def _seed(self):
        for seed in SEEDS:
            self._add(seed)

    def _add(self, given):
        issue = {"number": len(self._issues) + 1, "title": "", "description": "", "stateId": STATES[0]["id"], "priority": 0,
                 "labelIds": [], "assigneeId": None, "projectId": None, "writes": 0}
        self._issues.append(issue)
        self._change(issue, given)
        return issue

    @staticmethod
    def _change(issue, given):
        issue.update({name: given[name] for name in WRITABLE if name in given})

    def issue_keys(self):
        with self._lock:
            return sorted("%s-%d" % (TEAM["key"], issue["number"]) for issue in self._issues)

    def _node(self, issue):
        identifier = "%s-%d" % (TEAM["key"], issue["number"])
        priority = issue["priority"] if issue["priority"] in range(len(PRIORITIES)) else 0
        return {"id": "22222222-aaaa-4bbb-8ccc-%012d" % issue["number"], "identifier": identifier, "number": issue["number"],
                "title": issue["title"], "description": issue["description"],
                "url": "%s/fixture/issue/%s" % (self.url, identifier), "priority": priority, "priorityLabel": PRIORITIES[priority],
                "createdAt": FIXED_TIME,
                "updatedAt": recording_jira.moved_on(FIXED_TIME, issue["writes"]), "state": one_of(STATES, issue["stateId"]),
                "assignee": USER if issue["assigneeId"] == USER["id"] else None, "creator": USER,
                "labels": connection(one_of(LABELS, label) for label in issue["labelIds"] if one_of(LABELS, label)),
                "team": TEAM, "project": PROJECT if issue["projectId"] == PROJECT["id"] else None, "cycle": None, "parent": None,
                "trashed": None, "comments": connection([]), "subscribers": connection([]), "history": connection([])}

    # ----------------------------------------------------------------- answers

    @staticmethod
    def _can_create(given):
        return (isinstance(given, dict) and given.get("teamId") == TEAM["id"] and isinstance(given.get("title"), str)
                and bool(given["title"]))

    def _is_accepted_create(self, request):
        """Every GraphQL answer has status 200: what makes a create is the document, and that it was valid."""
        body = request["body"] if isinstance(request["body"], dict) else {}
        variables = body.get("variables") if isinstance(body.get("variables"), dict) else {}
        return (request["status"] == 200 and request["path"] == GRAPHQL_PATH
                and re.search(r"\bissueCreate\s*\(", str(body.get("query"))) is not None and self._can_create(variables.get("input")))

    @staticmethod
    def _is_search(method, path, body):
        return path == GRAPHQL_PATH and isinstance(body, dict) and re.search(r"\bissues\s*\(", str(body.get("query"))) is not None

    def _answer(self, method, path, query, body):
        if method != "POST" or path != GRAPHQL_PATH:
            return 404, {"errors": [{"message": "Not Found"}]}
        body = body if isinstance(body, dict) else {}
        variables = body.get("variables") if isinstance(body.get("variables"), dict) else {}
        with self._lock:
            try:
                return 200, {"data": self._graphql(str(body.get("query") or ""), variables)}
            except (Refused, TypeError, AttributeError) as error:
                return 200, {"data": None, "errors": [{"message": str(error)}]}

    def _graphql(self, document, variables):
        asks = lambda name: re.search(r"\b%s\s*\(" % name, document) is not None  # noqa: E731
        given = variables.get("input") if isinstance(variables.get("input"), dict) else {}
        if asks("issueCreate"):
            if not self._can_create(given):
                raise Refused("Argument Validation Error")
            return {"issueCreate": {"success": True, "issue": self._node(self._add(given))}}
        if asks("issueUpdate"):
            issue = self._find(variables.get("id"))
            self._change(issue, given)
            issue["writes"] += 1
            return {"issueUpdate": {"success": True, "issue": self._node(issue)}}
        if asks("issueBatchUpdate"):
            issues = [self._find(wanted) for wanted in variables.get("ids") or []]
            for issue in issues:
                self._change(issue, given)
                issue["writes"] += 1
            return {"issueBatchUpdate": {"success": True, "issues": [self._node(issue) for issue in issues]}}
        if asks("commentCreate"):
            self._find(given.get("issueId"))["writes"] += 1
            self._notes += 1
            return {"commentCreate": {"success": True, "comment": {"id": "77777777-aaaa-4bbb-8ccc-%012d" % self._notes}}}
        if asks("issueSubscribe"):
            self._find(variables.get("id"))
            return {"issueSubscribe": {"success": True}}
        if re.search(r"\bmutation\b", document):
            raise Refused("The stand-in does not know this document.")
        if asks("issues"):
            wanted = variables.get("filter") or {}
            return {"issues": connection(node for node in map(self._node, self._issues) if matches(node, wanted))}
        if asks("issue"):
            return {"issue": self._node(self._find(variables.get("id")))}
        if asks("users"):
            return {"users": connection([USER])}
        if asks("user"):
            return {"user": dict(USER, teams=connection([TEAM]))}
        if asks("teams"):
            wanted = variables.get("filter") or ({"key": {"eqIgnoreCase": variables["key"]}} if "key" in variables else {})
            return {"teams": connection([dict(TEAM, members=connection([USER]))] if matches(TEAM, wanted) else [])}
        if asks("team"):
            if variables.get("id") != TEAM["id"]:
                raise Refused("Entity not found: Team")
            return {"team": dict(TEAM, states=connection(STATES), members=connection([USER]), labels=connection(LABELS),
                                 projects=connection([PROJECT]))}
        if re.search(r"\bviewer\b", document):
            return {"viewer": USER, "organization": ORGANIZATION}
        raise Refused("The stand-in does not know this document.")

    def _find(self, wanted):
        """An issue by its id or its identifier: Linear takes either."""
        for issue in self._issues:
            node = self._node(issue)
            if wanted in (node["id"], node["identifier"]):
                return issue
        raise Refused("Entity not found: Issue")
