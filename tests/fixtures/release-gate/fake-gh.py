#!/usr/bin/env python3
"""fake-gh.py — stands in for `gh` in tests/bats/release_gate.bats.

Serves the REST paths scripts/publish/release-gate.py reads from saved snapshots,
and records every POST. Driven by environment variables:

  FAKE_GH_PHASES   space-separated snapshot files; the fake serves the first until
                   the gate finishes one whole read (the commit-status call), then
                   the next, and stays on the last.
  FAKE_GH_STATE    directory for the phase counter and the POST log (`posts.log`).
  FAKE_GH_FAIL_ON  substring of a path: that call exits 1.
  FAKE_GH_FAIL_FIRST  number of calls that fail before calls start to succeed.
  FAKE_GH_GARBAGE_ON  substring of a path: that call prints text that is not JSON.
  FAKE_GH_TOTAL_COUNT_EXTRA  number added to every runs listing's total_count (a cut-short list).
  FAKE_GH_TOTAL_DRIFT  N: each reading of the unfiltered run count is one higher, up to N more.
  FAKE_GH_RUNS_CAP  the unfiltered runs listing serves only this many runs (GitHub's listing cap).
  FAKE_GH_POST_ERRORS  set: every POST is logged (accepted) and then exits 1.
  FAKE_GH_CALLS_LOG  set: every path that is read is appended to `calls.log` in FAKE_GH_STATE.
"""
import json
import os
import sys
from urllib.parse import parse_qs, urlsplit


def main(argv):
    if not argv or argv[0] != "api":
        sys.stderr.write("fake-gh: only `api` is implemented\n")
        return 2
    args = argv[1:]
    state = os.environ["FAKE_GH_STATE"]
    path = args[-1]
    counter = os.path.join(state, "calls")
    calls = int(open(counter).read()) if os.path.exists(counter) else 0
    open(counter, "w").write(str(calls + 1))
    if calls < int(os.environ.get("FAKE_GH_FAIL_FIRST", "0")):
        sys.stderr.write("fake-gh: HTTP 502\n")
        return 1
    if "-X" in args:
        with open(os.path.join(state, "posts.log"), "a") as log:
            log.write(" ".join(args) + "\n")
        if os.environ.get("FAKE_GH_POST_ERRORS"):
            # The request was accepted (it is in the log) and the answer was lost.
            sys.stderr.write("fake-gh: HTTP 502\n")
            return 1
        return 0
    if os.environ.get("FAKE_GH_CALLS_LOG"):
        with open(os.path.join(state, "calls.log"), "a") as log:
            log.write(path + "\n")
    fail_on = os.environ.get("FAKE_GH_FAIL_ON")
    if fail_on and fail_on in path:
        sys.stderr.write("fake-gh: HTTP 500\n")
        return 1
    garbage_on = os.environ.get("FAKE_GH_GARBAGE_ON")
    if garbage_on and garbage_on in path:
        sys.stdout.write("<html>rate limited</html>\n")
        return 0

    phases = os.environ["FAKE_GH_PHASES"].split()
    phase_file = os.path.join(state, "phase")
    phase = int(open(phase_file).read()) if os.path.exists(phase_file) else 0
    snapshot = json.load(open(phases[min(phase, len(phases) - 1)]))

    parts = urlsplit(path)
    query = parse_qs(parts.query)
    per_page = int(query.get("per_page", ["30"])[0])
    page = int(query.get("page", ["1"])[0])

    def paged(items):
        return items[(page - 1) * per_page: page * per_page]

    route = parts.path
    if route.endswith("/actions/runs"):
        listed = snapshot["runs"]
        if "event" in query:
            listed = [r for r in listed if r.get("event") == query["event"][0]]
        total = len(listed) + int(os.environ.get("FAKE_GH_TOTAL_COUNT_EXTRA", "0"))
        drift = os.environ.get("FAKE_GH_TOTAL_DRIFT")
        if drift and "event" not in query and per_page == 1:
            # Each reading of the total is one higher: runs keep starting (up to the limit given).
            counter = os.path.join(state, "drift")
            seen = int(open(counter).read()) if os.path.exists(counter) else 0
            open(counter, "w").write(str(seen + 1))
            total += min(seen, int(drift))
        if "event" not in query:
            # GitHub serves only the first FAKE_GH_RUNS_CAP runs of the unfiltered listing,
            # and still reports how many there are.
            listed = listed[:int(os.environ.get("FAKE_GH_RUNS_CAP", str(len(listed) + 1)))]
        body = {"workflow_runs": paged(listed), "total_count": total}
    elif route.endswith("/jobs"):
        run_id = route.split("/")[-2]
        body = {"jobs": paged(snapshot["jobs"].get(run_id, []))}
    elif route.endswith("/check-runs"):
        checks = [{"name": c["name"], "status": c["status"], "conclusion": c["conclusion"],
                   "app": {"slug": c["app_slug"]}} for c in snapshot.get("check_runs", [])]
        body = {"check_runs": paged(checks)}
    elif route.endswith("/issues"):
        # As the REST API serves them: the author under user.login, and a `pull_request`
        # key on the entries that are pull requests. `state=closed` serves the snapshot's
        # "closed_issues" (R9); a `creator` is not applied, as a server that ignored it.
        closed = query.get("state", ["open"])[0] == "closed"
        listed = []
        for issue in snapshot.get("closed_issues" if closed else "open_issues", []):
            item = {"number": issue.get("number"), "title": issue.get("title"),
                    "user": {"login": issue.get("author")}, "updated_at": issue.get("updated_at"),
                    "html_url": issue.get("html_url"), "state": issue.get("state", "closed" if closed else "open"),
                    "body": issue.get("body"), "labels": [{"name": name} for name in issue.get("labels", [])]}
            for key in ("state_reason", "closed_at", "created_at"):
                if key in issue:
                    item[key] = issue[key]
            if issue.get("no_labels"):
                del item["labels"]
            if issue.get("pull_request"):
                item["pull_request"] = {"url": "u"}
            listed.append(item)
        body = paged(listed)
    elif route.endswith("/releases"):
        # R9: the public releases (tag_name, draft), as the snapshot's "releases" lists them.
        body = paged(snapshot.get("releases", []))
    elif route.endswith("/status"):
        body = {"statuses": paged(snapshot.get("statuses", []))}
        if len(body["statuses"]) < per_page:
            open(phase_file, "w").write(str(phase + 1))  # one whole read is done
    else:
        sys.stderr.write("fake-gh: unexpected path %s\n" % path)
        return 1
    sys.stdout.write(json.dumps(body))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
