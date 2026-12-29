#!/usr/bin/env python3
"""stale-contract-snapshots.py -- finds open pull requests whose contract snapshot tests ran on an outdated develop.

WHY THIS EXISTS
  A snapshot in tests/contracts/ records what the code produces. Two pull requests can each be green and turn
  develop red together, without a git conflict: one adds a snapshot, or entries to one, and the other changes what
  the code behind it produces (#3478 and #3456). Nothing runs the tests again when develop moves.

THE RULE
  The tests of a head ran on the develop of the moment its newest "Build and test" run was created (a re-run keeps
  that commit). For the commits that reached develop since then and are not in the head itself, a head is stale when:
    1. it ADDS a snapshot, and a commit touches a path the surfaces are built from; or
    2. it changes a snapshot, and a commit changes a snapshot of the same surface (`commands-app` counts as
       `commands`: it holds the difference from it); or
    3. it touches a path the surfaces are built from, and a commit ADDS a snapshot, which its tests never compared.
  A pull request that changes a surface develop already records needs no rule: its own test was red until it changed
  the snapshot too, which is case 2.

  This is an approximation. It can ask for one merge of develop that changes nothing, and it misses a surface built
  from a path that SURFACE_PATHS does not name.

USAGE
  stale-contract-snapshots.py --repo <owner/name> --ref <develop, checked out with its history> [--dry-run]
  stale-contract-snapshots.py --paths      # SURFACE_PATHS, one a line

  Publishes the commit status CONTEXT: failure on a stale head, which blocks the merge as any red check does. A push
  makes a new head, whose tests run on the current develop. A head that is not stale gets no status, unless it has
  an old failure, which is then replaced by a success.

EXIT  0 every pull request was judged; 1 one could not be judged or a status could not be published; 2 bad usage.
"""

import argparse
import datetime
import fnmatch
import json
import re
import subprocess
import sys
import time

CONTEXT = "Contract snapshots are current"
SNAPSHOTS = "tests/contracts/*.snap"
# Where the frozen surfaces come from (tests/contracts/README.md, "The surfaces"). `*` also matches `/`.
# .github/workflows/stale-contract-snapshots.yml starts on the same paths; its bats suite compares the two.
SURFACE_PATHS = (
    "Source/Core/include/Commands/**",
    "Source/Core/src/Commands/**",
    "Source/Core/include/Config/**",
    "Source/Core/src/Config/**",
    "Source/Core/include/Tracker/**",
    "Source/Core/src/Tracker/**",
    "Source/Core/include/Lua/**",
    "Source/Core/include/ILuaBindingHost.h",
    "Source/Core/src/AppController_LuaBindings*",
    "Source/Core/include/SmatchetDefaults.h",
    "Source/Core/include/ITracker*.h",
    "Source/Core/include/SmatchetThemeIds.h",
    "Source/Core/include/SmatchetUiModeIds.h",
    "Source/Core/src/MarkdownToAdf.cpp",
    "Source/Plugins/**",
    "tests/support/*Contract*",
    "tests/support/TrackerRequestRecorder*",
)
TEST_WORKFLOW = ".github/workflows/build-and-test.yml"
# develop may have moved while GitHub made the merge commit of a run.
MARGIN_S = 120
# A run that ended like this ran no test, or not to its end.
NOT_A_TEST_RUN = ("cancelled", "skipped", "action_required", "startup_failure")
MAX_FILES = 3000  # GitHub lists no more files of a pull request than this
DESCRIPTION_LIMIT = 140


class CheckError(Exception):
    pass


def gh(*arguments):
    """One `gh api` call, up to three attempts. Returns its output."""
    said = ""
    for attempt in range(3):
        if attempt:
            time.sleep(attempt)
        try:
            done = subprocess.run(["gh", "api", *arguments], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        except subprocess.TimeoutExpired:
            said = "no answer in 60 s"
            continue
        if done.returncode == 0:
            return done.stdout.decode("utf-8")
        said = done.stderr.decode("utf-8", "replace").strip()
    raise CheckError("gh api %s: %s" % (arguments[0], said[:200]))


def get(endpoint):
    try:
        return json.loads(gh(endpoint))
    except ValueError as error:
        raise CheckError("gh api %s: not JSON (%s)" % (endpoint, error))


def pages(endpoint, member=None):
    """Every item of a paged list."""
    items, number = [], 1
    while True:
        page = get("%s%sper_page=100&page=%d" % (endpoint, "&" if "?" in endpoint else "?", number))
        page = page[member] if member else page
        items.extend(page)
        if len(page) < 100:
            return items
        number += 1


def is_snapshot(path):
    return fnmatch.fnmatchcase(path, SNAPSHOTS)


def is_surface(path):
    return any(fnmatch.fnmatchcase(path, pattern) for pattern in SURFACE_PATHS)


def surface_of(path):
    """tests/contracts/commands-app.snap -> commands"""
    return re.sub(r"-(app|ui)$", "", path.rsplit("/", 1)[-1][: -len(".snap")])


class Change:
    """What a pull request, or a commit on develop, does to the snapshots and to the code behind them."""

    def __init__(self, files):
        """`files`: (path, is new) pairs."""
        self.added = sorted(path for path, new in files if new and is_snapshot(path))
        self.surfaces = set(surface_of(path) for path, _ in files if is_snapshot(path))
        self.touches_surface = any(is_surface(path) for path, _ in files)


def why_stale(pull, commit):
    """The reason `commit` makes the tests of `pull` outdated, or an empty string."""
    if pull.added and commit.touches_surface:
        return "changes code behind a snapshot this adds"
    common = sorted(pull.surfaces & commit.surfaces)
    if common:
        return "also changes the %s snapshot" % common[0]
    if pull.touches_surface and commit.added:
        return "adds a snapshot this was not tested with"
    return ""


def git(*arguments):
    done = subprocess.run(["git", "-c", "core.quotePath=false", *arguments], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if done.returncode != 0:
        raise CheckError("git %s: %s" % (arguments[0], done.stderr.decode("utf-8", "replace").strip()[:200]))
    return done.stdout.decode("utf-8", "replace")


def commits_since(ref, since, contained):
    """(short sha, subject, Change) of each commit that reached `ref` at or after the epoch time `since` and is not
    in the history of `contained`, newest first."""
    log = git("log", "--first-parent", "--diff-merges=first-parent", "--no-renames", "--name-status",
              "--since=@%d" % since, "--format=%x01%h%x02%s", ref, "^" + contained)
    found = []
    for block in log.split("\x01")[1:]:
        head, _, body = block.partition("\n")
        sha, _, subject = head.partition("\x02")
        files = [line.split("\t", 1) for line in body.splitlines() if "\t" in line]
        found.append((sha, subject, Change([(path, status == "A") for status, path in files])))
    return found


def pull_change(repo, number):
    files = pages("repos/%s/pulls/%d/files" % (repo, number))
    if len(files) >= MAX_FILES:
        raise CheckError("it changes %d files or more, and GitHub lists no more of them" % MAX_FILES)
    pairs = [(entry["filename"], entry["status"] in ("added", "renamed", "copied")) for entry in files]
    pairs += [(entry["previous_filename"], False) for entry in files if entry.get("previous_filename")]
    return Change(pairs)


def tested_at(repo, sha):
    """When the newest test run of this head was created (epoch seconds), or None when none ran."""
    runs = pages("repos/%s/actions/runs?head_sha=%s&event=pull_request" % (repo, sha), "workflow_runs")
    times = [run["created_at"] for run in runs
             if run["path"].split("@")[0] == TEST_WORKFLOW and run.get("conclusion") not in NOT_A_TEST_RUN]
    if not times:
        return None
    newest = datetime.datetime.strptime(max(times), "%Y-%m-%dT%H:%M:%SZ")
    return int(newest.replace(tzinfo=datetime.timezone.utc).timestamp())


def published_state(repo, sha):
    states = [entry["state"] for entry in pages("repos/%s/commits/%s/status" % (repo, sha), "statuses")
              if entry["context"] == CONTEXT]
    return states[0] if states else None


def publish(repo, sha, state, description):
    gh("repos/%s/statuses/%s" % (repo, sha), "-X", "POST", "-f", "context=" + CONTEXT, "-f", "state=" + state,
       "-f", "description=" + description[:DESCRIPTION_LIMIT],
       "-f", "target_url=https://github.com/%s/blob/develop/tests/contracts/README.md" % repo)


def judge(repo, ref, number, sha, dry_run):
    change = pull_change(repo, number)
    if not (change.surfaces or change.touches_surface):
        return
    tested = tested_at(repo, sha)
    if tested is None:
        print("#%d %s: no test run yet" % (number, sha[:12]))
        return
    # Compared with the commit checked out here, not with a develop that may have moved on.
    contained = get("repos/%s/compare/%s...%s" % (repo, git("rev-parse", ref).strip(), sha))["merge_base_commit"]["sha"]
    for commit, subject, landed in commits_since(ref, tested - MARGIN_S, contained):
        reason = why_stale(change, landed)
        if reason:
            print("#%d %s: STALE: %s (%s) %s" % (number, sha[:12], commit, subject, reason))
            if not dry_run:
                publish(repo, sha, "failure", "Merge develop, run update-contract-snapshots.sh: %s %s" % (commit, reason))
            return
    print("#%d %s: current" % (number, sha[:12]))
    if not dry_run and published_state(repo, sha) == "failure":
        publish(repo, sha, "success", "Tested with every contract change on develop")


def main():
    parser = argparse.ArgumentParser(description="Find open pull requests whose contract snapshot tests are outdated.")
    parser.add_argument("--repo")
    parser.add_argument("--ref")
    parser.add_argument("--dry-run", action="store_true", help="judge and print; publish nothing")
    parser.add_argument("--paths", action="store_true", help="print SURFACE_PATHS and exit")
    options = parser.parse_args()
    if options.paths:
        print("\n".join(SURFACE_PATHS))
        return 0
    if not options.repo or not re.match(r"^[\w.-]+/[\w.-]+$", options.repo) or not options.ref:
        parser.error("--repo <owner/name> and --ref are needed")
    try:
        pulls = pages("repos/%s/pulls?state=open&base=develop" % options.repo)
    except CheckError as error:
        print("::error::the open pull requests cannot be listed: %s" % error)
        return 1
    failed = 0
    for pull in pulls:
        try:
            judge(options.repo, options.ref, pull["number"], pull["head"]["sha"], options.dry_run)
        except (CheckError, KeyError, ValueError) as error:
            print("::error::#%s could not be judged: %s: %s" % (pull.get("number"), type(error).__name__, error))
            failed = 1
    return failed


if __name__ == "__main__":
    sys.exit(main())
