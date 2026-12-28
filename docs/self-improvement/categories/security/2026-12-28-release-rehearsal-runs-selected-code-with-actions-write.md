# A release rehearsal runs the selected commit's code with an Actions write token

- **Category**: security
- **Priority**: P2
- **Date**: 2026-12-28
- **Observed on**: CodeRabbit review 6514049696 of #3371 (merged without an answer to it)
- **Status**: open

## What happened

The `prove-commit` job in `.github/workflows/release.yml` holds `actions: write`. It checks out the ref given as `tag` and runs that ref's own `scripts/publish/release-gate.py` with the job's token. With `publish=false` the checks "started from the tag" and "on the default branch" are skipped, so any ref can be named. Report mode starts nothing, but only because the script cooperates. The `release` environment protects the job after this one, not this one.

Starting the workflow needs write access to the repository. The case to worry about is a maintainer who rehearses a ref with someone else's code in it: that code can then cancel, re-run or dispatch workflows. It gets no signing secret and no write access to contents.

Two smaller findings of the same review are also unanswered:

- The package check looks for the previous release on one page of releases. A valid predecessor outside that page is reported as missing. This refuses a release; it lets nothing through.
- A retry of a failed release does not remove an extra file already on the draft, so the exact-set check refuses again. `SIGNING.md` offers deleting the draft and running again, but not for this case.

## Concrete next action

Split the job: a `publish=false` run proves the commit in a job with `actions: read`, and only a publishing run, after the ancestry checks, gets `actions: write`. Extend `scripts/publish/release-workflow-lint.py` so that no job with a write token runs a script of an unchecked ref. Then answer the two smaller findings, in code or in `SIGNING.md`.
