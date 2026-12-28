# Plan — Release gate R3: upgrade matrix against published releases
<!-- plan-date: 2026-12-26 -->

> **Slug**: `release-gate-r3-upgrade-matrix` (matches this file's basename without `.md`).
>
> **Status**: `shipped`

<!-- index-summary: Release gate R3 — install each published release, create data with its own CLI, upgrade with the candidate installer, assert the data, the queue replay and the layout; uninstall; one downgrade. -->

## Context

[`docs/audits/TESTING_INFRA_AUDIT.md`](../../audits/TESTING_INFRA_AUDIT.md) finding 17: no test installs an old version and upgrades it. § 6.3 names the gate:

> **R3. Upgrade matrix.** For each of the last N releases: download it, install it, create data through the CLI (config, layouts, cache, an offline queue with pending writes, drafts), upgrade with the new installer, then assert that the data is intact, the queue replays and the layout loads. Also run the uninstaller, and one downgrade.

R1 and R2 merged as PR #3371. `scripts/publish/test-installer-smoke.sh` already "upgrades", but it installs the candidate over itself with no user data. Two facts found while planning make a real old-to-new run worth having:

- v0.6.9 and v0.7.0 open `Smatchet_LocalCache.sqlite` relative to the working directory. Started from the Start Menu shortcut, that is the install directory. The current build keeps the cache in `%LOCALAPPDATA%\Smatchet` and imports an old one from the working directory, the exe directory or the shared directory. No test runs that import against a file an old build wrote.
- The current build re-keys every cache and queue row from the tracker kind (`Jira`) to a site-qualified key, once, on first open. No test runs that against rows an old build queued.

After this lands: a release stays a draft unless, for every release in the matrix, data created by that release's own build survives the candidate installer, the queued writes replay with the requests the old build would have sent, the layout is not reset, the uninstaller removes the program and leaves the data, and one downgrade loses nothing.

## Approach

One script, `scripts/publish/upgrade-matrix.py`, runs the matrix and never builds. Callers hand it the candidate installer. It lists the published releases, downloads each installer (digest-checked, through the existing `package-contents.py`), and runs one **row** per release on the machine's real per-user install location (`%LOCALAPPDATA%\Programs\Smatchet`) and real user-data directory (`%LOCALAPPDATA%\Smatchet`), with the working directory the Start Menu shortcut gives. It deliberately does **not** set `SMATCHET_USER_DATA`: that override turns off the legacy cache import, which is the upgrade path under test. Because it wipes those directories, it refuses to start unless `--disposable-machine` is passed (the workflows pass it; a developer's profile is never touched by accident).

The backend is a recording Jira stand-in on `127.0.0.1` (`scripts/publish/lib/recording_jira.py`, standard library, runs in the driver process). All three builds accept plain http to a loopback Jira host, so the builds send real HTTP and every request is recorded. The Linear file fixture R4 uses is read-only: a queued create can never be replayed against it, so it cannot show "the queue replays with the same requests". No real tracker, token or user data is involved: the token is the literal `upgrade-matrix-fixture-token` and the email is `fixture@example.invalid`.

Each build is driven as R4 drives it: one hidden instance (`--ephemeral --mcp-port N`) per session, commands over its local endpoint, `app.quit`, exit code 0 required (one exception, for two published builds only: `KNOWN_EXIT_DEFECTS` under § Deviations). The `Instance` class, `unwrap_result`, `items_of`, `sha256_file`, `read_json` and `write_json` are imported from R4's `scripts/publish/capture-release-fixtures.py`, not copied; this PR was stacked on #3406 until that merged to `develop` (9db265bbf).

**An upgrade row** (old release `T`, candidate `C`):

1. Clean machine state (uninstall any Smatchet through its own uninstaller, remove the install and user-data directories). Fetch and install `T` silently. Assert the exe, `unins000.exe` and the per-user uninstall key.
2. *Setup session* (`T`): `config.set` `readOnlyMode=false`, `trackerType=Jira`, `domain=http://127.0.0.1:<port>`, `email`, `logMinLevel=debug`. These need a restart, so quit.
3. *Sync session* (`T`), backend up: wait until `tickets.list_active` lists the backend's issues, take the backend down, queue a **control create** (`ticket.create offline=true`), quit. *Data session* (`T`), backend up again: the build replays the control create at its first replay tick, and the recorded `POST /rest/api/3/issue` is what `T` sends for a queued create (a build's next tick after a failed or empty one is 30 to 300 seconds away and `offline.replay_now` does not shorten it, so the replay is always the first tick of a fresh session). `pane.new`, wait until the new pane has the focus, then `view.create` (name, JQL): the new view becomes the active one and the focused pane follows it, so the new pane ends on the new view and `main` keeps the default view (no `pane.rename`: a renamed tab is a session-only label by design). Then take the backend **down** (the listening socket is closed, so a request is refused before it is sent) and queue two more creates, one with non-ASCII text. Read back everything through the CLI (tickets with `tickets.list_active`, views, panes, `config.get`, `offline.list_pending`), quit, and snapshot the files: hashes of every user-data file, every row of every `pending_*` table, the ticket rows, `layout_schema_version`, the docked windows in `imgui.ini`.
4. Install `C` over it, silently. Assert the install is `C` (exe hash changed; version when the caller names one).
5. *Offline session* (`C`), backend still down. This is the intact check, and it runs offline on purpose so that it reads the migrated cache and not a fresh download: `app.version`; tickets equal (id, summary, status); views equal (id, name, JQL, fields); panes equal (id, title, view, focus); every `config.get` key the old build reported still has its value; `offline.list_pending` lists the same creates with equal payloads. After quit: every pending row is still there with the same id, payload and creation time; no row moved to a `_dead` table; all rows carry the one backend key the candidate uses; `layout_schema_version` is unchanged; every window docked before is still docked; the log has no layout-reset line.
6. *Replay session* (`C`), backend up: the build replays at its first tick; wait until the tracker has received one create per queued row and the queue is empty. The recorded writes must be exactly one `POST /rest/api/3/issue` per queued row, in queue order, each equal to the control request with only the summary replaced. No dead rows. The created issues are listed after the sync.
7. Uninstall with `C`'s uninstaller. Must remove: the exe, `unins000.exe`, the uninstall key, the Start Menu shortcut, and every file an installer wrote except `Scripts\*.lua` (kept by design since 0.7.x, see `SmatchetStandalone.iss`; in a row that starts at 0.6.9 or older the uninstaller still removes the scripts that release installed, edited or not, which is Issue #3449 and a named exception in the script until it is fixed). Must leave, byte for byte: every file under `%LOCALAPPDATA%\Smatchet`, and a legacy cache file an old build left in the install directory.

**The downgrade row** (candidate `C`, then the latest published release `T`): steps 1 to 3 with `C` creating the data, then `T`'s installer over it. What `T` must do with data `C` touched: start, answer commands and exit 0 offline and online (v0.6.9 and v0.7.0 may end with their known exit defect offline, see `KNOWN_EXIT_DEFECTS`); list the same views and panes and report the same config values (it reads those files); list the backend's tickets once it has synced; and destroy nothing: every user-data file `C` wrote still exists, and every pending row is unchanged in the cache database `C` used. Whether `T` sees `C`'s queue depends on the pair: a `T` that keeps its cache elsewhere (v0.7.0 under the current code) sends nothing, and a `T` that shares the cache file (v0.6.9 under v0.7.0, and every pair from the next release on) may deliver it. Both are right. What `T` sends must be a queued create, sent once and equal to the control request, and exactly the creates it did not send must still be queued, unchanged. The row then installs `C` again and asserts what a user who rolls back and forward gets: the full intact check against the data without the delivered creates, and the rest of the queue replays as in step 6.

**Which releases, and N.** N = 3: the newest three published, non-draft releases other than the candidate tag, prereleases included (R8 will ship them to users). Only v0.7.0 and v0.6.9 exist today, so the matrix is both. A row costs two silent installs, an uninstall and four to seven app sessions; the estimate is 5 to 8 minutes per row, so N = 3 plus the downgrade fits a 60-minute job beside `verify-shipped` (90) and well inside `verify-release-tests` (240), which bounds the release. The first run's timings go into § Verification (actual), and N is revisited there. The `baseline:` tag of `package-contents-approved.txt` must be in the matrix, and on a publishing run (`--expect-latest`) it must be the newest row. The caller also passes `--min-releases` (2 today, to be raised to 3 after the next release): fewer releases found is a failure, so a truncated release list fails instead of shrinking the matrix.

**Fail closed.** A release that cannot be listed, downloaded, digest-checked or installed, a build that cannot create the data, a session that does not exit 0 (but for the known exit defect of v0.6.9 and v0.7.0), a row that did not run: each is a failed row and exit 1. There is no skip flag and no exclusion list. A release that can truly no longer be installed is the owner's reviewed decision to change N. Every assertion of a row runs and is reported, up to a failed prerequisite (a build that does not install or start ends its row there; the report then holds the assertions reached, and the row counts as failed and unfinished) (a JSON report plus logs, recorded requests and file snapshots, uploaded as an artifact); the row fails if any failed. A difference between versions that is intended is listed in the script's `EXPECTED_DIFFERENCES` table with its reason: a reviewed code change, never a flag.

**Drafts.** No published release has a draft store and no build, the current one included, has a command that writes a draft, so drafts cannot be created "through the CLI" today. The matrix does not hand-write a drafts file. It carries a tripwire instead: it reads each build's command list (`GET /mcp/tools/list`), and a build that offers a `draft.*` command fails its row with "this build can create drafts; add them to the data set". The gap is recorded under § Out of scope.

**Wiring.** `release.yml` gains job `verify-upgrade` (Windows, `needs: [prove-commit, release]`, no `if`), and `publish` needs it. `build-and-test.yml`'s "Windows x64 installer smoke" lane runs the same script on the installer it just built, on develop pushes and on dispatch: that is where the candidate path is proven from a branch. The lane is skipped when the workflow's change filter finds no code change or an Android-only one (a docs-only tip, for example), so not every develop commit runs it; a dispatch with `full_run=true` runs it whatever the tip changed. A new workflow, `release-upgrade-matrix.yml`, runs the script on pull requests that touch it, with the latest published installer standing in as the candidate (no build): the old-build side of the matrix is exercised at review time.

## Interface contracts

N/A for product interfaces — no C++, command, MCP, config or cache format changes. Script contracts added:

- `package-contents.py releases --repo <owner/name> [--candidate-tag <tag>] --count <n>`: prints up to `n` tags, newest first, one per line; exit 1 when none. `latest_published_tag` is rewritten on the same helper.
- `upgrade-matrix.py run --candidate-installer <setup.exe> --repo <owner/name> --work <dir> --releases <n> --min-releases <m> --disposable-machine [--candidate-tag <tag>] [--candidate-version <v>] [--baseline-tag <tag>] [--expect-latest] [--renderer dx12]`. Exit 0 every row passed · 1 a row failed or did not run · 2 bad usage.
- `release.yml`: job id `verify-upgrade`; `publish.needs` gains it.

## Files to modify

1. `scripts/publish/upgrade-matrix.py` (new) — the matrix driver: rows, sessions, snapshots, assertions, report.
2. `scripts/publish/lib/recording_jira.py` (new) — the loopback Jira stand-in: serves reads, records every request, `up` / `down` switch.
3. `scripts/publish/package-contents.py` — `releases` subcommand; `latest_published_tag` shares its helper.
4. `.github/workflows/release.yml` — job `verify-upgrade`; `publish` needs it; header comment.
5. `scripts/publish/release-workflow-lint.py` — `verify-upgrade` is a gate job that always runs; its script call and `--releases 3` are pinned lines.
6. `.github/workflows/build-and-test.yml` — the installer lane runs the matrix on its own installer.
7. `.github/workflows/release-upgrade-matrix.yml` (new) — pull-request and dispatch self-check with published installers.
8. `scripts/publish/release-gate.json` — classify the new workflow.
9. `.github/workflows/all-checks-green.yml` — name the new workflow (it runs on pull requests).
10. `tests/bats/release_upgrade_matrix.bats` (new) — the driver against stub installers and a stub app; one weakening case per assertion.
11. `tests/support/upgrade_matrix_stub.py` (new) — the stub installer, app and uninstaller those cases run.
12. `scripts/dev/test-release-upgrade-matrix-bats.sh` (new) — bats wrapper.
13. `tests/bats/release_workflow_shape.bats` — weakening cases for the new job.
14. `tests/bats/release_package_diff.bats` — `releases` cases.
15. `scripts/publish/SIGNING.md` — "What a release run checks" gains R3.
16. `scripts/publish/INSTALLER_SMOKE_TEST.md` — points at the matrix.
17. `docs/plans/INDEX.md` — regenerated.

## Existing utilities reused

- `Instance`, `unwrap_result`, `items_of`, `sha256_file`, `read_json`, `write_json` — `scripts/publish/capture-release-fixtures.py` (R4, PR #3406): starting and driving a released build.
- `cmd_fetch` — `scripts/publish/package-contents.py`: downloads a release's installer and checks GitHub's digest.
- `package-contents.py baseline` — the committed name of the latest published release.
- The uninstall sequence of `scripts/publish/test-installer-smoke.sh` (read `UninstallString`, wait for the key, wait for the second-phase copy) — reimplemented in Python against `winreg`, because the driver is Python; the shell version stays for the smoke test. Not a C++ clone, and the two differ in language; noted for the reviewer.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted or split.

## UX Pillar callouts

- **Pillar 1**: no impact (no product code).
- **Pillar 2**: no impact (no product code).
- **Pillar 3 (never crash)**: gains a gate — every session of every build must exit 0 on data another version touched (v0.6.9 and v0.7.0 excepted for their known exit defect, offline only; never an unpublished candidate).
- **Pillar 4**: no impact.
- **Pillar 6 (offline-first)**: gains a gate — after an upgrade the cached tickets must render with the backend down, and queued writes must replay.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

N/A — the diff is scripts, workflows, tests and docs; nothing under `Source/`.

## Risks / non-goals

- **The script cannot be run on Linux against a real build** (releases are Windows executables). Mitigation: bats cases run the whole driver against a stub installer and app; the pull-request self-check runs it against real published builds on a Windows runner; the candidate path is proven through one dispatch of the installer lane.
- **The Jira stand-in is written from reading the client code.** A request it does not know is answered 404 and recorded, so the first real run shows any gap in the uploaded request log.
- **A real upgrade defect is likely to be found.** It is a product bug: filed as a GitHub Issue, the assertion stays, and the PR says which row is red and why.
- **Stacked on #3406.** If that PR changes the imported names, this branch merges it again. Closed: #3406 merged to `develop` and this branch took `develop` in; the imported names are unchanged.
- **Runner time.** The matrix adds about 20 minutes to the installer lane (90-minute timeout today) and one Windows job to a release run.
- Non-goals: the in-app updater's download path (audit § 7 row 7), ARM64, the Unreal plugin, differential output comparison (R5).

## Implementation handoff

N/A — single slice, this session. Order: plan → merge #3406's branch → tests and stub → driver and backend → lint and workflows → docs → pull-request self-check green → one dispatch of the installer lane.

## Verification

- **Test-first (keep this bullet)**: no existing behaviour changes. New behaviour lands with its tests: `tests/bats/release_upgrade_matrix.bats` (driver), `release_workflow_shape.bats` (wiring), `release_package_contents.bats` (`releases`). `latest_published_tag` is refactored: its existing cases in `release_package_contents.bats` pin it and must stay green unmodified.
- **Bucket A (CLI, bats)**: a passing stub matrix; then one case per way the gate can be weakened or the product can regress, each asserting exit 1 and the reason: a ticket lost by the upgrade, a queued create lost, a queued payload changed, a row moved to dead, a replayed request that differs, a duplicate replay, a layout reset, a view lost, a config value lost, a session that exits non-zero, an uninstaller that deletes user data, an uninstaller that leaves the exe, a downgrade that deletes a queue row, a release that cannot be downloaded, an installer that fails, an empty release list, a newest row that is not the baseline, a build offering `draft.*`, a run without `--disposable-machine`.
- **Bucket A (lint)**: `publish` not needing `verify-upgrade`; the job given an `if`; the script call replaced; `--releases` lowered; `continue-on-error` on its step.
- **Live, Windows runner**: `release-upgrade-matrix.yml` on this PR (v0.6.9 → v0.7.0, downgrade v0.7.0 → v0.6.9); one `workflow_dispatch` of `build-and-test.yml` on this branch with `full_run=true` for the candidate rows (without it, a docs-only or Android-only tip skips the installer lane and the dispatch ends without running them).
- **Bucket E / build gate**: N/A — no product code.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: run before finalising; outcome recorded in § Deviations.
- **Manual residue**: none planned.

## Open questions

None for the owner. Settled by the first live run, and recorded in § Verification (actual): the per-row time; whether any `config.get` value or request body legitimately differs between versions.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- **Drafts in the data set** — needs a product command that writes a draft (none exists). Follow-up entry under `docs/self-improvement/categories/`; the tripwire above fails the matrix the day a build has one.
- **Queued field edits and comments from an old build** — `ticket.set_field` exists in 0.6.9 and 0.7.0, but there it sends the edit straight to the tracker (`app.SubmitFieldEdit`, `Commands/Builtin/BuiltinCommands_TicketMutations.cpp:60` at both tags) and fails when the tracker is out of reach. In those builds only the grid queues an edit (`SmatchetGridFieldEditPipeline.cpp:50`), so `ticket.set_field` cannot put one in an old build's queue. `debug.grid.edit-burst` (`BuiltinCommands_Perf.cpp`, registered at both tags) goes through the grid path and may queue one with `count=1` once the Jira stand-in serves a field catalog and edit metadata; read in the source, not tried. The data set has no queued edit yet. Covered for creates; the generic "every `pending_*` row survives" assertion compares any other row only if one is there, and the data set queues creates only: the field edit is the first item of the backlog entry `docs/self-improvement/categories/test/2026-12-27-upgrade-matrix-queues-no-field-edit.md`.
- **The in-app updater path** — it starts the same installer interactively; audit § 7 row 7.

## Implementation log
- `f88bd0d72` · this plan.
- `6fc674fe3` · the driver `upgrade-matrix.py`, the recording Jira stand-in, the stub and its bats file, `verify-upgrade` in `release.yml`, the pull-request workflow, the lint and gate-list entries, the docs.
- `08a20b382` · the downgrade row accepts an old build that shares the cache and delivers the queue; what it sent is compared with the reference request.
- `79f2aac65`, `bcb2a8e0b`, `e8f3d8988` · `KNOWN_EXIT_DEFECTS`: v0.6.9 and v0.7.0 end with 0xC0000409 when asked to quit with two panes and the tracker unreachable (#2282, fixed after v0.7.0). Accepted for those published builds only, and only if the build was alive when asked to quit.
- `a6550da21`, `324389101`, `6405acd2c` · the data set holds only what a build stores: no `pane.rename`, `jqlQuery` checked by its rule, the pane opened before the view so that two panes are on two views.

## Deviations from plan

- **Plan-lock not seeded.** `lock-claim.sh release-gate-r3-upgrade-matrix` was refused (HTTP 403: this session may push only its own branch, not `refs/locks/*`). The lock is advisory; no `lock-slug:` line, nothing to release.
- **`releases` cases live in `tests/bats/release_package_diff.bats`**, where the `latest` cases for the same helper already are; § Files to modify row 14 named the wrong file.
- **The control create is queued in its own session** (step 3 above was rewritten): the first draft replayed it inside the data session, which waits out a 30-second retry timer in the old builds.
- **`release-fixtures-capture.yml` classified in `release-gate.json` (`ignored`).** The workflow comes from #3406, which this branch is stacked on, and is not classified there; `release-workflow-lint.py` fails on the merged tree without the entry. Not one of this plan's files; reported to the session that owns #3406. Resolved in #3406's final head, which classifies it itself; this branch no longer carries the entry.
- **Installer lane timeout 90 → 120 minutes** in `build-and-test.yml`: the lane gains the matrix (budget 30 minutes).
- **Changes from the pre-push review** (all in the first product commit): `--min-releases` (a release list could shrink to the baseline alone and pass); installers and uninstallers start with the same scrubbed environment as the builds; UTF-8 output (a cp1252 console would have failed every row); the replay wait needs the creates at the tracker, not only an empty queue; a release without the Lua hooks script must be listed in `NO_HOOKS_SCRIPT`; a downgraded build that sends the candidate's queue is compared with the control request; 16 more weakening cases. A second review round then found that the downgrade row failed a correct old build that shares the candidate's cache and delivers the queue (the pair this PR's own workflow runs); the row was reworked as described in § Approach, every session now waits for the view and pane commands (registered from the first frame) before it reads anything, and the stub models a cache that is still opening.
- **`KNOWN_EXIT_DEFECTS`** (after the first Windows run). v0.6.9 and v0.7.0 both ended with exit code 0xC0000409 when they quit with the tracker out of reach and a replay in flight: the closed Issue #2282 (the sync worker of a pane without focus is not joined at exit; fixed by #2286 and #2291 after 0.7.0 shipped; identified from the logs and the tagged source, no minidump was taken). A published build cannot be fixed and the downgrade row must run one, so the script accepts that exit code for those two releases, only in a session with the tracker out of reach, and never for an unpublished candidate. `--candidate-is-published` lets the pull-request workflow, whose stand-in candidate is v0.7.0, declare that; the script verifies it against the release list and refuses it with `--expect-latest`. The check for the candidate is unchanged.
- **The data set after the second Windows run.** Both rows ran to their end on the real installers; two comparisons failed in every direction, and both were the data set's mistake, not a defect. `pane.rename` sets a label for the session only (the command says so), so the rename was dropped: the pane, its view, its title (the view's name) and the focus are what is compared. `jqlQuery` in `config.get` mirrors the focused pane's view in a running window, so it is no longer set and is the one entry of `EXPECTED_DIFFERENCES`; the matrix checks the rule instead (after a start the stored query is the focused pane's view's). The review of that change found that in the real builds both panes ended on the same view (`view.create` activates the view on the focused pane, and `pane.new` copies the focused pane), so the order is now `pane.new` then `view.create`, which leaves the two panes on different views. The stub follows the same rules.
- **Drafts follow-up** filed as `docs/self-improvement/categories/test/2026-12-26-upgrade-matrix-has-no-drafts.md`.

## Verification (actual)
- **Passed, Windows runner, real installers.** `Release upgrade matrix` at `6405acd2c` (the newest published release, v0.7.0, stands in for the candidate; one older release exists): `upgrade from v0.6.9` 62 checks in 44 s, `downgrade to v0.6.9` 72 checks in 66 s. The whole job takes about five minutes, so N = 3 costs little; revisit N only if a row grows past a few minutes.
- **The two runs before it failed, and what each showed.** `08a20b382`: both published builds end with 0xC0000409 when asked to quit offline (#2282, already fixed on develop; no new issue). `e8f3d8988`: both rows ran to their end; two comparisons failed because the data set held a session-only tab label and a setting that is rewritten at each start.
- **Passed, Linux, against the stub.** `release_upgrade_matrix.bats` 79 cases (two passing shapes, the rest one weakened build or one bad input each), `release_workflow_shape.bats` 55, `release_package_diff.bats` 14, `release-workflow-lint.py`, `pre-ship.sh`.
- **Not finished when this was written.** The built-installer path (`Windows x64 installer smoke` in `build-and-test.yml`, dispatched once on the branch): its result is in the pull request's description. `verify-upgrade` in `release.yml` has not run: it runs only in a release, which this work must not start.
- **Not run.** A row from three releases back (two are published), and drafts (no command creates one; backlog entry filed).
- **CodeRabbit.** Seven findings at `49f90787b`, and one more at `9a0473c01`, fixed: the exemption after 0.6.9 covers only the scripts that release's installer put there (case: a script only the candidate ships is deleted in a 0.6.9 row). Also from that review: after each replay the build is started once more, and must list no queued create and send none again (case: a build that puts the delivered rows back as it quits). From the third review: the edited Lua hooks script is compared byte for byte after the upgrade and again after the candidate's sessions, not only searched for the edit (cases: an installer that rewrites the file around the edit; a candidate that rewrites it at start). From the fifth review: the run is bound to the candidate installer's SHA-256, taken at the start, checked before every install of the candidate and at the end (cases: an older installer changes the file; the release it is downgraded to changes it; it changes after its last install). This does not see a file changed and put back between checks, nor tampering with anything else on the machine. From the sixth review: while the candidate replays, and on its second start, nothing may be written to the tracker but the queued creates (any request that is not a read and not an accepted create fails the row; cases: an edit sent with the replay, an edit sent on a later start). Not judged: the candidate's own data-creating sessions in the downgrade row, and offline sessions (a refused connection is not recorded). Four in this work, fixed: replayed requests are counted when the session is over, however it ended (case: a send during the quit); a snapshot with an unreadable file or directory fails the row (case: a dangling link); after an uninstall the Lua scripts must be as they were, unless a release up to 0.6.9 was installed in the row, whose uninstall log lists them (case: an uninstaller that deletes them); the index command's path in this file. One answered, not changed: `--min-releases 2` in `release.yml` cannot tell a short list from a complete one once three releases exist; raising it to 3 with the next release is already the recorded follow-up. Two in files of the fixtures work (#3406), answered and left to that pull request.

What a build saves as it quits: a build's views and panes are read while it runs, so each later session of the candidate (replay, second start) is compared with the one before; a quit that empties the views file is then seen by the next start. The candidate's last quit in a row has no session after it, so the disk is read: the view and pane files must be the bytes they were before that session, and the cache database must hold no queued row. (Byte equality is stricter than "nothing lost": a build that rewrote an older build's file in a new shape for the first time in that last session would fail it. The builds read save these files only on a change, and no session of a row makes one after the data is created.) A Start Menu shortcut left by the uninstall that cleans the machine between and after the rows is residue and fails the run. The settings a build reports are compared the same way, session to session (case: a setting saved back at its default as a session quits). After the last quit of a row the settings file is read from disk and every saved setting must have the value it had before that session, except the keys ending in `_enc`: a build encrypts its secrets again at each save, so those differ with nothing lost (case: a setting saved back at its default as the last session quits). A build does save its settings in that session (at the first sync). Read from the source, no other key changes there; one, `views_sidebar_width`, is clamped by the layout without the user and is expected to be on disk before the last session. The first Windows run of this check decides. The old build's online session in the downgrade row is now held to the same rule as the candidate's: nothing written to the tracker but queued creates.

The suite's running time: one after another the then 63 cases took about 17 minutes in the shared `Agentic self-tests (bats)` job and pushed it past its 25-minute limit. Removed: a half-second wait per session before the first request (`_await_listening`), and stub-only wait floors and sleeps that were longer than the stub needs (on Windows every wait is as before). `scripts/dev/test-release-upgrade-matrix-bats.sh` then runs up to four copies of the file side by side, each test in exactly one copy and each copy on a port range of its own, and fails unless the copies together ran every test. Measured here on four cores: about 18 minutes before; after, three runs of 1 min 59 s, 1 min 48 s and 2 min 2 s, 63 of 63 each (the suite has 79 cases since). In CI the script took 1049 s before; its time after is known from the first run at this head.
- **Review.** Five rounds by the code-review agent: 30 findings, 28 fixed, 2 low deferred (weakening cases for six minor checks; `--candidate-is-published` checks the tag, not the installer's bytes).

## Archive (post-ship — DO IN THIS PR, never a follow-up)
*The `git mv` is the step that reliably gets dropped (empirically ~62% of post-ship plans drifted stale-in-place). Bind it to the impl-log write: in the SAME PR that populates the three sections above —*
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
3. *regen the index: `bash agent-layer/agents/scripts/core/test-plan-index.sh --fix`.*

The Lua hooks script on the way back: the downgrade row now edits the candidate's `Scripts\SmatchetHooks.lua` before the old installer runs. A published release after 0.6.9 must leave the file as the user had it (its installer and its two sessions); an installer up to 0.6.9 replaces it, which is printed as a note and not failed. The candidate's installer, run again, must leave the file as it found it, and so must the candidate's three sessions after it. On the pull-request lane the stand-in candidate is v0.7.0, which ships no hooks script, so these checks run there only against the stub; with a built candidate they run in the installer lane and in `release.yml`.

The workflow lint: the step that runs the matrix is pinned whole: its keys, its `env`, its shell and every line of its script that is not a comment (a line added after the pinned ones could shrink the matrix, because the last `--releases` wins; an `env` could turn the publishing flag off). The workflow and the upgrade job set no `defaults` and no `env` (a variable such as `SHELLOPTS=noexec` makes bash read a script and run none of it), the job no `container`; no gate job sets `defaults`, a shell other than `bash` or `pwsh`, a job-wide variable other than `SMATCHET_NO_CCACHE`, or in a step a variable bash or python acts on by itself (`BASH_ENV`, `SHELLOPTS`, `PATH`, `PYTHON*`, an exported function); the pinned script holds no control or separator character. The lint guards against an edit that weakens the gate in a reviewed diff; it is not a sandbox. Not covered: what another step of the job does before the matrix runs (a file it puts on `PATH`, a variable it writes to `GITHUB_ENV`, the script it overwrites), and the job's runner.

From the review at `29a773e69`: after the last quit of a row the candidate's cache must hold every ticket that session listed, with its summary and status (`tickets_v2` and `ticket_field_values_v2`; cases: a build that drops its cached tickets as it goes, one that keeps the ids and drops their fields, and one that leaves tickets under two keys; every file stays and nothing is queued). The stub keeps its cache in those two tables, as a build does. An uninstaller whose second phase is still running when the wait for it runs out fails the row, and the next row does not install over it (it is a leftover of the clean-machine check, asked up to ten times so one unreadable process list does not stop a row). The registered uninstaller's exit code must be 0. Left out on purpose: a second phase that ends late and lets the next row run has no case (the stub's never ends); the uninstaller run inside the clean-up between rows reports through its leftovers, not its exit code. Not covered, and not this gate's one downgrade: an old build, upgraded, then rolled back to the old build, whose own cache file still lists the creates the candidate delivered (Issue #3454; backlog entry item 4).
