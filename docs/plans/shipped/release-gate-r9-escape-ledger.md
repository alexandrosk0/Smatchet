# Plan — Release gate R9: every release escape becomes a permanent test
<!-- plan-date: 2026-12-30 -->

> **Slug**: `release-gate-r9-escape-ledger`
>
> **Status**: `shipped`

- **Branch:** `claude/release-gate-r9-escape-ledger`
- **Source:** `docs/audits/TESTING_INFRA_AUDIT.md` § 6.3 row R9. Gates R1 to R8 are on `develop` (R8: #3521).

## Context

R9: "A regression found after release gets a postmortem naming the gate that should have caught it and a test added to the contract. The repository already does this for merge-gate escapes; extend it to releases."

After this lands: a defect that shipped in a published release has a record in this repository that names the test which now fails on it; a pull request cannot remove or disable that test; and a release is refused while such a record is owed.

Facts read from the tree (commit 23b76d5) and from the GitHub API on 2026-12-30:

- Merge-gate escapes have a ledger (`docs/self-improvement/postmortems.md`), a skill and a SessionStart nudge. The last two live in the `agent-layer` submodule, which this work does not change. The ledger is prose: nothing checks that a "preventing gate" it names still exists.
- R8 defines a regression report: an open Issue, not a pull request, that names version X.Y.Z or vX.Y.Z in title or body and carries none of `enhancement`, `question`, `documentation`, `invalid` (`release-gate.json § staged_exposure.regression_issues`; `_regression_issues`, `_version_pattern` in `release-gate.py`). Comments are not read.
- Published releases: v0.6.9 (2026-08-05) and v0.7.0 (2026-08-18).
- The R5 fixture `tests/fixtures/differential/approved-v0.6.9-to-v0.7.0.json` names two defects of v0.7.0. Its `ref` `#3350` is the pull request that fixed the first; the Issue is **#3288** (packages without Lua scripts). The second is Issue #3482 (the Jira field list loses History and Comments).
- **Both Issues were closed within two days of being filed.** A rule that reads only open Issues never sees the usual course of an escape: report, fix with `Fixes #N`, automatic close. Two open Issues name 0.7.0 today (#3168, #3525).
- An Issue can name a released version without being a defect of it: #3454 names v0.7.0 and v0.6.9 as the older builds of a rollback scenario; its defect was in an unreleased build.
- Where tests run, and what can switch one off:
  - bats: `tests/bats/<x>.bats` runs only through a wrapper `scripts/dev/test-*.sh` that names it; `scripts/dev/run-selftests-parallel.sh` runs every wrapper in `agentic-selftests.yml` job "Agentic self-tests (bats)" on every pull request, except the wrappers `CI_SKIP_RE` in `scripts/dev/test-all.sh` names. A case can `skip`.
  - doctest: a `*.test.cpp` is compiled only when `tests/CMakeLists.txt` or `tests/Lua/CMakeLists.txt` lists it. `doctest::skip` and `SMATCHET_QUARANTINED_TEST_CASE` switch a case off.
  - UI tests: `IM_REGISTER_TEST(e, "Group", "Name")` in a file listed in `tests/ui/CMakeLists.txt`; `tests/ui/not-run-in-ci.txt` lists the ones no lane runs; the job "Every UI test runs in a lane" checks the rest from run records.
  - Contract snapshots: `tests/contracts/*.snap`, each read by a test that names the file.
  - The upgrade matrix and the differential run have no stable name per check; their behaviour is pinned by named bats cases against stand-ins.

## Approach

**1. The ledger: one JSON file per escape, `tests/release-escapes/<id>.json`.** JSON because the checker and the gate read it with the standard library and no grammar of our own, as `differential-approved.json` does; one file per record because two sessions that each record an escape then never conflict, and a deleted record is a deleted file. `<id>` is the Issue number, or `private-<n>` for a record without a public Issue. Fields:

| Field | Value |
|---|---|
| `schema` | `1` |
| `issue` | the Issue number (equals the file name); absent in a private record |
| `versions` | the published versions the defect shipped in, `["0.7.0"]` |
| `state` | `open` (a test is owed) · `closed` (tests named and proven) · `no-test-possible` · `not-an-escape` |
| `what_escaped` | one paragraph |
| `root_cause` | blameless; or the exact value `not established` |
| `gate` | `R1` … `R8`: the gate that should have caught it; or `none` (no gate covers the class) |
| `gate_existed` | whether that gate existed when the version was published |
| `tests` | for `closed`: at least one `{kind, path, name}` |
| `reason` | for `open`: what is missing; for `no-test-possible` and `not-an-escape`: why |
| `owner`, `decided` | for `no-test-possible`: the GitHub login of the person who owns the decision, and the date |
| `fixed_by` | optional pull request numbers |

`not-an-escape` is added to the three states of the brief because the rule finds Issues by a version in their text, and an Issue can name a released version without being a defect of it (#3454). Without the state, such an Issue could be settled only by a label that is wrong for it. It needs a reason and is listed in every report.

A **private** record (a security escape) holds `schema`, `visibility: "private"`, `versions`, `reference` (an advisory id or a date), `state` (`open` or `closed`) and `owner`, and nothing else; the checker refuses any other field, so a description cannot be added by mistake. Its test is not named and not checked; the report says so.

**2. The checker: `scripts/publish/release-escapes.py`** (Python, no network; exit codes as its siblings). Commands:

- `check [--root R] [--base REF]`: every record is well formed; every test of a closed record (a) exists, (b) is in a list a lane runs, (c) is not switched off; with `--base`, no record file that exists at the merge base with `REF` is missing. Per kind:

| Kind | Exists | Registered | Refused |
|---|---|---|---|
| `bats` | `@test "<name>" {` in `tests/bats/<f>.bats` | a non-comment line of a `scripts/dev/test-*.sh` names the file; that wrapper is not matched by `CI_SKIP_RE`; `agentic-selftests.yml` runs `run-selftests-parallel.sh` | a `skip` command in the case's body |
| `doctest` | `TEST_CASE("<name>"` (adjacent literals joined) in `tests/**/*.test.cpp` | the path is on a non-comment line of `tests/CMakeLists.txt` or `tests/Lua/CMakeLists.txt` | `doctest::skip`, `doctest::may_fail`, `doctest::should_fail` on the case; `SMATCHET_QUARANTINED_TEST_CASE` |
| `ui` | `IM_REGISTER_TEST(…, "<Group>", "<Name>")` in `tests/ui/*.cpp`, named `Group/Name` | the file is listed in `tests/ui/CMakeLists.txt` | the test is in `tests/ui/not-run-in-ci.txt` |
| `contract-snapshot` | the line `<name>` in `tests/contracts/<f>.snap` | a file under `tests/` names `<f>.snap` | — |

  The lane of each kind is a fixed table in the script (workflow file, job name, the line that runs the suite). The checker proves that the workflow has that job and line, and that `release-gate.json` lists the workflow as `required` or `checked` (for a required workflow: the job among `required_jobs`), so that a red run of the lane refuses a release (R1). The upgrade matrix and the differential run get no kind of their own: a record names the bats case that pins the check. A kind the script does not know is refused.
- `report`: one line per record, by state; `not established`, `no-test-possible`, `not-an-escape` and private records are always shown.
- `--selftest`.

**3. When it runs.** `tests/bats/release_escapes.bats` (wrapper `scripts/dev/test-release-escapes-bats.sh`) runs in the agentic self-test lane on every pull request. One case runs `check --base origin/develop` on the tree as committed: a pull request that deletes, renames, skips or unlists an escape's test, or deletes a record, is red at review time. This is the "permanent" in R9.

**4. The release gate reads it.** `release-gate.py run` (job `prove-commit`):

- reads the published releases, the open Issues, and the Issues **closed as completed** that were updated since the newest published release became public (`issues?state=closed&since=…`; `state_reason` `not_planned` and `duplicate` are settled as "not a defect" and do not count);
- applies R8's rule (same manifest values, same functions) for every published version except the tag under release;
- refuses, with kind `escape`, for each such Issue that has no record, and for each record whose state is `open`; it also runs the offline check, so a closed record whose test is gone from the tagged commit refuses too;
- refuses before any lane is started (as for an open finding);
- waiver: a new manual-run input `allow_owed_escapes`, a sentence of 15 to 500 characters that names each owed Issue as `#N` (R8's rule for `allow_open_regressions`: a waiver covers what its author saw). Shown in the run summary.

Why closed Issues are read, beyond the brief: see Context. The window keeps the listing bounded (about 1,600 entries today, fewer after each release); what was closed before the newest release was published is not read again, which is stated in the runbook.

The ledger is read from the tagged commit, like every other input of `prove-commit`: a closed record on `develop` proves nothing about a tag that lacks the test.

**Promotion does not read the ledger.** It changes a flag on files that are already public and tested; an owed test of an earlier release says nothing about them, and the next `prove-commit` refuses. Promotion keeps R8's own rule for the version being promoted.

**5. The reminder.** No scheduled workflow: runners are scarce and the two places where it matters already speak. `report` and the pull-request case list open records by Issue; the gate's refusal names each Issue and what it owes; a `publish=false` rehearsal shows the same in report mode. A person or agent can ask at any time: `release-gate.py escapes --repo owner/name` (read-only, same reads as the gate).

**6. Seeds.** Records for the Issues the rule finds today against 0.6.9 and 0.7.0, each with what was verified in the code, the Issue and the fixing pull request. A root cause that was not verified is `not established`. Expected: #3288 and #3482 (from the R5 fixture), #3024, #3304 closed with their tests; #3168, #3525 open (no fix yet); #3454 `not-an-escape`; #3449, #3511, #2282 after tracing. The exact list is what `escapes` returns from the live API.

**7. Docs.** `SIGNING.md` ("Release escapes": what a record is, what to do with a regression report, the waiver, what is not read), the audit's R9 row and § 6.4, `docs/guides/testing-surface.md`, `tests/release-escapes/README.md`, the header of `release.yml`.

## Interface contracts

- `release.yml`: new `workflow_dispatch` input `allow_owed_escapes`; `prove-commit` passes it as `--allow-owed-escapes=`. Job digest and pinned lines change.
- `release-gate.py`: `run` gains `--allow-owed-escapes` and `--escapes`; `evaluate` gains `--escapes`; new subcommand `escapes`; new blocker kind `escape`; snapshot gains `escape_reports` and `published_versions` (absent in an old snapshot: no report).
- `release-gate.json`: new key `release_escapes` (`ledger` path); schema stays 1; the loader requires the key.
- New: `scripts/publish/release-escapes.py`, `tests/release-escapes/`.
- No C++, no command, MCP tool, Lua binding or config key.

## Files to modify

| File | Change |
|---|---|
| `scripts/publish/release-escapes.py` | new: ledger loader, checker, report |
| `scripts/publish/release-gate.py`, `release-gate.json` | escape reads, blocker, waiver, `escapes` command |
| `scripts/publish/release-workflow-lint.py` | `PINNED_ENV`, `PINNED_LINES`, `WHOLE_PINS["prove-commit"]` |
| `.github/workflows/release.yml` | input, env and argument in `prove-commit`, header comment |
| `tests/release-escapes/*.json`, `README.md` | the ledger and its seeds |
| `tests/bats/release_escapes.bats`, `scripts/dev/test-release-escapes-bats.sh` | new |
| `tests/bats/release_gate.bats`, `release_workflow_shape.bats` | escape cases; the shape case for the new argument |
| `tests/fixtures/release-gate/fake-gh.py` | releases and closed Issues in the stand-in |
| `scripts/publish/SIGNING.md`, `docs/audits/TESTING_INFRA_AUDIT.md`, `docs/guides/testing-surface.md` | docs |

## Existing utilities reused

`release-gate.py`: `gh_pages`, `gh_json`, `_version_pattern`, `_unnamed`, `_inert_title`, `_clean_reason`, `_reason_problem`, `_waiver_line`, `emit`, `_list_releases`, `_parse_time`, `_blocker`. `tests/fixtures/release-gate/fake-gh.py`. The shape suite's `_swap_refused` pattern.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted.

## UX Pillar callouts

- **Pillars 1, 2, 4, 6**: no impact (no product code).
- **Pillar 3 (never crash)**: no impact on the app; the scripts fail closed (an unreadable record, a kind they do not know, an API answer of another shape refuses).

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

N/A — the diff touches no file under `Source/`.

## Risks / non-goals

- **Outside text.** Issue titles reach the run summary and the log. Every one goes through `_inert_title` and `emit`; tested with hostile titles (`::error::`, `##[`, zero-width characters, backticks). Bodies are matched and never printed.
- **A false match blocks a release.** An Issue that names a version in passing needs a `not-an-escape` record or the waiver. Accepted: the rule is R8's, and a second definition would be worse.
- **Volume.** The closed listing is bounded by the window and by `gh_pages`' page limit; past it the gate refuses and says so (fail closed).
- **Static proof only.** The checker proves a test is declared, listed and not switched off by the mechanisms it knows. It does not prove the test fails on the escaped behaviour (review does), nor that a `#if` leaves it compiled in, nor a UI test's in-body `SKIP:` (the job "Every UI test runs in a lane" covers that from run records).
- **The first real run is the owner's.** `release.yml` cannot run in pull-request CI; the new step is proven against the stand-in and by the lint.
- Non-goals: a scheduled reminder; reading Issue comments; kinds for the upgrade matrix and the differential run; changing `agent-layer`; fixing #3168 or #3525.

## Implementation handoff

N/A — single slice, this session. Order: characterization commit (tests only), ledger and checker, gate, workflow and lint, docs.

## Verification

- **Test-first (keep this bullet)**: no product code changes (`product_globs` is `Source/`). The tooling that changes behaviour is `release-gate.py run`; the first commit adds cases to `tests/bats/release_gate.bats` that pin what must not change: a snapshot without the new keys still decides as before, and an open finding still refuses before any lane is started.
- **Bucket A**: `tests/bats/release_escapes.bats` (each refusal of the checker, each proven by removing the safeguard once), `release_gate.bats` (no record, open record, closed Issue in and out of the window, `not_planned`, excluded label, pull request, waiver naming and not naming, hostile title, API error), `release_workflow_shape.bats`.
- **Bucket E**: N/A — no UI.
- `python3 scripts/publish/release-workflow-lint.py`; every `tests/bats/release_*.bats`; `scripts/dev/pre-ship.sh`; shellcheck; `tests/bats/no_new_ps1.bats`; `check-test-first.sh`.
- A read-only `escapes` run against the real repository, to seed and to confirm the result.
- **Build gate**: N/A — no C++.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: a planning agent on Opus reviews this plan before implementation; outcome recorded in § Deviations.
- **Manual residue**: the first real release run.
- Not exercised by pull-request CI: `release.yml` itself, the installer smoke lane, the soak proofs.

## Open questions

1. Owner: #3454, #3482 and #3535 are `open` and wait for a person: `not-an-escape` for #3454 (no published build moves the cache) and #3535 (a defect of develop that names 0.7.0 as its baseline), a test or a decision for #3482. A finding of the differential run always names the release it compared with, so each one will need this decision or a wording without the version. **Decided 2026-12-30:** the owner answered that #3454 and #3535 are not faults of a published version; both records are `not-an-escape` with that owner and date. #3482 still waits.
2. Owner: a tag-push release is refused while a record is open, since a tag push cannot waive (#3525 was closed by #3536 before this merged; #3168 still has no fix). Release by hand with `allow_owed_escapes`, or fix them first.
3. Owner: should closed Issues be read at all (as built: yes, from `closed_since` on)?
4. Owner: `agentic-selftests.yml` is `checked`, not `required`, in `release-gate.json`. `prove-commit` runs the ledger proof itself, so the release does not depend on it; making the workflow required would be a separate change.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — nothing is deferred from an earlier plan; grep of `**/CONTEXT*.md`, `docs/adr/` and `docs/self-improvement/categories/` for "R9" done at seal time.

- The review fingerprint does not cover `scripts/publish/` or `tests/bats/` (backlog `docs/self-improvement/categories/test/2026-12-28-release-soak-gate-follow-ups.md`): reported, not changed here.
- The layer's `postmortem-owed.sh` nudge for release escapes: the layer is the owner's.

## Implementation log

- `eb541c2` · characterization: four cases in `tests/bats/release_gate.bats` that pin what the commit proof does before it reads escapes.
- Ledger and checker: `scripts/publish/release-escapes.py`, `tests/release-escapes/` (README and eleven seeds), `tests/bats/release_escapes.bats`, wrapper `scripts/dev/test-release-escapes-bats.sh`.
- Gate: `release-gate.py` (`collect_escapes`, `_judge_escapes`, `--allow-owed-escapes`, command `escapes`), `release-gate.json` § `release_escapes`, the stand-in `fake-gh.py` (closed issues, releases, a call log), the `escapes:` cases in `release_gate.bats`.
- Workflow: input `allow_owed_escapes`, its env and argument in `prove-commit`; lint pins and the shape case in the same commit.
- Docs: `SIGNING.md` "Release escapes", the audit's R9 row, `testing-surface.md`.
- Seeds, from a read-only `escapes` run against the repository and a trace of each issue: closed #3024, #3288, #3304 (R2, package contents), #3449 (R3), #3169, #3511 (gate `none`); open #3168, #3525 (no fix when seeded; closed with the tests of #3536 before this merged), #3482, #3454, #3535 (a person's decision; #3535 was filed while this was built and names 0.7.0 only as the build it was compared with). No release gate existed when 0.7.0 was published, so every record has `gate_existed: false`.

## Deviations from plan

Changes after the plan review on Opus (each was a finding of that review or of the implementation):

- **Closed issues are read from a fixed date**, `release_escapes.closed_since` in the manifest (the day v0.6.9 was published), not "since the newest release": a window relative to the release forgets a debt at the next one.
- **A version counts when it has a public release or a fixture set**, so a withdrawn release still counts.
- **`not-an-escape` and `no-test-possible` need `owner` and `decided`**; the seeding session set neither state. #3454, which the plan expected as `not-an-escape`, is seeded `open` with the reading in its reason.
- **The private form holds a reference and a state, and is not a way out of the gate** (the coordinator's point, after the plan): open refuses, closed needs a named person and a date because its test may not be nameable in public, nothing about the defect is accepted, and a public record cannot be turned private.
- **Issues a scheduled lane filed are R7's and are not counted by R9**, open or closed.
- **An issue that is open again while its record is closed is owed** (code review): a record otherwise settled its issue for good.
- **After the two reviews on Opus the proof was tightened**: a skip behind a helper, in a case arm or after a here-document; `setup` in other spellings; a wrapper with a bats filter; doctest decorators on the suite or without the namespace; the snapshot's reader case; a lane step with `if:` or `continue-on-error`; closed to `no-test-possible`. #3449 gained a static case on the installer script, since its two matrix cases pin the gate and not the product.
- **Proof of a test is stricter than "listed"**: doctest by the target's own source list (the lane follows the target), UI by the registry call and the literal name, snapshot by a fixed reader table.
- **`--base` also refuses** closed to `not-an-escape` and fewer tests on a closed record.
- **No `--selftest`**: the bats suite is the test, and the orphan-bats gate keeps it in the lane.
- **No `tests/fixtures/release-escapes/`**: the stand-in trees are built by the suite's `_tree()`.
- **The escape reads happen once before the lanes are started and once before a waited-for commit is called proven**, not at every look.
- **The reminder is a job-summary block** (`check --summary-file`, issue numbers only) written by the pull-request case in CI; no scheduled workflow and no new job.
- **#2282** was expected as a seed; the rule does not find it (it names no version in title or body), and it is already accepted for the two published builds in `KNOWN_EXIT_DEFECTS`.
- **The lint gained a manifest check** (`release_escapes.closed_since`), beyond the pins the plan listed.
- The plan-lock push to `refs/locks` was refused (403), as the brief expected.

## Verification (actual)

Run locally before the one push; the pull request body has the results for its head. `release.yml` itself cannot run in pull-request CI: the new input is proven against the stand-in `gh` and held by the lint. The first real release run is the owner's.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
3. *regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.*
