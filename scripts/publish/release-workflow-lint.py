#!/usr/bin/env python3
"""release-workflow-lint.py -- keep the release gates wired the way they were reviewed.

release.yml cannot run in pull-request CI, so its shape is checked as text instead. This reads
.github/workflows/*.yml and scripts/publish/release-gate.json under --root and fails on anything
that would let a release become public without its gates, or let a lane the gate relies on stop
telling the truth:

  release.yml
    * the release is made public in the `publish` job only, and that job needs every gate job
      and has no status function (`always()`, `failure()`, ...) in its `if`;
    * the gate jobs always run: no `if` (a step may have `if: always()`, nothing else), no
      `continue-on-error`, on the job or on a step;
    * the lines that do the gating are there word for word (PINNED_LINES): the gate call and
      its mode selection, the two R2 script calls, `ctest`, the R3 upgrade matrix call with the
      number of releases it covers, `--draft` on every published build,
      the tag and tested-files checks before the release is made public;
    * the jobs in WHOLE_PINS are the reviewed ones to the letter (the commit proof with the R4
      question about earlier releases, the capture, and the job that pushes the captured set);
    * every later job needs `prove-commit` and checks out the commit id it resolved;
    * every action is pinned by a full commit id, no expression is written into a `run:` script
      (values reach a script through `env:`), and no job has more than read access by default.

  release-promote.yml and everything that can change a release (R8, staged exposure)
    * the `publish` job is pinned whole: it makes a prerelease unless the gate script recorded a
      written reason;
    * the promotion workflow is pinned whole, starts by hand only, has the one job, and writes
      nothing but `contents`;
    * no workflow and no script under scripts/publish deletes a release or one of its files; only
      release.yml and release-promote.yml change a release; files are replaced (`--clobber`) only
      at the reviewed places, and release-github.sh replaces them only for a draft.

  CMakePresets.json
    * `ninja-publish-test-msvc` (unit-test rigs) and `ninja-publish-ui-test-msvc` (UI test
      engine) exist, are Release + LTO, keep their test code on and apart, and do not turn on
      an option the build refuses in Release/LTO.

  the lanes the gate reads (release-gate.json)
    * every workflow file is classified exactly once, every classified file exists;
    * every trigger of a required or checked workflow is a known event;
    * every job of a required workflow is listed as required or optional, and every listed job
      exists;
    * a required workflow can be dispatched, has no job-level `continue-on-error`, and never
      checks out a fixed ref (it must test the commit it was started for);
    * no required or checked workflow cancels a run that was not started by a pull request.

Usage: release-workflow-lint.py [--root <repo root>]
Exit:  0 clean · 1 findings (one per line) · 2 cannot read an input
"""

import argparse
import hashlib
import json
import os
import re
import sys

try:
    import yaml
except ImportError:  # pragma: no cover - reported, not worked around
    sys.stderr.write("release-workflow-lint: PyYAML is required (pip install pyyaml)\n")
    sys.exit(2)

GATE_JOBS = ("prove-commit", "release", "verify-shipped", "verify-release-tests", "verify-upgrade", "capture-fixtures", "verify-differential")
ALWAYS_RUN_JOBS = ("prove-commit", "verify-shipped", "verify-release-tests", "verify-upgrade", "capture-fixtures", "verify-differential")
# After the release is public; it gates nothing in its own run.
STORE_JOB = "store-fixtures"
PROVEN_SHA = "${{ needs.prove-commit.outputs.sha }}"
PR_ONLY_CANCEL = "${{ github.event_name == 'pull_request' }}"
STATUS_FUNCTIONS = re.compile(r"\b(always|failure|cancelled|success)\s*\(", re.IGNORECASE)  # GitHub ignores case here
PINNED_ACTION = re.compile(r"^[^@\s]+@[0-9a-f]{40}$")
UNDRAFT = re.compile(r"--draft=false|\"draft\"\s*:\s*false|-[fF]\s+draft=false")
# R8, staged exposure. The two workflows that may change a release, and what no workflow or publish
# script may do at all: delete a release or one of its files.
PROMOTE_FILE = "release-promote.yml"
RELEASE_WRITERS = ("release.yml", PROMOTE_FILE)
# Read on one line per command (`_code_lines` joins a backslash continuation). Between two words
# of a command there may be blanks, quotes and commas, so the argument list of a Python call
# (`["gh", "release", "delete", ...]`) reads like the shell line. A field (`-f`, `-F`, `--field`,
# `--raw-field`, `--input`) makes `gh api` a POST without any `-X`.
_GAP = r"[\s\"',]+"
_METHOD = r"(?:-X|--method|--request)[\s=\"',]*"
_REPO_FLAG = r"(?:(?:-R|--repo)[\s=\"',]+[^\s\"',]+%s)?" % _GAP
_WRITE_VERB = _METHOD + r"(?:PATCH|POST|PUT|DELETE)\b"
_DELETE_VERB = _METHOD + r"DELETE\b"
_GH_RELEASE = r"\bgh%s%srelease%s%s" % (_GAP, _REPO_FLAG, _GAP, _REPO_FLAG)
_IMPLICIT_POST = (r"\bgh%sapi\b(?![^\n]*%sGET\b)(?=[^\n]*/releases\b)" % (_GAP, _METHOD)
                  + r"[^\n]*[\s\"',](?:-[fF]|--field|--raw-field|--input)\b")
RELEASE_CHANGE = re.compile(
    r"%s(?:create|edit|upload|delete|delete-asset)\b|%s[^\n]*\breleases\b|\breleases\b[^\n]*%s|%s"
    % (_GH_RELEASE, _WRITE_VERB, _WRITE_VERB, _IMPLICIT_POST), re.IGNORECASE)
RELEASE_DELETE = re.compile(
    r"%s(?:delete|delete-asset)\b|%s[^\n]*\breleases\b|\breleases\b[^\n]*%s"
    % (_GH_RELEASE, _DELETE_VERB, _DELETE_VERB), re.IGNORECASE)
# A Python script builds a command as a list, over several lines, and may hand it to a helper that
# adds `gh` itself. Its text is read as words (`_words`): `release ... delete` with or without `gh`,
# and a DELETE near a path under `releases`. This is a tripwire for a reviewer, not a proof: a
# command put together from variables is not seen.
WORDS_DELETE = re.compile(
    r"\brelease\s+(?:(?:-R|--repo)[\s=]+\S+\s+)?(?:delete|delete-asset)\b"
    r"|(?:-X|--method|--request)[\s=]*DELETE\b(?:\s+\S+){0,12}?\s+\S*/releases\b"
    r"|/releases\b\S*(?:\s+\S+){0,12}?\s+(?:-X|--method|--request)[\s=]*DELETE\b", re.IGNORECASE)
WORDS_UPLOAD = re.compile(r"\brelease\s+(?:(?:-R|--repo)[\s=]+\S+\s+)?upload\b", re.IGNORECASE)
# Each `--clobber` in release.yml, by job: replacing the files of a draft that a failed run left, and
# adding the checksum list to the draft this run made. One more would be a new way to replace files.
CLOBBER_USES = {"release": 2}
# scripts/publish/release-github.sh, in this order: the replacement of files is reached only for a draft.
RELEASE_SCRIPT = "release-github.sh"
CLOBBER_GUARD = (
    'is_draft="$(gh release view "$EFFECTIVE_TAG" --json isDraft --jq .isDraft 2>/dev/null || true)"',
    '[ "$is_draft" = "true" ] || die "Release \'$EFFECTIVE_TAG\' is public (or its state could not be read). '
    'The files of a public release are never replaced: publish the fix as a higher version."',
    'gh release upload "$EFFECTIVE_TAG" "${ASSET_PATHS[@]}" --clobber',
)
# job -> lines that must be in one of its `run:` scripts, whole (indentation aside) and in this
# order. An edit that neuters one of them (`|| true`, `if true`, another mode) no longer matches.
# (step of prove-commit, env name, value): where the override and its reason may come from. A tag
# push has no inputs, so these expressions are empty there and the override cannot be on.
PINNED_ENV = (
    ("Resolve release parameters", "INPUT_ALLOW_UNPROVEN", "${{ github.event.inputs.allow_unproven_commit }}"),
    ("Prove every other check on the commit", "PARAM_ALLOW_UNPROVEN", "${{ steps.params.outputs.allow_unproven }}"),
    ("Prove every other check on the commit", "PARAM_UNPROVEN_REASON",
     "${{ github.event.inputs.allow_unproven_commit }}"),
    ("Prove every other check on the commit", "PARAM_OPEN_FINDINGS_REASON",
     "${{ github.event.inputs.allow_open_findings }}"),
    ("Prove every other check on the commit", "PARAM_OWED_ESCAPES_REASON",
     "${{ github.event.inputs.allow_owed_escapes }}"),
)
PINNED_LINES = {
    "prove-commit": [
        '$unprovenReason = "$env:INPUT_ALLOW_UNPROVEN".Trim()',
        "$allowUnproven = ($unprovenReason -ne '') -and ($unprovenReason -ne 'false')",
        '"allow_unproven=$($allowUnproven.ToString().ToLowerInvariant())" >> $env:GITHUB_OUTPUT',
        "set -euo pipefail",
        'if [ "$PARAM_ALLOW_UNPROVEN" = "true" ]; then',
        'gate_args+=(--mode override "--reason=$PARAM_UNPROVEN_REASON")',
        'elif [ "$PARAM_PUBLISH" = "true" ]; then',
        "gate_args+=(--mode enforce --dispatch --wait-minutes 340)",
        "else",
        "gate_args+=(--mode report)",
        "fi",
        'gate_args+=("--allow-open-findings=$PARAM_OPEN_FINDINGS_REASON")',
        'gate_args+=("--allow-owed-escapes=$PARAM_OWED_ESCAPES_REASON")',
        'python3 scripts/publish/release-gate.py "${gate_args[@]}"',
    ],
    "release": [
        'if [ "${PARAM_PUBLISH:-}" = "true" ]; then',
        "release_args+=(--publish)",
        "release_args+=(--draft)",
        'bash scripts/publish/release-github.sh "${release_args[@]}"',
    ],
    "verify-shipped": [
        "set -euo pipefail",
        'if [ "$PARAM_SIGN" = "true" ]; then verify_args+=(--require-valid-signatures); fi',
        'if [ "$PARAM_PUBLISH" = "true" ]; then verify_args+=(--expect-latest); fi',
        'bash scripts/publish/verify-shipped-binaries.sh "${verify_args[@]}"',
    ],
    "verify-release-tests": [
        "cmake --preset ninja-publish-test-msvc",
        "cmake --build --preset ninja-publish-test-msvc",
        "ctest --preset ninja-publish-test-msvc --no-tests=error",
        "cmake --preset ninja-publish-ui-test-msvc",
        "cmake --build --preset ninja-publish-ui-test-msvc",
        "bash scripts/publish/run-release-ui-suite.sh --exe build/ninja-publish-ui-test-msvc/Smatchet.exe",
    ],
    # R3. `--releases 3` is the reviewed size of the matrix and `--min-releases` its floor (a release list
    # that comes back shorter fails); `--disposable-machine` is not a gate, it is
    # the script's guard against a developer's profile, and without it the script refuses to run.
    "verify-upgrade": [
        "set -euo pipefail",
        "(cd out/release/assets && sha256sum --check --strict SHA256SUMS.txt)",
        'matrix_args=(run --candidate-installer "$installer" --repo "$GITHUB_REPOSITORY" --work '
        '"$RUNNER_TEMP/upgrade-matrix" --releases 3 --min-releases 2 --disposable-machine --candidate-tag "$PARAM_TAG")',
        'if [ "$PARAM_PUBLISH" = "true" ]; then matrix_args+=(--expect-latest); fi',
        'python scripts/publish/upgrade-matrix.py "${matrix_args[@]}"',
    ],
    # R5. `--approved` names the reviewed file; without `--expect-latest` a publishing run could compare
    # with an older release than the newest; `--candidate-commit` and `--candidate-ref` are what the
    # candidate must say it was built from.
    "verify-differential": [
        "set -euo pipefail",
        "(cd out/release/assets && sha256sum --check --strict SHA256SUMS.txt)",
        'differential_args=(run --candidate-installer "$installer" --repo "$GITHUB_REPOSITORY" --work '
        '"$RUNNER_TEMP/differential" --approved scripts/publish/differential-approved.json --disposable-machine '
        '--candidate-tag "$PARAM_TAG" --candidate-commit "$PARAM_SHA")',
        'if [ "$PARAM_PUBLISH" = "true" ]; then differential_args+=(--expect-latest --candidate-ref "$PARAM_TAG"); fi',
        'python scripts/publish/differential-run.py "${differential_args[@]}"',
    ],
    "publish": [
        "set -euo pipefail",
        'if [ "$tag_commit" != "$PARAM_SHA" ]; then',
        "exit 1",
        "fi",
        "python3 scripts/publish/release-gate.py assets-match \\",
        '--sums tested-assets/SHA256SUMS.txt --assets "$RUNNER_TEMP/assets.json"',
        'gh api -X PATCH "repos/${GITHUB_REPOSITORY}/releases/${release_id}" -f tag_name="$PARAM_TAG" -F draft=false -F prerelease="$prerelease" --silent',
    ],
}

# R8: job `promote` of the promotion workflow. The checks and the one write go through the gate script,
# and a real change needs the exact word.
PROMOTE_LINES = [
    "set -euo pipefail",
    'if [ "$GITHUB_REF" != "refs/heads/${DEFAULT_BRANCH}" ]; then',
    "exit 1",
    "fi",
    'if [ "$INPUT_DRY_RUN" = "false" ]; then promote_args+=(--apply); fi',
    'python3 scripts/publish/release-gate.py "${promote_args[@]}"',
]

# job -> digest_of() what was reviewed. For the jobs where any added line, key, variable or output can matter: the
# one that decides whether a release may be built, the capture, whose uploads are public, and the one that pushes
# with a write token. The lint prints the new value when one changes.
WHOLE_PINS = {
    "prove-commit": "ecd8a44888b34077a3fbeb7ba4c1b953ec15d96b99ca119970670405ceddc649",
    # R8: the job that makes the release public decides there whether it is a prerelease.
    "publish": "d951e4e166d89728ba982ace271b31f0f6b5e33fc2bd54174074d914025512e3",
    "capture-fixtures": "567258becc3529116e5573f94adf9d34e7ce51f55359301de851d27b7af67f3c",
    STORE_JOB: "279436fd06b1db9adf7e509dd03124c7cee3589b3f419e3d62e309fa621c2156",
    # A step before the comparison could rewrite the script or the approved-changes file it reads.
    "verify-differential": "e503633b5df40c297ec9b1270bccd90a3f5850a3c2b9fe88fa4b5c707b714a6c",
}

# R8: digest_of() the whole promotion workflow, triggers and permissions included. It holds a write
# token for releases and runs outside the `release` environment, so nothing in it changes unreviewed.
PROMOTE_PIN = "0e7d4ca267c21d838b41f0d4600ddf1af25922f69ed93f97e2a26e78855b42f2"

# The step of `verify-upgrade` that runs the matrix, whole: its keys, its environment and every line of its
# script that is not a comment. A matcher that only looks for the pinned lines accepts what is added around
# them: a later `matrix_args+=(--releases 1)` (argparse takes the last value), an `env` that turns
# PARAM_PUBLISH off, a shell given as a command line that ends with `exit 0`. Changing the step means
# changing this, in the same reviewed diff.
MATRIX_STEP_KEYS = ("name", "shell", "env", "run")
MATRIX_STEP_SHELL = "bash"
MATRIX_STEP_ENV = {
    "GH_TOKEN": "${{ github.token }}",
    "PARAM_TAG": "${{ needs.prove-commit.outputs.tag }}",
    "PARAM_PUBLISH": "${{ needs.prove-commit.outputs.publish }}",
}
MATRIX_STEP_RUN = (
    "set -euo pipefail",
    "(cd out/release/assets && sha256sum --check --strict SHA256SUMS.txt)",
    'installer="$(find out/release/assets -maxdepth 1 -type f -name \'*windows-setup.exe\' ! -name \'*arm64*\')"',
    'matrix_args=(run --candidate-installer "$installer" --repo "$GITHUB_REPOSITORY" --work '
    '"$RUNNER_TEMP/upgrade-matrix" --releases 3 --min-releases 2 --disposable-machine --candidate-tag "$PARAM_TAG")',
    'if [[ "$PARAM_TAG" =~ ^v[0-9]+\\.[0-9]+\\.[0-9]+ ]]; then',
    'matrix_args+=(--candidate-version "${PARAM_TAG#v}")',
    "fi",
    'if [ "$PARAM_PUBLISH" = "true" ]; then matrix_args+=(--expect-latest); fi',
    'python scripts/publish/upgrade-matrix.py "${matrix_args[@]}"',
)

# The step of `verify-differential` that runs the differential run, pinned whole in the same way. An added
# `differential_args+=(--draft)` would turn every unapproved difference into a report; `--old-tag` or another
# `--approved` would compare with a release or a file nobody reviewed for this one.
# The differential run is also told the proven commit: the candidate must report it.
DIFFERENTIAL_STEP_ENV = dict(MATRIX_STEP_ENV, PARAM_SHA=PROVEN_SHA)
DIFFERENTIAL_STEP_RUN = (
    "set -euo pipefail",
    "(cd out/release/assets && sha256sum --check --strict SHA256SUMS.txt)",
    'installer="$(find out/release/assets -maxdepth 1 -type f -name \'*windows-setup.exe\' ! -name \'*arm64*\')"',
    'differential_args=(run --candidate-installer "$installer" --repo "$GITHUB_REPOSITORY" --work '
    '"$RUNNER_TEMP/differential" --approved scripts/publish/differential-approved.json --disposable-machine '
    '--candidate-tag "$PARAM_TAG" --candidate-commit "$PARAM_SHA")',
    'if [[ "$PARAM_TAG" =~ ^v[0-9]+\\.[0-9]+\\.[0-9]+ ]]; then',
    'differential_args+=(--candidate-version "${PARAM_TAG#v}")',
    "fi",
    'if [ "$PARAM_PUBLISH" = "true" ]; then differential_args+=(--expect-latest --candidate-ref "$PARAM_TAG"); fi',
    'python scripts/publish/differential-run.py "${differential_args[@]}"',
)
# job -> (the script its pinned step runs, what a message calls the run, the name the message gives the
# pinned tables, the pinned lines, the pinned environment). Keys and shell are the same for both.
PINNED_STEPS = {
    "verify-upgrade": ("upgrade-matrix.py", "the matrix", "MATRIX", MATRIX_STEP_RUN, MATRIX_STEP_ENV),
    "verify-differential": ("differential-run.py", "the differential run", "DIFFERENTIAL", DIFFERENTIAL_STEP_RUN,
                            DIFFERENTIAL_STEP_ENV),
}

# The variables a gate job may set for all of its steps, and the ones no gate step may set: with these bash
# or python does something the script does not say (runs another file first, reads the script without
# running it, finds another `python`).
GATE_JOB_ENV = ("SMATCHET_NO_CCACHE",)
INTERPRETER_VARIABLE = re.compile(r"^(BASH_ENV|ENV|SHELLOPTS|BASHOPTS|BASH_FUNC_.*|PATH|PYTHON[A-Z]+)$")

# preset -> (kinds it must exist as, options that must be ON, options that must not be ON)
TEST_PRESETS = {
    "ninja-publish-test-msvc": (("configurePresets", "buildPresets", "testPresets"),
                                ("SMATCHET_ENABLE_LTO", "SMATCHET_LTO_TESTS", "SMATCHET_BUILD_TESTS", "SMATCHET_BUILD_LUA_TESTS"),
                                # ImGui would be compiled with test-engine hooks the unit-test rigs do not link.
                                ("SMATCHET_BUILD_UI_TESTS",)),
    "ninja-publish-ui-test-msvc": (("configurePresets", "buildPresets"),
                                   ("SMATCHET_ENABLE_LTO", "SMATCHET_BUILD_UI_TESTS"),
                                   ("SMATCHET_BUILD_TESTS",)),
}
# Source/Core/CMakeLists.txt stops the configure when one of these is ON in a Release or LTO build.
REFUSED_IN_RELEASE = ("SMATCHET_ENABLE_TEXTURE_FAULT_INJECTION",)
WRITE_SCOPES_ALLOWED = {
    "prove-commit": {"actions"},
    "release": {"contents", "id-token", "attestations"},
    "publish": {"contents"},
    STORE_JOB: {"contents"},
}


class _UniqueKeyLoader(yaml.SafeLoader):
    """SafeLoader that refuses a mapping with a repeated key. PyYAML keeps the last
    value and GitHub rejects the file, so a silent pass here would be a false one."""

    def construct_mapping(self, node, deep=False):
        seen = set()
        for key_node, _ in node.value:
            if key_node.tag == "tag:yaml.org,2002:merge":
                continue
            key = self.construct_object(key_node, deep=True)
            if key in seen:
                raise yaml.constructor.ConstructorError(
                    "while constructing a mapping", node.start_mark,
                    "found duplicate key %r" % (key,), key_node.start_mark)
            seen.add(key)
        return super().construct_mapping(node, deep=deep)


def load_yaml(path):
    with open(path, "r", encoding="utf-8") as handle:
        return yaml.load(handle, Loader=_UniqueKeyLoader)  # a SafeLoader subclass


def triggers(workflow):
    # PyYAML reads the bare key `on` as the boolean True.
    raw = workflow.get("on", workflow.get(True))
    if isinstance(raw, str):
        return [raw]
    if isinstance(raw, list):
        return list(raw)
    if isinstance(raw, dict):
        return list(raw.keys())
    return []


def needs_of(job):
    needs = job.get("needs", [])
    return [needs] if isinstance(needs, str) else list(needs or [])


def steps_of(job):
    return [step for step in (job.get("steps") or []) if isinstance(step, dict)]


def digest_of(node):
    """The SHA-256 of a job as GitHub reads it: every key and value, comments in a script included. An
    action's commit id is left out, so a version update does not touch the pin; PINNED_ACTION checks its form."""
    def plain(value):
        if isinstance(value, dict):
            return {str(key): str(item).split("@")[0] if key == "uses" else plain(item) for key, item in value.items()}
        return [plain(item) for item in value] if isinstance(value, list) else value
    text = json.dumps(plain(node), sort_keys=True, ensure_ascii=True)
    return hashlib.sha256(text.encode("ascii")).hexdigest()


def lint_whole_pins(jobs, problems):
    for name, wanted in WHOLE_PINS.items():
        found = digest_of(jobs[name])
        if found != wanted:
            problems.append("release.yml: job `%s` is not the reviewed one. It is pinned whole; if the change is "
                            "meant, set its entry in WHOLE_PINS of release-workflow-lint.py to %s in the same pull "
                            "request" % (name, found))


def _code_lines(text):
    """The lines of a script that are not comments, so a sentence about deleting is not a deletion, with
    each command on one line: a backslash at the end of a line continues it."""
    code = "\n".join(line for line in text.splitlines() if not line.lstrip().startswith("#"))
    return re.sub(r"\\\n[ \t]*", " ", code)


def _words(text):
    """A script's code as words on one line: no quotes, commas, brackets or line breaks."""
    return " ".join(re.sub(r"[\"',\[\]()]", " ", _code_lines(text)).split())


def lint_promote(workflow, problems):
    """R8: the promotion workflow is the reviewed one, started by hand only, with one job."""
    found = digest_of(workflow)
    if found != PROMOTE_PIN:
        problems.append("%s: the workflow is not the reviewed one. It is pinned whole; if the change is meant, "
                        "set PROMOTE_PIN in release-workflow-lint.py to %s in the same pull request"
                        % (PROMOTE_FILE, found))
    if triggers(workflow) != ["workflow_dispatch"]:
        problems.append("%s: it must start by hand only (`workflow_dispatch`); another trigger would promote "
                        "a release nobody decided to promote" % PROMOTE_FILE)
    if workflow.get("permissions") != {"contents": "read"}:
        problems.append("%s: the workflow-level permissions must be exactly `contents: read`" % PROMOTE_FILE)
    jobs = workflow.get("jobs") or {}
    if list(jobs) != ["promote"]:
        problems.append("%s: it must have the one job `promote`" % PROMOTE_FILE)
        return
    job = jobs["promote"]
    job_permissions = job.get("permissions")
    if not isinstance(job_permissions, dict):
        problems.append("%s: job `promote` must list its permissions one by one (found `%s`)"
                        % (PROMOTE_FILE, job_permissions))
        job_permissions = {}
    writes = sorted(scope for scope, level in job_permissions.items() if level == "write")
    if writes != ["contents"]:
        problems.append("%s: job `promote` may write `contents` and nothing else (found %s)"
                        % (PROMOTE_FILE, ", ".join(writes) or "no write scope"))
    scripts = [step.get("run") for step in steps_of(job) if isinstance(step.get("run"), str)]
    for step in steps_of(job):
        uses = step.get("uses")
        if isinstance(uses, str) and not PINNED_ACTION.match(uses):
            problems.append("%s: action `%s` is not pinned by a full commit id" % (PROMOTE_FILE, uses))
    for script in scripts:
        if "${{" in script:
            problems.append("%s: an expression is written into the script; pass it through `env:`" % PROMOTE_FILE)
    lines = [line.strip() for script in scripts for line in script.splitlines()]
    position = 0
    for wanted in PROMOTE_LINES:
        try:
            position = lines.index(wanted, position) + 1
        except ValueError:
            problems.append("%s: job `promote` no longer has the line `%s` (or it moved before an earlier pinned "
                            "line). It is part of a release gate: see PROMOTE_LINES in release-workflow-lint.py"
                            % (PROMOTE_FILE, wanted))
            break


def lint_release_writes(workflows, publish_dir, problems):
    """R8: no workflow or publish script deletes a release or one of its files, only the two release
    workflows change a release at all, and files are replaced only where a draft is known."""
    for file_name, workflow in sorted(workflows.items()):
        jobs = workflow.get("jobs") if isinstance(workflow, dict) else None
        for job_id, job in (jobs if isinstance(jobs, dict) else {}).items():
            if not isinstance(job, dict):
                continue
            clobbers = 0
            for step in steps_of(job):
                script = _code_lines(str(step.get("run") or ""))
                label = "%s: job `%s`, step `%s`" % (file_name, job_id, step.get("name", "?"))
                if RELEASE_DELETE.search(script):
                    problems.append(label + ": deletes a release or one of its files. A published release and "
                                    "its installer stay available; a bad one is withdrawn by hand (SIGNING.md)")
                elif RELEASE_CHANGE.search(script) and file_name not in RELEASE_WRITERS:
                    problems.append(label + ": changes a release. Only %s may" % " and ".join(RELEASE_WRITERS))
                clobbers += script.count("--clobber")
            allowed = CLOBBER_USES.get(job_id, 0) if file_name == "release.yml" else 0
            if clobbers > allowed:
                problems.append("%s: job `%s` uses `--clobber` %d time(s), %d reviewed. It replaces release "
                                "files; see CLOBBER_USES in release-workflow-lint.py"
                                % (file_name, job_id, clobbers, allowed))
    if not os.path.isdir(publish_dir):
        problems.append("scripts/publish: cannot be listed")
        return
    names = []  # every script below scripts/publish, by its path from there
    for folder, folders, files in os.walk(publish_dir):
        folders[:] = sorted(folder_name for folder_name in folders if folder_name != "__pycache__")
        names.extend(os.path.relpath(os.path.join(folder, file_name), publish_dir).replace(os.sep, "/")
                     for file_name in sorted(files))
    for name in names:
        path = os.path.join(publish_dir, name)
        if not name.endswith((".sh", ".py")) or name == os.path.basename(__file__) or not os.path.isfile(path):
            continue
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            raw = handle.read()
        text = _code_lines(raw)
        words = _words(raw)
        if RELEASE_DELETE.search(text) or WORDS_DELETE.search(words):
            problems.append("scripts/publish/%s: deletes a release or one of its files. A published release and "
                            "its installer stay available (SIGNING.md, 'Staged exposure')" % name)
        if name != RELEASE_SCRIPT:
            if "--clobber" in text and WORDS_UPLOAD.search(words):
                problems.append("scripts/publish/%s: replaces release files (`--clobber`); only %s may, and "
                                "only for a draft" % (name, RELEASE_SCRIPT))
            continue
        lines = [line.strip() for line in text.splitlines()]
        if sum("--clobber" in line and "gh release upload" in line for line in lines) != 1:
            problems.append("scripts/publish/%s: it must replace release files in exactly one place" % name)
        position = 0
        for wanted in CLOBBER_GUARD:
            try:
                position = lines.index(wanted, position) + 1
            except ValueError:
                problems.append("scripts/publish/%s: no longer has the line `%s` in its place. The files of a "
                                "public release are never replaced: see CLOBBER_GUARD in release-workflow-lint.py"
                                % (name, wanted))
                break
    if RELEASE_SCRIPT not in names:
        problems.append("scripts/publish/%s is missing" % RELEASE_SCRIPT)


def lint_release(workflow, problems):
    jobs = workflow.get("jobs") or {}
    for name in GATE_JOBS + ("publish", STORE_JOB):
        if name not in jobs:
            problems.append("release.yml: job `%s` is missing" % name)
    if any(name not in jobs for name in GATE_JOBS + ("publish", STORE_JOB)):
        return

    tag_patterns = ((workflow.get("on", workflow.get(True)) or {}).get("push") or {}).get("tags") or []
    if not tag_patterns:
        problems.append("release.yml: no `on.push.tags` trigger, so a tag push would not be gated at all")

    default_permissions = workflow.get("permissions")
    if default_permissions != {"contents": "read"}:
        problems.append("release.yml: the workflow-level permissions must be exactly `contents: read`")

    for job_name, job in jobs.items():
        for step in steps_of(job):
            run = step.get("run")
            label = "release.yml: job `%s`, step `%s`" % (job_name, step.get("name", step.get("uses", "?")))
            if isinstance(run, str):
                if "${{" in run:
                    problems.append(label + ": an expression is written into the script; pass it through `env:`")
                if UNDRAFT.search(run) and job_name != "publish":
                    problems.append(label + ": makes the release public outside the `publish` job")
            uses = step.get("uses")
            if isinstance(uses, str) and not uses.startswith("./") and not PINNED_ACTION.match(uses):
                problems.append(label + ": action `%s` is not pinned by a full commit id" % uses)
        allowed = WRITE_SCOPES_ALLOWED.get(job_name, set())
        job_permissions = job.get("permissions")
        if not isinstance(job_permissions, dict):
            problems.append("release.yml: job `%s` must list its permissions one by one (found `%s`)"
                            % (job_name, job_permissions))
            job_permissions = {}
        for scope, level in job_permissions.items():
            if level == "write" and scope not in allowed:
                problems.append("release.yml: job `%s` asks for `%s: write`, which it has no use for"
                                % (job_name, scope))

    publish = jobs["publish"]
    if not any(UNDRAFT.search(step.get("run") or "") for step in steps_of(publish)):
        problems.append("release.yml: job `publish` no longer makes the release public")
    missing = [name for name in GATE_JOBS if name not in needs_of(publish)]
    if missing:
        problems.append("release.yml: job `publish` does not need %s, so it would run without waiting for it"
                        % ", ".join("`%s`" % name for name in missing))
    if STATUS_FUNCTIONS.search(str(publish.get("if", ""))):
        problems.append("release.yml: job `publish` uses a status function in `if`; it would run after a failed gate")
    if not any("assets-match" in (step.get("run") or "") for step in steps_of(publish)):
        problems.append("release.yml: job `publish` no longer checks that the draft holds the tested files")

    lint_whole_pins(jobs, problems)

    for name in ALWAYS_RUN_JOBS:
        job = jobs[name]
        if "if" in job:
            problems.append("release.yml: gate job `%s` has an `if`; a skipped gate is not a passed gate" % name)
        for step in steps_of(job):
            if "if" in step and str(step["if"]).strip() not in ("always()", "${{ always() }}"):
                problems.append("release.yml: job `%s`, step `%s` has an `if`; a skipped gate step is not a "
                                "passed one (only `if: always()` is allowed here)" % (name, step.get("name", "?")))
    if (jobs["prove-commit"].get("permissions") or {}).get("issues") != "read":
        problems.append("release.yml: job `prove-commit` needs `issues: read`; the gate lists the open issues "
                        "the scheduled lanes filed (R7)")
    for step_name, variable, wanted in PINNED_ENV:
        step = next((step for step in steps_of(jobs["prove-commit"]) if step.get("name") == step_name), None)
        if step is None or (step.get("env") or {}).get(variable) != wanted:
            problems.append("release.yml: job `prove-commit`, step `%s` must set `%s: %s` (the override and its "
                            "reason come from the manual-run input and from nowhere else)" % (step_name, variable, wanted))
    for name, wanted in PINNED_LINES.items():
        have = [line.strip() for step in steps_of(jobs[name]) for line in str(step.get("run") or "").splitlines()]
        position = 0
        for line in wanted:
            try:
                position = have.index(line, position) + 1
            except ValueError:
                problems.append("release.yml: job `%s` no longer has the line `%s` (whole, and in its place). "
                                "It is part of a release gate: see PINNED_LINES in release-workflow-lint.py"
                                % (name, line))
                break
    for name, (script, what, table, pinned_run, pinned_env) in PINNED_STEPS.items():
        scripts_run = [str(step.get("run") or "") for step in steps_of(jobs[name])]
        # The stand-in flag belongs to the workflow that tests the script with a published installer. Here the
        # candidate is the build being released, and a published release's known defect is never its own.
        if any("--candidate-is-published" in run for run in scripts_run):
            problems.append("release.yml: job `%s` passes `--candidate-is-published`; the candidate of a "
                            "release run is not a published release" % name)
        # A draft reports and exits 0. It belongs to the installer lane of build-and-test.yml.
        if name == "verify-differential" and any("--draft" in run for run in scripts_run):
            problems.append("release.yml: job `%s` passes `--draft`; a release run decides, it does not report" % name)
        pinned_steps = [step for step in steps_of(jobs[name]) if script in str(step.get("run") or "")]
        if len(pinned_steps) != 1:
            problems.append("release.yml: job `%s` must run %s in exactly one step, not %d"
                            % (name, script, len(pinned_steps)))
        for step in pinned_steps:
            where = "release.yml: job `%s`, step `%s`" % (name, step.get("name", "?"))
            extra = sorted(set(step) - set(MATRIX_STEP_KEYS))
            if extra:
                problems.append("%s has %s; the step is pinned whole (%s_STEP_KEYS in release-workflow-lint.py)"
                                % (where, ", ".join("`%s`" % key for key in extra), table))
            if step.get("shell") != MATRIX_STEP_SHELL:
                problems.append("%s must run with `shell: %s`" % (where, MATRIX_STEP_SHELL))
            if step.get("env") != pinned_env:
                problems.append("%s: its `env` is not the pinned one (%s_STEP_ENV)" % (where, table))
            run = str(step.get("run") or "")
            # bash ends a line at a newline only; a carriage return or a Unicode separator inside a comment
            # would hide the rest of that line from bash and show it to a splitter that knows more line ends.
            if any(char not in "\n\t" and (ord(char) < 32 or char in "\x7f\x85\u2028\u2029") for char in run):
                problems.append("%s: its script holds a control or separator character" % where)
            lines = [line.strip(" ") for line in run.split("\n")]
            lines = [line for line in lines if line and not line.startswith("#")]
            for line in lines:
                if line not in pinned_run:
                    problems.append("%s has a line that is not pinned: `%s` (%s_STEP_RUN)" % (where, line, table))
            if [line for line in lines if line in pinned_run] != list(pinned_run):
                problems.append("%s: its pinned lines are not each there once and in order (%s_STEP_RUN)" % (where, table))
    # A step's exit status is the gate. `bash` and `pwsh` end with the script's status; a shell given as a
    # command line (`bash -c "bash {0}; exit 0"`) need not, and a default shell would reach steps that name none.
    # The same goes for what a step inherits. A variable can change what bash or python does with a pinned
    # script (BASH_ENV, SHELLOPTS=noexec, an exported function named python, PYTHONPATH), and so can a
    # default shell, directory or container: the workflow and the upgrade job set none of these.
    for key in ("defaults", "env"):
        if key in workflow:
            problems.append("release.yml: the workflow sets `%s`; a gate step is given what it needs in the step" % key)
    for name, (_, what, _, _, _) in PINNED_STEPS.items():
        for key in ("defaults", "env", "container"):
            if key in jobs[name]:
                problems.append("release.yml: job `%s` sets `%s`; the step that runs %s is pinned "
                                "whole and inherits nothing" % (name, key, what))
    for name in GATE_JOBS + ("publish",):
        if "defaults" in jobs[name]:
            problems.append("release.yml: job `%s` sets `defaults`" % name)
        job_env = jobs[name].get("env", {})
        if not isinstance(job_env, dict) or set(job_env) - set(GATE_JOB_ENV):
            problems.append("release.yml: job `%s` sets an `env` beyond %s; every step of a gate job inherits it "
                            "(GATE_JOB_ENV in release-workflow-lint.py)"
                            % (name, ", ".join("`%s`" % key for key in GATE_JOB_ENV)))
        for step in steps_of(jobs[name]):
            step_env = step.get("env", {})
            if not isinstance(step_env, dict) or any(INTERPRETER_VARIABLE.match(str(key)) for key in step_env):
                problems.append("release.yml: job `%s`, step `%s` has an `env` that is not a plain list of names, or "
                                "sets a variable bash or python acts on by itself" % (name, step.get("name", "?")))
        for step in steps_of(jobs[name]):
            if "shell" in step and step["shell"] not in ("bash", "pwsh"):
                problems.append("release.yml: job `%s`, step `%s` has `shell: %s`; only `bash` and `pwsh` are known "
                                "to end with the script's exit status" % (name, step.get("name", "?"), step["shell"]))
    for name in GATE_JOBS:
        job = jobs[name]
        if job.get("continue-on-error"):
            problems.append("release.yml: gate job `%s` has `continue-on-error`" % name)
        for step in steps_of(job):
            if step.get("continue-on-error"):
                problems.append("release.yml: job `%s`, step `%s` has `continue-on-error`"
                                % (name, step.get("name", "?")))
        if name != "prove-commit" and "prove-commit" not in needs_of(job):
            problems.append("release.yml: job `%s` does not need `prove-commit`" % name)
    if needs_of(jobs["prove-commit"]):
        problems.append("release.yml: job `prove-commit` must not wait for another job")
    for name in ("verify-shipped", "verify-upgrade", "capture-fixtures", "verify-differential"):
        if "release" not in needs_of(jobs[name]):
            problems.append("release.yml: job `%s` does not need `release` (it tests what that job built)" % name)

    for name in ("release", "verify-shipped", "verify-release-tests", "verify-upgrade", "capture-fixtures", "verify-differential", "publish"):
        checkouts = [step for step in steps_of(jobs[name]) if str(step.get("uses", "")).startswith("actions/checkout@")]
        if not checkouts:
            problems.append("release.yml: job `%s` has no checkout step" % name)
        for step in checkouts:
            if (step.get("with") or {}).get("ref") != PROVEN_SHA:
                problems.append("release.yml: job `%s` does not check out the commit `prove-commit` resolved "
                                "(`ref: %s`)" % (name, PROVEN_SHA))


def lint_presets(presets, problems):
    for name, (kinds, must_be_on, must_be_off) in sorted(TEST_PRESETS.items()):
        found = {kind: next((p for p in presets.get(kind) or [] if p.get("name") == name), None) for kind in kinds}
        for kind in kinds:
            if found[kind] is None:
                problems.append("CMakePresets.json: no `%s` entry under %s (release.yml uses it)" % (name, kind))
        configure = found["configurePresets"]
        if configure is None:
            continue
        cache = configure.get("cacheVariables") or {}
        if cache.get("CMAKE_BUILD_TYPE") != "Release":
            problems.append("CMakePresets.json: `%s` must be a Release build, like the build that ships" % name)
        for option in must_be_on:
            if cache.get(option) != "ON":
                problems.append("CMakePresets.json: `%s` must set %s=ON" % (name, option))
        for option in must_be_off:
            if cache.get(option) == "ON":
                problems.append("CMakePresets.json: `%s` must not set %s=ON (the two test builds are separate "
                                "on purpose: see the preset's description)" % (name, option))
        for option in REFUSED_IN_RELEASE:
            if cache.get(option) == "ON":
                problems.append("CMakePresets.json: `%s` sets %s=ON, which the build refuses in Release/LTO; "
                                "the preset could never configure" % (name, option))


MATRIX_WORK = re.compile(r"--work[=\s]+(\S+)")
# R7. What every soak lane is held to; see lint_soak_lane.
SOAK_IF = "inputs.soak == 'release'"
SOAK_OPTIONS = ["nightly", "release"]
# A literal issue title in a workflow script: `title="..."` with no shell expansion in it.
ISSUE_TITLE = re.compile(r"""(?:\btitle=|--title[=\s]+)(?:"([^"]*)"|'([^']*)')""")


def _names_installer_directory(work):
    """True when a path has a component that is an installer directory: `installer` itself, or a
    name ending in `-installer` (`x64-installer`). Whole components, compared without case:
    Windows paths are case-insensitive, so `out/Installer` is the same directory as
    `out/installer`, while `installer-logs` or `reinstaller` is a different one."""
    for part in re.split(r"[\\/]+", work.strip("\"'")):
        folded = part.casefold()
        if folded == "installer" or folded.endswith("-installer"):
            return True
    return False


def lint_soak_lane(file_name, workflow, entry, problems):
    """R7: a soak lane is recognisable, takes its size from the manifest, and proves the size it ran.

    release-gate.py accepts a run as the release soak when its title ends with the marker and its
    proof job passed. Each rule below is one way an edit could make that acceptance worthless."""
    soak = entry["soak"]
    marker = soak.get("marker", "")
    proof_name = soak.get("proof_job")

    dispatch = (workflow.get("on") or workflow.get(True) or {}).get("workflow_dispatch") or {}
    soak_input = (dispatch.get("inputs") or {}).get("soak") or {}
    if soak_input.get("type") != "choice" or soak_input.get("options") != SOAK_OPTIONS \
            or soak_input.get("default") != "nightly":
        problems.append("%s: a soak lane needs the dispatch input `soak` (type choice, options %s, default "
                        "nightly); the gate dispatches it with soak=release" % (file_name, SOAK_OPTIONS))

    # The marker may reach the title in one way only: as the literal chosen when the input says
    # release. A title built from anything else could carry the marker on a nightly-size run.
    run_name = str(workflow.get("run-name", ""))
    wanted_start = "${{ %s && '" % SOAK_IF
    literal = run_name[len(wanted_start):].split("'", 1)[0] if run_name.startswith(wanted_start) else ""
    if not marker or not literal.endswith(marker) or run_name.count(marker) != 1:
        problems.append("%s: `run-name` must be `${{ %s && '<title> %s' || ... }}` and name the marker nowhere "
                        "else; the gate recognises a release soak by its title" % (file_name, SOAK_IF, marker))

    jobs = workflow.get("jobs") or {}
    proof = [(job_id, job) for job_id, job in jobs.items() if job.get("name", job_id) == proof_name]
    others = [job_id for job_id, job in jobs.items() if job.get("name", job_id) != proof_name]
    request = "soak-profile.py request --workflow %s" % file_name
    asked = [step for job_id in others for step in steps_of(jobs[job_id]) if request in str(step.get("run", ""))]
    if not asked or any(str(step.get("if", "")).strip() != SOAK_IF or "id" not in step for step in asked):
        problems.append("%s: a soak lane needs a step with an id and `if: %s` that runs `%s` (the size of a "
                        "release soak is read from release-gate.json, not written in the workflow)"
                        % (file_name, SOAK_IF, request))
    if len(proof) != 1:
        return  # lint_lanes reports a listed job the workflow does not have
    proof_id, proof_job = proof[0]
    if str(proof_job.get("if", "")).strip() != SOAK_IF:
        problems.append("%s: job `%s` must have exactly `if: %s`: skipped on other runs, and skipped (never "
                        "passed) when a job it needs did not succeed" % (file_name, proof_name, SOAK_IF))
    missing = sorted(set(others) - set(needs_of(proof_job)))
    if missing:
        problems.append("%s: job `%s` must need every other job (%s); it would pass while one of them failed "
                        "or was still running" % (file_name, proof_name, ", ".join(missing)))
    verify = "soak-profile.py verify --workflow %s" % file_name
    script = "\n".join(str(step.get("run", "")) for step in steps_of(proof_job))
    if verify not in script:
        problems.append("%s: job `%s` does not run `%s`" % (file_name, proof_name, verify))
    for name in sorted(soak.get("minimum") or {}):
        value = "${{ needs.%s.outputs.%s }}" % ("%s", name)
        sources = [(step.get("env") or {}).get(name.upper()) for step in steps_of(proof_job)]
        if '--measured "%s=${%s}"' % (name, name.upper()) not in script \
                or not any(source in [value % job_id for job_id in others] for source in sources):
            problems.append("%s: job `%s` must pass `--measured \"%s=${%s}\"` with %s set from a lane job's "
                            "output `%s`; a size that is not measured is not proven"
                            % (file_name, proof_name, name, name.upper(), name.upper(), name))
    for step in steps_of(proof_job):
        if step.get("continue-on-error") or "if" in step:
            problems.append("%s: job `%s`, step `%s` has an `if` or `continue-on-error`; the proof would pass "
                            "without checking" % (file_name, proof_name, step.get("name", "?")))
    if re.search(r"\|\||;\s*exit 0|\bexit 0\b|\bset \+e\b", script):
        problems.append("%s: job `%s` masks the exit code of its script (any `||`, `exit 0`, `set +e`)"
                        % (file_name, proof_name))


def lint_issue_titles(file_name, workflow, prefixes, problems):
    """R7: an issue a required lane files must be one the gate looks for, or it would not block."""
    for job_id, job in (workflow.get("jobs") or {}).items():
        for step in steps_of(job):
            for double, single in ISSUE_TITLE.findall(str(step.get("run", ""))):
                title = double or single
                if title in ("$title", "${title}"):
                    continue  # the variable the literals above are assigned to
                # A title with an expansion in it cannot be checked beyond its literal start.
                if not title.split("$", 1)[0].startswith(tuple(prefixes)):
                    problems.append("%s: job `%s` files an issue titled \"%s\", which starts with none of "
                                    "`finding_issues.title_prefixes` in release-gate.json; the release gate "
                                    "would not see it" % (file_name, job.get("name", job_id), title))


def lint_lanes(workflows, manifest, problems):
    classes = manifest.get("workflows") or {}
    counted = set(manifest.get("counted_events") or [])
    known_events = counted | set(manifest.get("ignored_events") or [])
    seen = {}
    for class_name in ("required", "checked", "ignored"):
        for file_name in classes.get(class_name) or {}:
            if file_name in seen:
                problems.append("release-gate.json: %s is listed under both `%s` and `%s`"
                                % (file_name, seen[file_name], class_name))
            seen[file_name] = class_name
    for file_name in sorted(set(workflows) - set(seen)):
        problems.append("release-gate.json: workflow %s is not classified (required, checked or ignored). "
                        "Add it with the others so the release gate knows what its verdict means" % file_name)
    for file_name in sorted(set(seen) - set(workflows)):
        problems.append("release-gate.json: %s is listed but .github/workflows/%s does not exist"
                        % (file_name, file_name))
    findings = manifest.get("finding_issues")
    findings = findings if isinstance(findings, dict) else {}
    finding_prefixes = [prefix for prefix in findings.get("title_prefixes") or []
                        if isinstance(prefix, str) and prefix.strip()]
    if not finding_prefixes or not findings.get("author"):
        problems.append("release-gate.json: `finding_issues` must name the `author` the lanes file issues as and "
                        "their `title_prefixes`; without them an open finding does not refuse a release (R7)")
    escapes = manifest.get("release_escapes")
    if not isinstance(escapes, dict) or not isinstance(escapes.get("closed_since"), str):
        problems.append("release-gate.json: `release_escapes` must give `closed_since`, the date from which a "
                        "closed issue that names a published version needs a record (R9)")

    for file_name, class_name in sorted(seen.items()):
        workflow = workflows.get(file_name)
        if workflow is None or class_name == "ignored":
            continue
        events = triggers(workflow)
        for event in events:
            if event not in known_events:
                problems.append("%s: trigger `%s` is neither a counted nor an ignored event in release-gate.json"
                                % (file_name, event))
        concurrency = workflow.get("concurrency")
        if isinstance(concurrency, dict) and any(event in counted and event != "pull_request" for event in events):
            cancel = concurrency.get("cancel-in-progress", False)
            if cancel not in (False, PR_ONLY_CANCEL):
                problems.append("%s: `cancel-in-progress: %s` can cancel a run on develop or a dispatched run; "
                                "only `%s` (or false) is allowed" % (file_name, cancel, PR_ONLY_CANCEL))
        for job_id, job in (workflow.get("jobs") or {}).items():
            for step in steps_of(job):
                script = str(step.get("run", ""))
                if "upgrade-matrix.py" not in script:
                    continue
                for work in MATRIX_WORK.findall(script):
                    if _names_installer_directory(work):
                        problems.append("%s: job `%s` gives upgrade-matrix.py the work directory `%s`; it downloads "
                                        "published installers there, and a step that looks for the built "
                                        "installer under an installer directory could pick one of them"
                                        % (file_name, job.get("name", job_id), work))
        if class_name != "required":
            continue
        entry = classes["required"][file_name] or {}
        if isinstance(entry.get("soak"), dict):
            lint_soak_lane(file_name, workflow, entry, problems)
        lint_issue_titles(file_name, workflow, finding_prefixes, problems)
        if "workflow_dispatch" not in events:
            problems.append("%s: a required workflow needs a `workflow_dispatch` trigger (the gate dispatches it)"
                            % file_name)
        listed = set(entry.get("required_jobs") or []) | set(entry.get("optional_jobs") or [])
        actual = set()
        for job_id, job in (workflow.get("jobs") or {}).items():
            job_name = job.get("name", job_id)
            actual.add(job_name)
            if job_name not in listed:
                problems.append("%s: job `%s` is neither a required nor an optional job in release-gate.json"
                                % (file_name, job_name))
            if job.get("continue-on-error"):
                problems.append("%s: job `%s` has `continue-on-error`; its failure would read as a pass"
                                % (file_name, job_name))
            for step in steps_of(job):
                if not str(step.get("uses", "")).startswith("actions/checkout@"):
                    continue
                ref = (step.get("with") or {}).get("ref")
                if ref is not None and "github." not in str(ref):
                    problems.append("%s: job `%s` checks out the fixed ref `%s`; a dispatch against a tag "
                                    "would test that ref instead of the tag" % (file_name, job_name, ref))
        for job_name in sorted(listed - actual):
            problems.append("release-gate.json: %s lists the job `%s`, which the workflow does not have"
                            % (file_name, job_name))


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--root", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
    options = parser.parse_args(argv)
    workflow_dir = os.path.join(options.root, ".github", "workflows")
    manifest_path = os.path.join(options.root, "scripts", "publish", "release-gate.json")
    try:
        workflows = {}
        for file_name in sorted(os.listdir(workflow_dir)):
            if file_name.endswith((".yml", ".yaml")):
                workflows[file_name] = load_yaml(os.path.join(workflow_dir, file_name))
        with open(manifest_path, "r", encoding="utf-8") as handle:
            manifest = json.load(handle)
        with open(os.path.join(options.root, "CMakePresets.json"), "r", encoding="utf-8") as handle:
            presets = json.load(handle)
    except (OSError, ValueError, yaml.YAMLError) as error:
        sys.stderr.write("release-workflow-lint: cannot read the inputs: %s\n" % error)
        return 2

    problems = []
    if "release.yml" not in workflows:
        problems.append("release.yml: the file is missing")
    else:
        lint_release(workflows["release.yml"], problems)
    if PROMOTE_FILE not in workflows:
        problems.append("%s: the file is missing, so a prerelease could not be promoted by the checked "
                        "procedure" % PROMOTE_FILE)
    else:
        lint_promote(workflows[PROMOTE_FILE], problems)
    lint_release_writes(workflows, os.path.join(options.root, "scripts", "publish"), problems)
    lint_presets(presets, problems)
    lint_lanes(workflows, manifest, problems)

    if problems:
        for problem in problems:
            print(problem)
        print("release-workflow-lint: %d finding(s). The release gates are described in "
              "scripts/publish/SIGNING.md, 'What a release run checks'." % len(problems))
        return 1
    print("release-workflow-lint: OK (%d workflows)" % len(workflows))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
