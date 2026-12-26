<!-- index-summary: release gate R6 — snapshot tests that freeze the command, MCP tool, Lua API, config key and tracker request contracts -->
# Plan — Release gate R6: frozen contract surfaces
<!-- plan-date: 2026-12-26 -->

> **Slug**: `release-gate-r6-contract-snapshots` (matches this file's basename without `.md`).
>
> **Status**: `shipped`

## Context

[`docs/audits/TESTING_INFRA_AUDIT.md`](../../audits/TESTING_INFRA_AUDIT.md) § 6 defines the release gate. Row R6:

> **Frozen contract surfaces.** Snapshot tests for the command list and argument schemas, MCP tool schemas, the Lua API, config keys, the database schema and per-backend request shapes. Changing a snapshot is a deliberate, reviewed act.

It closes accidental interface breaks: a renamed command, a removed argument, a changed default or a changed request body that no existing test asserts. Today the nearest pins are a floor (`all.size() >= 80` in `tests/Commands/BuiltinCommandsDispatch.test.cpp`), an exact scenario-name set (`tests/Core/SmatchetScenarioRegistry.test.cpp`), a `run_lua` schema check (`tests/Plugins/Mcp/McpToolSchemas.test.cpp`) and per-request body assertions in the backend `*Http.test.cpp` suites. None pins a whole surface, and the repo has no text-snapshot helper.

The owner asked for the release gate "all the way", one gate per session. This plan is R6 only. **The database schema snapshot is not in it**: the R4 session owns the cache database code in this round and adds that snapshot there.

**Intended outcome**: after this lands, a change to any of the five surfaces below fails a test with a diff that names the entries and says whether the change is breaking or additive, and the only way to make the test pass again is an explicit regeneration command whose output is a reviewable text diff.

## Approach

**One helper, five generators.** `tests/support/ContractSnapshot.h` holds the whole mechanism: an entry map (`id → value`, ordered), a line-based file format, an exact comparison with a classified diff, and the regeneration switch. Each surface contributes only a generator that fills the entry map **from the running code**:

| # | Surface | Generated from | Snapshot file | Test binary |
|---|---|---|---|---|
| 1 | Commands and argument schemas | `CommandRegistry::All()` after `RegisterBuiltinCommands`, `RegisterViewCommands` and `RegisterPaneCommands` on a headless `AppController` | `tests/contracts/commands.snap` | `SmatchetCommandsTests` |
| 2 | MCP tool names and input schemas | the `tools/list` builder the server itself calls, over the same registry, plus `BuildRunLuaToolEntry()` | `tests/contracts/mcp-tools.snap` | `SmatchetCommandsTests` |
| 3 | Lua API | the globals of a `LimitedLuaState` after the production `smatchet::lua::InitLuaCore`, and which of them the script sandbox blocks | `tests/contracts/lua-api.snap` | `SmatchetLuaTests` |
| 4 | Config keys, types and defaults | the JSON that `ConfigManager::Save(TrackerConfig{})` writes into an empty profile | `tests/contracts/config-keys.snap` | `SmatchetCommandsTests` |
| 5 | Tracker request shapes | every HTTP request the real `JiraClient`, `GitHubClient`, `LinearClient` and `PlaneClient` send to the loopback fixture server while one shared driver calls each role-interface operation | `tests/contracts/requests-{jira,github,linear,plane}.snap` | `SmatchetCommandsTests` |

**Why `SmatchetCommandsTests`.** It is the one target that links the whole core (`SmatchetCore_PosixCheck`) with cpr and httplib, so it can build the real registry and drive the real clients, and it is the binary that runs on Linux, on every code PR (`mobile-posix-core-check`) and in a cloud container. `SmatchetTests` cannot host the registry (its header comment in `tests/CMakeLists.txt` says why) and does not build on Linux. The cost is the feature profile of that lane, stated under § Risks.

**Format.** UTF-8 text, one entry per line, `<id> => <value>`, sorted by id, `#` comment header naming the surface, the generating test and the regeneration command. No timestamps, versions, ports, absolute paths or host names. One entry per line makes the review diff the contract diff.

**Comparison and classification.** The test loads the file, parses it into the same map, and compares exactly. A mismatch fails with one line per difference (`- removed`, `~ changed` with both values, `+ added`) and a verdict:

- **BREAKING** — an id was removed, a value changed, or an added entry is one the surface marks as breaking (a new *required* argument on an existing command; any new request an operation did not send before).
- **ADDITIVE** — only new ids, none marked breaking (a new command, a new optional argument, a new config key, a new Lua global).

Both need the snapshot regenerated; the message says which kind it is so the reviewer knows what they are approving.

**Never empty.** Every surface declares a floor (minimum entry count, set just under today's size). The test fails when the generator yields fewer entries than the floor, when the snapshot file is missing, or when it parses to fewer entries than the floor. Zero matching zero cannot pass.

**"A deliberate, reviewed act."** Three parts, modelled on [`golden-image-approval.md`](../../../agent-layer/docs/agent-rules/golden-image-approval.md):

1. A normal run only reads. Nothing in the test writes a snapshot unless `SMATCHET_UPDATE_CONTRACT_SNAPSHOTS=1` is set, and with `CI` set that variable makes the test **fail** instead of write, so a CI lane can never heal itself.
2. Regeneration is its own command, `bash scripts/dev/update-contract-snapshots.sh`, which runs the two binaries with the switch on and then prints `git diff --stat -- tests/contracts`. It is the only documented way to change a snapshot.
3. The snapshots live alone in `tests/contracts/`, with a `README.md` that states the rule: a `.snap` diff in a PR is a contract change; the PR body names it (`contract-change: <surface> — breaking|additive — <why>`), and a breaking one updates the matching user guide (`docs/guides/{cli,mcp,lua}.md`). The golden rule's "a snapshot taken while a bug is live certifies the bug" applies: regenerate only after reading the diff the failing test printed.

**Request shapes: what is recorded.** Method, path, query (keys sorted, values kept — the driver's inputs are constants), a fixed allow-list of contract headers, and the body *shape*: JSON with every scalar replaced by its type name, except a GraphQL `query` document, which is kept with whitespace collapsed because the document is the contract. Credentials never reach the file: `Authorization` is reduced to its scheme (`Basic <redacted>`, `Bearer <redacted>`, or `<redacted>` for Linear's bare key), `x-api-key` to `<redacted>`, and no other header outside the allow-list is written (`User-Agent` carries a version, `Host` a port). A separate assertion scans both the generated text and the checked-in file for the fixture credentials and fails if one appears.

**Request shapes: completeness.** C++ cannot enumerate the virtuals of `ITrackerIssueReader` and its five sibling role interfaces, so the driver's operation table is written by hand. To keep a new operation from being left out, a test scans the six role headers for `virtual` declarations (using `tests/_helpers/source_literal_scan.h`) and requires every method name to be either driven or listed in a `kNoRequestOperations` table with a reason (`BuildBrowseUrl` — builds a string, sends nothing). A new virtual fails that test until someone decides which it is.

**One product change.** `AppendRegistryToolEntries` sits in an anonymous namespace of `McpPlugin.cpp`, a file no test target compiles. It moves, body unchanged, into `McpJsonRpcPure.{h,cpp}` as `smatchet::mcp::pure::AppendRegistryToolEntries(commands, localCommandLine, mcpLuaAllowed, out)`; the one caller passes `smatchet::session::LaunchedByLocalCommandLine()` for the new parameter, which was read inside the function before. Behaviour is identical. This is the "smallest read-only seam" the R6 brief allows where a surface has no introspection path.

## Interface contracts

- **MCP `tools/list` wire format**: unchanged. `AppendRegistryToolEntries` gains an explicit `bool localCommandLine` parameter and a public home; the JSON it appends is byte-identical.
- **`CommandRegistry`, `Command`, `ParamSpec`**: read only (`All()`, public members).
- **`ITrackerBackend` and its six role interfaces**: read only; no virtual added, removed or changed.
- **sol2 bindings**: read only. The Lua test walks `lua_State` globals; it registers nothing.
- **Config format**: read only. The test saves a default `TrackerConfig` into a `TestEnvGuard` directory.
- **Test support**: `JiraCatalogHttpFixture` gains `SetRequestObserver(std::function<void(const httplib::Request&)>)`, called from `Dispatch` for every request before routing, and `SetFallbackJson(body)` for unscripted routes. Both default to today's behaviour (no observer, 404).

## Files to modify

### File-level changes

| # | File | Change | Symbol |
|---|---|---|---|
| 1 | `tests/support/ContractSnapshot.h` (NEW) | entry map, file format, load, compare, classified diff, update switch | `smatchet_tests::contract::CheckSnapshot` |
| 2 | `tests/Commands/ContractSnapshotHelper.posix.test.cpp` (NEW) | the helper's own tests: removed / changed / added / breaking-added, empty and missing file, floor, update refused under `CI` | — |
| 3 | `tests/Commands/CommandContractSnapshot.posix.test.cpp` (NEW) | surfaces 1 and 2 | — |
| 4 | `tests/Commands/ConfigContractSnapshot.posix.test.cpp` (NEW) | surface 4 | — |
| 5 | `tests/Commands/TrackerRequestContractSnapshot.posix.test.cpp` (NEW) | surface 5: recorder, shared operation driver, per-backend scripts, completeness scan, secret scan | — |
| 6 | `tests/support/TrackerRequestRecorder.h` (NEW) | renders an `httplib::Request` into a redacted, deterministic entry | `smatchet_tests::contract::RenderRequest` |
| 7 | `tests/Lua/LuaApiContractSnapshot.test.cpp` (NEW) | surface 3 | — |
| 8 | `tests/support/JiraCatalogHttpFixture.h` | request observer + fallback body | `SetRequestObserver` |
| 9 | `tests/CMakeLists.txt` | list files 2–5 at the end of `add_executable(SmatchetCommandsTests`; add `Source/Plugins/Mcp/McpJsonRpcPure.cpp`, the `tests/support` + `tests/_helpers` + `Source/Plugins/Mcp` include dirs and `SMATCHET_TESTS_REPO_ROOT` to that target | `SmatchetCommandsTests` |
| 10 | `tests/Lua/CMakeLists.txt` | list file 7 at the end of `add_executable(SmatchetLuaTests`; add `SMATCHET_TESTS_REPO_ROOT` | `SmatchetLuaTests` |
| 11 | `Source/Plugins/Mcp/McpJsonRpcPure.h`, `Source/Plugins/Mcp/McpJsonRpcPure.cpp` | new home of the tool-entry builder | `AppendRegistryToolEntries` |
| 12 | `Source/Plugins/Mcp/McpPlugin.cpp` | drop the anonymous-namespace copy, call the pure one | `BuildToolCatalogJson` |
| 13 | `tests/contracts/*.snap` (NEW, 8 files), `tests/contracts/README.md` (NEW) | the snapshots and the rule | — |
| 14 | `scripts/dev/update-contract-snapshots.sh` (NEW) | the regeneration command | — |
| 15 | `docs/guides/testing-surface.md` | one inventory row + pointer to `tests/contracts/README.md` | — |
| 16 | `docs/self-improvement/categories/test/2026-12-26-contract-snapshots-full-feature-profile.md` (NEW) | the residue under § Risks | — |

`tests/Core/*.test.cpp` and `tests/Plugins/*/*.test.cpp` are guarded by a configure-time FATAL that requires each to be listed in `SmatchetTests`; the new posix files sit under `tests/Commands/` like the existing `*.posix.test.cpp` there, which that guard does not cover.

## Existing utilities reused

- `BuiltinsFixture` pattern — `tests/Commands/BuiltinCommandsDispatch.test.cpp` — headless `AppController` + `RegisterBuiltinCommands`.
- `Command::BuildJsonSchema` — `Source/Core/src/Commands/Command.cpp` — the published argument schema; the MCP snapshot uses its output, not a re-derivation.
- `BuildRunLuaToolEntry` — `Source/Plugins/Mcp/McpJsonRpcPure.cpp` — already pure and public.
- `JiraCatalogHttpFixture` — `tests/support/JiraCatalogHttpFixture.h` — the loopback server all four backends' HTTP suites already use; extended, not duplicated.
- `smatchet_tests::TestEnvGuard` — `tests/support/TestEnvGuard.h` — isolated user-data directory.
- `CoreFixture` / `LuaHostFixture` / `FakeLuaBindingHost` — `tests/Lua/LuaBindings.test.cpp`, `tests/support/` — a real `LimitedLuaState` with `InitLuaCore` and no UI.
- `CreateSandboxEnvironment` — `Source/Core/include/Lua/LuaSandboxEnv.h` — which globals a script cannot reach.
- `source_literal_scan.h` — `tests/_helpers/` — reading a product header from a test.
- `json_safe::ParseBounded` — `Source/Core/include/Json/BoundedJsonParse.h` — every JSON parse in the new tests (the `bare-json-parse-untrusted` rule covers test code too).
- `DefaultTrackerBackendFactory` — `Source/Core/include/Tracker/DefaultTrackerBackendFactory.h` — builds each backend the way the app does.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — one 12-line function moves between two files of the same plugin; no over-cap file is split.

## UX Pillar callouts

- **Pillar 1 (perf)**: no impact — the moved function runs once per `tools/list` request, off the UI thread, with the same body.
- **Pillar 2 (UI never freezes)**: no impact — no UI-thread code changes.
- **Pillar 3 (never crash)**: no product behaviour change. Test code follows the same rules: RAII, bounded parses, no raw `new`, file reads capped.
- **Pillar 4 (accessibility)**: no impact.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

N/A — the diff touches no file under `Source/Core/`. The product change is confined to `Source/Plugins/Mcp/` and moves one function without changing it.

1. **PR-fast CI** — N/A, no scenario path changes.
2. **Pillar 2 static scanner** — N/A, no new I/O.
3. **Dispatcher drain** — N/A.
4. **Visible-cue bucket-E harness** — N/A.
5. **Marker inventory** — N/A, no markers added.

## Risks / non-goals

- **Feature profile of the Linux lane.** `posix-core-check` builds with MCP, AI, Whisper and Lua off. The command, MCP and config snapshots therefore do not contain entries that exist only with those flags on: the `ai.*` commands, `view.toggle.mcp_server`, `view.toggle.scripts`, the Whisper plugin's commands, the `whisper_*` config keys and `show_lua_automation_window`. On Windows the secret keys are also written under `*_enc` names. Covering them needs the full-feature registry in a test binary, which exists nowhere today (the Windows rig cannot link the builtin command TUs), or a driver over the running app's `commands.list`. Not solved here; filed as the backlog entry in row 16 and named in the PR body. The snapshots' headers state the profile so nobody reads them as the full list.
- **Lua snapshot runs only on Windows CI.** `SmatchetLuaTests` is built by the Windows test presets. The snapshot is generated on Linux from the same sources (a local build of that target) and verified on Windows CI; a platform-dependent global name would show up there as a readable diff. The UI-only bindings (`imgui`, `ai`, `SmatchetDrawList`, the real `ui.*` bodies) are registered by `AppController::Impl::InitLuaUi`, a private member of an ImGui translation unit that no unit-test target links. They are not in this snapshot (the core no-op twins of `ui.*` and `register_*` are, so their names are frozen). Same backlog entry.
- **Request shapes depend on the fixture's answers.** A client that gets a 404 stops after its first request. The driver scripts enough of each backend's responses for multi-step operations to run through; each snapshot records exactly the requests sent against those scripted answers, and a request added behind a branch the script does not reach is not seen. The first request of every operation is always recorded.
- **Summaries and descriptions are not frozen.** They are prose read by people and models and change often; freezing them would turn every wording fix into a contract change. Names, types, required flags, defaults, enums, bounds and behaviour flags are frozen.
- **MCP `initialize` capabilities, the `smatchet://commands` resource and the HTTP routes** are built inside `McpPlugin.cpp` and need a running server. Not in this snapshot.
- **CLI flags of the standalone executable** (`--db-path`, `--mcp-port`, …) are parsed by if-chains in `Source/Standalone/` with no table to read. Not in this snapshot.
- **Conflict with sibling sessions**: no file here is in PR #3371's diff or in the `att-w3-s7b-comments` lock's write set. `tests/CMakeLists.txt` is appended to at the end of one target's list.
- **Non-goal**: the database schema snapshot (R4), and R3, R5, R7–R9.

## Implementation handoff

N/A — single session. Order inside it:

1. Helper + its own tests (row 1–2).
2. MCP seam (rows 11–12), then surfaces 1, 2 and 4 (rows 3–4).
3. Fixture observer and recorder (rows 6, 8), then surface 5 (row 5).
4. Surface 3 (rows 7, 10), generated with a local Linux build of `SmatchetLuaTests`.
5. Regeneration script, README, guide row, backlog entry.
6. For each surface: break it on purpose, see the test fail with the right verdict, revert.

## Verification

- **Test-first (keep this bullet)**: the only product change is behaviour-preserving (`AppendRegistryToolEntries` moves with its body unchanged) — `test-first: n/a — behaviour-preserving refactor`. The new MCP snapshot then pins its output.
- **Bucket A (doctest)**:
  - `SmatchetCommandsTests` — helper cases; `commands.snap`, `mcp-tools.snap`, `config-keys.snap`, four `requests-*.snap`; role-interface completeness scan; credential scan. Run: `cmake --build --preset posix-core-check --target SmatchetCommandsTests && ./build/posix-core-check/tests/SmatchetCommandsTests`.
  - `SmatchetLuaTests` — `lua-api.snap`. Locally on Linux from a one-off build directory; on CI by the Windows test lanes.
  - **Each test shown to fail**: one deliberate local break per surface, reverted — rename a command, make an optional argument required, flip a config default, change one request path per backend, remove one Lua global. Recorded in § Verification (actual) with the verdict line each produced.
- **Bucket E**: N/A — no UI.
- **Bash-driver**: `scripts/dev/update-contract-snapshots.sh` run on an unchanged tree leaves `git status` clean (idempotence check).
- **Build gate**: Linux `posix-core-check` locally (the Windows dual-target build is CI's; no `Source/Core/` file changes). `McpPlugin.cpp` is compiled locally in a second build directory with `SMATCHET_WITH_MCP=ON` to check the moved function's call site.
- **Lint gates**: `bash agent-layer/agents/scripts/project/test-lint-rules.sh --diff origin/develop`.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: run on this plan before implementation; outcome recorded in § Deviations.
- **Manual residue**: none. The uncovered feature-gated entries are a coverage gap with a backlog entry, not a manual step.

## Open questions

- Does `SmatchetLuaTests` build on Linux from a one-off configure (`SMATCHET_WITH_LUA_AUTOMATION=ON`, `SMATCHET_BUILD_LUA_TESTS=ON`)? Answered by a probe before step 4. If it does not, the Lua snapshot's first content comes from the failing Windows CI run's printed output, which costs one extra push.
- Can `RegisterViewCommands` and `RegisterPaneCommands` run on a headless `AppController` with a default `Views` and the global UI session? Answered by the first build. If one cannot, its commands are named in the PR body as not covered.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — nothing designed elsewhere is deferred by this plan; the residue is new and lives in the backlog entry of row 16. Grep of `**/CONTEXT*.md`, `docs/adr/` and `docs/self-improvement/categories/` for "contract snapshot" before finalising: no stray references.

- Database schema snapshot — R4's session.
- A `.coderabbit.yaml` path instruction or a CI check that enforces the `contract-change:` PR-body line — both files are guard files that need the owner; suggested in the final report.
- Full-feature (Windows, MCP + AI + Whisper + Lua UI) variants of the command, MCP, config and Lua snapshots — backlog entry.

## Implementation log

- **Helper**: `tests/support/ContractSnapshot.h` (format, exact compare, BREAKING / ADDITIVE verdict, floors, update switch refused under `CI`) and `ContractSnapshotDoctest.h`; four cases of its own in `ContractSnapshotHelper.posix.test.cpp`.
- **Commands and MCP tools**: `CommandContractSnapshot.posix.test.cpp` registers builtin, `view.*` and `pane.*` commands on a headless `AppController` (both open questions answered yes by the first build). 310 command entries, 311 MCP entries.
- **Config keys**: `ConfigContractSnapshot.posix.test.cpp`, 260 entries.
- **Tracker requests**: `TrackerRequestRecorder.h` plus `TrackerRequestContractSnapshot.posix.test.cpp`; one fresh client per operation against `JiraCatalogHttpFixture`, which gained `SetRequestObserver` and `SetFallbackHandler`. Requests recorded: Jira 49, GitHub 22, Linear 20, Plane 38.
- **Lua API**: `tests/Lua/LuaApiContractSnapshot.test.cpp`, 113 entries. `SmatchetLuaTests` builds and passes on Linux from `build/posix-lua-tests` (open question answered yes).
- **Product seam**: `AppendRegistryToolEntries` moved to `McpJsonRpcPure.{h,cpp}` with an explicit `localCommandLine` parameter; `McpPlugin.cpp` calls it.
- **Regeneration**: `scripts/dev/update-contract-snapshots.sh`; rule and gaps in `tests/contracts/README.md`; guide row; backlog entry.

## Deviations from plan

- **Request bodies keep their values**, not type names (plan-review finding): the driver's inputs are constants, and a type-only shape would hide a renamed enum value or a changed GraphQL variable. Date-times keep their format and lose their digits.
- **Headers by exclusion, not an allow-list**: every header except the transport's own is recorded, and one whose name says credential keeps its scheme only. A new header a client starts sending is then visible.
- **No `kNoRequestOperations` table**: an operation that sends nothing is recorded as `sends-no-request` from the run itself, which also catches one that starts to send.
- **One client per operation**, so one operation's cache cannot decide what the next sends.
- **MCP tools are split** into tool, property and enum-value entries (code-review finding): as one entry per tool, a new optional property read as BREAKING.
- **Enum handling** (code-review finding): one entry per allowed value, and `enum=restricted` on the argument, so restricting a free-form argument is BREAKING and a new allowed value is ADDITIVE.
- **The Lua walk starts from a bare state**, not `LuaHostFixture`, and reads the sandbox's own table copies (code-review finding): the fixture opens the same libraries itself and would have hidden one `InitLuaCore` stopped opening.
- **`SetFallbackHandler`** takes a handler, not a fixed body: answers differ by path.
- **`tests/_helpers/source_literal_scan.h`** is included by relative path; no include directory was added.
- **`grill-with-docs`**: run as an independent plan review before implementation (APPROVE-WITH-CHANGES; its findings are the first four bullets and the per-backend `#00` markers). A second independent review ran on the finished diff.
- **Not done, by design of this plan**: full-feature profile, UI-side Lua bindings, read-only config keys, MCP envelope, CLI flags — backlog entry `docs/self-improvement/categories/test/2026-12-26-contract-snapshots-full-feature-profile.md`.

## Verification (actual)

- `SmatchetCommandsTests` (Linux, `posix-core-check`): 297 cases pass, 18 of them contract snapshot cases. `SmatchetLuaTests` (Linux, `build/posix-lua-tests`): 93 cases pass. Baseline before the change: 279 cases pass.
- **Each test shown to fail** (deliberate local break, rebuilt, reverted):

  | Break | Surface | Verdict printed |
  |---|---|---|
  | rename `app.check_updates` | commands, mcp-tools | BREAKING (1 removed, 0 changed, 1 added) on each |
  | new optional argument `attach.open note` | commands, mcp-tools | ADDITIVE (0 removed, 0 changed, 1 added) on each |
  | the same argument made required | commands, mcp-tools | BREAKING (…1 added, 1 of them breaking) on each |
  | default of `ai_prefs_verify_on_save` flipped, `agents_md_global_path` no longer saved | config-keys | BREAKING (1 removed, 1 changed, 0 added) |
  | Jira `/watchers` path | requests-jira | BREAKING (0 removed, 1 changed) |
  | GitHub `/comments` path | requests-github | BREAKING (0 removed, 1 changed) |
  | Linear teams query document | requests-linear | BREAKING (0 removed, 2 changed) |
  | Plane `/work-items/` path | requests-plane | BREAKING (0 removed, 4 changed) |
  | `log_info` and `tracker.get_type` renamed | lua-api | BREAKING (2 removed, 0 changed, 2 added) |
  | snapshot file missing | every surface | fails: "cannot read … Create it with …" |
  | update switch with `CI` set | lua-api | fails: "never rewritten on CI" |

- **Determinism**: three read-only runs equal; two regenerations byte-identical (sha256).
- **Regeneration script**: exit 2 with `CI` set, on a bad `--only`, and on a missing binary (before anything is written).
- **MCP call site**: `McpPlugin.cpp` and `McpJsonRpcPure.cpp` compiled with `SMATCHET_WITH_MCP=ON` in a second build directory.
- **Gates**: `test-lint-rules.sh --diff origin/develop` pass; `dup_audit.py --diff origin/develop` clean; `scripts/dev/test-docs.sh` 19/19.
- **Not run locally**: the Windows build and `SmatchetLuaTests` on Windows (CI), and the MCP-on test rig `SmatchetTests`, which does not build on Linux.
- **Not checked by a human**: the eight snapshot files. They were generated and read by the agent that wrote the tests.
