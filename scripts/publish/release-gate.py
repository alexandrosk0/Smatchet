#!/usr/bin/env python3
"""release-gate.py — decide whether a commit is proven enough to release (gate R1).

The release workflow (.github/workflows/release.yml, job `prove-commit`) refuses a
tag unless every counted check on the tagged commit passed, including the
after-merge lanes and the nightly lanes. This script is that decision.

What counts is written down in scripts/publish/release-gate.json, not here:
which events' runs count for a commit, which workflows must have passed
(`required`), which must have passed if they ran (`checked`), and which say
nothing about the commit's content (`ignored`).

Gate R7 (soak the candidate) is decided here too. A required workflow with a
`soak` entry is proven only by a release soak: a run whose title ends with the
entry's marker and whose proof job passed (that job fails unless the lane
measured at least the manifest's minimum size; scripts/publish/soak-profile.py).
The newest run of the lane still has to be green as well, so a nightly-size
run can neither stand in for the soak nor hide a failure. And the commit is
refused while an issue that a scheduled lane filed is open (`finding_issues`),
unless a manual run waives that one check with a written reason.

Subcommands:
  evaluate      Decide from a saved snapshot (no network). Used by the tests.
  run           Read the commit's runs through `gh api`, decide, and in enforce
                mode start the lanes that never ran, wait for them, and decide
                again.
  assets-match  Check that the draft release's assets are the files that were
                tested: every line of SHA256SUMS.txt has an asset with that
                digest, and there is no other asset.

It fails closed. An API error, a response that is not the expected JSON, a
workflow or event the manifest does not classify, or a check still pending at
the deadline refuses the release.

Exit codes:
  0  proven (or mode report / override, which never refuse)
  1  refused: a check failed, is missing, or is still pending
  2  usage error
  3  could not decide: API or manifest error (a refusal too)

Tests: tests/bats/release_gate.bats (recorded API responses under
tests/fixtures/release-gate/).
"""

import argparse
import hashlib
import json
import os
import subprocess
import sys
import time
import urllib.parse

EXIT_PROVEN = 0
EXIT_REFUSED = 1
EXIT_USAGE = 2
EXIT_ERROR = 3

MANIFEST_SCHEMA = 1
WORKFLOW_DIR = ".github/workflows/"
ACTIONS_APP = "github-actions"
# Statuses GitHub documents for a run or job that has not finished.
PENDING_STATUSES = frozenset(["queued", "in_progress", "waiting", "requested", "pending"])
# A check run from another app may also end neutral or skipped (that is how such
# apps say "nothing to report"); a GitHub Actions job may not.
OTHER_APP_OK = frozenset(["success", "neutral", "skipped"])
PAGE_SIZE = 100
# 50 pages of 100: far above what one commit carries. Past it something is wrong
# with the request, and guessing would be failing open.
MAX_PAGES = 50
# GitHub serves at most this many workflow runs of a filtered listing, then empty pages.
LISTING_CAP = int(os.environ.get("RELEASE_GATE_LISTING_CAP", "1000"))
# Readings of a cut-short run listing before the gate gives up on a count that keeps moving.
STABLE_COUNT_ATTEMPTS = 3
# How long a dispatched or re-run lane may take to show up before it is called lost.
START_GRACE_SECONDS = 600
# One `gh api` call may take this long; a call that hangs is retried like one that failed, so
# the gate's own deadline is always reached.
API_CALL_SECONDS = 120
# Added to a workflow's name to track the dispatch of its release soak apart from its other runs.
SOAK_TRACK = " [release soak]"
# The shortest marker a soak entry may name: anything shorter would end ordinary run titles.
SOAK_MARKER_MIN = 6


class GateError(Exception):
    """The gate could not decide. Always a refusal."""


class ListingCut(GateError):
    """A listing that GitHub cut short. `items` is the part that was served."""

    def __init__(self, message, items):
        super().__init__(message)
        self.items = items


# --------------------------------------------------------------------------- manifest


def load_manifest(path):
    try:
        with open(path, "r", encoding="utf-8") as handle:
            manifest = json.load(handle)
    except (OSError, ValueError) as error:
        raise GateError("cannot read the manifest %s: %s" % (path, error))
    if not isinstance(manifest, dict) or manifest.get("schema") != MANIFEST_SCHEMA:
        raise GateError("%s: expected an object with \"schema\": %d" % (path, MANIFEST_SCHEMA))
    for key in ("counted_events", "ignored_events"):
        value = manifest.get(key)
        if not isinstance(value, list) or not all(isinstance(item, str) for item in value):
            raise GateError("%s: \"%s\" must be a list of event names" % (path, key))
    if not manifest["counted_events"]:
        raise GateError("%s: \"counted_events\" is empty, so no run would count" % path)
    both = set(manifest["counted_events"]) & set(manifest["ignored_events"])
    if both:
        raise GateError("%s: events both counted and ignored: %s" % (path, ", ".join(sorted(both))))
    _check_finding_issues(path, manifest.get("finding_issues"))
    workflows = manifest.get("workflows")
    if not isinstance(workflows, dict):
        raise GateError("%s: \"workflows\" must be an object" % path)
    seen = {}
    for cls in ("required", "checked", "ignored"):
        entries = workflows.get(cls)
        if not isinstance(entries, dict):
            raise GateError("%s: \"workflows.%s\" must be an object keyed by workflow file" % (path, cls))
        for name, entry in entries.items():
            if name in seen:
                raise GateError("%s: %s is listed under both %s and %s" % (path, name, seen[name], cls))
            seen[name] = cls
            if not isinstance(entry, dict):
                raise GateError("%s: workflows.%s.%s must be an object" % (path, cls, name))
            if cls == "ignored" and not str(entry.get("reason", "")).strip():
                raise GateError("%s: ignored workflow %s needs a \"reason\"" % (path, name))
            if cls == "required":
                _check_required_entry(path, name, entry)
                stray = set(entry.get("proof_events") or ()) - set(manifest["counted_events"])
                if stray:
                    raise GateError("%s: %s \"proof_events\" names events that are not counted: %s"
                                    % (path, name, ", ".join(sorted(stray))))
    if not workflows["required"]:
        raise GateError("%s: no required workflow, so nothing would have to pass" % path)
    return manifest


def _is_count(value):
    """A whole number above zero. `True` is an int to Python and is not a size."""
    return isinstance(value, int) and not isinstance(value, bool) and value > 0


def _check_finding_issues(path, findings):
    """Which open issues are a lane's unfixed finding. Without this the gate would not look."""
    if not isinstance(findings, dict):
        raise GateError("%s: \"finding_issues\" must be an object (author, title_prefixes)" % path)
    author = findings.get("author")
    if not isinstance(author, str) or not author.strip():
        raise GateError("%s: \"finding_issues.author\" must name the account the lanes file issues as" % path)
    prefixes = findings.get("title_prefixes")
    if (not isinstance(prefixes, list) or not prefixes
            or not all(isinstance(prefix, str) and prefix.strip() for prefix in prefixes)):
        raise GateError("%s: \"finding_issues.title_prefixes\" must be a non-empty list of title beginnings; "
                        "with none, no open finding would block" % path)


def _check_soak_entry(path, name, entry):
    """A soak entry decides which runs count as the lane's release proof: every field is required."""
    soak = entry["soak"]
    if not isinstance(soak, dict):
        raise GateError("%s: %s \"soak\" must be an object" % (path, name))
    marker = soak.get("marker")
    if not isinstance(marker, str) or marker != marker.strip() or len(marker) < SOAK_MARKER_MIN:
        raise GateError("%s: %s \"soak.marker\" must be at least %d characters with no space around it"
                        % (path, name, SOAK_MARKER_MIN))
    if soak.get("proof_job") not in entry["required_jobs"]:
        raise GateError("%s: %s \"soak.proof_job\" must be one of its required_jobs" % (path, name))
    for key in ("request", "minimum"):
        sizes = soak.get(key)
        if (not isinstance(sizes, dict) or not sizes
                or not all(isinstance(size, str) and _is_count(value) for size, value in sizes.items())):
            raise GateError("%s: %s \"soak.%s\" must map at least one size name to a whole number above zero"
                            % (path, name, key))
    dispatch = entry.get("dispatch")
    if not isinstance(dispatch, dict) or dispatch.get("inputs", {}).get("soak") != "release":
        raise GateError("%s: %s has a soak entry, so its \"dispatch\" inputs must hold \"soak\": \"release\" "
                        "(the gate would start it at nightly size)" % (path, name))


def _check_required_entry(path, name, entry):
    jobs = entry.get("required_jobs")
    if not isinstance(jobs, list) or not jobs or not all(isinstance(job, str) for job in jobs):
        raise GateError("%s: required workflow %s needs a non-empty \"required_jobs\" list" % (path, name))
    optional = entry.get("optional_jobs", {})
    if not isinstance(optional, dict):
        raise GateError("%s: %s \"optional_jobs\" must map a job name to its reason" % (path, name))
    for job, reason in optional.items():
        if not str(reason).strip():
            raise GateError("%s: optional job \"%s\" of %s needs a reason" % (path, job, name))
        if job in jobs:
            raise GateError("%s: job \"%s\" of %s is both required and optional" % (path, job, name))
    proof = entry.get("proof_events")
    if proof is not None:
        if not isinstance(proof, list) or not proof or not all(isinstance(event, str) for event in proof):
            raise GateError("%s: %s \"proof_events\" must be a non-empty list of event names" % (path, name))
        if not str(entry.get("proof_events_reason", "")).strip():
            raise GateError("%s: %s \"proof_events\" needs a \"proof_events_reason\"" % (path, name))
    dispatch = entry.get("dispatch")
    if dispatch is not None:
        inputs = dispatch.get("inputs", {}) if isinstance(dispatch, dict) else None
        if not isinstance(inputs, dict) or not all(isinstance(v, str) for v in inputs.values()):
            raise GateError("%s: %s \"dispatch\" must be {\"inputs\": {name: string}}" % (path, name))
    if "soak" in entry:
        _check_soak_entry(path, name, entry)


def workflow_class(manifest, workflow_file):
    for cls in ("required", "checked", "ignored"):
        if workflow_file in manifest["workflows"][cls]:
            return cls
    return None


# --------------------------------------------------------------------------- decision


def _workflow_file(run_path):
    """`.github/workflows/x.yml` (optionally `@ref`) -> `x.yml`."""
    path = str(run_path).split("@", 1)[0]
    if not path.startswith(WORKFLOW_DIR):
        raise GateError("workflow run has an unexpected path: %r" % (run_path,))
    return path[len(WORKFLOW_DIR):]


def _is_pending(item):
    return item.get("status") != "completed"


def _require_known_status(item, what):
    status = item.get("status")
    if status != "completed" and status not in PENDING_STATUSES:
        raise GateError("%s has an unknown status %r" % (what, status))


def _blocker(kind, workflow, detail, fix, job=None, action=None, run_id=None, attempt=None, track=None):
    return {
        "kind": kind,  # failed | pending | missing | unclassified | finding
        "workflow": workflow,
        "job": job,
        "detail": detail,
        "fix": fix,
        "action": action,  # None | "dispatch" | "rerun"
        "run_id": run_id,
        "attempt": attempt,
        # What a started lane is remembered under: the workflow, or its release soak.
        "track": track or workflow,
    }


def _rerun_hint(run):
    return "re-run it once it is understood: gh run rerun %s" % run.get("id")


def _dispatch_hint(workflow, entry, ref):
    dispatch = entry.get("dispatch")
    if dispatch is None:
        return "this workflow has no dispatch entry in the manifest: run it by hand against the commit"
    inputs = "".join(" -f %s=%s" % (key, value) for key, value in sorted(dispatch.get("inputs", {}).items()))
    return "run it against the commit: gh workflow run %s --ref %s%s" % (workflow, ref or "<tag>", inputs)


def evaluate(manifest, snapshot, ref=None, waive_findings=False):
    """Pure decision. Returns {"proven": bool, "blockers": [...], "passed": [...], "waived": [...]}.

    `waive_findings`: open issues filed by the lanes are listed under "waived" and do not block."""
    sha = snapshot.get("sha")
    runs = snapshot.get("runs")
    jobs_by_run = snapshot.get("jobs")
    if not isinstance(sha, str) or not isinstance(runs, list) or not isinstance(jobs_by_run, dict):
        raise GateError("snapshot is missing \"sha\", \"runs\" or \"jobs\"")
    counted = set(manifest["counted_events"])
    ignored = set(manifest["ignored_events"])

    by_workflow = {}
    blockers = []
    for run in runs:
        if not isinstance(run, dict):
            raise GateError("snapshot holds a workflow run that is not an object")
        if run.get("head_sha") != sha:
            raise GateError("run %s is for commit %s, not %s" % (run.get("id"), run.get("head_sha"), sha))
        event = run.get("event")
        if event in ignored:
            continue
        workflow = _workflow_file(run.get("path"))
        if event not in counted:
            blockers.append(_blocker(
                "unclassified", workflow,
                "run %s was started by event \"%s\", which the manifest neither counts nor ignores" % (run.get("id"), event),
                "add the event to counted_events or ignored_events in scripts/publish/release-gate.json"))
            continue
        # A lane whose runs from some events hide a failure (a step that may not
        # fail a pull request) is proven only by a run from an event it names.
        if not _is_proof_event(manifest, workflow, event):
            continue
        if not isinstance(run.get("id"), int):
            raise GateError("a run of %s has no numeric id" % workflow)
        _require_known_status(run, "run %s of %s" % (run.get("id"), workflow))
        by_workflow.setdefault(workflow, []).append(run)

    passed = []
    for workflow in sorted(by_workflow):
        cls = workflow_class(manifest, workflow)
        if cls is None:
            blockers.append(_blocker(
                "unclassified", workflow,
                "the manifest does not classify this workflow",
                "add it to workflows.required, .checked or .ignored in scripts/publish/release-gate.json"))
            continue
        if cls == "ignored":
            continue
        decider = _deciding_run(by_workflow[workflow])
        if decider is None:
            continue  # every run was skipped: no proof; a required workflow is reported below
        entry = manifest["workflows"][cls][workflow]
        soak = entry.get("soak") if cls == "required" else None
        soak_run = _soak_run(by_workflow[workflow], soak)
        # The newest run is judged as R1 judges it. A lane with a soak entry is also judged on
        # its newest release soak, when that is another run.
        judged = [(decider, soak is None or soak_run is decider)]
        if soak_run is not None and soak_run is not decider:
            judged.append((soak_run, True))
        found = []
        for run, is_proof in judged:
            verdict = _judge_run(workflow, run, "the release soak, " if soak is not None and is_proof else "")
            if verdict is not None:
                found.append(verdict)
            elif cls == "required":
                found.extend(_judge_jobs(workflow, entry, run, jobs_by_run, ref, is_proof))
        if soak is not None and soak_run is None:
            # No release soak: the newest run cannot prove the lane, so only its failure is
            # reported. The missing soak is reported below and a new run will supersede this one.
            found = [blocker for blocker in found if blocker["kind"] == "failed"]
        blockers.extend(found)
        if found or (soak is not None and soak_run is None):
            continue
        # A soak that failed and was followed by one that passed is the pattern of a finding a
        # random seed hits only sometimes. The newer run decides (as for every lane), but the
        # report names the failed ones so the pass is not read as "never failed".
        earlier = sorted(run["id"] for run in by_workflow[workflow]
                         if soak is not None and _is_soak_run(run, soak) and run is not soak_run
                         and run.get("status") == "completed"
                         and run.get("conclusion") not in ("success", "skipped", "cancelled"))
        passed.append({"workflow": workflow, "class": cls, "run_id": (soak_run or decider)["id"],
                       "event": (soak_run or decider).get("event"), "soak": soak is not None,
                       "earlier_failed_soaks": earlier})

    for workflow in sorted(manifest["workflows"]["required"]):
        entry = manifest["workflows"]["required"][workflow]
        runs_here = by_workflow.get(workflow, [])
        soak = entry.get("soak")
        if soak is not None:
            if _soak_run(runs_here, soak) is None:
                others = len([run for run in runs_here if _ran(run)])
                blockers.append(_blocker(
                    "missing", workflow,
                    "no release soak of this lane on the commit: %s (a soak's title ends with \"%s\")"
                    % ("%d run(s) at another size do not count" % others if others
                       else "no run of this workflow counts", soak["marker"]),
                    _dispatch_hint(workflow, entry, ref), action="dispatch", track=workflow + SOAK_TRACK))
        elif _deciding_run(runs_here) is None:
            blockers.append(_blocker(
                "missing", workflow,
                "no run of this workflow on the commit (a skipped run does not count)",
                _dispatch_hint(workflow, entry, ref),
                action="dispatch" if entry.get("dispatch") is not None else None))

    blockers.extend(_judge_other_checks(snapshot))
    findings = _judge_open_issues(manifest, snapshot)
    waived = findings if waive_findings else []
    if not waive_findings:
        blockers.extend(findings)
    return {"sha": sha, "proven": not blockers, "blockers": blockers, "passed": passed, "waived": waived}


def _is_proof_event(manifest, workflow, event):
    """False for a run of a required workflow from an event its entry does not accept as proof."""
    proof_events = manifest["workflows"]["required"].get(workflow, {}).get("proof_events")
    return proof_events is None or event in proof_events


def _ran(run):
    return not (run.get("status") == "completed" and run.get("conclusion") == "skipped")


def _deciding_run(runs):
    """The newest run that actually ran. A newer run supersedes an older one."""
    ran = [run for run in runs if _ran(run)]
    if not ran:
        return None
    return max(ran, key=lambda run: run["id"])


def _is_soak_run(run, soak):
    """True for a run started as a release soak: its title, which the workflow's `run-name`
    writes from the `soak` input, ends with the marker. The title is known from the moment the
    run is queued, so a soak is recognised while it is still running; its proof job, which
    checks the size it reached, is required separately."""
    title = run.get("display_title")
    return isinstance(title, str) and title.rstrip().endswith(soak["marker"])


def _soak_run(runs, soak):
    """The newest release soak among `runs`, or None (also when the lane has no soak entry)."""
    if soak is None:
        return None
    return _deciding_run([run for run in runs if _is_soak_run(run, soak)])


def _judge_run(workflow, run, what=""):
    run_id = run["id"]
    attempt = run.get("run_attempt")
    if _is_pending(run):
        return _blocker("pending", workflow, "%srun %s is %s" % (what, run_id, run.get("status")),
                        "wait for it to finish", run_id=run_id, attempt=attempt)
    conclusion = run.get("conclusion")
    if conclusion == "success":
        return None
    if conclusion == "cancelled":
        # Cancelled is not a verdict on the commit: the lane never finished.
        return _blocker("missing", workflow, "%srun %s was cancelled, so the lane did not finish" % (what, run_id),
                        "re-run it: gh run rerun %s" % run_id, action="rerun", run_id=run_id, attempt=attempt)
    return _blocker("failed", workflow,
                    "%srun %s concluded %s (%s)" % (what, run_id, conclusion, run.get("html_url", "no url")),
                    _rerun_hint(run), run_id=run_id, attempt=attempt)


def _judge_jobs(workflow, entry, run, jobs_by_run, ref, is_proof=True):
    """Blockers from one run's jobs. `is_proof` False: a run of a soak lane at another size,
    whose proof job is skipped by design; every other job is still held to its verdict."""
    run_id = run["id"]
    soak = entry.get("soak")
    proof_job = soak["proof_job"] if soak is not None else None
    jobs = jobs_by_run.get(str(run_id))
    if not isinstance(jobs, list):
        raise GateError("snapshot has no job list for run %s of required workflow %s" % (run_id, workflow))
    blockers = []
    by_name = {}
    for job in jobs:
        name = job.get("name")
        if not isinstance(name, str):
            raise GateError("run %s of %s has a job without a name" % (run_id, workflow))
        _require_known_status(job, "job \"%s\" of run %s" % (name, run_id))
        by_name.setdefault(name, []).append(job)
        if _is_pending(job):
            blockers.append(_blocker("pending", workflow, "job is %s in run %s" % (job.get("status"), run_id),
                                     "wait for it to finish", job=name, run_id=run_id))
        elif job.get("conclusion") not in ("success", "skipped"):
            blockers.append(_blocker("failed", workflow,
                                     "job concluded %s in run %s" % (job.get("conclusion"), run_id),
                                     _rerun_hint(run), job=name, run_id=run_id))
    for name in entry["required_jobs"]:
        if name == proof_job and not is_proof:
            continue
        found = by_name.get(name, [])
        if found and all(job.get("status") == "completed" and job.get("conclusion") == "success" for job in found):
            continue
        if any(_is_pending(job) or job.get("conclusion") not in ("success", "skipped") for job in found):
            continue  # already reported above as pending or failed
        state = "was skipped" if found else "did not run"
        if name == proof_job:
            blockers.append(_blocker(
                "missing", workflow,
                "the soak's proof job %s in run %s, so nothing checked the size the run reached" % (state, run_id),
                _dispatch_hint(workflow, entry, ref), job=name, action="dispatch", run_id=run_id,
                track=workflow + SOAK_TRACK))
            continue
        blockers.append(_blocker(
            "missing", workflow, "required job %s in run %s (a path filter or an `if:` left it out)" % (state, run_id),
            _dispatch_hint(workflow, entry, ref), job=name,
            action="dispatch" if entry.get("dispatch") is not None else None, run_id=run_id))
    return blockers


def _judge_open_issues(manifest, snapshot):
    """One `finding` blocker per open issue that a scheduled lane filed (gate R7).

    Such an issue is opened by a lane's failure on the default branch and nothing closes it
    when the lane passes again. A pass after the last recurrence is also what an intermittent
    finding looks like, so the gate does not guess: an open issue blocks, and closing it is
    the statement that it is fixed."""
    issues = snapshot.get("open_issues", [])
    if not isinstance(issues, list):
        raise GateError("snapshot \"open_issues\" must be a list")
    author = manifest["finding_issues"]["author"]
    prefixes = tuple(manifest["finding_issues"]["title_prefixes"])
    blockers = []
    for issue in issues:
        if not isinstance(issue, dict):
            raise GateError("snapshot holds an open issue that is not an object")
        number = issue.get("number")
        title = issue.get("title")
        if not isinstance(number, int) or isinstance(number, bool) or not isinstance(title, str):
            raise GateError("snapshot holds an open issue without a number or a title")
        if issue.get("pull_request") or issue.get("author") != author or not title.startswith(prefixes):
            continue
        blockers.append(_blocker(
            "finding", "issue #%d" % number,
            "open issue filed by a scheduled lane: \"%s\" (last updated %s, %s)"
            % (title, issue.get("updated_at") or "unknown", issue.get("html_url") or "no url"),
            "fix it and close the issue. If it is already fixed, closing it is the statement that it is: "
            "gh issue close %d. To release with it open, start the release by hand with the "
            "allow_open_findings input set to the reason" % number))
    return blockers


def _judge_other_checks(snapshot):
    blockers = []
    check_runs = snapshot.get("check_runs", [])
    statuses = snapshot.get("statuses", [])
    if not isinstance(check_runs, list) or not isinstance(statuses, list):
        raise GateError("snapshot \"check_runs\" and \"statuses\" must be lists")
    for check in check_runs:
        app = check.get("app_slug")
        if app == ACTIONS_APP:
            continue  # judged through its workflow run, where the event is known
        name = "%s / %s" % (app, check.get("name"))
        _require_known_status(check, "check run \"%s\"" % name)
        if _is_pending(check):
            blockers.append(_blocker("pending", name, "check run is %s" % check.get("status"), "wait for it to finish"))
        elif check.get("conclusion") not in OTHER_APP_OK:
            blockers.append(_blocker("failed", name, "check run concluded %s" % check.get("conclusion"),
                                     "resolve it in the app that posted it, or re-run that check"))
    for status in statuses:
        context = "status / %s" % status.get("context")
        state = status.get("state")
        if state == "success":
            continue
        if state == "pending":
            blockers.append(_blocker("pending", context, "commit status is pending", "wait for it to report"))
        else:
            blockers.append(_blocker("failed", context, "commit status is %s" % state,
                                     "resolve it in the service that posted it"))
    return blockers


# --------------------------------------------------------------------------- GitHub


def gh_api(args, attempts=None):
    """One `gh api` call, retried a few times. A failure that persists is a GateError:
    the gate never guesses, but one bad gateway in a wait of hours must not end it.
    `attempts=1` is for a request that must not be repeated (a POST)."""
    command = [os.environ.get("RELEASE_GATE_GH", "gh"), "api"] + list(args)
    if attempts is None:
        attempts = max(1, int(os.environ.get("RELEASE_GATE_API_ATTEMPTS", "4")))
    pause = float(os.environ.get("RELEASE_GATE_API_RETRY_SECONDS", "15"))
    failure = ""
    for attempt in range(1, attempts + 1):
        try:
            result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False,
                                    timeout=API_CALL_SECONDS)
        except OSError as error:
            raise GateError("cannot run %s: %s" % (command[0], error))
        except subprocess.TimeoutExpired:
            result = None
        if result is not None and result.returncode == 0:
            return result.stdout.decode("utf-8", "replace")
        if result is None:
            failure = "no answer within %d s" % API_CALL_SECONDS
        else:
            failure = "exit %d: %s" % (result.returncode, result.stderr.decode("utf-8", "replace").strip()[:500])
        if attempt < attempts:
            print("release-gate: `gh api %s` failed (%s); attempt %d of %d" % (args[-1], failure, attempt, attempts),
                  file=sys.stderr, flush=True)
            time.sleep(pause * attempt)
    raise GateError("`gh api %s` failed %d times (%s)" % (args[-1], attempts, failure))


def gh_json(path):
    text = gh_api([path])
    try:
        return json.loads(text)
    except ValueError:
        raise GateError("`gh api %s` did not return JSON" % path)


def gh_pages(path, list_key, cap=None):
    """All items of a paged list endpoint. `list_key` None means the body is the list.

    `cap` is for an endpoint that stops at that many results without saying so (the runs
    listing): reaching it raises ListingCut. Every endpoint is also held to its total_count."""
    separator = "&" if "?" in path else "?"
    items = []
    for page in range(1, MAX_PAGES + 1):
        body = gh_json("%s%sper_page=%d&page=%d" % (path, separator, PAGE_SIZE, page))
        chunk = body if list_key is None else (body.get(list_key) if isinstance(body, dict) else None)
        if not isinstance(chunk, list):
            raise GateError("`gh api %s` returned an unexpected shape" % path)
        items.extend(chunk)
        if len(chunk) < PAGE_SIZE:
            # A short list must not be read as complete.
            total = body.get("total_count") if isinstance(body, dict) else None
            if (cap is not None and len(items) >= cap) or (isinstance(total, int) and total > len(items)):
                raise ListingCut("`gh api %s` returned %d results and there are more; the list is cut short, "
                                 "so it proves nothing" % (path, len(items)), items)
            return items
    raise GateError("`gh api %s` did not end within %d pages" % (path, MAX_PAGES))


def _run_count(path):
    body = gh_json(path + "&per_page=1")
    total = body.get("total_count") if isinstance(body, dict) else None
    if not isinstance(total, int) or isinstance(total, bool) or total < 0:
        raise GateError("`gh api %s` gave no total_count" % path)
    return total


def _list_runs(manifest, repo, sha):
    """Every run on the commit that the decision can depend on.

    One listing of every event is the normal case. A commit with more runs than GitHub
    serves (dozens of ignored-event runs attach to each default-branch commit) is read per
    counted event instead, each listing held to completeness. Nothing may hide in the part
    that was cut: the counts of all classified events must add up to the count of all runs,
    or a run from an unclassified event exists somewhere and the gate refuses."""
    base = "repos/%s/actions/runs?head_sha=%s" % (repo, sha)
    try:
        return gh_pages(base, "workflow_runs", cap=LISTING_CAP)
    except ListingCut:
        pass
    # The sum is only a proof against a total that did not move while it was taken: a run
    # that starts in between would be counted on one side only and could stand in for a
    # run from an unclassified event.
    for _ in range(STABLE_COUNT_ATTEMPTS):
        total = _run_count(base)
        by_id = {}
        for event in manifest["counted_events"]:
            for run in gh_pages("%s&event=%s" % (base, event), "workflow_runs", cap=LISTING_CAP):
                if not isinstance(run, dict) or run.get("event") != event:
                    raise GateError("the runs list for event %s holds something else" % event)
                by_id[run.get("id")] = run
        classified = len(by_id) + sum(_run_count("%s&event=%s" % (base, event))
                                      for event in manifest["ignored_events"])
        if _run_count(base) != total:
            continue
        if classified != total:
            raise GateError("the commit has %d runs and %d are from events the manifest classifies; "
                            "the listing is cut short, so the others cannot be named. Find their event "
                            "(gh api '%s') and classify it in scripts/publish/release-gate.json"
                            % (total, classified, base))
        return list(by_id.values())
    raise GateError("the number of runs on the commit changed during each of %d readings, so the "
                    "cut-short listing could not be shown to be complete; run the gate again"
                    % STABLE_COUNT_ATTEMPTS)


def collect(manifest, repo, sha):
    """Read everything the decision needs for one commit."""
    # One listing for the commit, every event: a run from an event the manifest does
    # not classify has to be seen to be refused.
    runs = []
    for run in _list_runs(manifest, repo, sha):
        if not isinstance(run, dict):
            raise GateError("the runs list holds a non-object")
        if run.get("event") in manifest["ignored_events"]:
            continue
        # Dropped here as in evaluate(), so the job lists fetched below and the
        # "has a new run shown up" test are about runs that can be proof.
        # Only for a counted event: a run from an unclassified one has to reach evaluate().
        if (run.get("event") in manifest["counted_events"]
                and not _is_proof_event(manifest, _workflow_file(run.get("path")), run.get("event"))):
            continue
        runs.append({key: run.get(key) for key in
                     ("id", "path", "event", "status", "conclusion", "run_attempt", "head_sha", "html_url",
                      "display_title")})
    jobs = {}
    by_workflow = {}
    for run in runs:
        # As evaluate() does: a run from an unclassified event refuses there and decides nothing.
        if run.get("event") in manifest["counted_events"]:
            by_workflow.setdefault(_workflow_file(run.get("path")), []).append(run)
    for workflow, entry in manifest["workflows"]["required"].items():
        candidates = [run for run in by_workflow.get(workflow, []) if isinstance(run.get("id"), int)]
        # The runs evaluate() judges: the newest, and the newest release soak when that is another.
        for run in (_deciding_run(candidates), _soak_run(candidates, entry.get("soak"))):
            if run is None or str(run["id"]) in jobs:
                continue
            listed = gh_pages("repos/%s/actions/runs/%d/jobs?filter=latest" % (repo, run["id"]), "jobs")
            jobs[str(run["id"])] = [{key: job.get(key) for key in ("name", "status", "conclusion")} for job in listed]
    open_issues = _list_open_issues(manifest, repo)
    check_runs = []
    for check in gh_pages("repos/%s/commits/%s/check-runs" % (repo, sha), "check_runs"):
        app = (check.get("app") or {}).get("slug")
        if app == ACTIONS_APP:
            continue
        check_runs.append({"name": check.get("name"), "status": check.get("status"),
                           "conclusion": check.get("conclusion"), "app_slug": app})
    combined = gh_pages("repos/%s/commits/%s/status" % (repo, sha), "statuses")
    statuses = [{"context": status.get("context"), "state": status.get("state")} for status in combined]
    return {"sha": sha, "runs": runs, "jobs": jobs, "check_runs": check_runs, "statuses": statuses,
            "open_issues": open_issues}


def _list_open_issues(manifest, repo):
    """The repository's open issues by the account the lanes file as. Not tied to the commit:
    a finding on the default branch is open until someone closes it."""
    author = manifest["finding_issues"]["author"]
    listed = gh_pages("repos/%s/issues?state=open&creator=%s" % (repo, urllib.parse.quote(author, safe="")), None)
    issues = []
    for issue in listed:
        if not isinstance(issue, dict):
            raise GateError("the issues list holds a non-object")
        # The listing also serves pull requests. The author is checked again here: the filter
        # above only keeps the list short, the decision does not rest on the server applying it.
        if "pull_request" in issue or (issue.get("user") or {}).get("login") != author:
            continue
        issues.append({"number": issue.get("number"), "title": issue.get("title"), "author": author,
                       "updated_at": issue.get("updated_at"), "html_url": issue.get("html_url")})
    return issues


def start_lane(repo, ref, manifest, blocker):
    """Start a lane that never ran. Returns a line for the log.

    The request is sent once. An error answer does not prove the lane was not started (a
    gateway error can follow an accepted request), and sending it again could start a second
    full run. So an error is logged and the caller waits as for a started lane: if no run
    shows up within the grace period, the gate refuses and names the lane."""
    workflow = blocker["workflow"]
    if blocker["action"] == "rerun":
        args = ["-X", "POST", "repos/%s/actions/runs/%d/rerun" % (repo, blocker["run_id"])]
        done = "re-ran cancelled run %d of %s" % (blocker["run_id"], workflow)
    else:
        inputs = manifest["workflows"]["required"][workflow]["dispatch"].get("inputs", {})
        args = ["-X", "POST", "-f", "ref=%s" % ref]
        for key in sorted(inputs):
            args += ["-f", "inputs[%s]=%s" % (key, inputs[key])]
        args.append("repos/%s/actions/workflows/%s/dispatches" % (repo, workflow))
        done = "dispatched %s against %s" % (workflow, ref)
    try:
        gh_api(args, attempts=1)
    except GateError as error:
        return "could not confirm that %s was started (%s); waiting to see whether a run appears" % (workflow, error)
    return done


# --------------------------------------------------------------------------- report


def render_report(result, mode, tag, note=None):
    lines = []
    sha = result.get("sha", "?")
    headline = "proven" if result["proven"] else "NOT proven"
    lines.append("## Release gate R1: commit %s is %s" % (sha[:12], headline))
    lines.append("")
    if tag:
        lines.append("Tag: `%s`. Mode: `%s`." % (tag, mode))
        lines.append("")
    if note:
        lines.append(note)
        lines.append("")
    if result["blockers"]:
        lines.append("| Problem | Workflow | Job | Detail | What to do |")
        lines.append("|---|---|---|---|---|")
        for blocker in result["blockers"]:
            lines.append("| %s | %s | %s | %s | %s |" % (
                blocker["kind"], blocker["workflow"], blocker["job"] or "", blocker["detail"], blocker["fix"]))
        lines.append("")
    if result.get("waived"):
        lines.append("Open findings that were waived and did not block:")
        lines.append("")
        for blocker in result["waived"]:
            lines.append("- %s: %s" % (blocker["workflow"], blocker["detail"]))
        lines.append("")
    for item in result["passed"]:
        if item.get("earlier_failed_soaks"):
            lines.append("**Note:** an earlier release soak of %s failed on this commit (run %s) and a newer "
                         "one passed. The lane files an issue for a failed soak; read it before releasing."
                         % (item["workflow"], ", ".join(str(run_id) for run_id in item["earlier_failed_soaks"])))
            lines.append("")
    if result["passed"]:
        lines.append("Passed: " + ", ".join(
            "%s (%srun %s, %s)" % (item["workflow"], "release soak, " if item.get("soak") else "",
                                    item["run_id"], item["event"]) for item in result["passed"]))
        lines.append("")
    return "\n".join(lines)


def emit(text, summary_file):
    print(text)
    if summary_file:
        try:
            with open(summary_file, "a", encoding="utf-8") as handle:
                handle.write(text + "\n")
        except OSError as error:
            print("release-gate: could not write the summary file: %s" % error, file=sys.stderr)


# --------------------------------------------------------------------------- commands


def cmd_evaluate(options):
    manifest = load_manifest(options.manifest)
    try:
        with open(options.snapshot, "r", encoding="utf-8") as handle:
            snapshot = json.load(handle)
    except (OSError, ValueError) as error:
        raise GateError("cannot read the snapshot %s: %s" % (options.snapshot, error))
    result = evaluate(manifest, snapshot, options.ref)
    if options.json:
        print(json.dumps(result, indent=2, sort_keys=True))
    else:
        print(render_report(result, "evaluate", options.ref))
    return EXIT_PROVEN if result["proven"] else EXIT_REFUSED


def cmd_run(options):
    manifest = load_manifest(options.manifest)
    if options.mode != "enforce":
        return _run_once_without_refusing(options, manifest)
    poll = float(os.environ.get("RELEASE_GATE_POLL_SECONDS", "300"))
    grace = float(os.environ.get("RELEASE_GATE_START_GRACE_SECONDS", str(START_GRACE_SECONDS)))
    deadline = time.time() + options.wait_minutes * 60.0
    started = {}  # (track, action, run id of a re-run) -> {"until": ts, "run_id": int|None, "attempt": int|None, "newest": int}
    waiver = _findings_waiver_note(options)
    while True:
        snapshot = collect(manifest, options.repo, options.sha)
        _save_snapshot(snapshot, options.snapshot_out)
        result = evaluate(manifest, snapshot, options.ref, waive_findings=waiver is not None)
        if result["proven"]:
            emit(render_report(result, options.mode, options.ref, waiver if result["waived"] else None),
                 options.summary_file)
            return EXIT_PROVEN
        note = "Refused. Nothing was built, signed or published."
        if waiver is not None and result["waived"]:
            note += "\n\n" + waiver
        # A failed or unclassified check, or an open finding, cannot be waited out: refuse before
        # starting anything.
        if any(blocker["kind"] in ("failed", "unclassified", "finding") for blocker in result["blockers"]):
            emit(render_report(result, options.mode, options.ref, note), options.summary_file)
            return EXIT_REFUSED
        newest = _newest_run_ids(manifest, snapshot)
        states = [_progress(blocker, started, newest, grace, options, manifest) for blocker in result["blockers"]]
        # "final": a lane that was started and never appeared, or ran and left the same gap.
        # Waiting for the other lanes would not change the answer.
        if "final" in states or "wait" not in states:
            emit(render_report(result, options.mode, options.ref, note), options.summary_file)
            return EXIT_REFUSED
        if time.time() >= deadline:
            note = ("Refused: still waiting after %d minutes. Run the workflow again once the lanes "
                    "above have finished; lanes that passed are not run twice." % options.wait_minutes)
            emit(render_report(result, options.mode, options.ref, note), options.summary_file)
            return EXIT_REFUSED
        print("release-gate: %d check(s) not finished; next look in %ds" % (len(result["blockers"]), int(poll)), flush=True)
        time.sleep(poll)


def _save_snapshot(snapshot, path):
    """Keep what the decision was made from, so a refusal can be replayed with `evaluate`."""
    if not path:
        return
    try:
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(snapshot, handle, indent=1, sort_keys=True)
            handle.write("\n")
    except OSError as error:
        print("release-gate: could not write the snapshot: %s" % error, file=sys.stderr)


def _findings_waiver_note(options):
    """The summary text for a waived open-findings check, or None when it is not waived."""
    if not options.allow_open_findings:
        return None
    return ("**Open findings WAIVED by `allow_open_findings`** (requested by %s). Reason given: `%s`"
            % (options.actor or "an unnamed actor", options.allow_open_findings))


def _newest_run_ids(manifest, snapshot):
    """Newest run id per track: per workflow, and per workflow's release soak. A soak the gate
    dispatched has shown up when a newer *marked* run exists; another run of the lane (the
    schedule firing on the same commit) is not it."""
    newest = {}
    for run in snapshot["runs"]:
        workflow = _workflow_file(run.get("path"))
        if not isinstance(run.get("id"), int):
            continue
        newest[workflow] = max(newest.get(workflow, 0), run["id"])
        soak = manifest["workflows"]["required"].get(workflow, {}).get("soak")
        if soak is not None and _is_soak_run(run, soak):
            newest[workflow + SOAK_TRACK] = max(newest.get(workflow + SOAK_TRACK, 0), run["id"])
    return newest


def _progress(blocker, started, newest, grace, options, manifest):
    """What a pending or missing blocker means for the loop: "wait" or "final"."""
    if blocker["kind"] == "pending":
        return "wait"
    if blocker["action"] is None or not options.dispatch:
        return "final"
    track = blocker["track"]
    # A re-run is remembered per run: one lane can have two cancelled runs to re-run (its
    # newest run and its newest release soak), and one must not be taken for the other.
    key = (track, blocker["action"], blocker["run_id"] if blocker["action"] == "rerun" else None)
    record = started.get(key)
    if record is None:
        print("release-gate: " + start_lane(options.repo, options.ref, manifest, blocker), flush=True)
        started[key] = {"until": time.time() + grace, "newest": newest.get(track, 0),
                        "run_id": blocker["run_id"], "attempt": blocker["attempt"]}
        return "wait"
    # Started once already. Either the new run has not shown up yet, or it ran
    # and left the same gap, in which case starting it again would not help.
    if blocker["action"] == "rerun":
        shown = blocker["attempt"] != record["attempt"]
    else:
        shown = newest.get(track, 0) > record["newest"]
    if shown:
        blocker["detail"] += "; it was started by this gate and the gap is still there"
        return "final"
    if time.time() < record["until"]:
        return "wait"
    blocker["detail"] += "; the run this gate started never appeared (is the ref still at this commit?)"
    return "final"


OVERRIDE_REASON_MIN = 15
OVERRIDE_REASON_MAX = 500


def _clean_reason(text):
    """An override's reason as one printable line that is safe inside the summary's Markdown."""
    reason = " ".join("".join(char if char.isprintable() else " " for char in (text or "")).split())
    return reason.replace("`", "'")


def _run_once_without_refusing(options, manifest):
    """Modes report and override: say what the gate sees, never refuse."""
    if options.mode == "override":
        heading = ("**OVERRIDDEN by `allow_unproven_commit`** (requested by %s). Reason given: %s\n\n"
                   "The problems below were not required to be fixed for this release."
                   % (options.actor or "an unnamed actor", "`%s`" % options.reason))
    else:
        heading = "Report only: this run does not publish, so the gate is not enforced."
    try:
        snapshot = collect(manifest, options.repo, options.sha)
        _save_snapshot(snapshot, options.snapshot_out)
        result = evaluate(manifest, snapshot, options.ref, waive_findings=bool(options.allow_open_findings))
    except GateError as error:
        emit("## Release gate R1: could not decide\n\n%s\n\n%s\n" % (heading, error), options.summary_file)
        return EXIT_PROVEN
    emit(render_report(result, options.mode, options.ref, heading), options.summary_file)
    return EXIT_PROVEN


def _sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def cmd_assets_match(options):
    try:
        with open(options.sums, "r", encoding="utf-8") as handle:
            sum_lines = [line.rstrip("\r\n") for line in handle if line.strip()]
        with open(options.assets, "r", encoding="utf-8") as handle:
            assets = json.load(handle)
    except (OSError, ValueError) as error:
        raise GateError("cannot read the inputs: %s" % error)
    if not isinstance(assets, list) or not sum_lines:
        raise GateError("expected a non-empty SHA256SUMS file and a JSON list of assets")
    expected = {}
    for line in sum_lines:
        parts = line.split(None, 1)
        if len(parts) != 2 or len(parts[0]) != 64:
            raise GateError("unreadable SHA256SUMS line: %r" % line)
        expected[parts[1].lstrip("*")] = parts[0].lower()
    sums_name = os.path.basename(options.sums)
    expected[sums_name] = _sha256(options.sums)
    problems = []
    seen = set()
    for asset in assets:
        name = asset.get("name") if isinstance(asset, dict) else None
        digest = asset.get("digest") if isinstance(asset, dict) else None
        if not isinstance(name, str):
            raise GateError("an asset has no name")
        seen.add(name)
        if name not in expected:
            problems.append("%s is on the release but was not among the tested files" % name)
        elif not isinstance(digest, str) or not digest.startswith("sha256:"):
            problems.append("%s has no sha256 digest on the release, so it cannot be compared" % name)
        elif digest[len("sha256:"):].lower() != expected[name]:
            problems.append("%s differs from the tested file (release %s, tested %s)" % (name, digest, expected[name]))
    for name in sorted(set(expected) - seen):
        problems.append("%s was tested but is not on the release" % name)
    if problems:
        print("release-gate: the draft release does not hold the files that were tested:")
        for problem in problems:
            print("  - " + problem)
        print("Leave the release as a draft, run the release workflow again (it replaces a draft's files), "
              "and do not publish the draft by hand.")
        return EXIT_REFUSED
    print("release-gate: all %d release assets match the tested files" % len(expected))
    return EXIT_PROVEN


def build_parser():
    here = os.path.dirname(os.path.abspath(__file__))
    default_manifest = os.path.join(here, "release-gate.json")
    parser = argparse.ArgumentParser(description="Release gate R1: release only a proven commit.")
    commands = parser.add_subparsers(dest="command")
    commands.required = True

    evaluate_parser = commands.add_parser("evaluate", help="decide from a saved snapshot")
    evaluate_parser.add_argument("--snapshot", required=True)
    evaluate_parser.add_argument("--manifest", default=default_manifest)
    evaluate_parser.add_argument("--ref", default=None, help="tag or branch named in the suggested commands")
    evaluate_parser.add_argument("--json", action="store_true")
    evaluate_parser.set_defaults(handler=cmd_evaluate)

    run_parser = commands.add_parser("run", help="read the commit's checks from GitHub and decide")
    run_parser.add_argument("--repo", required=True, help="owner/name")
    run_parser.add_argument("--sha", required=True, help="full commit id the release is built from")
    run_parser.add_argument("--ref", required=True, help="tag (or branch) at that commit; lanes are dispatched against it")
    run_parser.add_argument("--manifest", default=default_manifest)
    run_parser.add_argument("--mode", choices=("enforce", "report", "override"), default="enforce")
    run_parser.add_argument("--dispatch", action="store_true", help="start lanes that never ran (enforce mode)")
    run_parser.add_argument("--wait-minutes", type=int, default=0, help="how long to wait for unfinished lanes")
    run_parser.add_argument("--summary-file", default=os.environ.get("GITHUB_STEP_SUMMARY"))
    run_parser.add_argument("--actor", default=os.environ.get("GITHUB_ACTOR"))
    run_parser.add_argument("--reason", default=None, help="why the proof is waived (required with --mode override)")
    run_parser.add_argument("--allow-open-findings", default="", metavar="REASON",
                            help="waive the open-findings check only (gate R7): a sentence saying why an issue "
                                 "a scheduled lane filed may stay open for this release. Empty keeps the check")
    run_parser.add_argument("--snapshot-out", default=None, help="write what was read from GitHub to this file")
    run_parser.set_defaults(handler=cmd_run)

    assets_parser = commands.add_parser("assets-match", help="check the draft's assets are the tested files")
    assets_parser.add_argument("--sums", required=True, help="SHA256SUMS.txt from the tested artifact")
    assets_parser.add_argument("--assets", required=True, help="JSON list of the release's assets (name, digest)")
    assets_parser.set_defaults(handler=cmd_assets_match)
    return parser


def main(argv):
    parser = build_parser()
    options = parser.parse_args(argv)
    if options.command == "run":
        if len(options.sha) != 40 or any(char not in "0123456789abcdef" for char in options.sha):
            parser.error("--sha must be a full 40-character lowercase commit id")
        if options.repo.count("/") != 1:
            parser.error("--repo must be owner/name")
        if options.wait_minutes < 0:
            parser.error("--wait-minutes must not be negative")
        if options.mode == "override":
            # The run summary is the only record of why a release went out without proof.
            options.reason = _clean_reason(options.reason)
            # A reason is a sentence. `true`, `yes` or `n/a` typed into the input is not one, and
            # must not switch the gate off.
            if len(options.reason) < OVERRIDE_REASON_MIN or " " not in options.reason:
                parser.error("--mode override needs --reason: a sentence (at least %d characters, more than "
                             "one word) saying why this release cannot wait for the proof" % OVERRIDE_REASON_MIN)
            if len(options.reason) > OVERRIDE_REASON_MAX:
                parser.error("--reason must be at most %d characters" % OVERRIDE_REASON_MAX)
        # An empty value is the workflow input left blank: the check stays on. Anything else has
        # to be a reason, by the same rule as above.
        options.allow_open_findings = _clean_reason(options.allow_open_findings)
        if options.allow_open_findings:
            if len(options.allow_open_findings) < OVERRIDE_REASON_MIN or " " not in options.allow_open_findings:
                parser.error("--allow-open-findings needs a sentence (at least %d characters, more than one "
                             "word) saying why the open finding may stay open for this release"
                             % OVERRIDE_REASON_MIN)
            if len(options.allow_open_findings) > OVERRIDE_REASON_MAX:
                parser.error("--allow-open-findings must be at most %d characters" % OVERRIDE_REASON_MAX)
    try:
        return options.handler(options)
    except GateError as error:
        mode = getattr(options, "mode", "enforce")
        print("release-gate: could not decide: %s" % error, file=sys.stderr)
        if mode == "enforce":
            print("release-gate: refusing. Fix the cause above (a GitHub API outage is fixed by running the "
                  "workflow again later).", file=sys.stderr)
            return EXIT_ERROR
        return EXIT_PROVEN


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
