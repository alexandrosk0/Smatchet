# Plan — Release gate R5: differential run against the previous release
<!-- plan-date: 2026-12-28 -->

> **Slug**: `release-gate-r5-differential` (matches this file's basename without `.md`).
>
> **Status**: `shipped`

<!-- index-summary: Release gate R5 — drive the previous release and the candidate with one generated script, compare command answers, tracker requests, cache database, settings files and screenshots, and fail on any difference the approved-changes file does not name. -->

## Context

[`docs/audits/TESTING_INFRA_AUDIT.md`](../../audits/TESTING_INFRA_AUDIT.md) § 6.3 names the gate:

> **R5. Differential run against the previous release.** Drive the previous release's exe and the candidate with the same script (every CLI command, MCP tool and Lua binding against the fixture backends, plus the screenshot scenarios) and diff the JSON, the outgoing HTTP requests, the resulting database and the images. Each difference must match an entry in an approved-changes file reviewed with the release. This is the mechanical form of "existing functionality did not change".

R1 to R4 and R6 are merged. R6 (`tests/contracts/*.snap`) freezes what the candidate's surface *is*, in a Linux test build. R3 (`scripts/publish/upgrade-matrix.py`) follows one user's data across an upgrade. Neither compares what two shipped binaries *do* with the same input. After this lands, a release stays a draft unless every difference in behaviour between the newest published release and the candidate, over the script below, is named in a reviewed file.

Facts found while planning (from source at `a00fe5a3d` and at the two tags; no build was run here):

- A running build lists its own commands with flags and argument schemas (`commands.list {"full":true}`), its tools (`GET /mcp/tools/list`, JSON-RPC `tools/list` on `/mcp/messages`) and, through a `pairs(_G)` walk in `debug.lua_eval` and `run_lua`, its Lua bindings. So the script can be generated from the candidate.
- All four tracker clients accept a base URL on `127.0.0.1` in v0.6.9, v0.7.0 and the current code. Only Jira has a stand-in (`scripts/publish/lib/recording_jira.py`) and only Jira has been driven that way on shipped builds.
- No build offers a fixed clock or a random seed.
- The seven screenshot scenarios of `scripts/dev/test-screenshot-diff.sh` are registered in both published releases and draw on an empty profile.
- `/mcp/tools/call` is rate-limited (burst 20, then 5 a second) in all three versions.
- v0.6.9 and v0.7.0 end with `0xC0000409` when they quit with two panes and the tracker out of reach (#2282).

## Approach

One script, `scripts/publish/differential-run.py`, with the pure parts in `scripts/publish/lib/differential.py`. It never builds. `run` installs two builds one after the other on a disposable machine, drives each with the same script, records what each did into a **record** (a directory of JSON files), compares the two records and applies the approved-changes file. `compare` does the last two steps on two existing records, which is also how the tests reach the comparison without a build.

### 1. The script both builds run

**Generated from the candidate.** The candidate is installed and driven first. Its `commands.list {"full":true}` (paged to the end), `tools/list` and Lua walk are its **surface**. The driver expands the surface into a list of **steps** with a committed table, `SCRIPT` in `scripts/publish/lib/differential_script.py`: command name to one of

| Class | What is sent | Used for |
|---|---|---|
| `call` | the listed argument sets, executed | reads, and writes that land on the stand-in or in the disposable profile |
| `dry-run` | the listed argument sets with `__dry_run` | destructive commands that support it |
| `unconfirmed` | the call without `__confirm` | destructive commands that must not run; the answer must be `confirm-required` in both builds |
| `shape` | as `call`, compared by keys and JSON types, not values | answers that are timings or process facts (`perf.*`, `debug.thread_dump`) |
| `excluded` | nothing, with a reason | leaves the machine, ends the process, or needs hardware |

The same steps, in the same order, are then sent to the old build. Nothing about the old build shapes the script.

**A command cannot be forgotten, twice over.** At run time a command the candidate lists that `SCRIPT` does not name is not called and fails the run (`not classified`). At pull-request time a bats case compares `SCRIPT` with `tests/contracts/commands.snap` and `lua-api.snap`, so the pull request that adds a command or a binding fails until it classifies it. The snapshot profile lacks the AI, Whisper and three toggle commands; those are classified by hand and the run-time check covers them.

**A command the old build lacks or types differently is a difference, not a crash.** The two surfaces are compared entry by entry (stream `surface`): a command, an argument, a flag, a default, an enum value, a tool's schema, a Lua name. Steps for a command the old build does not list are still sent to the candidate (it must not crash) and are reported as *not compared: new in the candidate*; the one difference to approve is the surface entry. An unknown command, a refused argument, a timeout and a dead process are recorded as that step's answer and compared like any other.

**Sessions** (one hidden `--ephemeral` instance each, as R3 and R4 start a build; each must exit 0):

1. *setup*: tracker settings through the build's own `config.set`; Lua over the endpoint switched on.
2. *reads*, tracker in reach and synced: every `call`/`dry-run`/`unconfirmed`/`shape` step that changes nothing; the JSON-RPC envelope (`initialize`, `tools/list`, `resources/list`, `resources/read`, an unknown method, `tools/call` for the no-argument reads); the Lua walk and one snippet per Smatchet binding that changes nothing.
3. *writes*, tracker in reach: create, field edits, comment, worklog, transition, the Lua create and edit bindings; each is a real request at the stand-in.
4. *queue*, one pane, synced, then the tracker out of reach: two queued creates, `offline.list_pending`. The build quits with the rows queued and the database is read then. One pane only, so the published builds' exit defect (#2282) is not provoked.
5. *replay*, tracker in reach again: the driver waits until the stand-in has received both creates and the queue lists none, then the state is read.
6. *command line*: eight `Smatchet.exe cmd ... --spawn` runs (a read, a list, an unknown command, a missing argument, a destructive command without `--yes`, `--dry-run`, `--pretty`, `--help`): exit code, stdout and stderr. They run before the interface session, on a profile with one pane.
7. *interface*, tracker in reach: every view, pane, grid, `ui.*` and toggle command once, in name order; after each step `pane.list` and `view.current` are read, so two steps that cancel each other are seen one by one. The session ends back at one pane.
8. *screenshots*: the seven scenarios, each captured twice, on an empty profile with the update check off in the seeded config.

**Order on the machine.** The candidate is installed once to read its surface (the script is generated from it) and wiped. The old build is installed, its command list is read, and it runs the steps for the commands it lists. The candidate then runs the same steps on a clean profile. The steps for commands the old build does not list are sent to the candidate alone, in one more session after its record is complete, so nothing they change reaches a compared stream.

**Every step has an expected outcome** (`ok`, an error code, `exit N`). A candidate step that comes to anything else fails the run, as does one with no answer: two builds that fail a step in the same way would otherwise compare equal while the command under test never ran. An `unconfirmed` step is sent to a build only if that build lists the command as destructive.

After each of sessions 1 to 5 and 7, and after the command-line runs, the cache database and the user-data files are read into the record. Each build starts every profile with the same seeded settings (writes allowed, update check off, Lua over the endpoint on). A fresh stand-in on the same port serves each build.

Calls are paced, and a `rate-limited` answer is waited out and sent again (bounded, not recorded). Every wait has a deadline; every HTTP call has a timeout.

### 2. What is compared, and how

| Stream | Unit of comparison | Made comparable by |
|---|---|---|
| `surface` | one entry of the command list, tool list or Lua walk | nothing |
| `answers` | one JSON path in one step's envelope (or exit code, stdout, stderr) | same script, same order |
| `requests` | writes: the ordered list per session, each method, path, query, body and the headers `content-type`, `accept`, `user-agent`, and whether `authorization` carried the fixture credential. Reads: the set of distinct requests per session | the same stand-in port for both builds |
| `database` | schema: one `sqlite_master` entry, `user_version`. Rows: one column of one row, rows found by primary key | read from a copy with its `-wal` |
| `files` | one JSON path in `smatchet_config.json`, `smatchet_views.json`, `smatchet_panes.json`; one key of one section of `imgui.ini`; the set of file names in the user-data directory | same install and user-data paths for both builds |
| `images` | one scenario: its size, and the box around its differing pixels | see § 3 |

**Determinism before masking.** The two builds run on one machine, one after the other, at the same install path and user-data path, against one stand-in on one port with fixed issue data and fixed dates, with one endpoint port and the same step order. That removes paths, ports, tracker data and ordering from the list of things to normalise.

**Normalisation: eight rules (six planned, two added after the first real run; see § Deviations), each a function in `differential.py` with its own tests, including a case it must not hide.**

| Rule | Replaces | Must not hide |
|---|---|---|
| `run-clock` | a date-time or an epoch number that lies inside the run's own time window, by `<now>` (format kept) | a date outside the window: the stand-in's fixed dates are in January 2026 and stay as they are |
| `build-version` | the exact version each build was installed as, by `<version>` | any other version string; a build that reports the wrong version fails its own check |
| `secret-setting` | the value under a key that names a credential (`token`, `*_api_key`, `*_pat`, their `_enc` forms), by `<encrypted>`, `<not encrypted>` or `<secret>`; the value is replaced before a record is written | the key appearing or disappearing; a value emptied; a secret that starts to be stored in clear |
| `volatile-column` | the columns `claimed_by`, `claimed_at`, `attempts` of the queue tables are not compared: whether a replay tick fell before the build quit is timing | any other column; a table not in the list; whether a row has a `last_error` (always compared; its text when both have one) |
| `row-identity` | nothing: rows are matched by primary key without `backend_key`, which is compared as a value, unless that would make two rows of one build the same row | a row gone, added or re-keyed |
| `spawn-chatter` | the port and the log path in the two `[spawn]` lines of the command-line client's stderr that name them | every line, a `[spawn] WARN` line included; stdout |
| `build-identity` | the commit, short commit and build time the build's own `app.version` reports, wherever those exact values stand | another commit, a cut commit, "unknown"; anything of a build that reports no identity. The branch it reports is replaced only as `git.branch` (not `unknown` or `(detached)`) and printed in the report (a draft build says its branch, the release build of the same commit its tag, so an entry for one could not match the other) |
| `run-identity-name` | a process id or clock time inside a file name (`Smatchet-<pid>.log`, `perf-snapshot-<time>.json`) and the address in the Lua key `sol.gc@<address>` | one snapshot or one such key more or fewer (the count joins the name: `x3`); any other file name; an address in any other key. The number of per-process logs is printed, not compared: Windows may give two processes one id |

Declared limits, not rules, each counted in the report: read requests are compared as a set, and a read sent at least three times and five requests more often by one build is a difference; `shape` steps compare keys and types only; `listing` steps (the answers that repeat the command list) are compared in the surface stream; the prose that describes a command is not compared. A difference in the database, the files or the read set that is identical after several sessions is listed once, at the first session, with the others named. Log files, `instance.json` and lock files are not compared; their names are.

### 3. Images

Both builds draw on the same runner in the same job on DX12/WARP, so they are compared with each other and no golden is stored. Each scenario is captured twice per build. A pixel that differs between two captures of the *same* build by more than the tolerance is noise by construction and is left out of the cross-build comparison; if such pixels exceed 0.5% of the image for either build, the scenario fails as *unstable* and is not passed. Outside that mask, a pixel whose channels differ by more than 4 (the tolerance `test-screenshot-diff.sh` uses) between the builds is a difference. The report gives the count and the bounding box and writes a diff image. A different size is its own difference. PNGs are decoded with the standard library (8-bit RGB and RGBA, not interlaced, which is what the builds write); any other PNG fails the scenario.

### 4. The approved-changes file

`scripts/publish/differential-approved.json`, read by `--approved`. JSON, because the driver parses it with the standard library on any runner and a reviewer reads one object per change:

```json
{"baseline": "v0.7.0",
 "entries": [
  {"where": ["surface", "commands", "sync.stats"], "from": "<absent>", "to": {"destructive": false, "params": []},
   "kind": "intended", "why": "new command: sync statistics", "ref": "#2871"}
 ]}
```

- `where` is the difference's path, a list starting with the stream. Each segment is literal. `*` stands for exactly one segment and is accepted only where the path format marks a row key or a list position; it cannot stand for a stream, a session, a file, a table or a column, and an entry that uses it must give `count`, the exact number of differences it names.
- `from` and `to` are the exact values (or `<absent>`); there is no placeholder for "any value". An image entry carries `region` and `pixels` instead: the number of differing pixels must be about `pixels`, every differing pixel must lie inside the region, and it may be at most 16 pixels wider than the change on any side. A pixel that flickers in the candidate alone counts as changed; only the old build's own noise is masked.
- `kind` is `intended` or `regression`. A `regression` entry needs an Issue in `ref` and is refused unless the candidate is itself a published release (the pull-request lane); a release cannot approve a regression.
- An entry that matches no difference fails the run. A difference no entry matches fails the run. One difference matched by two entries fails the run. A duplicate entry, an unknown key and a missing `why` or `ref` fail the run.
- `baseline` must be the release the candidate is compared with. After a release the file is reset to the new baseline with no entries, as `package-contents-approved.txt` is; stale entries would fail anyway.

The report lists every entry with the number of differences it matched, so a reviewer sees an entry that swallowed more than expected.

### 5. Trackers

**Jira only.** The request stream needs a server on `127.0.0.1` per tracker, and only Jira has one. GitHub, Linear and Plane are **not covered by R5**: their request shapes are frozen for the candidate by R6 (`requests-{github,linear,plane}.snap`), but no two shipped builds are compared on them. Reason for not doing it now: three stand-ins, two of them GraphQL, is a slice of its own, and the gate is useful on one tracker first. The report, the release summary and the docs say "Jira" wherever they say what was compared. Follow-up entry under `docs/self-improvement/categories/test/`.

The stand-in grows the routes the *writes* session needs (edit, comment, worklog, transitions, a small field catalog) in a subclass in `scripts/publish/lib/differential_jira.py`, so R3's stand-in answers exactly as before. The base class gains only the optional recording of the compared headers.

### 6. Where it runs

- `release.yml`, job `verify-differential` (Windows, `needs: [prove-commit, release]`, no `if`): the candidate is the installer the run built, the old build is the newest published release, `--expect-latest` on a publishing run. `publish` needs it. Timeout 60 minutes, as `verify-upgrade`.
- `.github/workflows/release-differential.yml`, on pull requests that touch the harness and on dispatch: the published v0.7.0 stands in as the candidate against v0.6.9 (`--candidate-is-published`), with its own approved-changes file `tests/fixtures/differential/approved-v0.6.9-to-v0.7.0.json`.
- The "Windows x64 installer smoke" lane of `build-and-test.yml` runs it with `--draft` on each `develop` build against the newest published release: it reports every difference and proposes the entries, and fails only if a build cannot be driven. That is how the release file's entries are known before a tag. `release-workflow-lint.py` refuses `--draft` in `release.yml`.
- Runtime is measured on the first lane run and recorded in § Verification (actual). Estimate: two installs, about fourteen sessions and 28 screenshot runs, 15 to 25 minutes.

### 7. The first real run

v0.7.0 against v0.6.9 will show differences. Each is an intended change (an entry citing its pull request) or a regression (an Issue after a dedup search, and a `regression` entry so the lane states it). The list goes to the audit session before the entries are final. No product code changes here.

**Fail closed.** No skip flag. A build that does not install or start, a session that does not exit 0, a step that could not be sent, a stream that could not be read, an unclassified command, an unstable screenshot, an unreadable approved-changes file: each fails the run. `--disposable-machine` is required, as for R3.

## Interface contracts

N/A for product interfaces: no C++, command, MCP, config or cache change. Script contracts added:

- `differential-run.py run --candidate-installer <setup.exe> --repo <owner/name> --work <dir> --approved <file> --disposable-machine [--candidate-tag <tag>] [--candidate-version <v>] [--old-tag <tag>] [--expect-latest] [--candidate-is-published] [--renderer dx12]`. Exit 0 no unapproved difference and no stale entry · 1 otherwise, or a build could not be driven · 2 bad usage.
- `differential-run.py compare --old <record> --new <record> --approved <file> [--report <file>] [--candidate-is-published]`. Same exit codes.
- `differential-run.py coverage --commands-snap <file> --lua-snap <file>`: prints how many commands and bindings each class holds and every exclusion with its reason; exit 1 when a snapshot entry is not classified.
- `release.yml`: job id `verify-differential`; `publish.needs` gains it.
- `recording_jira.RecordingJira(..., record_headers=())`: optional, default unchanged.

## Files to modify

1. `scripts/publish/differential-run.py` (new) — the driver: installs, sessions, records, `run` / `compare` / `coverage`.
2. `scripts/publish/lib/differential.py` (new) — pure: normalisation rules, stream comparison, approval matching, PNG decode and image comparison.
3. `scripts/publish/lib/differential_script.py` (new) — the `SCRIPT` table: every command and Lua binding with its class, arguments or exclusion reason.
4. `scripts/publish/lib/differential_jira.py` (new) — the stand-in's extra routes for the writes session.
5. `scripts/publish/lib/recording_jira.py` — optional recording of the compared headers.
6. `scripts/publish/differential-approved.json` (new) — approved changes for the next release, baseline v0.7.0.
7. `tests/fixtures/differential/approved-v0.6.9-to-v0.7.0.json` (new) — approved changes of the pull-request lane's pair.
8. `tests/bats/release_differential.bats` (new) — comparison, each normalisation rule, approval matching, the whole run against stub builds.
9. `tests/support/differential_stub.py` (new) — stub installer and app with one switchable difference per stream; `tests/support/differential_records.py` (new) — hand-made records for the `compare` cases.
10. `scripts/dev/test-release-differential-bats.sh` (new) — bats wrapper.
11. `.github/workflows/release-differential.yml` (new) — the pull-request and dispatch lane.
12. `scripts/publish/release-gate.json` — classify the new workflow.
13. `.github/workflows/all-checks-green.yml` — name the new workflow.
14. `.github/workflows/build-and-test.yml` — a `--draft` run in the installer lane. With the release wiring.
14a. `.github/workflows/release.yml` — job `verify-differential`; `publish` needs it; header comment. Last step, after merging `develop`.
15. `scripts/publish/release-workflow-lint.py` — the new job is a gate job that always runs; its step is pinned.
16. `tests/bats/release_workflow_shape.bats` — weakening cases for the new job.
17. `scripts/publish/SIGNING.md` — what a release run checks; how a reviewer reads the approved changes; reset after a release.
18. `scripts/publish/INSTALLER_SMOKE_TEST.md` — points at the differential run.
19. `docs/audits/TESTING_INFRA_AUDIT.md` — the R5 row's status.
20. `docs/self-improvement/categories/test/2026-12-28-differential-run-jira-only.md` (new) — the three trackers not covered.
21. `docs/plans/INDEX.md` — regenerated.

## Existing utilities reused

- `Machine`, `Session`, `session`, `clean_environment`, `fetch_installer`, `run_tool`, `known_exit_defect` — `scripts/publish/upgrade-matrix.py`: installing, wiping and starting a build on the disposable machine. Imported by path, not copied.
- `Instance`, `unwrap_result`, `items_of`, `sha256_file`, `read_json`, `write_json`, `copy_database_for_reading` — `scripts/publish/capture-release-fixtures.py`.
- `RecordingJira` — `scripts/publish/lib/recording_jira.py`: subclassed.
- `package-contents.py releases | fetch | baseline` — listing and downloading published installers, digest-checked.
- The scenario invocation and the tolerance of `scripts/dev/test-screenshot-diff.sh`; its C++ diff tool is not used because the release job has no compiler step and the comparison needs a noise mask and a bounding box.
- `tests/support/upgrade_matrix_stub.py` — the shape of a stub build (launchers, endpoint, fault switch); the R5 stub is its own file because its faults are differences between two builds, not defects of an upgrade.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted or split.

## UX Pillar callouts

- **Pillar 1, 2, 4**: no impact (no product code).
- **Pillar 3 (never crash)**: gains a gate — every session of the candidate must exit 0 over the whole script, including the steps for commands the old build lacks.
- **Pillar 6 (offline-first)**: gains a gate — what a build queues and what it sends on replay is compared with the previous release.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

N/A — the diff is scripts, workflows, tests and docs; nothing under `Source/`.

## Risks / non-goals

- **A normaliser hides a real difference.** The main risk. Five rules, each with a must-not-hide test; the two declared limits are counted in every report.
- **The harness cannot run a real build here.** Mitigation: the stub cases run the whole driver on Linux; the pull-request lane runs it on two published builds on a Windows runner. Each lane run takes a push, so the driver records everything and never stops at the first difference.
- **Timing differences that are not regressions** (a sync that lands a step later, a screenshot caught mid-frame). Mitigation: the script waits on state, not time, before each session's reads; screenshots carry the same-build noise mask. What remains after the first runs is fixed in the script's waits, not masked.
- **The next release differs from v0.7.0 by about a thousand commits** (audit finding 25), so the release file's first set of entries is large. It can only be produced by a run on a built candidate (the installer lane of `build-and-test.yml` on dispatch). See § Open questions.
- **`release.yml` is shared** with #3466 and the R7 session. The wiring is the last step, after merging `develop`.
- Non-goals: GitHub, Linear and Plane requests (§ 5); the Unreal plugin; ARM64; the light build; perf timings; scenarios other than the seven screenshot ones (listed and compared by name, not run: their output is timings, which R2 runs on the candidate).

## Implementation handoff

N/A — single slice, this session. Order: plan → tests for comparison, normalisation and approvals with hand-written records → `differential.py` → stub and whole-run tests → driver, script table and stand-in → the pull-request lane, `release-gate.json`, `all-checks-green.yml` → first real run and its list → docs → merge `develop` → `release.yml`, lint and shape tests.

## Verification

- **Test-first (keep this bullet)**: no existing behaviour changes. `recording_jira.py` gains an optional argument: `tests/bats/release_upgrade_matrix.bats` pins its current behaviour and must stay green unmodified. New behaviour lands with its tests, the comparison tests before the comparison code.
- **Bucket A (CLI, bats), `compare` on hand-written records**: equal records pass; one case per stream where a single difference fails and is named (surface entry, answer value, answer key, exit code, write request body, write order, a new distinct read, schema entry, `user_version`, row value, row gone, config key, layout key, file name, image pixel, image size).
- **Bucket A, normalisation**: for each rule one case it normalises and one it must not: a date inside and outside the window; the build's version and another version; an `*_enc` value and an `*_enc` key that disappears; a volatile column and its neighbour; a re-keyed row and a missing row.
- **Bucket A, approvals**: an exact entry approves; a stale entry fails; an entry with the wrong `from` or `to` does not approve; `*` in a segment that is not a row key is refused; an entry for one row does not approve another; an image entry does not approve pixels outside its region; a `regression` entry is refused for a candidate that is not published; a duplicate, an unknown key, a missing `why` or `ref`, a wrong `baseline` fail.
- **Bucket A, images**: same-build noise is masked; noise over the cap fails as unstable; a cross-build change outside the mask fails; an interlaced or 16-bit PNG fails.
- **Bucket A, the whole run against stub builds**: two equal stubs pass; one stub fault per stream fails and is named; a command only the candidate has is one surface difference and its steps are not compared; an unclassified command fails; a build that will not start, a session that exits non-zero, a run without `--disposable-machine` fail.
- **Bucket A, coverage**: `SCRIPT` covers every command of `commands.snap` and every member of `lua-api.snap`.
- **Bucket A (lint)**: `publish` not needing `verify-differential`; the job given an `if`; its step changed; `continue-on-error`; `--candidate-is-published` passed in `release.yml`.
- **Live, Windows runner**: `release-differential.yml` on this pull request, v0.7.0 against v0.6.9.
- **Bucket E / build gate**: N/A — no product code.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: run before finalising; outcome recorded in § Deviations.
- **Manual residue**: the release reviewer reads the approved-changes entries; that is the gate's human step, by design.

## Open questions

None that stops the work. One is the owner's and is reported, not asked: who writes the release file's first entries (candidate against v0.7.0). This plan produces them from one dispatch of the installer lane if the run is allowed from this branch, attributes what it can to pull requests, and reports the rest.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- **GitHub, Linear and Plane stand-ins** — § 5; follow-up entry (file 20).
- **A fixed clock and seed in the product** — would retire the `run-clock` rule; a product change.
- **Running every registered scenario** — about thirty exist; only the seven that produce an image are run.
- **`imgui.*` Lua draw calls** — valid only inside a window callback; compared by name.

## Implementation log

- Plan committed first; then the comparison library, the driver, the stub build and 101 tests; then the PR lane on two published releases; then the job in `release.yml` and the draft run in the installer lane, merged with gate R4's job (#3466).
- Two review-agent rounds before the first real run (32 findings), a third on the final head (see the pull request).
- Three real runs on windows-2022, v0.7.0 against v0.6.9, each about 8 minutes for both builds (454 s, 466 s, 470 s). Run 1 failed on two wrong steps and one unstable screenshot; run 2 listed 125 differences; run 3, with two more rules, listed 76: 57 approved, 19 not (the 57 included 18 that the later review reclassified; see below).
- The 19: the four bundled Lua scripts are not in the v0.7.0 packages (4 installed files, 9 approval lines, and the Scripting window opening), a known regression fixed on develop (#3350); the History and Comments fields missing from the Jira field list (3 lines), filed as #3482; and two screenshot scenarios that v0.6.9 draws in two ways, whose second measurement is listed in the entry (`other_draws`).
- The review of the final head (a separate reviewer, 10 findings: 1 High, 3 Medium, 6 Low) showed that 18 entries first written as intended and citing #1966 were wrong. The selected dock tab, the Scripting window in the saved layout and all seven screenshots show the Scripting window opened by the Lua error that the missing scripts cause: the repository's golden picture of v0.7.0 shows it. They are entered as regressions (#3350); the MCP Server docking is #1984. Also fixed from that review: `build-identity` replaces only a 40-digit commit, the short form of that commit and a compiler-format build time, and two builds reporting one commit fail; the whole job `verify-differential` is pinned in the lint; merged names keep every distinct value; tests for each. Declared and left for a follow-up: the redraw can pick the old build's wrong draw, `other_draws` is not tied to the redraw note, a stalled request body, the draft lane's baseline, and tests for the pixel-slack cap and for "one unstable scenario does not stop the others".
- A second separate review (the merge coordinator's, on 8c2c1102e) found no way to pass a bad release and several ways to refuse a good one. Fixed: the branch a build reports is printed and no longer compared, and the pretty-printed version answer is compared by layout, so entries completed from a draft run on develop match the tag build (tested end to end with hand-made records); the number of per-process logs is printed, not compared; the ticket-change monitor is off in the run's settings; a test loads both committed approved-changes files; the lint's status-function check ignores letter case. The three branch entries (#2116) are gone, which leaves 73. Issue #3482 was closed: develop already applies the catalog corrections to a pane's fetch (#2452, #2476).
- Run 4 (head 8c2c1102e, 462 s) was red on two things that are properties of the published builds, not of the harness. v0.7.0 answered `fields.list_available` with all 7 fields this time, so the three #3482 entries matched nothing: the loss is a race. And v0.6.9 drew the two narrow user-info scenarios in a way not measured before. An entry may now carry `sometimes` (a reason; only on `regression` or the new kind `old-build-defect`; it lifts the stale check and nothing else; printed in every report and counted in the job summary). The two image entries list the new measurements as `other_draws`.
- A third separate review (of the fixes above, 8 findings) led to: the installer lane checks out the whole history, because the build reports `git.shallow` and a draft entry for it could not match the release build; the pretty answer's values must equal the one-line form's; a final newline counts in the layout; `unknown` and `(detached)` are not branches; the branch is replaced under `git` only; merged names keep how many of each value. Found on the way and fixed with a test: a list of text with a repeated element was matched by position but its elements were then not compared.
- The audit session asked that the ref survive as an assertion: `release.yml` now tells the run the proven commit (always) and the tag as ref (publishing runs), and a candidate that reports another fails with its own message.
- For the 0.8.0 file (candidate against v0.7.0): the three `fields.list_available` lines need `old-build-defect` entries with `sometimes`, ref #3482, direction 5 to 7.
- The coordinator's review of 8c2c1102e..4e7a23548 (3 findings, 1 Medium): the compiler and CMake versions a build reports are compared by major and minor and printed, because the hosted image moves by a patch between the draft on develop and the tag build; an intended entry inside an element a `sometimes` entry covers whole is not stale when that entry matched; negative tests for each condition of that rule.
- Run 5 (head 4e7a23548, 469 s): 73 differences, 70 approved, all seven screenshots among them. The three not approved were the field list again, in the other direction: v0.6.9 answered 5 fields and v0.7.0 answered 7. So the race is in both builds and is not a regression of v0.7.0. The file holds both directions now, each with `sometimes` (76 entries): v0.7.0 losing the fields as `regression`, v0.6.9 losing them as `old-build-defect`.
- Coverage on the real candidate: 127 commands listed, 115 sent, 10 excluded with a reason, 2 only in the candidate; 70 Lua names listed, 17 called (the rest are tables, constants and bindings that need a window); 7 screenshot scenarios, drawn twice.

## Deviations from plan

- **Plan stress-test (2026-12-28, high effort, before any code):** 3 Critical, 7 High, 6 Medium, 2 Low, all taken into §§ 1 to 6 above. The ones that changed the design: every step declares an expected outcome and a candidate mismatch fails the run (two builds failing alike compared equal); a fresh stand-in per build on a pinned port (the second build saw the first one's issues); the queue session is split so the database is read while the rows are queued; entries take exact `from` and `to` and `*` needs a `count` (the draft had a `<present>` placeholder); an image region must fit the change; steps for commands the old build lacks run after the candidate's record is complete; the candidate's own image noise is a difference; the `secret-setting` rule replaces `encrypted-setting` (the product keeps a clear-text key when encryption fails); a `--draft` run in the installer lane.
- **`volatile-column` leaves the three tick columns out entirely.** The plan compared set against unset. Whether a replay tick fell before the build quit is timing, and an exact-match approvals file cannot absorb a difference that comes and goes.
- **A repeated difference is folded.** One changed setting showed in the files after each of the six sessions, so one intended change needed six entries. An identical difference in the database, the files or the read set is listed once, with the other sessions named.
- **No plan lock.** `lock-claim.sh` could not push `refs/locks/release-gate-r5-differential` (HTTP 403 for this session's token); the work went on without one and the pull request carries no `lock-slug:` line.
- **Source check of the step table (2026-12-28).** An agent read the commands at v0.6.9, v0.7.0 and HEAD against every step. Eight expectations were wrong and are corrected: `ticket.create` in read-only mode is `backend-error`; the command-line runs use `offline.prune_dead` (`cache.recreate` is newer than v0.7.0); `sync.full` is sent as a dry run only (v0.7.0 lists it as destructive, and confirmed it recreates the cache from the endpoint's thread); `pane.focus` goes by id; three pane closes, not four; `view.delete` of the only view is refused before its dry run; `lua.approve-script` on a missing file is `validation-error`; the column commands use the keys `id` and `field:<id>`. `whisper.cancel-download` was not classified. A step for a command only the candidate has may name `lead` steps sent before it (`pane.reopen` needs a closed pane).
- **Adversarial review of the harness (2026-12-28, high effort, read-only): 1 Critical, 6 High, 11 Medium, 5 Low.** Fixed on the branch, each with a test: a reorder hidden by an added element; the dock layout lost in `imgui.ini`; streams empty in both builds passing (the driver now fails a record with no walked Lua state, no drawn scenario, no cache rows, no write, or no captured client output); `*` approving any read request; `spawn-chatter` removing warnings; a parameter called `summary` stripped as prose; the old build's unanswered steps passing as differences. Also: an image entry states its pixel count; `also_in` is part of an entry; a lone table reports its row count; every HTTP method is recorded; the client's output goes to files with a bounded wait; the same installer on both sides is refused. Left for a follow-up, declared in "What it does not cover": the run-clock window is the whole run; query strings are compared decoded; `run_tool` of `upgrade-matrix.py` has no timeout of its own (the job's applies).
- **The desktop is not widened.** Both builds draw at whatever size the runner gives; the report prints the size, and a window smaller than the scenarios ask for clips both alike.
- **First real run (2026-12-28, v0.7.0 against v0.6.9, windows-2022): both builds driven in 454 s; three failures, no difference listed.** `ai.dump-request` needs `provider` and `prompt`; the stand-in did not serve `/rest/api/3/user/search`; and v0.6.9 drew `user-info-desktop-unified` two ways in two runs (151415 of 769972 pixels), which stopped the whole comparison. Changed: one scenario that cannot be compared is a failure of its own and the rest is still compared; an OLD build whose two captures disagree is drawn up to twice more and the first two that agree are compared, with a note (the candidate is never drawn again).
- **Second real run (2026-12-28, head c4e390017): both builds driven in 466 s; 125 differences.** 61 were the run's own identity in a name or a value (process ids in log names, a clock time in a snapshot name, a memory address in a Lua key, the build's commit, time and branch, and the timings `debug.grid.edit-burst` answers): two rules added (`build-identity`, `run-identity-name`) and that step's six duration members compared by type, the rest of its answer exactly. 59 are intended changes with an entry each (#2035, #2081, #2013, #1941, #1966, and #2116 for the branch each release was built from, which is shown and approved, not replaced). The names of the installed files joined the surface stream, to see whether the bundled scripts are there before the first start. 13 are unexplained and have no entry: Lua script approvals on a fresh profile (4 in v0.6.9, none in v0.7.0), the synthetic `history` and `comments` fields missing from `fields.list_available`, and `show_lua_automation_window`.

## Verification (actual)

- `bash scripts/dev/test-release-differential-bats.sh`: 101 passed, 0 failed. Upgrade matrix 81/0, workflow shape 77/0, release gate 54/0, release fixtures 41/0, workflow lint OK, docs check clean.
- The lane `Release differential` on the final head: see the pull request for the run and its result.
- Not verified: the screenshot differences by eye (the artifact host is closed to the sessions that did the work); `release.yml`'s job `verify-differential` in a real release run (it runs first at the next tag or rehearsal); GitHub, Linear and Plane.

## Archive (post-ship — DO IN THIS PR, never a follow-up)

- [x] § Implementation log, § Deviations and § Verification (actual) filled.
- [x] `> **Status**:` set to `shipped` and the file moved to `docs/plans/shipped/` in the same pull request.
- [ ] `docs/plans/INDEX.md` regenerated.
