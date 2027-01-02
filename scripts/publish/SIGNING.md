# Windows Signing

Smatchet's release script signs the standalone payload and the generated Inno Setup installer.

**Signing is mandatory for published releases**: `release-github.sh --publish` refuses to run
without `--sign` unless you explicitly pass `--allow-unsigned-publish`. Two things depend on it:
unsigned binaries trigger Windows SmartScreen warnings for every user, and the in-app
auto-updater verifies the downloaded installer's Authenticode signature before launching it —
an unsigned published installer is downloaded and then **rejected** by updating clients.
Local bundles built without `--publish` may stay unsigned (e.g. CI installer smoke jobs).

What gets signed:

- `Smatchet.exe`
- any staged runtime `.dll` files
- the outer installer `.exe`
- the Inno-generated uninstaller `unins000.exe` through Inno Setup's `SignTool` hook

## Prerequisites

- Windows SDK `signtool.exe`
- one signing identity, selected in exactly one of these ways:
  - **Azure Trusted Signing** (recommended — see below): the provider DLL + its
    metadata JSON; no certificate material on disk
  - PFX file
  - certificate thumbprint from the Windows certificate store
  - certificate subject/common name from the Windows certificate store

Passing more than one selector is an error, and so is passing none while
`--sign` is set.

## Environment Variables

You can drive signing entirely from environment variables:

```bash
export SMATCHET_SIGN_PFX_PATH='C:/secure/smatchet-signing.pfx'
export SMATCHET_SIGN_PFX_PASSWORD='your-pfx-password'
export SMATCHET_SIGN_TIMESTAMP_URL='http://timestamp.digicert.com'
```

Or use a certificate already imported into the Windows certificate store:

```bash
export SMATCHET_SIGN_CERT_SHA1='0123456789ABCDEF0123456789ABCDEF01234567'
export SMATCHET_SIGN_USE_MACHINE_STORE=1   # optional
export SMATCHET_SIGN_TIMESTAMP_URL='http://timestamp.digicert.com'
```

Supported variables:

- `SMATCHET_SIGNTOOL_PATH`
- `SMATCHET_SIGN_PFX_PATH`
- `SMATCHET_SIGN_PFX_PASSWORD`
- `SMATCHET_SIGN_CERT_SHA1`
- `SMATCHET_SIGN_CERT_SUBJECT`
- `SMATCHET_SIGN_USE_MACHINE_STORE`
- `SMATCHET_SIGN_TIMESTAMP_URL`
- `SMATCHET_SIGN_TRUSTED_SIGNING_DLIB`
- `SMATCHET_SIGN_TRUSTED_SIGNING_METADATA`

## Azure Trusted Signing

Trusted Signing is Microsoft's managed signing service. It is the preferred
identity for published releases:

- the certificate is issued by a Microsoft CA whose **SmartScreen reputation is
  inherited**, so a fresh release does not have to earn its own reputation the
  way a new OV certificate does — this is the fastest route out of the
  "Windows protected your PC" screen short of an EV certificate
- no private key ever exists on a build machine or in a repository secret; the
  signing key lives in the service and access is an Azure RBAC role
  (`Trusted Signing Certificate Profile Signer`) on the certificate profile

Mechanically it is still `signtool.exe`. Instead of `/f cert.pfx`, signtool
loads a provider DLL that mints a short-lived certificate per signature:

```bash
export SMATCHET_SIGN_TRUSTED_SIGNING_DLIB='C:/ts/bin/x64/Azure.CodeSigning.Dlib.dll'
export SMATCHET_SIGN_TRUSTED_SIGNING_METADATA='C:/ts/metadata.json'
bash scripts/publish/release-github.sh --tag v0.6.7 --sign --publish
```

`metadata.json` names the account and certificate profile — no secrets:

```json
{
  "Endpoint": "https://eus.codesigning.azure.net",
  "CodeSigningAccountName": "smatchet-signing",
  "CertificateProfileName": "smatchet-public"
}
```

The DLL ships in the `Microsoft.Trusted.Signing.Client` NuGet package
(`bin/x64/Azure.CodeSigning.Dlib.dll` — it must match signtool's architecture).

Credentials come from the environment, via `DefaultAzureCredential`. A service
principal with a client secret is the shape CI uses:

```bash
export AZURE_TENANT_ID='...'
export AZURE_CLIENT_ID='...'
export AZURE_CLIENT_SECRET='...'
```

Two things the script handles for you:

- **Timestamping.** A Trusted Signing certificate is valid for days, so an
  untimestamped signature stops verifying almost immediately — and the in-app
  updater then refuses the installer. When Trusted Signing is selected the
  default timestamp server changes to `http://timestamp.acs.microsoft.com`
  (the ACS chain requires it); `--timestamp-url` still overrides.
- **The uninstaller.** The same `/dlib` + `/dmdf` pair is passed to Inno Setup's
  `SignTool` hook, so `unins000.exe` is signed by the same identity as everything
  else in the release.

## Release Usage

Sign a local release bundle:

```bash
bash scripts/publish/release-github.sh --sign --allow-dirty
```

Sign and publish a tagged release:

```bash
bash scripts/publish/release-github.sh --tag v0.6.7 --sign --publish
```

You can also override settings directly on the command line:

```bash
bash scripts/publish/release-github.sh \
  --tag v0.6.7 \
  --sign \
  --signing-certificate-path 'C:/secure/smatchet-signing.pfx' \
  --signing-certificate-password 'your-pfx-password' \
  --timestamp-url 'http://timestamp.digicert.com'
```

## CI (GitHub Actions)

`.github/workflows/release.yml` runs `release-github.sh --sign --publish` on
every `v*.*.*` tag push.

Two rules of that workflow to know before a release:

- **A publishing run starts from the tag.** A tag push does. A manual run must pick the tag under
  "Use workflow from" (`gh workflow run release.yml --ref v1.2.3 -f tag=v1.2.3`); one started from a
  branch is refused, because the build provenance records the ref the run was started from.
- **The release is a draft until it has been verified and tested.** It is created as a draft and
  made public by the last job (`publish`), after `SHA256SUMS.txt`, the SBOM and the attestations
  exist and after the packages in it passed their tests (next section). If a run fails part way,
  the draft stays hidden; run the workflow again and it replaces the draft's files. A published
  release is never overwritten. A repeated run keeps the draft's title and notes; to change them,
  edit the draft on the releases page or delete it before running again. The pre-release flag
  always follows the run that publishes.
- **The release becomes public as a prerelease.** Only users who turned on prerelease updates are
  offered it. It becomes a full release later, by a separate step ("Staged exposure" below).

### What a release run checks

A tag push (or a manual run with `publish=true`) goes through nine jobs. All but the
last two are gates: `publish` starts only when every one of them succeeded, and nothing is public before it.

| Job | What it does | It refuses when |
|---|---|---|
| `prove-commit` | Reads every workflow run on the tagged commit from the GitHub API. Re-runs a lane that was cancelled (a `build-and-test` run that a newer develop push overtook counts as cancelled), dispatches a lane that never ran on this commit (a full `build-and-test` run with `full_run=true`, and the nightly lanes: sanitizers, monkey, UI monkey, perf, fresh-clone configure, TSan, Linear live smoke, fuzz), then waits up to 340 minutes. Four of the nightly lanes are dispatched as a release soak (`soak=release`: command monkey, UI monkey, fuzz, perf; sizes below). It also lists the open issues that the scheduled lanes filed. | an earlier published release has no fixture set in the tagged commit, any lane on the commit failed, is still missing or unfinished at the deadline, is one the gate has never been told about, or the API could not be read. A cancelled or skipped lane does not count as passed. A soak lane that ran only at nightly size, or whose soak ran short, does not count either. An open issue filed by a scheduled lane refuses the release. |
| `release` | Builds, signs and uploads the draft, with checksums, SBOM and attestations, from the commit id `prove-commit` resolved. | as before (version mismatch, tag not on `develop`, signing errors), or the tag no longer points at that commit. |
| `verify-shipped` | Tests the packages from the draft as they are, on DX12: checksums, each package's file list against the previous release, the portable and light apps start, install / reinstall / uninstall, the command-line probes, the PR-fast scenarios and the screenshot scenarios against the shipped exe. With `sign=true` every exe and the installer must carry a valid signature. | any of it fails, or a file list changed without an approved entry (below). |
| `verify-release-tests` | Builds the presets `ninja-publish-test-msvc` and `ninja-publish-ui-test-msvc` (the release's Release + LTO + static-runtime settings, with the unit-test rigs and the UI test engine compiled in, which the shipped exe does not have) and runs `ctest` on the first and the whole UI suite on the second. | a test fails, or the UI suite never ran. |
| `verify-upgrade` | Runs `scripts/publish/upgrade-matrix.py` on the installer from the draft. For each of the three newest published releases (all of them while fewer exist): installs that release, has that build create data through its command endpoint (settings, a saved view, a second pane in the layout, synced tickets, two ticket creations and one field edit queued while the tracker is unreachable, and an edit to the Lua hooks script when that release shipped one), installs the new build over it and checks that every ticket and queued write is present and equal, that the queue is sent once and in order with the requests the old build would have sent, and that the layout and view load. Then it uninstalls and checks what was removed and kept. One more row installs the newest published release over the new build (a downgrade) and upgrades again. Two more rows per release go back to it after the upgrade: it must not send again what the new build delivered, and creates queued there must be listed or reported by the new build once it is installed again. A last row per release does the upgrade with two ticket creations queued for Linear: those of 0.6.9 and 0.7.0 name no account, so the new build must keep them, say that they are held and send nothing; those of a later release must be sent once. The tracker is a local stand-in on `127.0.0.1`; no real tracker or token is used. | a release cannot be downloaded or installed, an old build cannot create the data, anything is lost, changed, sent twice or sent differently, the layout falls back to the default, a build exits with an error, the uninstaller removes user data or leaves the program, a row did not run, or fewer published releases are found than the workflow's `--min-releases` says exist. Nothing skips a row. |
| `capture-fixtures` | Starts the app from the portable zip of the draft with a synthetic tracker, has it write a profile, and keeps the files as this release's [fixture set](../../tests/fixtures/releases/README.md). | a command of the capture fails, the build does not exit cleanly, or the files hold machine or credential data. |
| `verify-differential` | Runs `scripts/publish/differential-run.py` on the installer from the draft. It installs the newest published release, then the new build, each on a clean profile, and sends both the same steps: every command the new build lists (for real, as a dry run, or without its confirmation), the JSON-RPC envelope, one call for each Lua binding, eight command-line runs and seven screenshot scenarios. It compares the command and tool lists, every answer, the requests sent to the tracker stand-in, the cache database and the settings files after each session, and the screenshots. The trackers are local stand-ins on `127.0.0.1`: Jira for all of it, GitHub, Plane and Linear for reads, writes and an offline queue. No real tracker or token is used. | any difference is not named by exactly one entry of `scripts/publish/differential-approved.json`, an entry names no difference, the file is for another release than the newest published one, an entry approves a regression, a build cannot be installed or started or does not exit with code 0, a step of the new build does not come to the outcome the script expects, the new build lists a command the script does not classify, or a screenshot is unstable. Nothing skips a step or a stream. The run is told the commit this workflow proved and, when publishing, the tag: a candidate that reports another commit or ref fails, and no entry can approve that. |
| `publish` | Checks that the tag still points at the proven commit and that the draft holds exactly the tested files (same names, same SHA-256), then makes the release public. | either check fails. It does not run at all unless the seven jobs above succeeded. |
| `store-fixtures` | Adds the captured set to the store as it is on the default branch and pushes that to the branch `release-fixtures/<tag>`. **Someone then opens the pull request**, from the link in the run summary, and merges it. | the set does not match its manifest, or the branch exists with other files. The release is already public then; fix the cause and re-run the job (the set is kept as a run artifact for 90 days). |

Which lanes `prove-commit` requires, which it only reads, and which it ignores (with the reason)
is the list in `scripts/publish/release-gate.json`; the decision is
`scripts/publish/release-gate.py`. A new workflow or a new job in a required workflow has to be
added to that list in the same change, or `tests/bats/release_workflow_shape.bats` fails.

Things to know before tagging:

- **It takes hours, not minutes.** A commit whose own `build-and-test` run skipped a lane (a
  docs-only or version-bump commit does) gets a full run dispatched, and the nightly lanes are
  dispatched against the tag, four of them at soak size (the longest, the fuzzers, runs
  about two and a quarter hours). Expect three to four hours on a quiet queue. If `prove-commit` runs
  out of time it says which lanes are still running; start the release workflow again when they
  have finished and it picks them up, it does not start them a second time.
- **The soak (gate R7).** Before a release the command monkey, the UI monkey, the fuzzers and
  the perf suite run longer than they do nightly. The sizes are the `soak` entries in
  `scripts/publish/release-gate.json`: `request` is what a lane is asked to run, `minimum` is
  what it must have measured. Today: command monkey, 3 random seeds of 15 minutes pre-handler
  and 5 minutes handler fuzzing each; UI monkey, 12 walks with a new seed each, every walk to
  its 4-minute budget; fuzzers, a 2-hour step shared by all drivers (at least 3 minutes each);
  perf, 3 passes of every scenario, gated on the median. A run counts as the soak only when
  it was started with `soak=release` (its title ends with `[release soak]`) and its last job,
  `Release soak proof (...)`, passed; that job fails when the lane measured less than the
  minimum. The lane's newest run must be green as well, so a later nightly-size failure on the
  same commit still refuses. The sanitizer lanes have no separate soak size: the release
  dispatches `sanitizer-nightly.yml` whole (five jobs: the two feature-off doctest rigs, the
  all-features rigs under MSVC ASan, and the UI suite, the UI tests that need a fixture and the
  UI monkey under Clang ASan+UBSan and under MSVC ASan).
- **An open lane issue refuses the release.** When a scheduled lane fails on `develop` it opens
  an issue (titles begin with one of `finding_issues.title_prefixes` in `release-gate.json`),
  and nothing closes it when the lane passes again. While one is open, `prove-commit` refuses
  and names it. Fix it and close the issue; if it is already fixed, closing it is the
  statement that it is. To release with it open, start the run by hand with
  `allow_open_findings` set to the reason (one sentence, 15 to 500 characters) that names every
  issue it waives as `#N`; an issue it does not name still refuses. That waives this check only, not the proof of the commit; the run summary records who asked, the
  reason and the issues.
- **An owed release escape refuses the release.** `prove-commit` also refuses while an issue
  names a published version and has no record in `tests/release-escapes/`, while a record there
  is `open`, and when a test a record names is no longer run in the tagged commit. What to do,
  and the waiver (`allow_owed_escapes`): [Release escapes](#release-escapes).
- **A red lane means a new commit.** Fix it on `develop`, tag the fixed commit. Re-running the
  red lane on the same commit is right only when it was a confirmed flake; the gate then reads the
  newest run.
- **A changed package file list needs an approved entry.** `scripts/publish/package-contents-approved.txt`
  names the previous release (`baseline: <tag>`) and lists every file that is meant to appear in
  or disappear from a package since then. Anything else that differs stops the release. After a
  release is published, set `baseline:` to its tag and empty the list
  (`INSTALLER_SMOKE_TEST.md`, "Package contents").
- **The previous release's fixture set must be merged first.** Every release run ends with a branch
  `release-fixtures/<tag>` that waits for a pull request. Until it is merged, and the new tag is on a
  commit that has it, `prove-commit` refuses.
- **A change in behaviour needs an approved entry.** `scripts/publish/differential-approved.json`
  names the previous release (`baseline`) and holds one entry for each difference the new build is
  meant to show against it: where, the old value, the new value, why, and the pull request. The
  "Windows x64 installer smoke" lane runs the comparison as a draft on every `develop` commit and
  uploads `proposed-entries.json`, an entry for each difference that has none yet; read that list
  before tagging, add the intended ones in a reviewed pull request, and fix the rest. The reviewer
  of that pull request is the person who decides that a difference is intended: read `why`, and
  check `ref`. After a release is published, set `baseline` to its tag and empty the list
  (`INSTALLER_SMOKE_TEST.md`, "Differential run").
- **`publish=false` is a rehearsal.** `prove-commit` reports what it would decide without
  starting or blocking anything, and the four test jobs and the fixture capture run on the unpublished build.

### When a release run fails

- The draft was never public: users and the in-app updater have not seen it.
- **Do not publish the draft by hand.** A draft that exists after a failed run holds files that
  were not proven or did not pass their tests. Fix the cause and run the workflow again (same tag
  if the commit was fine and the failure was the environment, a new tag on a new commit
  otherwise), or delete the draft.
- The run summary of `prove-commit` has a table with one row per lane and a "what to do" column.

### What the gates do not cover

- **One release at a time.** Each package's file list is compared with the newest published
  release at the time `verify-shipped` runs. Two tags released at the same moment are both
  compared with the same older release. Finish one release before starting the next.
- **The mobile texture-guard smoke is not proof.** That job is advisory: its scenario step is
  masked, so the job is green when the scenario fails. The gate lists it as optional and does
  not read it. Until the lane is made blocking, the dynamic-texture crash class is not gated
  by a release.
- **A draft beyond the newest 100 releases is not found.** The publish step looks for the
  draft among the 100 newest releases. A draft just made by the same run is always there.
- **`Linear live smoke` passes without its sandbox key.** The lane exits green when the
  `LINEAR_TEST_API_KEY` secret is absent, and the gate reads a green job as a pass. Before a
  release, open the lane's log for the tagged commit and check that it talked to Linear.
- **The fuzz lane counts only when dispatched or scheduled.** On a pull request its fuzz step
  cannot fail the job, so `release-gate.json` names the events that prove it (`proof_events`).
  A lane that gains such a step needs the same entry.
- **Draft files are compared, then published.** `publish` checks the draft's files against the
  tested ones and then makes that same release (by id) public. Someone with write access who
  replaces a file between the two steps is not detected; do not edit a draft while a run is going.
- **The previous release's installer runs in CI.** To compare installed file lists, the
  installer lane and `verify-shipped` download the newest published installer (checked against the
  digest, or failing that the size, GitHub reports for it) and run it. Whoever can replace a published release file
  can therefore run code in those jobs. They hold a read-only token and no signing credential.
- **The upgrade check starts from what the old builds can create.** The builds up
  to 0.7.0 have no command that keeps a draft, so only a later release brings one into its row; the
  downgrade row has one already. The matrix fails when a build offers a `draft.*` command it does
  not use, so that this is noticed. Queued field edits, comments and transitions are not created either: the published
  builds queue only ticket creations from the command endpoint.
- **The upgrade check runs old installers too.** `verify-upgrade` downloads and runs up to three
  published installers (checked as above), with a read-only token and no signing credential.
- **An upgrade difference that is intended is written in the script.** `EXPECTED_DIFFERENCES` in
  `scripts/publish/upgrade-matrix.py` accepts a known difference in the data compared item by item
  (tickets, views, panes, settings, queued rows, files). Any other check (the layout version
  stamp, the docked windows, the focused pane) is accepted by changing that check. Both are code
  changes, reviewed like any other. There is no option that skips a release. One difference needs no
  entry: after a downgrade, a setting the older release does not list on its own data is noted instead
  of compared. It must still be in the settings file, and have its value once the candidate is back.
- **A published release's known defect is accepted for that release only.** v0.6.9 and v0.7.0 can
  end in `std::terminate` when they quit with two panes while the tracker is out of reach (#2282, fixed since).
  The downgrade row has to run such a build, so `KNOWN_EXIT_DEFECTS` in the script accepts exactly
  that exit code, from that release, in a session that ran with the tracker out of reach, and only if the build was still running when
  it was asked to quit; the data is still checked afterwards. It never applies to the build being released: a candidate that
  ends this way fails. An entry needs the issue that records the defect.
- **The differential run runs the previous installer too**, with a read-only token and no signing
  credential, and it compares one tracker: Jira. What else it leaves out is listed in
  `INSTALLER_SMOKE_TEST.md`, "What it does not cover".
- **Release escapes are found by what issues say.** The gate reads the title and the body of
  an issue, not its comments, and counts a version only when it is written out (`0.7.0`,
  `v0.7.0`). A regression reported without a version number, in a comment, or outside GitHub is
  not seen until someone writes its record. Pull requests are not read. An issue that has a
record is not read again for the versions it names; only its being open again while the record
is `closed` is noticed. Closed issues are read from
  `release_escapes.closed_since` in `release-gate.json` on (2026-08-05, the day v0.6.9 was
  published); an issue closed as "not planned" or as a duplicate is not counted and is named in
  the run summary. The test a record names is proven to exist and to be run by a lane, by reading
  the sources; that it fails on the defect is judged by the review of the record. Promotion
  (`release-promote.yml`) does not read the ledger: it promotes files that are already public,
  and its own check on issues that name the version stays as it is.
- **Raise `--min-releases` after a release.** `verify-upgrade` asks for the three newest published
  releases and fails when it finds fewer than `--min-releases` (2 today: v0.7.0 and v0.6.9 are all
  that exist). Once a third release is published, set it to 3 in `release.yml` and in
  `scripts/publish/release-workflow-lint.py`, so that a release list that comes back short cannot
  pass. The two change together: the lint pins the line twice (`PINNED_LINES` and `MATRIX_STEP_RUN`)
  and fails on a floor it does not name. A fork with fewer published releases than the floor cannot
  pass `verify-upgrade` until it lowers both to the number it has.
- **A repository with no published release cannot publish through this workflow.** The package
  comparison needs a previous release and nothing waives it. A fork's first release has to be
  published by hand, once.

### Staged exposure

Release gate R8. A release reaches users in two steps, so that a defect the gates missed meets the
users who asked for early builds before it meets everyone.

**Step 1: publication, as a prerelease.** The `publish` job of `release.yml` sets the prerelease
flag on every release it makes public. The in-app updater offers a prerelease only to a user who
switched on "include prereleases". The `prerelease` input is no longer needed and changes nothing.

A full release at once needs the input `allow_full_release` on a manual run: the reason, one
sentence of 15 to 500 characters. It is recorded in the run summary with who asked. Empty keeps the
prerelease. Anything that is not a sentence fails the run before the build starts, and a tag push
has no inputs, so a tag push always makes a prerelease. Use it for a fix that every user needs now.

Two more refusals at publication, both in `release-gate.py exposure`:

- A tag that a run of the release workflow already made public is not published again. This holds
  also after the release was made a draft again or deleted (see "Withdrawing" below), and for a
  re-run of the very run that published it: "Re-run all jobs" on that run is refused in
  `prove-commit`, before anything is built.
- The version must be above every public release. The updater judges only the newest entry of the
  list, so a lower version published later would hide the newer one or never be offered.

**Step 2: promotion, by hand.** Start the workflow "Promote a prerelease" (`release-promote.yml`)
from the default branch with the tag. It is a dry run unless `dry_run` is switched off: a dry run
makes every check and changes nothing.

```bash
gh workflow run release-promote.yml --ref develop -f tag=v1.2.3                   # dry run
gh workflow run release-promote.yml --ref develop -f tag=v1.2.3 -f dry_run=false  # promote
```

It builds nothing and uploads nothing. It changes the prerelease flag of the one release, selected
by its id, and reads the release back; if anything else about it differs afterwards, the flag is
set back and the run fails. Before the change it refuses unless all of this holds
(`release-gate.py promote`):

| Check | Why |
|---|---|
| One release exists for the tag, it is public and still a prerelease | A draft was never offered to anyone; a full release has nothing to promote |
| No public release has the same or a higher version | A superseded prerelease is not the one to promote; promote the newest or publish a fix |
| Exactly one run of the release workflow made it public, for the commit the tag points at now | A release published by hand passed no gate; a moved tag names other source |
| No file was added or changed after that run finished | The files users get are the ones the gates tested |
| The files are the ones `SHA256SUMS.txt` lists, by name and SHA-256 (the comparison of `assets-match`) | Same reason; the list itself is covered by the row above |
| Each listed file carries build provenance from `release.yml` at that tag and commit | The file was built by the release workflow, from that source |
| It has been public for `staged_exposure.minimum_days` (7) | Time for a regression to be met and reported |
| No open issue names the version (next paragraph) | A reported regression stops the promotion |
| No issue filed by a scheduled lane is open (the R7 check of `prove-commit`) | A known finding stops a release at both steps |
| The release has notes | Builds up to 0.7.0 fail their update check on a release without notes |

Three rows have a waiver each, an input that takes the reason (15 to 500 characters, recorded in
the run summary): the minimum age (`allow_early_promotion`), the open issues that name the version
(`allow_open_regressions`) and the open lane findings (`allow_open_findings`). The two about issues must name every issue they waive as `#N`; an issue
opened after the reason was written is not covered by it. Nothing waives the other rows.

**What counts as a regression report.** An open issue (not a pull request) whose title or body
names the version as a whole word, with or without the `v` (`1.2.3`, `v1.2.3`, `1.2.3.0`; not
`11.2.3`, not `1.2.30`), and that has none of the labels `enhancement`, `question`,
`documentation`, `invalid`. No label is required: an issue a user files arrives without one. Both
lists are in `scripts/publish/release-gate.json` (`staged_exposure`). Limits, stated plainly:

- Comments are not read. A regression reported as a comment on an older issue does not stop the
  promotion; give it an issue of its own or name the version in the issue's title.
- A report that does not name the version is not counted. The run's summary lists every open issue
  created since the release became public that the rule did not count, so the person promoting
  reads them. The check is a floor under that reading, not a replacement for it.
- An issue that names the version for another reason (a question that quotes it) stops the
  promotion until it is closed, labelled, or waived by number. That is the intended direction.

**One prerelease at a time.** The updater reads the ten newest releases and judges the first one a
user may see. Promote or withdraw a prerelease before publishing the next version; publication
refuses a version that is not above every public release, and promotion refuses a prerelease that
a higher public release has overtaken.

**The previous installer stays available.** Nothing in the release procedure deletes or replaces
a public release or one of its files, and `release-workflow-lint.py` fails the pull request that
would add such a step (`gh release delete`, `delete-asset`, a `DELETE` on a release, one more
`--clobber`, a release change outside the two release workflows). `release-github.sh --clobber`
replaces files only on a draft. Promotion compares every other public release before and after
its one change. A user whom an update failed installs the previous release's installer over it;
the upgrade matrix runs exactly that with real installers, for each published release it covers
(`upgrade-matrix.py`, rows "back to ... after the upgrade delivered its queue" and "back to ...,
queue there, upgrade again").

**Withdrawing a bad prerelease, by hand.** No workflow does this.

1. Make the release a draft again: `gh release edit v1.2.3 --draft` (or the releases page). Its
   files and notes are kept, and it leaves the list the updater reads. Do not delete it and do not
   delete the tag: the record of what was shipped stays.
2. What users see. A user without prerelease updates never saw it. A user on the prerelease
   channel who has not updated is no longer offered it. A user who already installed it stays on
   it: the updater never offers a lower version, so nothing takes them back automatically. They
   can install the previous release's installer by hand (see the row above and the limit below).
3. The fix goes out as a higher version, through the whole procedure. The withdrawn tag cannot be
   published again, and a re-tagged commit under the same version would not be offered to the
   users who have the withdrawn build.
4. Merge the branch `release-fixtures/<tag>` that the withdrawn release's run pushed, all the
   same. Users installed that build, so its data format is on their disks; the stored set is what
   keeps later releases reading it. A stored set is never removed, and a set whose release is no
   longer listed blocks nothing.
5. Do not set the differential baseline to a withdrawn release, and do not raise the upgrade
   matrix's `--min-releases` for it: both count published releases, and a draft is not one.

**Tags on older commits.** A tag push runs the workflow as it is at the tag. A commit from before
this gate has the old `publish` job and would publish a full release. Tag only commits that
contain this change; for an older line, branch from it and bring the release workflow forward
first. A manual publishing run must be started from the tag, so it runs the tag's own copy of the
workflow too and behaves like the tag push: nothing in this gate stops it. Only a run started from
a newer ref fails at `prove-commit` (the old tag's tree has no `release-gate.py exposure`), and
that ref is refused for publishing anyway.

**A publication whose last step failed.** If the `publish` job fails after GitHub has already made
the release public (the answer to its one change was lost), the release is public and no run
counts as having published it. That version can then be neither published again (`exposure`
refuses a version that is not above every public release) nor promoted (no publishing run is
found). Withdraw it as above if it must not stay, and ship the next version.

**By hand.** `release-github.sh --publish` without `--draft` creates a public release directly,
with no gate and no prerelease flag unless `--prerelease` is passed. The workflow always passes
`--draft`. A release made that way cannot be promoted (no publishing run is found for it).

**What this proves and what it does not.** Proven by tests against a stand-in for the GitHub API
(`tests/bats/release_promote.bats`, `tests/fixtures/release-gate/fake-gh-promote.py`): each
refusal above, each waiver, that a dry run changes nothing, that the one write is the flag of the
one release, and that the workflows cannot lose these lines unnoticed
(`tests/bats/release_workflow_shape.bats`). Not proven until the first real release goes through
it: the two workflows on GitHub itself, `gh attestation verify` against a real attestation (the
releases up to 0.7.0 have none), and the timestamps GitHub reports for a real asset. Run the
promotion as a dry run first. Not covered at all: how many users are on the prerelease channel
(with none, the waiting period observes nothing), and reports that reach the owner outside the
issue list.

### Release escapes

Release gate R9. A defect that reached users in a published version must leave a test behind that
fails on it, and the release after it is refused until that test is named. The records are in
[`tests/release-escapes/`](../../tests/release-escapes/README.md), one file per issue.

**What makes an issue a release escape.** The rule of a regression report under
[Staged exposure](#staged-exposure): an issue (not a pull request) whose title or body names a
published version as a whole word, with none of the labels `enhancement`, `question`,
`documentation`, `invalid`. Here it is read for every published version except the one being
released, and for closed issues too: a regression that was fixed still owes its test. A version
counts as published when it has a public release or a fixture set under
`tests/fixtures/releases/`, so a release that was withdrawn still counts.

**What to do with a regression report.**

1. Fix the defect as usual. The fix carries a test that fails without it.
2. Add `tests/release-escapes/<issue>.json`: the versions, what escaped, the root cause as far as
   the code or the issue shows it (otherwise `not established`), the release gate that should
   have caught it (`R1` to `R8`, or `none`), and the test: file and name. State `closed`.
3. If the fix is not there yet, add the record with state `open` and the reason. The next
   release is refused until it is closed.
4. If no test can fail on it, or the issue names a version without being a defect of that
   version (a question, a request, a report against a build that was never published), a person
   sets `no-test-possible` or `not-an-escape` with the reason, their login and the date. A
   mislabelled request is settled more simply by its label, or by closing it as "not planned".
5. If the gate named in the record exists and missed it, the record's pull request also says
   what changes in that gate. A record with `gate` set to `none` is a gap in the contract; it is
   listed in [`TESTING_INFRA_AUDIT.md`](../../docs/audits/TESTING_INFRA_AUDIT.md) § 6.
6. A vulnerability goes through [`SECURITY.md`](../../SECURITY.md), and nothing about it is
   written into a record, a pull request or an issue. Its record is the private form: a
   reference and a state, added with the fix or when the advisory is published; `closed` there is
   the word of the person named in it, since the test may not be nameable in public. If it was
   reported in a public issue, do not write that issue's record: move the report to a private
   advisory and close the issue as "not planned"
   ([README](../../tests/release-escapes/README.md#a-security-escape)).

`python3 scripts/publish/release-gate.py escapes --repo <owner>/<name>` lists what a release
would be refused for today, without starting anything. `python3 scripts/publish/release-escapes.py
report` prints the records.

**What refuses a release.**

| Found | Waived by `allow_owed_escapes` |
|---|---|
| An issue names a published version and has no record | yes, when the reason names it as `#N` |
| A record is `open` | yes, the same way (a private record by its file name, `private-1`) |
| An issue is open again while its record is `closed` | yes, the same way |
| A record is malformed, or a test it names is gone, renamed, can skip, or is not run by a lane the release reads | no: fix the record or put the test back |
| The issues or the releases cannot be read | no: the run ends "could not decide" (exit code 3) |

`allow_owed_escapes` is the waiver of this gate. The override of the whole commit proof,
`allow_unproven_commit` ([Overriding the commit proof](#overriding-the-commit-proof)), is above
it as it is above every check of `prove-commit`: such a run lists everything in the table, the
last two rows included, records who asked and why, and refuses nothing.

**Issues a scheduled lane filed** (gate R7: the lanes' author and one of the lanes' titles) are
not counted here, open or closed. Their text is a log, and a version in a log is not a report
against that version. While one is open it refuses the release by R7's rule.

**More than a hundred owed.** A report lists the first hundred and counts the rest;
`release-gate.py escapes` lists all. A reason of 500 characters cannot name that many, so settle
them in bulk first: a request or a question by its label, what is not a report by closing it as
"not planned".

**Releasing with an escape owed.** Start the run by hand with `allow_owed_escapes` set to the
reason: one sentence of 15 to 500 characters that names every owed issue as `#N`. A reason that
leaves one out waives none, so an escape reported after the reason was written is not covered.
The run summary records who asked, the reason and each issue. A tag push has no inputs and
cannot waive. The ledger that is read is the one in the tagged commit.

**Keeping `closed_since` current.** The list of closed issues that GitHub returns holds pull
requests too, and everything closed earlier that was touched since: about 1,500 entries from
2026-08-05 to the end of 2026. The gate reads at most 5,000 (and at most 5,000 open ones).
Beyond that it ends "could not decide" and says so; it never decides on a list that was cut. Before then, move
`release_escapes.closed_since` in `release-gate.json` forward to a day before which every closed
issue that names a published version has its record (`release-gate.py escapes` shows none owed).
Records stay in force whatever the date is. An issue closed before the date and edited afterwards
to name a version is no longer found.

**Each run summary lists**, whether it refuses or not: the records in state `no-test-possible`
and `not-an-escape` with who decided, every record whose root cause is `not established`, the
private records by reference, and the issues that were not counted because of how they were
closed.

**On every pull request** `release-escapes.py check --base origin/develop` runs in the lane
"Agentic self-tests (bats)" (`tests/bats/release_escapes.bats`): a pull request that deletes or
renames a recorded test, makes it skippable, takes it out of its lane, deletes a record or
removes a test from one fails there, long before a release. That workflow is one the release
reads but does not require: a red run on the tagged commit refuses, a missing run does not.
`prove-commit` therefore runs the same proof itself.

### Overriding the commit proof

A manual run can fill in `allow_unproven_commit` with the reason for the override: one sentence
of 15 to 500 characters saying why the release cannot wait. Empty (or `false`) keeps the gate.
Anything that is not a sentence, such as `true`, `yes` or `n/a`, fails the run: it records no
reason.
`prove-commit` then still reads and prints every lane, records in the run summary who asked for
the override, the reason and what was unproven, and lets the build start. Use it for a release
that cannot wait for a lane that is broken for a reason unrelated to the product (a runner image, an expired sandbox key). It does not exist on a tag
push, and it does not skip `verify-shipped`, `verify-release-tests`, `verify-upgrade`, `verify-differential` or `capture-fixtures`: nothing
skips those. The refusal while an earlier release has no fixture set stays too: merge its `release-fixtures/<tag>`
branch and tag a commit that has it.
The override covers the release escapes of gate R9 as well: owed records, a recorded test that is
gone and a list that could not be read are printed in the run summary and do not refuse. To
release with an escape owed and every other check kept, use `allow_owed_escapes` instead.

It picks the signing identity itself: **Azure Trusted Signing** when the
`SMATCHET_TRUSTED_SIGNING_*` repository *variables* are configured, otherwise the
PFX secret. A manual dispatch can force either with the `signing_method` input
(`auto` / `trusted-signing` / `pfx`). A repo with only the PFX secret set keeps
behaving exactly as before.

### Trusted Signing in CI

Repository **variables** (Settings → Secrets and variables → Actions →
Variables) — these are not secrets:

- `SMATCHET_TRUSTED_SIGNING_ENDPOINT` — e.g. `https://eus.codesigning.azure.net`
  (its presence is also what switches `signing_method: auto` over)
- `SMATCHET_TRUSTED_SIGNING_ACCOUNT` — code signing account name
- `SMATCHET_TRUSTED_SIGNING_PROFILE` — certificate profile name

Repository **secrets** — an Entra service principal holding the
`Trusted Signing Certificate Profile Signer` role on that profile:

- `AZURE_TENANT_ID`
- `AZURE_CLIENT_ID`
- `AZURE_CLIENT_SECRET`

[`setup-trusted-signing-sp.sh`](setup-trusted-signing-sp.sh) creates that
service principal and both role assignments, then prints all six values (and
the `gh variable set` / `gh secret set` lines for them):

```bash
az login
bash scripts/publish/setup-trusted-signing-sp.sh \
  --resource-group <rg> --account <signing-account> --profile <certificate-profile>
```

It refuses to touch anything if the account or profile name doesn't resolve, so
a typo can't strand an app registration with a live secret. The client secret is
printed once and cannot be retrieved again — run it in a terminal you're
watching, not into a shared log. Two role scopes matter and the script gets them
right: **Signer on the certificate profile**, **Reader on the account**. Reader
scoped to the profile alone authenticates and then fails at profile lookup with
an opaque signtool error.

The workflow downloads the provider package by pinned version and SHA-256,
writes `metadata.json` into `RUNNER_TEMP`, and exposes the `AZURE_*` credentials
only to the step that builds and signs (the setup step that fetches the package
sees only whether each secret is set). Missing configuration fails the run
before the build starts, not at the first signature.

A client secret rather than federated OIDC is deliberate: the release job builds
for up to an hour before it signs anything, and a GitHub OIDC token minted at the
start of the job has long expired by then.

### PFX in CI

The PFX path reads the certificate from two repository secrets instead of a file
on disk:

- `SMATCHET_SIGN_PFX_BASE64` — the signing PFX, base64-encoded:

  ```powershell
  [Convert]::ToBase64String([IO.File]::ReadAllBytes('C:\secure\smatchet-signing.pfx')) |
    Set-Clipboard
  ```

  Paste the clipboard contents as the secret value.

- `SMATCHET_SIGN_PFX_PASSWORD` — the PFX passphrase.

The workflow decodes the secret to a temp file for the duration of the job
and deletes it in an `always()` cleanup step. To dry-run the pipeline
without publishing (e.g. to validate a cert rotation), dispatch the workflow
manually with `publish=false`.

### Bootstrap: publishing before a certificate exists

A tag push always requires signing. If you need to publish a release before
obtaining a code-signing certificate, dispatch the workflow manually with
`sign=false`, `publish=true`, **and** `allow_unsigned_publish=true` — all three
are required, so an unsigned publish can never happen by accident.

Understand what you are shipping:

- users get a Windows SmartScreen warning on every download and install
- **the in-app updater will refuse the unsigned installer** — it runs
  `WinVerifyTrust` and will not launch a build whose signature does not chain to
  a trusted root, so clients cannot auto-update *to* an unsigned release

Treat this as a one-time bootstrap (e.g. to establish a download page) and mark
the release as a prerelease. Sign every subsequent release.

## Keep the signer subject the same

The in-app updater installs an update only when the installer's certificate subject is identical to the subject of the application that is running. This stops an installer signed by someone else's valid certificate. It also means the subject is part of the update contract:

- **Do not switch credentials casually.** A PFX certificate and an Azure Trusted Signing profile have different subjects unless they were issued for exactly the same identity. The `auto` signing method in the release workflow switches to Trusted Signing as soon as the `SMATCHET_TRUSTED_SIGNING_*` variables exist, so set them only when you mean to change.
- **A renewal can change the subject** when the organization name or address on the certificate changes. Compare the new subject with the previous release before publishing: `(Get-AuthenticodeSignature .\Smatchet.exe).SignerCertificate.Subject`, run once on the installed copy of the previous release and once on the newly built `Smatchet.exe`. The two lines must be identical.
- **If the subject must change**, installed copies refuse the next update with "not signed by the publisher of this application" and tell the user to download it from the releases page. That is the intended behaviour, and it is a one-time manual update for every user. Say so in the release notes, with the new subject, so that the people who follow [`docs/security/VERIFYING_RELEASES.md`](../../docs/security/VERIFYING_RELEASES.md) and compare the subject with the one they recorded know the change is intended.

## Notes

- The release script requires exactly one certificate selector: `--signing-certificate-path`, `--signing-certificate-thumbprint`, `--signing-certificate-subject`, or `--signing-trusted-signing-dlib` (which additionally requires `--signing-trusted-signing-metadata`).
- ZIP files are not Authenticode-signed; the signed binaries live inside the portable ZIP and installer.
- For production distribution, use Azure Trusted Signing or a real OV/EV code-signing certificate. A self-signed certificate is fine only for local pipeline validation.
- The in-app updater (`AttachmentAppUpdateService::DownloadAndLaunchInstallerUpdate`) runs
  `WinVerifyTrust` on the downloaded installer and refuses to launch it unless the signature
  chains to a trusted root and, when the running application's own signature verifies, names the
  same publisher. Nothing switches these checks off. To validate the update pipeline with a self-signed
  certificate, use a disposable test machine: import your test root into its trusted-root store,
  sign both the installed application and the installer with that certificate, and remove the root
  afterwards. Never do this on a machine in normal use: it would trust anything signed with that key.
