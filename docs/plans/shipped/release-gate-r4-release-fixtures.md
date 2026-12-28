# Plan — Release gate R4: release fixtures kept forever, and an explicit cache format version
<!-- plan-date: 2026-12-26 -->

> **Slug**: `release-gate-r4-release-fixtures`
>
> **Status**: `shipped`

## Context

[`docs/audits/TESTING_INFRA_AUDIT.md`](../../audits/TESTING_INFRA_AUDIT.md) § 6.3 row R4 and finding 17: nothing tests that the current code can read data written by a released build. Re-checked at develop `cb1fb13`:

- `tests/fixtures/config/` holds `v4.json` and `v5.json` (hand-written, layout schema 4 and 5); `ConfigManager::kCurrentLayoutSchemaVersion` is 10.
- `rg user_version Source tests scripts` has no hit: the cache database carries no format version, and the tests that need an older cache recreate it with inline SQL (`tests/Core/LocalCacheTicketsV2Migration.test.cpp`, `tests/Core/LocalCacheIdentityRekey.test.cpp`).
- No file under `tests/fixtures/` was written by a released binary.

The owner asked for the release gate to be implemented gate by gate ("start with R1 and R2 on the release workflow and go all the way"); R1 and R2 are PR #3371. This plan is R4 only. After it lands: every published release from v0.6.9 on has a fixture set written by that release's own binary under `tests/fixtures/releases/<version>/`, a unit test opens every set with the current code and fails when one cannot be read or is skipped, and the cache database states its format in `PRAGMA user_version`.

## Approach

**Fixtures come from the published binaries, on a Windows runner.** A released Smatchet is a Windows executable; this repository's Linux lanes build only a unit-test subset, so no Linux job can run one. `scripts/publish/capture-release-fixtures.py` downloads the published portable zip of a version (or takes a local zip or exe), runs the executable against an empty, isolated user-data directory (`SMATCHET_USER_DATA`) with the Linear fixture backend that ships in release builds (`SMATCHET_TEST_LINEAR_BACKEND_FIXTURE`, read by `AppController::Initialize` at both tags), holds one hidden instance open (`--ephemeral --mcp-port N`, the way the build's own `cmd --spawn` starts one) and drives it through its local command endpoint, then asks it to quit and requires a clean exit. It copies the files that build wrote into a set directory with a `manifest.json` that records how the set was made (asset name and SHA-256, the commands sent and whether each succeeded, the runner image) and what the set must hold, read from the captured database (tickets, queued creates, row counts, `user_version`). A new workflow, `.github/workflows/release-fixtures-capture.yml`, runs the script on `windows-2022` for the versions asked for and uploads the sets as an artifact; this session downloads the artifact and commits it unchanged. The script never rewrites a captured file: a set is bytes a release wrote, or it is not committed. Rejected: building the tags from source on Linux (not the shipped binary, and the standalone does not build there), Wine (not installed in the lanes, and not how users run it), and writing the old formats with current code (the fabrication finding 17 is about).

**The workflow is also the script's test.** It runs on `workflow_dispatch` (inputs: versions) and on a pull request that changes the script, the workflow, or the capture input. A change to the capture path is therefore exercised against a real published release before it merges, and the release-time hook (below) is one more caller of the same script.

**`PRAGMA user_version` is a stamp, not a gate.** `kCacheFormatVersion` is 1. At the end of `InitSchema` the cache reads `user_version`: 0 (every database made before this change, and a new file) is set to 1; 1 is left alone; a higher number is left alone and logged once. Nothing else changes on disk. The stamp is one 4-byte header field that SQLite writes atomically in its own transaction; an interrupted or failed stamp leaves 0, and the next open stamps it. A failed stamp never fails the open (the database is fully usable unstamped); a corruption error from it raises the existing corruption latch. Because the schema is additive-only (Persistence invariant), a database stamped by a newer build is still readable by this one, so it opens normally and its stamp is never lowered. Builds through v0.7.0 never read or write `user_version`. By default a user who goes back to one of them does not meet the stamped file at all: those builds keep the database in the working directory, and this build copies it to the user-data directory and leaves the original. On a file both share (an absolute path), the older build opens it and SQLite keeps the stamp, but it does not see rows this build has already moved to site keys; queued writes there are held, not lost.

**The compatibility test is strict about its own inputs.** `tests/Core/ReleaseFixturesCompat.test.cpp` reads `tests/fixtures/releases/index.json`, lists the set directories on disk, and fails when the two differ, when a set named in a floor list compiled into the test (`v0.6.9`, `v0.7.0`) is missing, or when the fixture root is not found. For each set it copies the files to a temporary directory and opens the copy with the current code: the database with `LocalCacheManager` (no rebuild, no quarantine, every manifest ticket and queued create present, `user_version` stamped, the one-time migrations lose no row, the upgraded schema holds every table and column of the current schema snapshot), the config with `ConfigManager`, the views and panes files with their loaders. No set holds a field-catalog cache, so the test has no reader for one, and a set that holds a file without a reader fails (§ Deviations from plan); a reader must be added before such a set is committed. The one exception is `imgui.ini`, which has no reader and is accepted as checksum-only. A cache-schema snapshot test (`tests/Core/CacheSchemaSnapshot.test.cpp`) pins the tables, columns and indexes a fresh database gets, so a schema change shows up in review as a diff of `tests/fixtures/cache-schema/schema-v1.txt`.

## Interface contracts

- **SQLite cache format** (`Source/Core/src/Persistence/`): `PRAGMA user_version` becomes meaningful. New constant `smatchet::persistence::kCacheFormatVersion = 1` and pure decision `DecideCacheFormatStamp(int onDisk)` → `CacheFormatStamp::{Stamp, Current, NewerOnDisk}` in the new header `Source/Core/include/Persistence/CacheFormatVersionPure.h`. Values: 0 = unstamped (pre-R4 or new), 1 = today's additive schema. A later bump is reserved for a versioned step under the Persistence additive rule; an additive column or table does not bump it. No table, column, index or row changes. Additive, and invisible to builds that predate it.
- **`LocalCacheManager`** (`Source/Core/include/Persistence/LocalCacheManager.h`): new public `int ReadFormatVersion()` (takes a `ConnGuard`, returns `PRAGMA user_version`); new private `void StampFormatVersion_(const ConnGuard& guard)` called as the last statement of `InitSchema(const ConnGuard&)`, so the three callers of `InitSchema` (the constructor's retry loop, `RebuildFreshAfterCorruption`, the repair path through it) are covered without a change at any call site. No signature of an existing method changes; `ISyncCache` and `ILookupCache` are untouched.
- **Fixture set layout** (`tests/fixtures/releases/`): `index.json` (`{"schema":1,"sets":["v0.6.9","v0.7.0"]}`), `_capture-input/linear-backend.json` (the synthetic tracker data every capture loads), and per version a directory with `manifest.json` (`schema` 1; `version`, `asset{name,sha256,size}`, `captured{at,by,runner}`, `steps[]`, `files[]{name,size,sha256}`, `expect{tickets[],pending_creates[],backend_keys[],user_version,layout_schema_version,config{}}`) and the captured files under their own names. Documented in `tests/fixtures/releases/README.md`.
- No tracker interface, command registration, Lua binding, MCP schema, config key or view storage changes.

## Files to modify

Product (Persistence):

1. `Source/Core/include/Persistence/CacheFormatVersionPure.h` — new; the constant and the pure stamp decision.
2. `Source/Core/include/Persistence/LocalCacheManager.h` — declare `ReadFormatVersion` and `StampFormatVersion_`.
3. `Source/Core/src/Persistence/LocalCacheManager.cpp` — define both; call the stamp at the end of `InitSchema`.
4. `Source/Core/src/Persistence/AGENTS.md` — one invariant bullet for the format version.

Tests:

5. `tests/Core/LocalCacheFormatVersion.test.cpp` — new; characterization first (an unstamped and a higher-stamped database keep their rows and their stamp through an open), then the stamp behaviour.
6. `tests/Core/CacheSchemaSnapshot.test.cpp` and `tests/fixtures/cache-schema/schema-v1.txt` — new; the schema snapshot.
7. `tests/Core/ReleaseFixturesCompat.test.cpp` — new; the compatibility test.
8. `tests/support/CacheSchemaDump.h` — new; the normalized schema dump both tests use.
9. `tests/CMakeLists.txt` — list the three new test files in `SmatchetTsanTests` and `SmatchetTests`.
10. `tests/bats/release_fixtures.bats`, `scripts/dev/test-release-fixtures-bats.sh` — new; the capture script's manifest, verify and privacy checks against a stub executable.

Capture and fixtures:

11. `scripts/publish/capture-release-fixtures.py` — new; `capture`, `verify`, privacy scan.
12. `.github/workflows/release-fixtures-capture.yml` — new; the Windows capture job.
13. `tests/fixtures/releases/README.md`, `index.json`, `_capture-input/linear-backend.json`, `v0.6.9/**`, `v0.7.0/**` — new.
14. `.gitignore`, `.gitattributes` — the set directories are exempt from the app-local-state ignore rules and from line-ending normalization, so a set is committed byte for byte.

Docs and ledgers:

15. `docs/audits/TESTING_INFRA_AUDIT.md` — mark R4 and finding 17 with what now exists.
16. The release-time hook follow-up — a new `test` backlog entry of 2026-12-26, since done and archived in `docs/self-improvement/categories/applied.md`.
17. `docs/self-improvement/autonomy-grants.jsonl` — grant rows.

### File-level changes

| File | Symbol |
|---|---|
| `Source/Core/src/Persistence/LocalCacheManager.cpp` | `LocalCacheManager::InitSchema` |
| `Source/Core/src/Persistence/LocalCacheManager.cpp` | `NoteIfCorruption_` |
| `Source/Core/include/Persistence/LocalCacheManager.h` | `RecoveryReport` |

## Existing utilities reused

- `LocalCacheManager::InitSchema` (`Source/Core/src/Persistence/LocalCacheManager.cpp`) — the one place every open path initialises the schema; the stamp goes at its end.
- `LocalCacheManager::NoteIfCorruption_` — raises the corruption latch from the stamp's error path.
- `smatchet_tests::TempDbFile` (`TempDbFile.h`) and `tests/support/ScopedTempDir.h` — temporary files for the copies the tests open.
- `SMATCHET_TESTS_REPO_ROOT` (compile definition on both test targets, `tests/CMakeLists.txt`) — locates the fixture root without a working-directory guess.
- `json_safe::ParseBounded` (`Source/Core/include/Json/BoundedJsonParse.h`) — parses the manifest and index.
- `Sha256` (`Source/Core/include/Sha256.h`) — the test checks each captured file against the manifest digest.
- `ConfigManager`, `FieldCatalogCache` loaders — the readers under test.
- `scripts/publish/test-release-smoke.sh` — precedent for driving a packaged exe with `cmd ...`; not edited (PR #3371 changes it).

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted or split.

## UX Pillar callouts

- **Pillar 1 (perf, 144 Hz / 6.94 ms steady-state)**: no impact (the stamp runs once per cache open, on the open worker; no per-frame code changes).
- **Pillar 2 (UI-thread never blocks > 100 ms without visible cue)**: no impact (`InitSchema` already runs on the open worker; one `PRAGMA user_version` read, and one write on the first open only).
- **Pillar 3 (never crash)**: the stamp catches `std::exception`, logs and continues; a failed stamp cannot fail the open.
- **Pillar 4 (accessibility — keyboard nav / font scaling / WCAG AA)**: no impact (no UI).
- **Pillar 6 (offline-first)**: no row, table or queue is touched by the stamp; a failed stamp leaves the database as it was; a database stamped by a newer build opens normally and is never downgraded, rebuilt or refused.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

1. **PR-fast CI** — fires as usual; the map entry for `Source/Core/src/Persistence/LocalCacheManager*.cpp` is `cell-edit-burst`, which does not reach `InitSchema` after start. No baseline change expected.
2. **Pillar 2 static scanner** — N/A: no new I/O reachable from `ImGui::*`; `InitSchema` is worker-only.
3. **Dispatcher drain** — N/A: not touched.
4. **Visible-cue bucket-E harness** — N/A: no new stall path; the added work is one pragma read (microseconds) per open.
5. **Marker inventory** — N/A: no new markers.

**Pre-push local check**: N/A in this container (the standalone app does not build on Linux); the Perf PR-fast lane is the gate.

## Risks / non-goals

- **A stamp write on a database another process holds.** `InitSchema` already runs with the open's busy handler, and the stamp is skipped when the value is not 0, so a steady-state open adds no write. A `BUSY` on the first stamp is logged and retried at the next open.
- **A read-only or failing file.** The stamp failure is swallowed with a `LOG_WARN`; behaviour is exactly today's.
- **An older build meets a stamped database.** Builds through v0.7.0 never read `user_version` (no reference in `Source/` at either tag). By default they go on using their own pre-upgrade copy in the working directory; on a shared file they open it as before and the stamp survives, with the site-key caveat in § Approach.
- **A newer build's stamp meets this build.** Opened normally, stamp untouched, one `LOG_WARN`. Tested.
- **A future non-additive change.** Out of scope; the version number gives that change a place to be recorded, and its plan must be safe for builds already released, which open the file as is.
- **Fixture privacy.** The capture runs in a neutral directory on a hosted runner with synthetic tracker data; the script scans every captured file (text and database bytes) for the runner's user name, machine name, profile path and anything shaped like a token, and fails the capture on a hit rather than rewriting a file. The scan has limits: a machine or account value shorter than five characters is not searched for (it would match ordinary words), and the credential check knows a fixed list of token shapes, not every secret. A passing scan is therefore not proof of absence; the neutral directory and the synthetic data are the first line, and a new set's files are small enough to read in review.
- **Fixture size.** Each set is a config, a small SQLite file and a few JSON and INI files; the script refuses a set over 2 MiB.
- **What a release build does not write.** The Linear fixture backend is read-only and may publish no field catalog, so a set may hold no field-catalog cache or no queued field edit. The manifest records what was written; the test asserts what the manifest lists, and requires the config, the database and at least one ticket in every set.
- **`.github/` change.** The new workflow is a guarded path (the root `AGENTS.md` rule that a change to what guards the repository needs the owner): it is not merged on a green gate alone; the PR is left for the owner.
- Non-goals: R3 (install and upgrade matrix), R5–R9, the database-schema part of R6 beyond the snapshot named here, any change to `release.yml`.

## Implementation handoff

N/A — single slice, Persistence (`Source/Core/src/Persistence/AGENTS.md`), done by the plan's author. Order inside the slice:

1. Plan (this file).
2. Characterization tests and the schema snapshot, green on unmodified product code.
3. Capture script, workflow, capture input; run the workflow on the branch and commit the two sets it produced.
4. `user_version` (product) with its tests; the compatibility test.
5. Docs, ledgers, PR.

Pre-resolved decisions: additive-only schema (no table or column changes; `user_version` is a header field); one connection, one lock (`ReadFormatVersion` opens with a `ConnGuard`, `StampFormatVersion_` takes the caller's guard); the stamp is not routed through `RunTxn_` because it runs inside `InitSchema` under the constructor's guard, as the rest of schema-init does, and raises the latch itself through `NoteIfCorruption_`.

## Verification

- **Test-first (keep this bullet)**: today's open path is pinned by `tests/Core/LocalCacheManager.test.cpp`, `LocalCacheManagerCorruption.test.cpp` and `LocalCacheManagerOpenOptions.test.cpp`, none of which looks at `user_version` or at an older file's rows surviving an open. `tests/Core/LocalCacheFormatVersion.test.cpp` (characterization cases: an unstamped legacy-shaped file and a file stamped 7 both keep every row, and today's open leaves both stamps as they were) and `tests/Core/CacheSchemaSnapshot.test.cpp` land before the product commit and pass on unmodified code. The product commit then changes one expectation (0 becomes 1).
- **Bucket A (pure-logic doctest, `test-authoring` skill § Unit rig)**: `DecideCacheFormatStamp` table; stamp on a new file, on an unstamped file with rows, idempotence over repeated opens, a higher stamp left alone, a stamp after a corrupt-file rebuild, a stamp failure that does not fail the open; the schema snapshot; the release-fixture compatibility cases, including the negative ones (a set missing from the index, an index entry with no directory, a floor set missing, a truncated database, a digest mismatch) run against temporary copies. Run locally: `cmake --build --preset ninja-test-linux && ctest --preset ninja-test-linux`.
- **Bucket E (ImGui Test Engine, `cmake --build --preset ninja-ui-test-msvc`)**: N/A — no UI.
- **Bash-driver scenario / screenshot / sanitizer**: `tests/bats/release_fixtures.bats` drives the capture script with a stub executable (manifest shape, `--verify` catching a changed file, the privacy scan refusing a planted user name). The capture workflow run on this PR is the end-to-end check against the two published releases.
- **Build gate**: CI Windows lanes (`SmatchetStandalone` and `SmatchetCore_DX12` both compile `LocalCacheManager.cpp`); not buildable in this Linux container.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: run against this plan before the product commit; outcome recorded in § Verification (actual).
- **Manual residue**: none planned. The release-time capture step in `release.yml` is a follow-up (see § Out of scope), tracked by the backlog entry in § Files to modify row 16.

## Open questions

None open. Decided without asking (autonomous mode; listed in the PR body under *Decisions taken*, grill answers logged as one `pause` grant):

- *What does an older build do with a stamped file?* Ignores the stamp; by default it uses its own older copy (§ Approach).
- *May a later plan choose what released builds do with a higher stamp?* No. Their behaviour is fixed: open as is. A bump has to be safe under that.
- *Is a seed config compatible with "written by the released build"?* Yes, when recorded: the build rewrites the file with its own keys, and the manifest names the seed.
- *Which captured files must have a reader?* All but `imgui.ini`; the test fails on any other file it cannot read.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- **The capture step in `release.yml`.** PR #3371 changes that workflow. After it merges, a step after the publish step runs `capture-release-fixtures.py --version <tag>` and opens a PR with the new set (until then the workflow is dispatched by hand). Follow-up, tracked in the backlog entry.
- **R3, R5–R9** — other sessions or later plans.
- **Fixture sets for releases before v0.6.9** — no action; the two latest are the floor the audit names.
- **A Jira-shaped set.** The Jira fixture hook is compiled only into UI-test builds, so a release binary cannot produce one without credentials. No action.

## Implementation log

- `815898ef`, `d906040f` · this plan.
- `26e1de23` · capture script, the Windows capture workflow, the synthetic capture input.
- `19e02c83` · characterization tests for the cache open on old files (before any product change) and the schema snapshot.
- `165467cd`, `b224cad3`, `1de687b4` · capture rework after review: one held instance driven over its command endpoint, confirmed destructive commands, manifest scan, sets exempt from ignore rules and line-ending normalization.
- `61c65ebd`, `b2a988c3`, `305adf28` · fixes from the first two capture runs on `windows-2022`: read-only first-run profile, profile paths in the config, work-directory naming.
- `2b93e02b` · product: `CacheFormatVersionPure.h`, `StampFormatVersion_`, `ReadFormatVersion`, the Persistence leaf invariant; the format-version tests switch from characterization to the stamp.
- final commit · the v0.6.9 and v0.7.0 sets (workflow run 51953414497), `index.json`, README, `ReleaseFixturesCompat.test.cpp`, the bats suite, docs and ledgers.

## Deviations from plan

- **The capture drives one held instance over its command endpoint**, not one `cmd --spawn` per command: a spawned instance quits right after its command, before the sync has written the tickets.
- **The set's config starts from a seed** (`{"read_only_mode": false}`, recorded as `captured.seed_config`). A first-run profile is read-only and refuses the queued create; clearing it by command works in v0.6.9 and v0.7.0 but current code refuses that over the endpoint, so a seed is the route that keeps working for later releases.
- **The build runs under a profile inside the scratch tree.** Both builds save default paths under the user's profile into the config; the privacy scan refused the first complete capture for it. The paths in the sets are `C:/smatchet-fixture/...`. The work directory is no longer a scan needle; a component equal to the account or machine name is refused up front instead.
- **The stamp is decided again under an `IMMEDIATE` transaction** (review finding): with a plain read-then-write, this build could lower a stamp a newer build wrote between the two statements.
- **No `smatchet_field_catalog_cache.json` in either set.** The Linear fixture backend publishes no catalog, so the builds wrote none. The audit row names that file; a set that holds one needs a backend the release binary can serve without credentials, which does not exist today.
- **The upgraded-file schema check compares table and column names**, not full lines: a column an old build created and one a later `ALTER TABLE` added may differ in their default.
- **`tests/support/LocalCacheManagerTestAccess.h` gained `StampFormatVersion`** (not in § Files to modify): the only way to test a stamp that cannot be written and the lock hand-over.
- **During development the sets reached this session through the job log**, because the session's network could not reach the artifact store. That step and the branch `push:` trigger were removed before the pull request opened. The bytes were checked against each manifest's SHA-256 with `verify`.
- **The compatibility test reads the catalog cache only once a set has one.** § Approach promised a `FieldCatalogCache` read "when the release wrote one"; no set has the file, so there is no reader, and the test fails on a set that holds a file without a reader (`HasReader` / `IsChecksumOnly`). `imgui.ini` is checksummed only.
- **The identity re-key has its own case.** The two migrations the plan named are already flagged done in both sets, so they prove only that a second run changes nothing; the move to site keys is the one with work to do on these files.
- **`grill-with-docs` ran after the product commit**, not before it, and without a user (autonomous mode): see § Verification (actual).
- **Schema snapshot regenerated after develop gained two columns.** While this PR was open, #3409 added `pending_field_edits.queued_account` and `pending_field_edits_dead.queued_account` (`TEXT NOT NULL DEFAULT ''`, through `AddColumnIfMissing`). The branch was merged with develop and `tests/fixtures/cache-schema/schema-v1.txt` regenerated with `SMATCHET_UPDATE_CACHE_SCHEMA_SNAPSHOT=1`; the diff is those two lines. `kCacheFormatVersion` stays 1: an additive column does not bump it (Interface contracts), and version 1 is in no release yet. The compatibility test requires each upgraded release set to hold every column of the snapshot, so it now also proves the v0.6.9 and v0.7.0 caches gain both columns on open.

## Verification (actual)

- `SmatchetTsanTests` (Linux, `ninja-test-linux`): 2,528 cases passed, 1 skipped. Includes `cache format version*` (7 cases), `cache schema*` (2), `release fixtures*` (7, with the negative cases).
- `tests/bats/release_fixtures.bats`: 15 of 15, including `verify` over the two committed sets.
- `capture-release-fixtures.py verify --root tests/fixtures/releases --require v0.6.9 --require v0.7.0`: both sets match their manifests.
- Capture end to end: workflow run 51953414497 on `windows-2022`, both published builds, success. Two earlier runs failed and are the source of the fixes above.
- Code review: six rounds on Opus over the growing diff; every finding fixed (listed in the pull request).
- Not run locally: MSVC builds, `SmatchetTests` (Windows), bucket E. They run in CI on the pull request.
- `grill-with-docs` (non-interactive, a separate Opus pass over the plan, the Persistence leaf and glossary, ADR-0018, ADR-0026, Pillar 6, the audit row and the implementation): the additive-only, "record, not a gate" policy agrees with all of them; no ADR is needed. Twelve findings, all applied: the downgrade statement now accounts for the cache-location change and the site-key move; the test gained the re-key case and the reader lists; the README says what in a set does not come from the build alone and which files are read; the "a later plan decides what older builds do" wording is gone from the header, the leaf and this plan; the audit and backlog note the missing catalog cache; "format version" and "release fixture set" are in the Persistence glossary; stale "empty directory" and "release checklist" wording is corrected. Deferral residue sweep: clean.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
*The `git mv` is the step that reliably gets dropped (empirically ~62% of post-ship plans drifted stale-in-place). Bind it to the impl-log write: in the SAME PR that populates the three sections above —*
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
3. *regen the index: `bash agent-layer/agents/scripts/core/test-plan-index.sh --fix`.*
