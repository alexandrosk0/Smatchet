"""differential_github.py -- the GitHub stand-in of release gate R5 (scripts/publish/differential-run.py).

One repository, fixture/differential, with three issues and a merged pull request, served over
the REST routes and the GraphQL documents the client sends (frozen in
tests/contracts/requests-github.snap). Everything it holds is fixed, synthetic data: two builds
that send the same requests get the same answers.

It reads a GraphQL document only as far as it must: whether it is a search, a lookup of single
issues, the people search or the subscription. It returns every member it has, asked for or
not. Anything it does not know gets 404 (REST) or an `errors` list (GraphQL) and is recorded like
the rest, so a route or a document a newer build starts to need shows as a difference.

Standard library only.
"""

import os
import re
import sys
import urllib.parse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import recording_jira  # noqa: E402

OWNER, REPO = "fixture", "differential"
REPOSITORY = "/repos/%s/%s" % (OWNER, REPO)
USER = "fixture-user"
COMPARED_HEADERS = ("content-type", "accept", "user-agent", "x-github-api-version")
FIXED_TIME = "2026-01-01T00:00:00Z"
ISSUE = re.compile(r"^%s/issues/(\d+)(/[a-z]+)?(?:/([^/]+))?$" % re.escape(REPOSITORY))
# `i0:repository(owner:$o0,name:$r0){issueOrPullRequest(number:$n0){...`, one alias for each issue asked about.
ALIAS = re.compile(r"\b(\w+)\s*:\s*repository\s*\(\s*owner:\s*\$(\w+)\s*,\s*name:\s*\$(\w+)\s*\)\s*"
                   r"\{\s*(issueOrPullRequest|issue)\s*\(\s*number:\s*\$(\w+)\s*\)")
LABELS = ("bug", "enhancement")
MILESTONE = {"number": 1, "title": "Milestone one", "state": "open"}
SEEDS = (
    {"title": "Differential issue one", "state": "open", "labels": ["bug"], "assignees": [USER]},
    {"title": "Differential issue two", "state": "open", "labels": [], "assignees": []},
    {"title": "Differential issue three \u2014 \u00e9\u00f1\u00fc \u65e5\u672c", "state": "closed",
     "labels": ["bug", "enhancement"], "assignees": []},
    {"title": "Differential pull request", "state": "closed", "labels": [], "assignees": [], "pull": True},
)


def named(names):
    return [{"login": name} for name in names]


class DifferentialGitHub(recording_jira.RecordingTracker):
    create_path = REPOSITORY + "/issues"

    def __init__(self, log_path, port, token):
        super().__init__(log_path, "Bearer " + token, port, COMPARED_HEADERS)
        self._notes = 0

    def _seed(self):
        for seed in SEEDS:
            self._add(**seed)

    def _add(self, title, state="open", labels=(), assignees=(), pull=False, body=""):
        issue = {"number": len(self._issues) + 1, "title": title, "state": state, "labels": list(labels),
                 "assignees": list(assignees), "pull": pull, "body": body, "milestone": None, "writes": 0}
        self._issues.append(issue)
        return issue

    def issue_keys(self):
        """The ids a build lists in its default view, which asks for issues and not for pull requests."""
        with self._lock:
            return sorted("%s/%s#%d" % (OWNER, REPO, issue["number"]) for issue in self._issues if not issue["pull"])

    # ----------------------------------------------------------------- the two shapes of an issue

    def _rest(self, issue):
        number = issue["number"]
        value = {"id": 10000 + number, "node_id": "node-%d" % number, "number": number, "title": issue["title"],
                 "state": issue["state"], "body": issue["body"], "user": {"login": USER},
                 "assignee": {"login": issue["assignees"][0]} if issue["assignees"] else None,
                 "assignees": named(issue["assignees"]), "labels": [{"name": name} for name in issue["labels"]],
                 "milestone": issue["milestone"], "comments": 0, "created_at": FIXED_TIME,
                 "updated_at": recording_jira.moved_on(FIXED_TIME, issue["writes"]), "repository_url": self.url + REPOSITORY,
                 "html_url": "%s/%s/%s/issues/%d" % (self.url, OWNER, REPO, number)}
        if issue["pull"]:
            value["pull_request"] = {"merged_at": FIXED_TIME}
        return value

    @staticmethod
    def _node(issue):
        node = {"__typename": "PullRequest" if issue["pull"] else "Issue", "id": "node-%d" % issue["number"],
                "number": issue["number"], "title": issue["title"], "state": issue["state"].upper(), "body": issue["body"],
                "createdAt": FIXED_TIME,
                "updatedAt": recording_jira.moved_on(FIXED_TIME, issue["writes"]), "author": {"login": USER},
                "assignees": {"nodes": named(issue["assignees"])},
                "labels": {"nodes": [{"name": name} for name in issue["labels"]]},
                "milestone": issue["milestone"], "comments": {"totalCount": 0},
                "repository": {"name": REPO, "owner": {"login": OWNER}}, "viewerSubscription": "UNSUBSCRIBED",
                "parent": None, "subIssuesSummary": {"total": 0, "completed": 0, "percentCompleted": 0},
                "subIssues": {"nodes": [], "totalCount": 0, "pageInfo": {"hasNextPage": False, "endCursor": None}},
                "timelineItems": {"nodes": [], "pageInfo": {"hasPreviousPage": False, "hasNextPage": False,
                                                            "startCursor": None, "endCursor": None}}}
        if issue["pull"]:
            node.update({"state": "MERGED", "mergedAt": FIXED_TIME, "headRefName": "topic", "baseRefName": "main",
                         "mergeable": "UNKNOWN", "isDraft": False})
        return node

    # ----------------------------------------------------------------- answers

    def _answer(self, method, path, query, body):
        with self._lock:
            if path == "/graphql" and method == "POST":
                return 200, self._graphql(body if isinstance(body, dict) else {})
            return self._rest_answer(method, path, body if isinstance(body, dict) else {})

    @staticmethod
    def _is_search(method, path, body):
        return path == "/graphql" and isinstance(body, dict) and re.search(r"\bsearch\s*\(", str(body.get("query"))) is not None

    def _rest_answer(self, method, path, body):
        if method == "GET":
            fixed = {
                "/rate_limit": {"resources": {"core": {"limit": 5000, "remaining": 5000, "reset": 0}}},
                "/user": {"login": USER, "id": 1},
                "/user/repos": [{"id": 1, "full_name": "%s/%s" % (OWNER, REPO), "name": REPO, "owner": {"login": OWNER}}],
                REPOSITORY + "/assignees": named([USER]),
                REPOSITORY + "/labels": [{"name": name} for name in LABELS],
                REPOSITORY + "/milestones": [MILESTONE],
                REPOSITORY + "/issues/events": [],
                REPOSITORY + "/commits": [],
                "/orgs/%s/teams" % OWNER: [],
            }
            if path in fixed:
                return 200, fixed[path]
            if path == self.create_path:
                return 200, [self._rest(issue) for issue in self._issues]
        if method == "POST" and path == self.create_path:
            if not isinstance(body.get("title"), str) or not body["title"]:
                return 422, {"message": "Validation Failed"}
            issue = self._add(body["title"], body=str(body.get("body") or ""))
            self._change(issue, body)
            return 201, self._rest(issue)
        match = ISSUE.match(path)
        number = int(match.group(1)) if match else 0
        if not 1 <= number <= len(self._issues):
            return 404, {"message": "Not Found"}
        issue, part = self._issues[number - 1], match.group(2) or ""
        if part == "" and method == "GET":
            return 200, self._rest(issue)
        if part == "" and method == "PATCH":
            self._change(issue, body)
            issue["writes"] += 1
            return 200, self._rest(issue)
        if part == "/labels" and method == "POST" and isinstance(body.get("labels"), list):
            issue["writes"] += 1
            issue["labels"] += [str(name) for name in body["labels"] if str(name) not in issue["labels"]]
            return 200, [{"name": name} for name in issue["labels"]]
        if part == "/labels" and method == "DELETE" and match.group(3):
            name = urllib.parse.unquote(match.group(3))
            if name not in issue["labels"]:
                return 404, {"message": "Label does not exist"}
            issue["writes"] += 1
            issue["labels"].remove(name)
            return 200, [{"name": left} for left in issue["labels"]]
        if part == "/comments" and method == "GET":
            return 200, []
        if part == "/comments" and method == "POST":
            self._notes += 1
            issue["writes"] += 1
            return 201, {"id": 20000 + self._notes, "body": body.get("body"), "user": {"login": USER},
                         "created_at": FIXED_TIME, "updated_at": FIXED_TIME}
        return 404, {"message": "Not Found"}

    @staticmethod
    def _change(issue, body):
        for name in ("title", "state", "body"):
            if isinstance(body.get(name), str):
                issue[name] = body[name]
        for name in ("labels", "assignees"):
            if isinstance(body.get(name), list):
                issue[name] = [str(item) for item in body[name]]
        if "milestone" in body:
            issue["milestone"] = dict(MILESTONE) if body["milestone"] == MILESTONE["number"] else None

    def _graphql(self, body):
        document = str(body.get("query") or "")
        variables = body.get("variables") if isinstance(body.get("variables"), dict) else {}
        if re.search(r"\bsearch\s*\(", document):
            nodes = [self._node(issue) for issue in self._issues if self._wanted(issue, str(variables.get("q") or ""))]
            return {"data": {"search": {"issueCount": len(nodes), "nodes": nodes,
                                        "pageInfo": {"hasNextPage": False, "endCursor": None}}}}
        if "updateSubscription" in document:
            return {"data": {"updateSubscription": {"subscribable": {"viewerSubscription": "SUBSCRIBED"}}}}
        if "assignableUsers" in document:
            return {"data": {"repository": {"assignableUsers": {"nodes": named([USER])}}}}
        asked = ALIAS.findall(document)
        if asked:
            data, errors = {}, []
            for alias, owner, repo, member, number in asked:
                issue = self._find(variables.get(owner), variables.get(repo), variables.get(number))
                data[alias] = {member: issue}
                if issue is None:
                    errors.append({"type": "NOT_FOUND", "path": [alias, member], "message": "Could not resolve to an issue."})
            return dict({"data": data}, **({"errors": errors} if errors else {}))
        if re.search(r"\bissueOrPullRequest\s*\(", document):
            issue = self._find(variables.get("owner"), variables.get("repo"), variables.get("number"))
            return {"data": {"repository": {"issueOrPullRequest": issue}}}
        return {"data": None, "errors": [{"message": "The stand-in does not know this document."}]}

    def _find(self, owner, repo, number):
        if (owner, repo) != (OWNER, REPO) or not isinstance(number, int) or not 1 <= number <= len(self._issues):
            return None
        return self._node(self._issues[number - 1])

    @staticmethod
    def _wanted(issue, search):
        """The qualifiers that change the answer: of a pull request or an issue, open or closed, another repository."""
        words = search.lower().split()
        if ("is:issue" in words or "type:issue" in words) and issue["pull"]:
            return False
        if ("is:pr" in words or "type:pr" in words) and not issue["pull"]:
            return False
        if ("is:open" in words or "state:open" in words) and issue["state"] != "open":
            return False
        if ("is:closed" in words or "state:closed" in words) and issue["state"] == "open":
            return False
        repositories = [word[5:] for word in words if word.startswith("repo:")]
        return not repositories or "%s/%s" % (OWNER, REPO) in repositories
