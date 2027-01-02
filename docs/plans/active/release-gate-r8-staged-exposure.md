# Plan — Release gate R8: staged exposure, and a tested updater

- **Slug:** `release-gate-r8-staged-exposure`
- **Branch:** `claude/release-gate-r8-staged-exposure`
- **Source:** `docs/audits/TESTING_INFRA_AUDIT.md` § 6.3 row R8, finding 6, § 7 row 7. Gates R1 to R7 are on `develop` (R7: #3493).
- **Status:** active

## Context

R8 has two halves.

**A. Exposure is staged.** Today a tag push publishes a full release at once: `release.yml` sets `prerelease=false` unless a manual run ticks `prerelease`. Every user of the in-app updater is offered the build the moment it is public. The updater already has a channel switch (`update_include_prerelease`, default off), so a prerelease reaches only the users who opted in.

**B. The updater is the recovery path and is barely tested.** `Source/Core/src/AttachmentAppUpdateService.cpp` had 372 of 474 lines unexecuted at the time of the audit. The release-list request, the channel filter, the asset choice, the download and the verification have no test that reaches them: the request URL is a constant and both URL checks require GitHub hosts over HTTPS, so no stand-in can be put in front of the code as it is.

Facts read from the tree (commit 4a1b596b) that shape the design:

- The updater asks for `releases?per_page=10`, skips drafts, skips prereleases unless asked, and judges **only the first** remaining entry with a version tag. It compares `major.minor.patch` and ignores any suffix.
- A JSON `null` in a release field (`body`, `html_url`, `tag_name`, an asset's `name`) throws out of `CheckForAppUpdate`: `json::value(key, default)` throws on a type mismatch. Recorded as F83 in `docs/self-improvement/historical-review-findings-2026-08-16.jsonl`, still open. GitHub does send `"body": null` for a release without notes.
- `app.check_updates` calls `CheckForAppUpdate` on the dispatching thread. From the command palette that is the UI thread, for up to the 15 s timeout.
- No command, MCP tool or Lua binding downloads or installs. The only caller of `DownloadAndLaunchInstallerUpdate` is the "Download and Install" button of a modal that never opens in an `--ephemeral` session, and the installer is started interactively (no silent switch).
- The published v0.6.9 and v0.7.0 installers are unsigned, and the develop installer lane builds unsigned.
- Prereleases already count as published in every gate (R3 matrix, R4 fixture rule, R5 baseline, package-contents baseline).
- The `release` job writes `SHA256SUMS.txt` and a build-provenance attestation for every file it lists (`actions/attest-build-provenance`, `subject-checksums`). v0.7.0 has neither (published before those steps existed).
- No workflow or script deletes a release or an asset. `--clobber` is passed only while the release is a draft.
- Issue #3454 (open when this plan was written; fixed and closed by #3487 before this work merged): a rollback to an older build could send again the queued creates a newer build delivered.

## Approach

### A1. A publishing run publishes a prerelease

- New `workflow_dispatch` input `allow_full_release` (string, default empty), in the form of `allow_unproven_commit` and `allow_open_findings`: the written reason, 15 to 500 characters, more than one word.
- New subcommand `release-gate.py exposure`. It takes the event name, the reason and the value of the old `prerelease` input, and decides `prerelease=true|false`:
  - no reason: prerelease;
  - a reason, on `workflow_dispatch`, valid: full release, recorded in the run summary (who, reason);
  - a reason on any other event, or an invalid reason: exit 2;
  - a reason together with `prerelease=true`: exit 2 (the two contradict each other).
- `prove-commit` runs it early, so a bad reason fails before anything is built, and exports the result as its `prerelease` output. `publish` runs it again and uses that second answer for the PATCH, so the flag does not depend on an output of an earlier job alone.
- The old boolean input `prerelease` stays (a caller that passes it must not start failing) and is now redundant.
- `scripts/publish/release-github.sh --publish` run by hand without `--draft` can still publish a full release directly. It is not the release procedure (SIGNING.md says so already for the checks it skips); the doc gains one line. Not changed here.

### A2. Promotion: a separate, manual workflow

New workflow `.github/workflows/release-promote.yml`, `workflow_dispatch` only, one job, `contents: write` plus `issues: read`, `attestations: read`. Inputs: `tag`, `dry_run` (boolean, **default true**), and three written waivers `allow_early_promotion`, `allow_open_regressions`, `allow_open_findings`.

It uses **no deployment environment**. The `release` environment accepts tag runs only, and a run started from a tag executes that tag's copy of the workflow and of the gate values, which for every tag made before a later change to the gate is the wrong copy. The job therefore refuses any ref but the default branch, and checks out the default branch. The `publish` job that makes a release public today has no environment either. A reviewer requirement on promotion would need a new environment; that is the owner's setting (§ Open questions).

The logic is `release-gate.py promote`, all through the script's existing `gh` wrapper (`RELEASE_GATE_GH`), so the stand-in `gh` proves it. In order; any failure refuses and changes nothing:

1. **The release.** List `releases?per_page=100` (all pages). Exactly one entry has the tag. It is not a draft, has `published_at`, and has an integer id. If it is already a full release: say so and exit 0 without a PATCH (built: a refusal, exit 1; § Deviations). Everything after uses the id.
2. **The tag.** Peel `git/ref/tags/<tag>` (at most 8 levels, as `publish` does) to a commit.
3. **Same binaries.** Fetch the release by id. Download its `SHA256SUMS.txt` asset. Run the existing `assets-match` comparison (same function, its messages parametrised for the two callers) between that file and the `digest` GitHub reports for each asset: same names, same sha256, nothing extra, nothing missing. Then, for every file named in `SHA256SUMS.txt`: download the asset, hash it, and run `gh attestation verify <file> --repo <repo> --source-ref refs/tags/<tag> --source-digest <tag commit> --signer-workflow <repo>/.github/workflows/release.yml --deny-self-hosted-runners`. The attestation was written by the release run before publication and cannot be rewritten by editing the release, so it is the record of what was published; binding it to the tag's commit is the check that the tag still points at the commit that was released. `SHA256SUMS.txt` itself is not attested; every hash in it is.
4. **Age.** `now - published_at >= staged_exposure.minimum_days` (manifest, 7). Waiver: `allow_early_promotion`.
5. **Regression reports.** No open Issue counts against the version (rule below). Waiver: `allow_open_regressions`.
6. **Lane findings.** The same `_judge_open_issues` that `prove-commit` uses. Waiver: `allow_open_findings`.
7. **Other releases untouched.** Record id, tag, draft, prerelease and every asset's name and digest of every other release before the PATCH.
8. **The change.** With `dry_run`: print "would promote" and stop. Otherwise `PATCH releases/<id>` with `prerelease=false` and `make_latest=legacy`, nothing else. Read the release back by id: not a draft, not a prerelease, same tag, same assets. List the releases again: every other release equals the record of step 7. A difference fails the run loudly (it cannot undo it).

Each waiver is validated like the existing ones and recorded in the summary with the actor.

**What counts as a regression report against version `X.Y.Z`** (manifest `staged_exposure.regression_issues`): an open Issue that is not a pull request, carries the label `bug`, and names the version in its title or body: `X.Y.Z` or `vX.Y.Z` not directly preceded or followed by a digit or a dot-digit (so `0.8.0` does not match inside `10.8.0` or `0.8.01`). Any author, any priority. `bug` exists and is what `issue-triage.md` puts on every product bug; no `regression` label exists. An Issue that names the version without being about it (for example "fixed in 0.8.0") blocks until it is closed or the waiver names why: the rule fails closed.

### A3. Older releases stay available

- Lint: no workflow file and no file under `scripts/publish/` may contain a release or asset deletion (`release delete`, `release delete-asset`, `-X DELETE` on a `/releases` path), and `prerelease=false` as a literal PATCH field is allowed only in the promote job.
- Runtime: step 7 and 8 above.
- Docs: withdrawing a bad prerelease, by hand (§ Docs).

### A4. Fixtures and baselines for a prerelease

`store-fixtures` keeps running at publication, prerelease or not: users on the prerelease channel installed that build and their data has that format, whatever happens to the release later. The R4 rule (`capture-release-fixtures.py published`) asks for a set for every listed non-draft release, prereleases included; a withdrawn release (made a draft again, or deleted) is no longer listed, so the rule stops asking for it, and a set already merged stays in the store. No code change; a bats case pins "a stored set whose release is no longer listed is accepted", and the docs state the rule. The same holds for the baselines (`package-contents-approved.txt`, `differential-approved.json`): they move when the prerelease is published, and move back by hand if it is withdrawn.

### B1. Unit tests, and the smallest change that lets them reach the code

Order of commits (test-first):

1. `test(characterize)`: tests that run against the product code as it is. What is reachable today without a seam: the pure helpers already covered, plus `CheckForAppUpdate` end to end through a **TLS-terminating stand-in is not available in the unit rig** (httplib is built without OpenSSL), so this commit pins what is reachable: the guards before the network (`DownloadAndLaunchInstallerUpdate` argument, cancel, repository checks), `GetGitHubReleaseRepo`, and the configured-repository path up to the request by pointing the proxy variables at a closed loopback port (a Transport failure: `Ok == false`, an error text, no throw, and a second call asks again).
2. `refactor(updater)`: behaviour-preserving extraction, no `#if` for tests, nothing read from the environment or the config that was not read before:
   - `smatchet::app_update::SelectUpdateFromReleaseListing(body, currentVersion, repo, includePrerelease)`: the parse and the choice, moved out of `CheckForAppUpdate` unchanged.
   - `smatchet::app_update::CheckForAppUpdateAt(listingUrl, repo, currentVersion, includePrerelease)`: the request plus the function above. `CheckForAppUpdate` calls it with the constant GitHub address.
   - Windows only: `DownloadInstallerFile` gains two parameters, the size cap and the final-address check, and `VerifyAndLaunchInstaller` gains the launch step as a parameter. `DownloadAndLaunchInstallerUpdate` passes `kMaxInstallerBytes`, `IsTrustedInstallerFinalUrl` and the `ShellExecuteW` call. Both move from the anonymous namespace to `smatchet::app_update` so the Windows unit tests can call them.
   No address, check or policy becomes changeable at run time: the only callers in the product pass the constants. This is stated in the pull request, and `security-review` reads the diff.
3. `test(updater)`: tests through the extracted functions against a loopback HTTP stand-in (`tests/support/JiraCatalogHttpFixture.h`, which serves any path):
   - channel: prerelease skipped unless asked; a promoted release (same tag, flag cleared) offered to everyone; a draft never; a newer stable release behind ten newer prereleases is not seen (pinned as today's behaviour, documented as the reason only one prerelease is open at a time); `-prerelease` suffix ignored by the comparison; older, equal, newer.
   - answers: malformed, truncated, empty, not an array, an object per entry that is not an object, 8 MiB + 1, nesting deeper than the bounded parser allows, HTTP 403/404/500, a redirect followed, connection refused, a body cut off.
   - assets: none, wrongly named, an address outside the repository, an address with a port.
   - a failed check leaves no state behind: the next call asks the server again and succeeds.
   - Windows: download ends with a non-2xx status, is cut off, exceeds the cap, is cancelled, ends on an address the check refuses (file removed each time); an unsigned file is refused and removed and the launch step is never called; with `SMATCHET_UPDATE_ALLOW_UNSIGNED=1` the launch step is called once with the path while the file is still held open (a second writer cannot open it); a file whose bytes do not match its signature is refused even with the override, if a signed file can be made on the runner (else stated as not covered).
4. `fix(updater)`: `null` or a wrong type in a release field no longer throws (a few lines: read strings and booleans through type-checking helpers). The test from step 3 that pins the throw changes its assertion in this commit.

Tests go in `SmatchetTests` (the Windows target coverage is measured on). The portable ones also go in the Linux `SmatchetCommandsTests` rig so they run here before a push.

**Coverage numbers.** Before: the audit's 372 of 474 (Windows, OpenCppCoverage), re-read from the newest `coverage.yml` run on develop. After: the same lane on this pull request's head. Locally only the non-Windows lines can be measured (clang source coverage); both are reported, and which is which.

### B2. End to end on Windows

What the lanes can prove without a person at the screen, and what they cannot:

- **Added: the rollback after an upgrade** (`upgrade-matrix.py`, a new row "rollback to `<newest published>` after the upgrade"): the old build queues creates offline, the candidate is installed over it and delivers them, the old installer is installed over the candidate, the old build starts with the tracker in reach. Asserted: it starts and quits cleanly (known exit defects as today), the user's files are still there, the candidate's cache file keeps its rows, and the recording stand-in receives **no create a second time**. That last assertion is the test Issue #3454 asks for. It runs where a built candidate exists (the develop installer lane and `verify-upgrade`); on the pull-request lane the stand-in candidate is itself an old build and the row says so and is skipped by construction, not by a mask.
  - If the row shows the duplicate on v0.7.0 / v0.6.9: those builds are published and cannot change. The row then reports it under the Issue number for exactly those tags (the `KNOWN_EXIT_DEFECTS` pattern: a named, per-tag, per-defect allowance; anything else fails), the Issue gets the evidence, and whether a release may ship with it is listed for the owner. If the row shows no duplicate, it asserts that with no allowance.
- **Not added: the in-app path on an installed build** (find through a stand-in feed, press "Download and Install", run the wizard). It needs (a) TLS interception of `api.github.com` and `github.com` on the runner (a test root in the machine store and a revocation answer Schannel accepts), (b) input automation of an ImGui window of a build without the test engine, and (c) automation of the Inno Setup wizard. None can be tried from this container, and each attempt costs a CI round of hours. It is parked with what a later session needs (§ Out of scope). The download and verification code that path runs is covered by the Windows unit tests above; the installation itself by the matrix (silent).

### Docs

- `scripts/publish/SIGNING.md`: "Staged exposure" (publication as prerelease, the override, promotion and its checks, the waivers, withdrawal by hand, what users on each channel see, why the fix is a higher version, why only one prerelease at a time, what is and is not proven).
- `docs/guides/testing-surface.md`: the updater tests, the rollback row, the promote workflow's tests.
- `docs/audits/TESTING_INFRA_AUDIT.md`: status note in row R8, finding 6 and § 7 row 7.
- `release.yml` header comment; `docs/security/attack-surface.md` if the self-update text names functions that moved.

## Interface contracts

- `release.yml`: new input `allow_full_release`; `prerelease` output of `prove-commit` now defaults to true on a publishing run. **Behaviour change for the owner: a tag push publishes a prerelease.**
- New workflow `release-promote.yml` (inputs above).
- `release-gate.py`: new subcommands `exposure`, `promote`; `assets-match` keeps its arguments and exit codes.
- `release-gate.json`: new key `staged_exposure` (`minimum_days`, `regression_issues.labels` (built as `excluded_labels`), `regression_issues.version_in`); schema stays 1 (additive), the loader requires the key.
- C++: three functions added to `smatchet::app_update` in `AttachmentAppUpdateService.h`. No command, MCP tool, Lua binding or config key is added or changed, so no contract snapshot changes.

## Files to modify

| File | Change |
|---|---|
| `.github/workflows/release.yml` | input, `exposure` in `prove-commit` and `publish`, header comment |
| `.github/workflows/release-promote.yml` | new |
| `.github/workflows/release-upgrade-matrix.yml` | only if the new row needs a path trigger |
| `scripts/publish/release-gate.py`, `release-gate.json` | `exposure`, `promote`, manifest key |
| `scripts/publish/release-workflow-lint.py` | new digests, promote workflow pinned whole, deletion and `prerelease=false` rules, pinned env and lines for `publish` |
| `scripts/publish/upgrade-matrix.py`, `tests/support/upgrade_matrix_stub.py` | rollback row and its stub faults |
| `tests/fixtures/release-gate/fake-gh.py` | releases, tags, asset download, `attestation verify`, PATCH effects |
| `tests/bats/release_gate.bats`, `release_workflow_shape.bats`, `release_upgrade_matrix.bats`, `release_fixtures.bats` | one failing case per check |
| `Source/Core/include/AttachmentAppUpdateService.h`, `Source/Core/src/AttachmentAppUpdateService.cpp` | extraction, then the null fix |
| `tests/Core/AppUpdateReleaseListing.test.cpp`, `tests/Core/AppUpdateInstallerDownload.test.cpp`, `tests/CMakeLists.txt` | new tests |
| docs named above | |

## Existing utilities reused

`release-gate.py` (`gh_api`, `gh_pages`, `_judge_open_issues`, `_clean_reason`, `cmd_assets_match`, `emit`); `fake-gh.py`; `JiraCatalogHttpFixture.h`, `FakeAttachmentAppUpdateDeps.h`, `TestEnvGuard.h`; `recording_jira.py` (`creates_since`); the matrix's `Machine`, `Session`, `check_intact`.

## UX Pillar callouts

- **2 (never freezes):** the UI check and the download already run off the UI thread; tests pin that a slow or dead server returns within the timeouts and that cancel ends a stalled download. `app.check_updates` on the UI thread from the palette is filed, not changed here.
- **3 (never crash):** the `null` field throw is fixed; oversized and deeply nested answers are pinned as refused through `ParseBounded`.
- **6 (offline-first):** a failed check or download is never kept as the answer: the next call asks again. The rollback row counts queued offline writes.

## Perf-review-system gates

The diff touches `Source/Core/src/AttachmentAppUpdateService.cpp` and its header. The changed code runs on a worker thread, once per update check or download, never per frame; no allocation is added to a frame path and no scenario covers it. Perf PR-fast runs on the pull request as for any `Source/Core` diff; no baseline changes.

## Risks / non-goals

- The Windows-only C++ (download, verification) cannot be compiled or run here. First compile is CI. The extraction is kept mechanical for that reason.
- `gh attestation verify` is proven here against a stand-in only; its flags were read from `gh` 2.89.0's help. The first real dry run of the promotion is the owner's.
- Whether GitHub keeps `published_at` when a draft is published and when the flag is flipped is not verified; the age check reads it at promotion time only, before any change.
- Non-goals: fixing #3454; a silent or headless install command; a `regression` label; changing the updater's "first entry decides" rule; the 0.7.0 → 0.8.0 differential entries.

## Verification

- `python3 scripts/publish/release-workflow-lint.py`; `bash scripts/dev/test-release-gate-bats.sh`, `test-release-workflow-shape-bats.sh`, `test-release-upgrade-matrix-bats.sh`, `test-release-fixtures-bats.sh`, `test-release-differential-bats.sh`; `bash scripts/dev/pre-ship.sh`; the self-test set (`scripts/dev/test-all.sh`).
- For every check of `exposure` and `promote`: a bats case in which the bad input is refused, and the lint or the script weakened so that it would pass is caught (the shape suite's `_swap_refused` pattern for workflow lines; a direct case for each script branch).
- A dry run of `promote` against the real repository for v0.7.0 (read-only: it must refuse, v0.7.0 is a full release and has no `SHA256SUMS.txt`).
- C++: `SmatchetCommandsTests` here; `SmatchetTests` and coverage in CI.
- The rollback row: the stub suite here; the real row in the develop installer lane, started by hand on this branch (`build-and-test.yml`, `full_run`).

## Open questions (the owner's to confirm; defaults are in force until then)

1. Minimum age before promotion: **7 days**.
2. The regression rule (label `bug` plus the version named in title or body).
3. Whether promotion should need a reviewer: a new environment (for example `release-promote`) with a required reviewer, added to the workflow's job in one line.
4. ~~What to do about #3454 if the rollback row confirms it.~~ Settled: #3487 fixed it and its rows guard it.
5. The prerelease step and the seven days: confirmed by the owner on 2026-12-29, as relayed by the coordinating session (this session did not see the answer itself).

## Out of scope (flagged, not designed)

- The in-app update driven on an installed build (see B2). What a later session needs: a TLS stand-in for `api.github.com` and `github.com` reached through `HTTPS_PROXY` set for the one process; a test root in `LocalMachine\Root` with a CRL Schannel can fetch, or proof that a self-signed leaf placed in the root store passes libcurl's default revocation check; a way to press the modal's button in a non-ephemeral window; the wizard.
- R9.

## Implementation log

- `dceabaa` the plan. The plan was then attacked by a separate reviewer; what changed is under § Deviations.
- `441f28f` characterization tests, tests only, before any product change: the failed update check and the download guards (`tests/Core/AppUpdateCheck.test.cpp`, `tests/support/ScopedEnvVar.h`).
- `4baa2e0` the release procedure: `release-gate.py exposure` and `promote`, `staged_exposure` in `release-gate.json`, the `exposure` step in `prove-commit` and again in `publish`, `release-promote.yml`, the workflow lint (whole pins for `publish` and the promotion workflow, the never-delete and never-replace rules), the draft-only `--clobber` guard in `release-github.sh`, the fixtures cases.
- `03b46a3` the updater split into named steps behind `Source/Core/src/AppUpdateInternal.h`, with `tests/Core/AppUpdateListing.test.cpp` and `scripts/dev/test-updater-seam.sh`. No behaviour change.
- `4ac222b` the fix for wrong-typed listing fields (F83), proven by the cases that replaced the pinned throw.
- The rollback row of `upgrade-matrix.py`, its stub faults and bats cases, and the docs.
- **A second branch, `claude/release-gate-r8-staged-exposure-v2`, replaces the first** (pull request #3506). The first branch had merged the head of #3487 before #3487 was squash-merged, so that pull request's own commits stood between the merge-base and the head, and the test-first check rightly refused them. The second branch is cut from `develop` after #3487, #3476 and #3505 and holds this plan's commits in their order (the shas above are the first branch's; the messages are unchanged), one commit for the four doc corrections the first branch had made inside its merges, and one for what the review of the second branch found. `upgrade-matrix.py`, its stub, its bats file and `INSTALLER_SMOKE_TEST.md` are `develop`'s, unchanged.

## Deviations from plan

- **One pull request, not a seam refactor first.** The repository's rule is that a seam refactor ships on its own before the tests that use it. The task asked for one pull request, so the refactor is its own commit inside it, preceded by the characterization commit.
- **The seam is stricter than planned.** The plan put the test-facing functions in the public header and made the final-address check a parameter. Built: a private header beside the source, namespace `internal`, and the check that a download ends on GitHub's hosts is not a parameter. The Windows download tests therefore prove every failure and the refusal of a non-GitHub host, and cannot prove a successful download.
- **Promotion checks more than build provenance.** An attestation says who built a file, not that it was published by a gated run or unchanged since. Added: exactly one publishing run of the release workflow for the tag's commit, and no file added or changed after that run finished.
- **A published tag is never published again, and a superseded prerelease is never promoted** (`exposure --repo`, `promote`). The final review found that a re-run of the publishing run itself was let through; it is refused now, and the read-back after the promoting write no longer reports an outage as a refusal.
- **The rollback row of this plan was dropped at the merge with #3487.** That pull request landed first with two rows per published release ("back to ... after the upgrade delivered its queue", "back to ..., queue there, upgrade again") and the fix for #3454. One set of rows is kept: theirs. They prove, for every covered release, that an old build installed again sends no create the candidate had delivered, that it can queue creates, and that the candidate installed once more lists those creates (or tells the user of the older cache file) and sends each listed one once. Three checks of this plan's row are **not** carried over: the old build itself delivering a create queued after the rollback, exactly once; the candidate installed once more sending nothing again after a delivery; and the candidate's cache file being left alone by the old build in that sequence (the downgrade row checks that for the newest release only). They ran once with real installers (v0.6.9, v0.7.0, v0.6.9, v0.7.0; "Upgrade matrix between published releases" on f0694e6d3, 69 checks passed) and were recorded as open in `docs/self-improvement/categories/test/2026-12-27-upgrade-matrix-queues-no-field-edit.md`. Done 2026-12-31: `rollback_delivered_row` checks all three, for every release. Where § Approach B2 and the bullets here speak of a rollback row, they describe what was built before that merge.
- **No allowance for Issue #3454 in the rollback row.** The planned per-tag allowance would have hidden the defect it was written to find. The row fails if an old build sends a delivered create again.
- **The regression rule needs no label**, does not exclude `duplicate` or `wontfix`, and a waiver must name each issue as `#N`.
- **A listing with unreadable flags is a failed check**, not "up to date" (review of the fix).
- **F83 is fixed here**, as a few lines proven by a test in the same pull request; the plan had it as "pin, then fix".
- **`store-fixtures` is unchanged.** A prerelease gets its set like any release, and a withdrawn one keeps it; only tests and docs were added.
- **An already-full release is a refusal (exit 1), not exit 0**, so a promotion that changes nothing is never read as one that did. The manifest key is `regression_issues.excluded_labels`, not `labels`: no label is required, some exclude.
- **Review of the second branch** (code review and security review, separate runs): no Critical or High. Fixed: a sentence of SIGNING.md that promised a refusal for a manual run from an old tag, which does not exist; six checks of `promote` that no case held (two publishing runs, the jobs of an earlier attempt, the re-read by id, a publication time in the future, a tag moved during the write, and a file name listed twice), each now a case that fails when the check is removed, with the stand-in serving only the newest attempt's jobs unless all are asked for. Then, on the coordinating session's word, three of the Low findings were fixed too: (1) the update check counted only an entry with unreadable flags as unreadable, so a listing whose entries had no text tag, or were not objects, read "up to date" where the code on `develop` reported a failed check for a tag of the wrong type; now an entry that is not an object, or has no text tag, counts as unreadable, and a listing with no readable entry is a failed check (a tag that is text but no version, such as a nightly build's, is still an ordinary skip); the cases fail on the source before the fix; (2) the header comment of `AppUpdateInternal.h` said no setting reaches its parameters, while the repository name comes from the saved setting as before; (3) the titles of the issues `promote` lists by its regression rule, which anyone can write, went as they were into the promotion summary and the job log; they are now one line without control or invisible characters, at most 80 characters, inside a code span; a title never starts a line of the log, and the sequence `##[`, which the runner reads as a command anywhere in a line, is broken up in every report the gate script emits (the first form of this fix had missed that; its review found it). Not covered: the title of a lane finding, which only the Actions bot files, is still shown as written, and the script's progress and error lines do not pass through that step; no text from outside reaches them in `promote` or `exposure`. Open, Low, as documented: the concurrency group shared with the release run, and a publication whose last step failed (SIGNING.md).
- **The launch step is no longer tested through `SMATCHET_UPDATE_ALLOW_UNSIGNED`.** The application does not read that variable any more. The tests supply the verdict through `LaunchInstallerJudgedBy`, which is compiled into the test program only.
- **Not built:** the in-app end to end (dialog, download from a stand-in feed, installer wizard). Backlog: `docs/self-improvement/categories/test/2026-12-29-updater-in-app-end-to-end.md`.

## Verification (actual)

Local, Linux container, on the head merged with develop (#3487 included):

- `python3 scripts/publish/release-workflow-lint.py`: OK (47 workflows).
- `tests/bats/release_promote.bats` 53 (63 on the second branch), `release_gate.bats` 84, `release_workflow_shape.bats` 112, `release_fixtures.bats` 43: all pass. Before the review fixes, fifteen checks of `promote` and `exposure` were removed one at a time; each removal failed at least one case.
- `SmatchetCommandsTests -tc="update *,installer *"`: 26 cases, 268 assertions pass (27 and 362 on the second branch, with the cases of its review). The three cases of the fix fail on the unfixed source with `type_error.302`.
- `scripts/dev/test-updater-seam.sh`: 8 checks pass, six of them deliberate openings of the seam. Shell lint passes.
- `tests/bats/release_upgrade_matrix.bats` (develop's file) against the stub.

In CI on f0694e6d3 (before the merge): `Windows + MSVC` passed, so the `_WIN32` cases of `AppUpdateListing.test.cpp` and `SmatchetTests` ran; changed-line coverage of `AttachmentAppUpdateService.cpp` was 61 of 71; "Upgrade matrix between published releases" passed with this plan's rollback row.

Never run by this work: `release.yml` and `release-promote.yml` themselves (first real release, dry run first).
