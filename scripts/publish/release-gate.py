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
  exposure      Gate R8: decide whether a publishing run makes a prerelease
                (always, unless a manual run gives a written reason for a
                full release).
  promote       Gate R8: turn a published prerelease into a full release by
                changing its prerelease flag and nothing else, after proving
                it is the release that was published, old enough, and free
                of open regression reports and lane findings.
  escapes       Gate R9: list what is owed for defects that shipped in a
                published release (the same reads and rule as `run`), and
                change nothing.

Gate R9 (every escape becomes a permanent test) is part of `run`: the commit is
refused while an issue that reports a defect of a published version has no
record under tests/release-escapes/, while a record is still open, or while a
closed record's test is no longer in the tree and in a lane
(scripts/publish/release-escapes.py). A manual run can waive the owed records
with a written reason that names each issue.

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
import calendar
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import unicodedata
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
# Gate R9. The sibling script that reads the ledger, and where each release left its fixture set
# (a version that was withdrawn is no longer on the release list, and its users still have it).
ESCAPES_SCRIPT = "release-escapes.py"
FIXTURE_SETS = "tests/fixtures/releases"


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
    _check_staged_exposure(path, manifest.get("staged_exposure"))
    _check_release_escapes(path, manifest.get("release_escapes"))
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


VERSION_FIELDS = ("title", "body")


def _check_staged_exposure(path, staged):
    """Gate R8: how long a prerelease must have been public, and which open issues are a
    regression report against it. Without these the promotion would have nothing to wait for."""
    if not isinstance(staged, dict):
        raise GateError("%s: \"staged_exposure\" must be an object (minimum_days, regression_issues)" % path)
    if not _is_count(staged.get("minimum_days")):
        raise GateError("%s: \"staged_exposure.minimum_days\" must be a whole number of days above zero; "
                        "with none, a prerelease could be promoted the moment it is public" % path)
    issues = staged.get("regression_issues")
    if not isinstance(issues, dict):
        raise GateError("%s: \"staged_exposure.regression_issues\" must be an object" % path)
    fields = issues.get("version_in")
    if (not isinstance(fields, list) or not fields
            or not all(isinstance(field, str) and field in VERSION_FIELDS for field in fields)):
        raise GateError("%s: \"staged_exposure.regression_issues.version_in\" must be a non-empty list of %s; "
                        "with none, no issue would count against a version" % (path, " and ".join(VERSION_FIELDS)))
    excluded = issues.get("excluded_labels")
    if not isinstance(excluded, list) or not all(isinstance(label, str) and label.strip() for label in excluded):
        raise GateError("%s: \"staged_exposure.regression_issues.excluded_labels\" must be a list of label names "
                        "(it may be empty)" % path)


CLOSE_REASONS = ("completed", "not_planned", "duplicate", "reopened")


def _check_release_escapes(path, escapes):
    """Gate R9: from when closed issues are read, and which ways of closing one say "this was not
    a defect". Without the first a fixed and closed report would never be asked for its test."""
    if not isinstance(escapes, dict):
        raise GateError("%s: \"release_escapes\" must be an object (closed_since, uncounted_close_reasons)" % path)
    since = escapes.get("closed_since")
    if not isinstance(since, str):
        raise GateError("%s: \"release_escapes.closed_since\" must be a timestamp like 2026-08-05T18:34:23Z; "
                        "with none, an issue that was fixed and closed would never owe a record" % path)
    _parse_time(since, "%s: \"release_escapes.closed_since\"" % path)
    reasons = escapes.get("uncounted_close_reasons")
    if not isinstance(reasons, list) or not all(isinstance(reason, str) and reason in CLOSE_REASONS for reason in reasons) \
            or "completed" in reasons:
        raise GateError("%s: \"release_escapes.uncounted_close_reasons\" must be a list of GitHub close reasons "
                        "other than \"completed\" (%s)" % (path, ", ".join(CLOSE_REASONS)))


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
        "kind": kind,  # failed | pending | missing | unclassified | finding | escape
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


def evaluate(manifest, snapshot, ref=None, waive_reason="", ledger=None, waive_escapes=""):
    """Pure decision. Returns {"proven": bool, "blockers": [...], "passed": [...], "waived": [...],
    "waived_escapes": [...], "settled": [...]}.

    `waive_reason`: open issues filed by the lanes that it names as `#N` are listed under "waived" and do
    not block. The others do.
    `ledger`: what read_ledger() returned for the tree under release (gate R9); None judges no
    escape. `waive_escapes`: the written reason; owed records and reports it names as #N are
    listed under "waived_escapes" and do not block. Neither reason stands in for the other."""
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
    waived = []
    for finding in findings:
        named = waive_reason and not _unnamed(waive_reason, [_finding_number(finding)])
        (waived if named else blockers).append(finding)
    owed, waived_escapes = _judge_escapes(snapshot, ledger, waive_escapes) if ledger is not None else ([], [])
    blockers.extend(owed)
    settled = snapshot.get("escape_settled", [])
    if not isinstance(settled, list) or not all(_is_issue_number(number) for number in settled):
        raise GateError("snapshot \"escape_settled\" must be a list of issue numbers")
    return {"sha": sha, "proven": not blockers, "blockers": blockers, "passed": passed, "waived": waived,
            "waived_escapes": waived_escapes, "settled": sorted(settled)}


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
    issues = snapshot.get("open_issues")
    if not isinstance(issues, list):  # one that is missing must not read as "none open"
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
            "allow_open_findings input set to the reason, which names the issue as #%d" % (number, number)))
    return blockers


def _finding_number(finding):
    """The issue number of a blocker made by _judge_open_issues."""
    return int(finding["workflow"].split("#")[1])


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


def gh_pages(path, list_key, cap=None, too_long=""):
    """All items of a paged list endpoint. `list_key` None means the body is the list.
    `too_long` is added to the refusal when the list does not end within MAX_PAGES pages.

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
    raise GateError("`gh api %s` did not end within %d pages%s" % (path, MAX_PAGES, too_long))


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


# --------------------------------------------------------------------------- R9: release escapes


def _is_issue_number(value):
    return isinstance(value, int) and not isinstance(value, bool) and value > 0


_ESCAPES = []


def _escapes_module():
    """The sibling script that reads the ledger and proves its tests, loaded once. Its name has a
    hyphen, so it is loaded by path; it never imports this script."""
    if not _ESCAPES:
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), ESCAPES_SCRIPT)
        try:
            spec = importlib.util.spec_from_file_location("release_escapes", path)
            module = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(module)
        except (OSError, ImportError, SyntaxError, AttributeError) as error:
            raise GateError("cannot load %s: %s" % (path, error))
        _ESCAPES.append(module)
    return _ESCAPES[0]


def read_ledger(tree):
    """The ledger of the tree under release: {"records": [...], "problems": [...]}. A problem is a
    record that cannot be read, or a closed record whose test is not proven in this tree."""
    module = _escapes_module()
    try:
        records, problems = module.load_ledger(tree)
        test_problems, _ = module.check_tests(tree, records)
    except module.LedgerError as error:
        raise GateError("the ledger of release escapes cannot be read: %s" % error)
    except (TypeError, ValueError, KeyError, IndexError, AttributeError, RecursionError) as error:
        # A record in a shape the reader did not expect must end as "could not decide", in every
        # mode, and not as a traceback.
        raise GateError("the ledger of release escapes cannot be read: %s" % type(error).__name__)
    return {"records": records, "problems": [_plain_cell(problem) for problem in problems + test_problems],
            "describe": module.describe, "directory": module.LEDGER_DIR}


def _plain_cell(text, limit=600):
    """A sentence about a record for one cell of the report's table. It can quote a test's name or
    a key, which the record's author chose: control characters go, and so does what would end the
    cell, start markup or make a link."""
    text = "".join(char for char in str(text) if not unicodedata.category(char).startswith("C"))
    for old, new in (("|", "/"), ("<", "("), (">", ")"), ("](", "] ("), ("![", "! ["), ("://", ": //"), ("www.", "www ."), ("@", " @ ")):
        text = text.replace(old, new)
    return text[:limit] + ("..." if len(text) > limit else "")


def _released_versions(repo, tree, ref):
    """Every version users may have: the public releases, and the versions that left a fixture
    set in the tree (a release that was withdrawn is on no list any more). The tag under release
    is left out: it is not public yet, and a re-run after it is must not judge it."""
    versions = set()
    for release in _list_releases(repo):
        if not isinstance(release, dict):
            raise GateError("the release list holds an entry that is not an object")
        if not isinstance(release.get("draft"), bool):
            raise GateError("the release list holds an entry that does not say whether it is a draft")
        version = _version_of(release.get("tag_name"))
        if release["draft"] is False and version is not None:
            versions.add(version)
    sets = os.path.join(tree, FIXTURE_SETS)
    if os.path.isdir(sets):
        try:
            names = os.listdir(sets)
        except OSError as error:
            raise GateError("cannot list %s: %s" % (FIXTURE_SETS, error))
        versions.update(_version_of(name) for name in names if _version_of(name) is not None)
    versions.discard(_version_of(ref))
    return [".".join(str(part) for part in version) for version in sorted(versions)]


def _named_versions(issue, rule, patterns):
    """The versions an issue counts against, by R8's rule: [] for a pull request, for an issue
    with an excluded label, and for one that names none of them in the fields the rule reads."""
    if not isinstance(issue, dict) or not _is_issue_number(issue.get("number")):
        raise GateError("the issues list holds an entry without a number")
    if "pull_request" in issue:
        return []
    labels = issue.get("labels")
    if not isinstance(labels, list):
        raise GateError("issue #%d has no label list" % issue["number"])
    names = set(label.get("name") if isinstance(label, dict) else label for label in labels)
    if names & set(rule["excluded_labels"]):
        return []
    texts = [issue.get(field) for field in rule["version_in"]]
    return [version for version, pattern in patterns
            if any(isinstance(text, str) and pattern.search(text) for text in texts)]


# An issue's address as GitHub gives it; anything else is not printed.
ISSUE_URL = re.compile(r"^https://[A-Za-z0-9.-]{1,100}/[A-Za-z0-9_.-]{1,100}/[A-Za-z0-9_.-]{1,100}/issues/[0-9]{1,10}\Z")
# The closed listing holds pull requests too and grows with every merge.
ESCAPES_TOO_LONG = (": more issues and pull requests were closed since release_escapes.closed_since than the gate "
                    "reads. Move that date forward in release-gate.json, to a day before which every closed issue "
                    "that names a published version has its record (scripts/publish/SIGNING.md, \"Release escapes\")")
ESCAPES_TOO_MANY_OPEN = (": more issues and pull requests are open than the gate reads. Close or merge what is "
                         "settled (scripts/publish/SIGNING.md, \"Release escapes\")")
# Rows of owed escapes in one report. A summary beyond GitHub's size limit is dropped whole.
MAX_ESCAPE_ROWS = 100


def collect_escapes(manifest, repo, tree, ref):
    """What the escape decision needs from GitHub, as part of the snapshot: the issues that report
    a defect of a released version. Open ones, and ones closed as fixed since `closed_since`: a
    report is usually closed by the pull request that fixes it, days after it was filed, and it
    owes its test all the same. Bodies are matched and not kept."""
    rule = manifest["staged_exposure"]["regression_issues"]
    settings = manifest["release_escapes"]
    since = _parse_time(settings["closed_since"], "release_escapes.closed_since")
    versions = _released_versions(repo, tree, ref)
    patterns = [(version, _version_pattern(version)) for version in versions]
    reports = {}
    settled = set()
    finder = manifest["finding_issues"]
    prefixes = tuple(finder["title_prefixes"])
    # Open, closed, open again: an issue that is closed or reopened between two reads would be
    # in neither list of a single pass. What a later read says about an issue wins.
    open_path = "repos/%s/issues?state=open" % repo
    listings = (("open", open_path, ESCAPES_TOO_MANY_OPEN),
                ("closed", "repos/%s/issues?state=closed&since=%s" % (repo, settings["closed_since"]), ESCAPES_TOO_LONG),
                ("open", open_path, ESCAPES_TOO_MANY_OPEN))
    for state, path, too_long in listings:
        for issue in gh_pages(path, None, too_long=too_long):
            named = _named_versions(issue, rule, patterns)
            if issue.get("state") != state:
                raise GateError("issue #%d is in the list of %s issues and says it is %r"
                                % (issue["number"], state, issue.get("state")))
            title = issue.get("title")
            user = issue.get("user")
            if isinstance(user, dict) and user.get("login") == finder["author"] \
                    and isinstance(title, str) and title.startswith(prefixes):
                # A scheduled lane's finding on the default branch is gate R7's while it is open.
                # Its text is a log, and a version in a log is not a report against that version.
                continue
            if not named:
                continue
            number = issue["number"]
            reports.pop(number, None)
            settled.discard(number)
            if state == "closed":
                closed_at = issue.get("closed_at")
                if isinstance(closed_at, str) and _parse_time(closed_at, "issue #%d's closed_at" % number) < since:
                    continue
                if issue.get("state_reason") in settings["uncounted_close_reasons"]:
                    settled.add(number)
                    continue
            url = issue.get("html_url")
            reports[number] = {"number": number, "title": title if isinstance(title, str) else "",
                               "state": state, "versions": named,
                               "html_url": url if isinstance(url, str) and ISSUE_URL.match(url) else None}
    return {"published_versions": versions, "escape_reports": [reports[number] for number in sorted(reports)],
            "escape_settled": sorted(settled - set(reports))}


ESCAPE_HOWTO = "scripts/publish/SIGNING.md, \"Release escapes\""


def _waiver_names(waiver, owed_names):
    """The owed items a waiver's reason does not name: an issue as `#N`, a private record by its
    file name without `.json`. A waiver covers what its author saw."""
    missing = []
    for name in owed_names:
        if isinstance(name, int):
            if _unnamed(waiver, [name]):
                missing.append("#%d" % name)
        elif not re.search(r"(?<![A-Za-z0-9-])%s(?![0-9])" % re.escape(name), waiver):
            missing.append(name)
    return missing


def _judge_escapes(snapshot, ledger, waiver, rows=MAX_ESCAPE_ROWS):
    """(blockers, waived) of kind `escape`.

    Owed, and covered by a waiver that names each one: a report that has no record, a record that
    is still open, and an issue that is open again while its record is closed. Not covered by the
    waiver for escapes: a record that cannot be read and a closed record whose test is not proven
    in this tree; those are defects of the tree. (The override of the whole commit proof,
    allow_unproven_commit, records all of them and refuses none.)"""
    # `run` always sets the list. A snapshot without it (one saved before this gate, judged again
    # with `evaluate`) holds no report to judge; the ledger is still judged.
    reports = snapshot.get("escape_reports", [])
    if not isinstance(reports, list):
        raise GateError("snapshot \"escape_reports\" must be a list")
    directory = ledger["directory"]
    blockers = [_blocker("escape", "release escapes", problem,
                         "fix the record or put the test back (%s); allow_owed_escapes does not cover this"
                         % ESCAPE_HOWTO)
                for problem in ledger["problems"]]
    by_issue = {record["issue"]: record for record in ledger["records"] if not record["private"]}
    owed = []  # (sort key, name for the waiver, blocker)
    for record in ledger["records"]:
        if record["state"] != "open":
            continue
        if record["private"]:
            # Nothing of a private record but its file name and reference is printed.
            owed.append(((1, 0, record["id"]), record["id"], _blocker(
                "escape", "record %s" % record["id"],
                "the private record %s/%s (%s) is open: its test is owed" % (directory, record["file"], record["reference"]),
                "when the test is in place, the person who vouches for it sets the record to closed with their "
                "login and the date (%s)" % ESCAPE_HOWTO)))
            continue
        item = _blocker("escape", "issue #%d" % record["issue"],
                        "the record %s/%s is open: the test that fails on this defect is owed"
                        % (directory, record["file"]),
                        "add the test, name it in the record and set the record to closed (%s)" % ESCAPE_HOWTO)
        item["title"] = record["reason"]
        owed.append(((0, record["issue"], ""), record["issue"], item))
    for report in reports:
        if not isinstance(report, dict) or not _is_issue_number(report.get("number")) \
                or not isinstance(report.get("versions"), list):
            raise GateError("snapshot holds an escape report without a number or its versions")
        number = report["number"]
        url = report.get("html_url") or "no url"
        named = ", ".join(str(version) for version in report["versions"])
        record = by_issue.get(number)
        if record is not None:
            if record["state"] != "closed" or report.get("state") != "open":
                continue
            # Reported again in the same issue: the test the record names did not hold, or the
            # issue was reopened for another reason, which a person can tell and this script cannot.
            item = _blocker("escape", "issue #%d" % number,
                            "is open again and names the released version %s, while its record %s/%s is closed (%s)"
                            % (named, directory, record["file"], url),
                            "if the defect is back, set the record to open; if the issue is open for another "
                            "reason, close it or take the version out of its text (%s)" % ESCAPE_HOWTO)
        else:
            how = "open" if report.get("state") == "open" else "closed as completed"
            item = _blocker("escape", "issue #%d" % number,
                            "names the released version %s, is %s, and has no record %s/%d.json (%s)"
                            % (named, how, directory, number, url),
                            "add the record: what escaped, the gate that should have caught it, and the test "
                            "that fails on it now, or state open with what is missing (%s). If it is a "
                            "vulnerability, write nothing about it there: SECURITY.md first" % ESCAPE_HOWTO)
        item["title"] = report.get("title") or ""
        owed.append(((0, number, ""), number, item))
    owed.sort(key=lambda entry: entry[0])
    if not owed:
        return blockers, []
    missing = _waiver_names(waiver, [name for _, name, _ in owed]) if waiver else None
    if waiver and not missing:
        return blockers, [item for _, _, item in owed]
    for _, _, item in owed[:rows]:
        item["fix"] += ". To release with it owed, start the release by hand with the allow_owed_escapes input " \
                       "set to a reason that names it (an issue as #N)"
        blockers.append(item)
    if len(owed) > rows:
        blockers.append(_blocker(
            "escape", "release escapes",
            "%d more are owed and not listed here" % (len(owed) - rows),
            "settle them in bulk first: a request or a question by its label, a report that is not one by "
            "closing it as not planned (%s). `release-gate.py escapes` lists them all" % ESCAPE_HOWTO))
    if waiver:
        blockers.append(_blocker(
            "escape", "release escapes",
            "allow_owed_escapes does not name every owed issue: %s%s missing"
            % (", ".join(missing[:40]), " and %d more are" % (len(missing) - 40) if len(missing) > 40
               else (" is" if len(missing) == 1 else " are")),
            "name each owed issue as #N in the reason, so the waiver covers what its author saw"))
    return blockers, []


def _escape_lines(result, ledger):
    """The part of the report about release escapes: titles and reasons (text from outside, shown
    inert and never at the start of a line), what was waived, and the records a person decided."""
    lines = []
    titled = [blocker for blocker in result["blockers"] + result.get("waived_escapes", []) if blocker.get("title")]
    if titled:
        lines.append("Release escapes, by issue:")
        lines.append("")
        lines.extend("- %s: %s" % (blocker["workflow"], _inert_title(blocker["title"], 160)) for blocker in titled)
        lines.append("")
    if result.get("settled"):
        lines.append("Closed as not planned or as a duplicate, so not counted (%d): %s. Closing a real defect that "
                     "way hides it from this gate; read them."
                     % (len(result["settled"]), ", ".join("#%d" % number for number in result["settled"][:60])))
        lines.append("")
    if ledger is not None:
        decided = [record for record in ledger["records"]
                   if record["private"] or record["state"] in ("no-test-possible", "not-an-escape")
                   or record.get("root_cause") == "not established"]
        if decided:
            lines.append("Records without a proven test or an established cause (%d):" % len(decided))
            lines.append("")
            lines.extend("- %s" % _inert_title(ledger["describe"](record), 300) for record in decided)
            lines.append("")
    return lines


# --------------------------------------------------------------------------- report


def render_report(result, mode, tag, note=None, ledger=None):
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
    if result.get("waived_escapes"):
        lines.append("Release escapes that were waived and did not block:")
        lines.append("")
        for blocker in result["waived_escapes"]:
            lines.append("- %s: %s" % (blocker["workflow"], blocker["detail"]))
        lines.append("")
    lines.extend(_escape_lines(result, ledger))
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
    # The runner takes `##[command]...` as a workflow command wherever it stands in a line of the
    # log, and an issue's title or a run's name can carry one. No report of this script needs the
    # sequence, so it is broken up in every report: what is printed here and written to the summary.
    text = text.replace("##[", "## [")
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
    ledger = read_ledger(options.tree)
    result = evaluate(manifest, snapshot, options.ref, ledger=ledger)
    if options.json:
        print(json.dumps(result, indent=2, sort_keys=True))
    else:
        emit(render_report(result, "evaluate", options.ref, ledger=ledger), None)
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
    # Gate R9. The ledger is the tagged tree's; the issues are read once here, before any lane is
    # started, and once more before a commit that was waited for is called proven: an escape
    # reported during the hours of waiting must not be missed, and reading every issue of the
    # repository at each look would be thousands of requests.
    ledger = read_ledger(options.tree)
    escapes = collect_escapes(manifest, options.repo, options.tree, options.ref)
    waited = False
    while True:
        snapshot = collect(manifest, options.repo, options.sha)
        snapshot.update(escapes)
        _save_snapshot(snapshot, options.snapshot_out)
        result = evaluate(manifest, snapshot, options.ref, waive_reason=options.allow_open_findings, ledger=ledger,
                          waive_escapes=options.allow_owed_escapes)
        if result["proven"] and waited:
            waited = False
            escapes = collect_escapes(manifest, options.repo, options.tree, options.ref)
            continue
        notes = [text for text, used in ((waiver, result["waived"]), (_escapes_waiver_note(options), result["waived_escapes"]))
                 if text is not None and used]
        if result["proven"]:
            emit(render_report(result, options.mode, options.ref, "\n\n".join(notes) or None, ledger),
                 options.summary_file)
            return EXIT_PROVEN
        note = "\n\n".join(["Refused. Nothing was built, signed or published."] + notes)
        # A failed or unclassified check, an open finding or an owed escape cannot be waited out:
        # refuse before starting anything.
        if any(blocker["kind"] in ("failed", "unclassified", "finding", "escape") for blocker in result["blockers"]):
            emit(render_report(result, options.mode, options.ref, note, ledger), options.summary_file)
            return EXIT_REFUSED
        newest = _newest_run_ids(manifest, snapshot)
        states = [_progress(blocker, started, newest, grace, options, manifest) for blocker in result["blockers"]]
        # "final": a lane that was started and never appeared, or ran and left the same gap.
        # Waiting for the other lanes would not change the answer.
        if "final" in states or "wait" not in states:
            emit(render_report(result, options.mode, options.ref, note, ledger), options.summary_file)
            return EXIT_REFUSED
        if time.time() >= deadline:
            note = ("Refused: still waiting after %d minutes. Run the workflow again once the lanes "
                    "above have finished; lanes that passed are not run twice." % options.wait_minutes)
            emit(render_report(result, options.mode, options.ref, note, ledger), options.summary_file)
            return EXIT_REFUSED
        print("release-gate: %d check(s) not finished; next look in %ds" % (len(result["blockers"]), int(poll)), flush=True)
        waited = True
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


def _escapes_waiver_note(options):
    """The summary text for waived release escapes, or None when no reason was given."""
    if not options.allow_owed_escapes:
        return None
    return _waiver_line("allow_owed_escapes", options.allow_owed_escapes, options.actor, "Owed release escapes")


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
        ledger = read_ledger(options.tree)
        snapshot = collect(manifest, options.repo, options.sha)
        snapshot.update(collect_escapes(manifest, options.repo, options.tree, options.ref))
        _save_snapshot(snapshot, options.snapshot_out)
        result = evaluate(manifest, snapshot, options.ref, waive_reason=options.allow_open_findings,
                          ledger=ledger, waive_escapes=options.allow_owed_escapes)
    except GateError as error:
        emit("## Release gate R1: could not decide\n\n%s\n\n%s\n" % (heading, error), options.summary_file)
        return EXIT_PROVEN
    if result["waived_escapes"]:
        heading += "\n\n" + _escapes_waiver_note(options)
    emit(render_report(result, options.mode, options.ref, heading, ledger), options.summary_file)
    return EXIT_PROVEN


def _sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def _asset_problems(sums_path, assets):
    """How a release's assets differ from a SHA256SUMS file: a list of sentences, empty when
    they are the same files (same names, same sha256, nothing extra, nothing missing). Also
    returns the expected name -> digest map. The sums file is expected on the release too."""
    try:
        with open(sums_path, "r", encoding="utf-8") as handle:
            sum_lines = [line.rstrip("\r\n") for line in handle if line.strip()]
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
    sums_name = os.path.basename(sums_path)
    expected[sums_name] = _sha256(sums_path)
    problems = []
    seen = set()
    for asset in assets:
        name = asset.get("name") if isinstance(asset, dict) else None
        digest = asset.get("digest") if isinstance(asset, dict) else None
        if not isinstance(name, str):
            raise GateError("an asset has no name")
        if name in seen:
            problems.append("%s is on the release twice" % name)
        seen.add(name)
        if name not in expected:
            problems.append("%s is on the release but was not among the tested files" % name)
        elif not isinstance(digest, str) or not digest.startswith("sha256:"):
            problems.append("%s has no sha256 digest on the release, so it cannot be compared" % name)
        elif digest[len("sha256:"):].lower() != expected[name]:
            problems.append("%s differs from the tested file (release %s, tested %s)" % (name, digest, expected[name]))
    for name in sorted(set(expected) - seen):
        problems.append("%s was tested but is not on the release" % name)
    return problems, expected


def cmd_assets_match(options):
    try:
        with open(options.assets, "r", encoding="utf-8") as handle:
            assets = json.load(handle)
    except (OSError, ValueError) as error:
        raise GateError("cannot read the inputs: %s" % error)
    problems, expected = _asset_problems(options.sums, assets)
    if problems:
        print("release-gate: the draft release does not hold the files that were tested:")
        for problem in problems:
            print("  - " + problem)
        print("Leave the release as a draft, run the release workflow again (it replaces a draft's files), "
              "and do not publish the draft by hand.")
        return EXIT_REFUSED
    print("release-gate: all %d release assets match the tested files" % len(expected))
    return EXIT_PROVEN


# --------------------------------------------------------------------------- R8: staged exposure

SUMS_ASSET = "SHA256SUMS.txt"
RELEASE_WORKFLOW = ".github/workflows/release.yml"
# The job of the release workflow that makes a release public (its `name:`; the lint pins it).
PUBLISH_JOB_NAME = "Make the release public"
TAG_PEEL_LIMIT = 8
# One asset. The installer is about 100 MB; a file past this is not one of ours.
ASSET_MAX_BYTES = 2 * 1024 * 1024 * 1024
DOWNLOAD_SECONDS = 1800
ATTESTATION_SECONDS = 300


def _reason_problem(reason, option, purpose):
    """Why a waiver's reason is not one, or None. `reason` has been through _clean_reason."""
    if len(reason) < OVERRIDE_REASON_MIN or " " not in reason:
        return ("%s needs a sentence (at least %d characters, more than one word) saying %s"
                % (option, OVERRIDE_REASON_MIN, purpose))
    if len(reason) > OVERRIDE_REASON_MAX:
        return "%s must be at most %d characters" % (option, OVERRIDE_REASON_MAX)
    return None


def cmd_exposure(options):
    """A publishing run makes a prerelease. The one way to a full release at once is a manual
    run that says why in writing; main() has refused every other combination by now."""
    full = bool(options.allow_full_release)
    if options.repo:
        refusals = _publication_refusals(options.repo, options.tag)
        if refusals:
            emit("**Refused:** `%s` cannot be published.\n\n%s"
                 % (options.tag, "\n".join("- " + refusal for refusal in refusals)), options.summary_file)
            return EXIT_REFUSED
    if options.decision_file:
        try:
            with open(options.decision_file, "w", encoding="utf-8") as handle:
                handle.write("false\n" if full else "true\n")
        except OSError as error:
            raise GateError("cannot write the decision file: %s" % error)
    if full:
        emit("**Staged exposure SKIPPED by `allow_full_release`** (requested by %s). Reason given: `%s`\n\n"
             "`%s` is published as a full release at once: every user of the in-app updater is offered it."
             % (options.actor or "an unnamed actor", options.allow_full_release, options.tag), options.summary_file)
    else:
        emit("Staged exposure: `%s` is published as a prerelease. Only users who turned on prerelease updates "
             "are offered it. Promote it with the workflow \"Promote a prerelease\" once it has been public "
             "long enough without a regression report." % options.tag, options.summary_file)
    return EXIT_PROVEN


def _version_of(tag):
    """(major, minor, patch) of a release tag, or None for a tag that is not a version."""
    match = TAG_PATTERN.match(tag) if isinstance(tag, str) else None
    return tuple(int(part) for part in tag[1:].split(".")) if match else None


def _not_newest(releases, tag, own_id=None):
    """Tags of the other public releases whose version is not below `tag`'s. The updater judges
    only the first release of the list it is offered, so a release that is not the highest
    version would either never be offered or hide a higher one."""
    own = _version_of(tag)
    return sorted(release.get("tag_name") for release in releases
                  if isinstance(release, dict) and release.get("draft") is False and release.get("id") != own_id
                  and _version_of(release.get("tag_name")) is not None and _version_of(release["tag_name"]) >= own)


def _published_by(repo, tag):
    """The release workflow's runs for this tag whose publish job succeeded, in any attempt: a list
    of {run_id, head_sha, completed}. A tag is published once; this is the record that it was. The
    run that asks is not left out: while it publishes, its own publish job has not succeeded yet,
    and when an earlier attempt of it did, a re-run of all its jobs must not publish again."""
    published = []
    for run in gh_pages("repos/%s/actions/workflows/release.yml/runs" % repo, "workflow_runs"):
        times = []
        if not isinstance(run, dict) or not isinstance(run.get("id"), int):
            raise GateError("the release workflow's run list holds an entry without an id")
        if run.get("head_branch") != tag:
            continue
        for job in gh_pages("repos/%s/actions/runs/%d/jobs?filter=all" % (repo, run["id"]), "jobs"):
            if not isinstance(job, dict):
                raise GateError("run %d holds a job that is not an object" % run["id"])
            if job.get("name") == PUBLISH_JOB_NAME and job.get("conclusion") == "success":
                times.append(_parse_time(job.get("completed_at"), "the publish job's completed_at"))
        if times:
            # One entry per run: a later attempt that re-ran another job lists the publish job again.
            published.append({"run_id": run["id"], "head_sha": run.get("head_sha"), "completed": min(times)})
    return published


def _publication_refusals(repo, tag):
    """Why this tag may not be made public by this run. Read before anything is built, and
    again right before the release is made public."""
    refusals = []
    for earlier in _published_by(repo, tag):
        refusals.append("run %s already made %s public. A version is published once: if that release was "
                        "withdrawn, ship the fix as a higher version (SIGNING.md, \"Withdrawing a prerelease\")"
                        % (earlier["run_id"], tag))
    newer = _not_newest(_list_releases(repo), tag)
    if newer:
        refusals.append("%s is not above every public release (%s). The in-app updater judges only the newest "
                        "release it is offered and never offers a lower version, so this release would not "
                        "reach users as intended" % (tag, ", ".join(newer)))
    return refusals


def _gh_plain(args, seconds, stdout_path=None):
    """One `gh` call that is not `gh api` JSON: returns (exit code, stderr text, stdout text).
    With `stdout_path` the output goes to that file, as bytes, and the text is empty."""
    command = [os.environ.get("RELEASE_GATE_GH", "gh")] + list(args)
    try:
        if stdout_path is None:
            result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False,
                                    timeout=seconds)
            return result.returncode, result.stderr.decode("utf-8", "replace"), result.stdout.decode("utf-8", "replace")
        with open(stdout_path, "wb") as handle:
            result = subprocess.run(command, stdout=handle, stderr=subprocess.PIPE, check=False, timeout=seconds)
        return result.returncode, result.stderr.decode("utf-8", "replace"), ""
    except OSError as error:
        raise GateError("cannot run %s: %s" % (command[0], error))
    except subprocess.TimeoutExpired:
        raise GateError("`gh %s` gave no answer within %d s" % (args[0], seconds))


def _parse_time(text, what):
    """Seconds since the epoch of a GitHub timestamp (`2026-08-18T16:31:21Z`)."""
    try:
        return calendar.timegm(time.strptime(text, "%Y-%m-%dT%H:%M:%SZ"))
    except (TypeError, ValueError):
        raise GateError("%s is not a timestamp: %r" % (what, text))


def _release_state(release):
    """What must not change about a release: identity, visibility and the files it serves."""
    if not isinstance(release, dict) or not isinstance(release.get("id"), int) or isinstance(release.get("id"), bool):
        raise GateError("the release list holds an entry without an id")
    assets = release.get("assets")
    if not isinstance(assets, list) or not all(isinstance(asset, dict) for asset in assets):
        raise GateError("release %s has no asset list" % release.get("id"))
    return {"id": release["id"], "tag_name": release.get("tag_name"), "draft": release.get("draft"),
            "prerelease": release.get("prerelease"),
            "assets": sorted([asset.get("name"), asset.get("id"), asset.get("digest"), asset.get("size"),
                              asset.get("created_at"), asset.get("updated_at")] for asset in assets)}


def _list_releases(repo):
    return gh_pages("repos/%s/releases" % repo, None)


def _find_prerelease(releases, tag):
    """The one release for the tag, or a refusal sentence. Chosen once; every later call uses its id."""
    matches = [release for release in releases if isinstance(release, dict) and release.get("tag_name") == tag]
    if len(matches) != 1:
        return None, "expected exactly one release for tag %s, found %d" % (tag, len(matches))
    release = matches[0]
    state = _release_state(release)
    if state["draft"] is not False:
        return None, "the release for %s is a draft: it was never public, and promotion does not publish" % tag
    if not isinstance(state["prerelease"], bool):
        raise GateError("the release for %s does not say whether it is a prerelease" % tag)
    return release, None


def _peel_tag(repo, tag):
    """The commit a tag points at now. An annotated tag may point at another tag."""
    ref = gh_json("repos/%s/git/ref/tags/%s" % (repo, tag))
    target = ref.get("object") if isinstance(ref, dict) else None
    for _ in range(TAG_PEEL_LIMIT + 1):
        if not isinstance(target, dict) or not isinstance(target.get("sha"), str):
            raise GateError("the tag %s does not resolve to an object" % tag)
        if target.get("type") == "commit":
            sha = target["sha"]
            if len(sha) != 40 or any(char not in "0123456789abcdef" for char in sha):
                raise GateError("the tag %s resolves to %r, which is not a commit id" % (tag, sha))
            return sha
        if target.get("type") != "tag":
            raise GateError("the tag %s points at a %s, not a commit" % (tag, target.get("type")))
        nested = gh_json("repos/%s/git/tags/%s" % (repo, target["sha"]))
        target = nested.get("object") if isinstance(nested, dict) else None
    raise GateError("the tag %s is nested more than %d tag objects deep" % (tag, TAG_PEEL_LIMIT))


def _download_asset(repo, asset, dest):
    size = asset.get("size")
    if not isinstance(asset.get("id"), int) or not isinstance(size, int) or size <= 0 or size > ASSET_MAX_BYTES:
        raise GateError("the asset %s has no usable id or size" % asset.get("name"))
    code, errors, _ = _gh_plain(["api", "-H", "Accept: application/octet-stream",
                                 "repos/%s/releases/assets/%d" % (repo, asset["id"])], DOWNLOAD_SECONDS, dest)
    if code != 0:
        raise GateError("could not download the asset %s: %s" % (asset.get("name"), errors.strip()[:300]))
    if os.path.getsize(dest) != size:
        raise GateError("the asset %s downloaded as %d bytes, the release says %d"
                        % (asset.get("name"), os.path.getsize(dest), size))


def _same_binaries(repo, tag, commit, release, work):
    """Refusal sentences unless the release serves exactly the files that were published.

    Three things together say so. A run of the release workflow for this tag and commit ended
    with a successful publish job: that job compared the draft with the tested files. No asset
    was created or changed after that job finished, so the checksum list and every file are the
    ones it compared. And every file the list names carries build provenance from the release
    workflow at this tag and commit, which editing a release cannot forge."""
    assets = release["assets"]
    published = [run for run in _published_by(repo, tag) if run["head_sha"] == commit]
    if len(published) != 1:
        return ["expected exactly one run of the release workflow that made %s public at commit %s, found %d. "
                "A release published by hand, or a tag that was moved since, cannot be promoted by this workflow"
                % (tag, commit, len(published))]
    for asset in assets:
        for field in ("created_at", "updated_at"):
            if _parse_time(asset.get(field), "the %s of %s" % (field, asset.get("name"))) > published[0]["completed"]:
                return ["%s was added or changed after the release was made public (%s %s)"
                        % (asset.get("name"), field, asset.get(field))]
    sums = [asset for asset in assets if asset.get("name") == SUMS_ASSET]
    if len(sums) != 1:
        return ["the release has no %s (found %d): it was not published by the release workflow as it is now, "
                "and there is no record to compare its files with" % (SUMS_ASSET, len(sums))]
    sums_path = os.path.join(work, SUMS_ASSET)
    _download_asset(repo, sums[0], sums_path)
    problems, expected = _asset_problems(sums_path, assets)
    if problems:
        return problems
    by_name = {asset["name"]: asset for asset in assets}
    signer = "%s/%s" % (repo, RELEASE_WORKFLOW)
    for index, name in enumerate(sorted(expected)):
        if name == SUMS_ASSET:
            continue
        # Never a name from the release as a path: a number, inside the work directory.
        local = os.path.join(work, "asset-%d" % index)
        _download_asset(repo, by_name[name], local)
        if _sha256(local) != expected[name]:
            return ["%s as downloaded does not have the sha256 in %s" % (name, SUMS_ASSET)]
        code, errors, _ = _gh_plain(
            ["attestation", "verify", local, "--repo", repo, "--source-ref", "refs/tags/%s" % tag,
             "--source-digest", commit, "--signer-workflow", signer, "--deny-self-hosted-runners"],
            ATTESTATION_SECONDS)
        os.remove(local)
        if code != 0:
            return ["%s has no build provenance from %s at %s (commit %s): %s. Either the file is not the one "
                    "the release run built, or the tag no longer points at the commit that was released"
                    % (name, RELEASE_WORKFLOW, tag, commit, " ".join(errors.split())[:300] or "no detail")]
        print("release-gate: %s is the file the release run built at %s" % (name, commit[:12]), flush=True)
    return []


def _version_pattern(version):
    """`1.2.3`, `v1.2.3` or the four-part `1.2.3.0` Windows shows, as a whole version: not part
    of a longer number or of another version."""
    return re.compile(r"(?<![0-9A-Za-z])(?<![0-9]\.)v?\.?%s(?:\.0)?(?![0-9])(?!\.[0-9])" % re.escape(version),
                      re.IGNORECASE)


def _unnamed(reason, numbers):
    """The issue numbers a waiver's reason does not name as `#N`. A waiver covers what its
    author saw: an issue filed after the reason was written is not waived by it."""
    return [number for number in numbers if not re.search(r"#%d(?![0-9])" % number, reason)]


def _regression_issues(manifest, repo, version, published):
    """Open issues that count against the version (the rule is in the manifest and SIGNING.md), and the
    open issues created since the release became public that do not count: a report that names no
    version is not found by the rule, so the person promoting is shown those."""
    rule = manifest["staged_exposure"]["regression_issues"]
    patterns = [(version, _version_pattern(version))]
    counted = []
    since = []
    for issue in gh_pages("repos/%s/issues?state=open" % repo, None):
        if _named_versions(issue, rule, patterns):
            counted.append(issue)
        elif "pull_request" in issue:
            continue
        elif isinstance(issue.get("created_at"), str) \
                and _parse_time(issue["created_at"], "issue #%d's created_at" % issue["number"]) >= published:
            since.append(issue)
    return counted, since


def _others_changed(before, repo, own_id):
    """Sentences for every other release that is not as it was before the change."""
    after = {state["id"]: state for state in (_release_state(release) for release in _list_releases(repo)
                                               if isinstance(release, dict) and release.get("draft") is False)}
    changed = []
    for state in before:
        if state["id"] == own_id:
            continue
        now = after.pop(state["id"], None)
        if now is None:
            changed.append("release %s (%s) is gone" % (state["id"], state["tag_name"]))
        elif now != state:
            changed.append("release %s (%s) changed" % (state["id"], state["tag_name"]))
    after.pop(own_id, None)
    # A release that appeared meanwhile is someone else's act, not a change to an older one.
    return changed


def _waiver_line(name, reason, actor, what):
    return ("**%s WAIVED by `%s`** (requested by %s). Reason given: `%s`"
            % (what, name, actor or "an unnamed actor", reason))


# Characters that draw nothing and are not of a control or format category: fillers, the blank
# Braille pattern, the combining grapheme joiner, the Khmer inherent vowels, and the variation
# selectors (Mongolian, the basic sixteen and the supplement).
_INVISIBLE = frozenset(
    "\u034f\u115f\u1160\u17b4\u17b5\u2800\u3164\uffa0"
    + "".join(chr(code) for span in ((0x180B, 0x1810), (0xFE00, 0xFE10), (0xE0100, 0xE01F0))
              for code in range(*span)))


def _inert_title(title, limit=80):
    """An issue's title as text that does nothing where it is shown. Anyone can write a title, and
    it is shown in the summary the promotion is decided from and in the job log. One line, no
    control or formatting characters, at most `limit` characters, inside a Markdown code span whose
    fence is longer than any run of backticks in it: no link, tag, mention or emphasis is rendered.
    The runner reads a workflow command from a line of the log that starts with `::`, and from
    `##[` anywhere in a line. Callers put a title only after fixed text, so it never starts a line,
    and hand the line to emit(), which breaks up `##[`; the invisible characters that could hide
    that sequence from emit() are removed here."""
    text = " ".join(str(title).split())
    text = "".join(char for char in text
                   if not unicodedata.category(char).startswith("C") and char not in _INVISIBLE)
    text = " ".join(text.split())[:limit].strip()
    if not text:
        return "(no title)"
    longest = max((len(run) for run in re.findall("`+", text)), default=0)
    if longest == 0:
        return "`%s`" % text
    fence = "`" * (longest + 1)
    return "%s %s %s" % (fence, text, fence)


def cmd_promote(options):
    manifest = load_manifest(options.manifest)
    repo, tag = options.repo, options.tag
    version = tag[1:]
    lines = ["## Promotion of `%s`%s" % (tag, "" if options.apply else " (dry run: nothing is changed)"), ""]

    def finish(code, verdict):
        lines.extend(["", verdict])
        emit("\n".join(lines), options.summary_file)
        return code

    releases = _list_releases(repo)
    # Drafts are left out: a release run for another tag creates and edits one, and nobody sees it.
    before = [_release_state(release) for release in releases
              if isinstance(release, dict) and release.get("draft") is False]
    release, refusal = _find_prerelease(releases, tag)
    if refusal:
        return finish(EXIT_REFUSED, "**Refused:** %s." % refusal)
    release_id = release["id"]
    if release["prerelease"] is False:
        return finish(EXIT_REFUSED, "**Refused:** `%s` is already a full release. There is nothing to promote, "
                      "and this run checked nothing else about it." % tag)
    newer = _not_newest(releases, tag, own_id=release_id)
    if newer:
        return finish(EXIT_REFUSED, "**Refused:** %s is not above every other public release (%s). Promoting it "
                      "would offer users of the stable channel a version that a later release replaced."
                      % (tag, ", ".join(newer)))
    if not isinstance(release.get("body"), str) or not release["body"].strip():
        return finish(EXIT_REFUSED, "**Refused:** the release has no notes. Builds up to 0.7.0 fail their update "
                      "check on a release without notes; write them on the releases page first.")
    # From here on the release is the one with this id, whatever the tag name selects later.
    release = gh_json("repos/%s/releases/%d" % (repo, release_id))
    checked = _release_state(release)
    if checked["tag_name"] != tag or checked["draft"] is not False or checked["prerelease"] is not True:
        return finish(EXIT_REFUSED, "**Refused:** release %d is no longer the public prerelease for %s."
                      % (release_id, tag))
    published = _parse_time(release.get("published_at"), "the release's published_at")
    commit = _peel_tag(repo, tag)
    lines.append("- Release id %d, tag at commit `%s`, public since %s." % (release_id, commit, release["published_at"]))

    work = tempfile.mkdtemp(prefix="release-promote-")
    try:
        problems = _same_binaries(repo, tag, commit, release, work)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    if problems:
        lines.append("- The release does not hold the files that were published:")
        lines.extend("  - " + problem for problem in problems)
        return finish(EXIT_REFUSED, "**Refused.** Nothing was changed. Do not promote this release by hand.")
    lines.append("- Every asset is the file the release run built and attested at that commit (%d files)."
                 % len(checked["assets"]))

    blockers = []
    waivers = []
    minimum_days = manifest["staged_exposure"]["minimum_days"]
    age_seconds = time.time() - published
    if age_seconds < 0:
        raise GateError("the release's published_at is in the future: %s" % release["published_at"])
    age_text = "public for %.1f days, the minimum is %d" % (age_seconds / 86400.0, minimum_days)
    if age_seconds >= minimum_days * 86400:
        lines.append("- Age: %s." % age_text)
    elif options.allow_early_promotion:
        waivers.append(_waiver_line("allow_early_promotion", options.allow_early_promotion, options.actor,
                                    "Minimum age (%s)" % age_text))
    else:
        blockers.append("too early: %s. Wait, or start the promotion with the allow_early_promotion input set "
                        "to the reason" % age_text)

    regressions, since = _regression_issues(manifest, repo, version, published)

    def titles(issues):
        return ", ".join("#%d %s" % (issue["number"], _inert_title(issue.get("title"))) for issue in issues)

    named = titles(regressions)
    if since:
        # Shown, never counted: a user's report often names no version, and only a person can tell.
        lines.append("- Open issues created since the release became public that the rule does not count "
                     "(%d; read them before promoting): %s%s"
                     % (len(since), titles(since[:40]), "" if len(since) <= 40 else ", and more"))
    if not regressions:
        lines.append("- No open issue names %s." % version)
    elif options.allow_open_regressions and _unnamed(options.allow_open_regressions,
                                                      [issue["number"] for issue in regressions]):
        blockers.append("allow_open_regressions does not name every open issue that names %s (%s). Name each as "
                        "#N in the reason, so the waiver covers what its author saw" % (version, named))
    elif options.allow_open_regressions:
        waivers.append(_waiver_line("allow_open_regressions", options.allow_open_regressions, options.actor,
                                    "Open regression reports (%s)" % named))
    else:
        blockers.append("open issues name %s: %s. Fix and close them, close the ones that are not about this "
                        "version, or start the promotion with the allow_open_regressions input set to the reason"
                        % (version, named))

    finding_issues = _list_open_issues(manifest, repo)
    findings = _judge_open_issues(manifest, {"open_issues": finding_issues})
    finding_numbers = [_finding_number(item) for item in findings]
    if not findings:
        lines.append("- No open issue filed by a scheduled lane.")
    elif options.allow_open_findings and _unnamed(options.allow_open_findings, finding_numbers):
        blockers.append("allow_open_findings does not name every open lane finding (%s). Name each as #N in "
                        "the reason" % ", ".join("#%d" % number for number in finding_numbers))
    elif options.allow_open_findings:
        waivers.append(_waiver_line("allow_open_findings", options.allow_open_findings, options.actor,
                                    "Open lane findings (%s)" % ", ".join(item["workflow"] for item in findings)))
    else:
        blockers.extend("%s: %s. What to do: %s" % (item["workflow"], item["detail"], item["fix"])
                        for item in findings)

    lines.extend("- " + waiver for waiver in waivers)
    if blockers:
        lines.append("- Not met:")
        lines.extend("  - " + blocker for blocker in blockers)
        return finish(EXIT_REFUSED, "**Refused.** Nothing was changed.")

    # The checks took minutes. The release and the tag must still be what was checked.
    if (_release_state(gh_json("repos/%s/releases/%d" % (repo, release_id))) != checked
            or _peel_tag(repo, tag) != commit):
        return finish(EXIT_REFUSED, "**Refused:** release %d changed while it was being checked. Nothing was "
                      "changed by this run; start it again." % release_id)
    if not options.apply:
        return finish(EXIT_PROVEN, "**Would promote** `%s` (release %d). Start the workflow again with "
                      "`dry_run` off to do it." % (tag, release_id))

    # The one write: the flag, by id. Not repeated on a lost answer; the read below decides.
    try:
        gh_api(["-X", "PATCH", "-F", "prerelease=false", "-f", "make_latest=legacy",
                "repos/%s/releases/%d" % (repo, release_id)], attempts=1)
    except GateError as error:
        print("release-gate: the PATCH did not answer cleanly (%s); reading the release to see what happened"
              % error, file=sys.stderr)
    try:
        after = _release_state(gh_json("repos/%s/releases/%d" % (repo, release_id)))
        changed = _others_changed(before, repo, release_id)
        tag_moved = _peel_tag(repo, tag) != commit
    except GateError as error:
        # The write was sent and what it did cannot be read. Nothing more is written blind.
        lines.append("- The change was sent, and the release could not be read back: %s" % error)
        return finish(EXIT_ERROR, "**The promotion was sent and its result is unknown. Look at the releases "
                      "page now:** `%s` (release %d) is either a full release or still a prerelease. Run this "
                      "workflow again as a dry run to see which." % (tag, release_id))
    expected_after = dict(checked, prerelease=False)
    if after != expected_after or changed or tag_moved:
        lines.append("- After the change things are not as expected: %s"
                     % ("; ".join(changed) if changed else "the release's own state or its tag differs"))
        # Back to what users of the stable channel had: the flag only, by id, once.
        undone = "the release is a prerelease again"
        try:
            gh_api(["-X", "PATCH", "-F", "prerelease=true", "repos/%s/releases/%d" % (repo, release_id)], attempts=1)
        except GateError as error:
            undone = "putting the prerelease flag back FAILED (%s)" % error
        return finish(EXIT_ERROR, "**The promotion did not end as intended; %s. Look at the releases page now.**"
                      % undone)
    lines.append("- Every other release and its files are as they were.")
    return finish(EXIT_PROVEN, "**Promoted:** `%s` is a full release (requested by %s). No file was built or "
                  "uploaded." % (tag, options.actor or "an unnamed actor"))


def cmd_escapes(options):
    """Gate R9, read only: what `run` would refuse for, without a commit. For a person or an agent
    who wants to know what is owed before a release is started."""
    manifest = load_manifest(options.manifest)
    ledger = read_ledger(options.tree)
    snapshot = collect_escapes(manifest, options.repo, options.tree, options.tag)
    blockers, _ = _judge_escapes(snapshot, ledger, "", rows=MAX_PAGES * PAGE_SIZE)
    result = {"blockers": blockers, "settled": snapshot["escape_settled"]}
    lines = ["## Release escapes: %s" % ("%d owed" % len(blockers) if blockers else "nothing owed"), "",
             "Released versions read: %s." % (", ".join(snapshot["published_versions"]) or "none"), ""]
    for blocker in blockers:
        lines.append("- %s: %s. What to do: %s" % (blocker["workflow"], blocker["detail"], blocker["fix"]))
    if blockers:
        lines.append("")
    lines.extend(_escape_lines(result, ledger))
    emit("\n".join(lines), options.summary_file)
    return EXIT_REFUSED if blockers else EXIT_PROVEN


def build_parser():
    here = os.path.dirname(os.path.abspath(__file__))
    default_manifest = os.path.join(here, "release-gate.json")
    default_tree = os.path.dirname(os.path.dirname(here))
    tree_help = ("the checked-out tree whose ledger of release escapes (tests/release-escapes) and tests "
                 "are read; the default is the tree this script is in")
    parser = argparse.ArgumentParser(description="Release gate R1: release only a proven commit.")
    commands = parser.add_subparsers(dest="command")
    commands.required = True

    evaluate_parser = commands.add_parser("evaluate", help="decide from a saved snapshot")
    evaluate_parser.add_argument("--snapshot", required=True)
    evaluate_parser.add_argument("--manifest", default=default_manifest)
    evaluate_parser.add_argument("--ref", default=None, help="tag or branch named in the suggested commands")
    evaluate_parser.add_argument("--json", action="store_true")
    evaluate_parser.add_argument("--tree", default=default_tree, help=tree_help)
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
                                 "a scheduled lane filed may stay open for this release, naming each such issue as #N. "
                                 "An issue it does not name still refuses. Empty keeps the check")
    run_parser.add_argument("--allow-owed-escapes", default="", metavar="REASON",
                            help="waive the owed release escapes (gate R9): a sentence that names each owed "
                                 "issue as #N and says why the release goes out without its test. Empty keeps "
                                 "the check")
    run_parser.add_argument("--tree", default=default_tree, help=tree_help)
    run_parser.add_argument("--snapshot-out", default=None, help="write what was read from GitHub to this file")
    run_parser.set_defaults(handler=cmd_run)

    assets_parser = commands.add_parser("assets-match", help="check the draft's assets are the tested files")
    assets_parser.add_argument("--sums", required=True, help="SHA256SUMS.txt from the tested artifact")
    assets_parser.add_argument("--assets", required=True, help="JSON list of the release's assets (name, digest)")
    assets_parser.set_defaults(handler=cmd_assets_match)

    exposure_parser = commands.add_parser("exposure", help="R8: prerelease, or a full release with a written reason")
    exposure_parser.add_argument("--tag", required=True)
    exposure_parser.add_argument("--event", required=True, help="the event that started the run (github.event_name)")
    exposure_parser.add_argument("--allow-full-release", default="", metavar="REASON",
                                 help="a sentence saying why this release cannot go out as a prerelease first. "
                                      "Empty publishes a prerelease. Manual runs only")
    exposure_parser.add_argument("--prerelease-input", default="",
                                 help="the value of the old `prerelease` input; it may not be true with a reason")
    exposure_parser.add_argument("--decision-file", default=None, help="receives `true` (prerelease) or `false`")
    exposure_parser.add_argument("--repo", default=None,
                                 help="owner/name. Given for a publishing run: the tag must not have been "
                                      "published before and must be above every public release")
    exposure_parser.add_argument("--summary-file", default=os.environ.get("GITHUB_STEP_SUMMARY"))
    exposure_parser.add_argument("--actor", default=os.environ.get("GITHUB_ACTOR"))
    exposure_parser.set_defaults(handler=cmd_exposure)

    promote_parser = commands.add_parser("promote", help="R8: make a published prerelease a full release")
    promote_parser.add_argument("--repo", required=True, help="owner/name")
    promote_parser.add_argument("--tag", required=True, help="the release's tag, vMAJOR.MINOR.PATCH")
    promote_parser.add_argument("--manifest", default=default_manifest)
    promote_parser.add_argument("--apply", action="store_true",
                                help="change the release. Without it every check runs and nothing is changed")
    for name, purpose in PROMOTE_WAIVERS:
        promote_parser.add_argument("--" + name.replace("_", "-"), default="", metavar="REASON",
                                    help="waive one check: a sentence saying %s. Empty keeps the check" % purpose)
    promote_parser.add_argument("--summary-file", default=os.environ.get("GITHUB_STEP_SUMMARY"))
    promote_parser.add_argument("--actor", default=os.environ.get("GITHUB_ACTOR"))
    promote_parser.set_defaults(handler=cmd_promote)

    escapes_parser = commands.add_parser("escapes", help="R9: list what is owed for defects of published releases")
    escapes_parser.add_argument("--repo", required=True, help="owner/name")
    escapes_parser.add_argument("--tag", default=None,
                                help="a tag about to be released, vMAJOR.MINOR.PATCH: its own version is not judged")
    escapes_parser.add_argument("--manifest", default=default_manifest)
    escapes_parser.add_argument("--tree", default=default_tree, help=tree_help)
    escapes_parser.add_argument("--summary-file", default=os.environ.get("GITHUB_STEP_SUMMARY"))
    escapes_parser.set_defaults(handler=cmd_escapes)
    return parser


PROMOTE_WAIVERS = (
    ("allow_early_promotion", "why the release cannot wait for the minimum age"),
    ("allow_open_regressions", "why the open issues that name the version do not concern it"),
    ("allow_open_findings", "why the open finding of a scheduled lane does not concern this release"),
)
TAG_PATTERN = re.compile(r"^v[0-9]+\.[0-9]+\.[0-9]+\Z")


def _check_r8_options(parser, options):
    """Usage errors of `exposure` and `promote`: exit 2, before anything is read or written."""
    if options.command == "exposure":
        if options.repo is not None and (options.repo.count("/") != 1 or not TAG_PATTERN.match(options.tag)):
            parser.error("with --repo, --repo must be owner/name and --tag must look like v1.2.3")
        options.allow_full_release = _clean_reason(options.allow_full_release)
        if not options.allow_full_release:
            return
        problem = _reason_problem(options.allow_full_release, "--allow-full-release",
                                  "why this release cannot go out as a prerelease first")
        if problem:
            parser.error(problem)
        if options.event != "workflow_dispatch":
            parser.error("--allow-full-release is for a run a person started (workflow_dispatch), not for %r"
                         % options.event)
        if options.prerelease_input == "true":
            parser.error("--allow-full-release asks for a full release and the prerelease input asks for a "
                         "prerelease: leave one of them out")
        return
    if options.repo.count("/") != 1:
        parser.error("--repo must be owner/name")
    if not TAG_PATTERN.match(options.tag):
        parser.error("--tag must look like v1.2.3")
    for name, purpose in PROMOTE_WAIVERS:
        reason = _clean_reason(getattr(options, name))
        setattr(options, name, reason)
        problem = _reason_problem(reason, "--" + name.replace("_", "-"), purpose) if reason else None
        if problem:
            parser.error(problem)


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
        # Gate R9: the same rule. That the reason names every owed issue is checked when they are known.
        options.allow_owed_escapes = _clean_reason(options.allow_owed_escapes)
        problem = _reason_problem(options.allow_owed_escapes, "--allow-owed-escapes",
                                  "why the release goes out while the test for a shipped defect is owed, naming "
                                  "each owed issue as #N") if options.allow_owed_escapes else None
        if problem:
            parser.error(problem)
    if options.command == "escapes":
        if options.repo.count("/") != 1:
            parser.error("--repo must be owner/name")
        if options.tag is not None and not TAG_PATTERN.match(options.tag):
            parser.error("--tag must look like v1.2.3")
    if options.command in ("exposure", "promote"):
        _check_r8_options(parser, options)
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
