# Frozen contract surfaces

Release gate R6 of [`docs/audits/TESTING_INFRA_AUDIT.md`](../../docs/audits/TESTING_INFRA_AUDIT.md) § 6: the surfaces other programs and scripts depend on are written down here, one file per surface, and a test compares each file with what the code produces. Any difference fails the test. Changing a file in this directory is a contract change and is reviewed as one.

## The surfaces

| File | What one line is | Built by | Test binary |
|---|---|---|---|
| `commands.snap` | a command (category, flags), an alias, an argument (type, required, default, bounds) or one allowed enum value | `RegisterBuiltinCommands` + `RegisterViewCommands` + `RegisterPaneCommands` into the app's registry | `SmatchetCommandsTests` |
| `mcp-tools.snap` | an MCP tool and which clients `tools/list` shows it to, one property of its input schema (required or not, JSON schema), or one allowed enum value | `smatchet::mcp::pure::AppendRegistryToolEntries` (the function `tools/list` calls) plus `run_lua` | `SmatchetCommandsTests` |
| `config-keys.snap` | a key of `smatchet_config.json` with its JSON type and default | `ConfigManager::Save(TrackerConfig())` into an empty profile | `SmatchetCommandsTests` |
| `requests-jira.snap`, `requests-github.snap`, `requests-linear.snap`, `requests-plane.snap` | one HTTP request an operation sends: method, path, query, headers, body | every virtual of the six tracker role interfaces, called on the real client against the loopback fixture | `SmatchetCommandsTests` |
| `commands-app.snap`, `mcp-tools-app.snap`, `config-keys-app.snap` | what the full application (MCP, AI, Whisper and Lua on) adds to the three files above or changes in them; secret keys are left out of the last one | the running application's own registry, and the settings-file image of `TrackerConfig()` | the UI-test build, `scripts/dev/test-ui-contract-app-profile.sh` (Windows on CI) |
| `lua-api.snap` | a global with its Lua type and whether the sandbox blocks it, or a member of the table the sandbox hands a script | `smatchet::lua::InitLuaCore` on a bare state, then `CreateSandboxEnvironment` | `SmatchetLuaTests` |
| `lua-api-ui.snap` | what the app's own Lua state adds to `lua-api.snap` or changes in it (`imgui`, `ai`, `SmatchetDrawList`); the automation worker and the MCP server run scripts without these | the same, plus `smatchet_lua_init_detail::RegisterLuaUiApi` with empty function bodies | `SmatchetLuaTests` |

The database schema snapshot belongs to release gate R4 and is not here.

## Format

`<id> => <value>`, one entry per line, sorted by id. Lines that start with `#` are the header. The files are compared exactly; there is no tolerance and no ignore list.

Text that would differ between two runs or two machines is replaced before it is written: the fixture's address becomes `<fixture>`, a date-time keeps its format and loses its digits (`<time dddd-dd-ddTdd:dd:ddZ>`), a multipart boundary becomes `<boundary>`. A header that carries a credential keeps its name and scheme and loses its value (`authorization: Bearer <redacted>`). The request tests fail if a fixture credential, in clear or base64, appears in any entry or in any checked-in request file.

A snapshot records what the code does today, not what it should do. A line that looks wrong is a finding about the code; fix the code and regenerate.

Command summaries, argument descriptions and tool descriptions are prose and are not frozen.

## When a test fails

The message lists every entry that differs and starts with a verdict:

- **BREAKING**: an entry was removed or its value changed (a removed command, a retyped argument, a removed config key, a changed default, a different request), or a new entry was added that existing callers cannot satisfy (a new required argument on an existing command or tool, a free-form argument that becomes restricted to an enum, a new command that takes over the name of an alias, or any new request an operation sends).
- **ADDITIVE**: only new entries (a new command, a new optional argument, a new allowed enum value, a new config key, a new Lua function).

If the change was not intended, fix the code. If it was, regenerate the file and say so in the pull request.

## Regenerating

A test never rewrites its file in a normal run, and refuses to when `CI` is set. Regeneration is its own command:

```bash
bash scripts/dev/update-contract-snapshots.sh              # every surface
bash scripts/dev/update-contract-snapshots.sh --only lua   # or: --only commands
bash scripts/dev/update-contract-snapshots.sh --only app   # the *-app.snap files
```

The `*-app.snap` files hold only the difference from the other files, so a command that every build has never changes them. They come from the UI-test build of the application (`SMATCHET_EXE`), and `--only app` is the one way to rewrite them. It compares with the other files as they are on disk, so when a change touches both, regenerate the others first. An entry that moves to the light build leaves its `-app` file; that is reported as a removal and breaks nobody.

The other files need the two test binaries. On Linux:

```bash
cmake --preset posix-core-check -DSMATCHET_BUILD_TESTS=ON
cmake --build --preset posix-core-check --target SmatchetCommandsTests

cmake --preset posix-core-check -B build/posix-lua-tests -DSMATCHET_BUILD_TESTS=ON \
      -DSMATCHET_WITH_LUA_AUTOMATION=ON -DSMATCHET_BUILD_LUA_TESTS=ON
cmake --build build/posix-lua-tests --target SmatchetLuaTests
```

The script does not build. It fails if a binary writes fewer files than it owns, which is what a binary built before a test existed does; a binary built from other sources writes the surface of those sources, so build from the tree you are committing.

`SMATCHET_COMMANDS_TESTS_BIN` and `SMATCHET_LUA_TESTS_BIN` point the script at binaries elsewhere. The first four surfaces are generated from the `posix-core-check` build only: `SmatchetCommandsTests` is the one test binary that links every command and the real tracker clients, and it is built on Linux.

## When a pull request turns red without a push

The status `Contract snapshots are current` goes red on an open pull request when `develop` has changed a snapshot, or the code behind one, since its tests ran, in a way that both could be green and `develop` red after the merge. Merge `develop`, run `update-contract-snapshots.sh` (with `--only app` when a `*-app.snap` file is involved), read the difference and push once. The rule and its limits are in the header of [`scripts/ci/stale-contract-snapshots.py`](../../scripts/ci/stale-contract-snapshots.py).

## The rule for a change

1. Read every changed line of the diff the script prints. A removed or changed line is something a script, an MCP client, a saved config file or a tracker server relied on.
2. Commit the snapshot in the same pull request as the code that changes the surface.
3. Add a line to the pull request body: `contract-change: <surface> — additive|breaking — <why>`.
4. A breaking change also needs what the surface's users need: an alias for a renamed command, a migration for a renamed config key, a note in the changelog.

A snapshot committed by an agent in autonomous mode is listed in the pull request as *not checked by a human*, as a golden image is ([`golden-image-approval.md`](../../agent-layer/docs/agent-rules/golden-image-approval.md)).

## What is not covered

- **The Windows names of the secret keys.** `config-keys.snap` lists the secrets under their Linux names; on Windows they are written as `*_enc`, and only when set. `tests/Core/ConfigManager.test.cpp` covers those names.
- **Data members of a bound Lua type** (`Ticket.id`): sol2 resolves them without a table entry. Of the UI-side functions only the names are recorded, as for the rest of the Lua API; no test here runs them.
- **Config keys that are read but never written**: legacy aliases that `Load` accepts, and the separate views, panes and recents files.
- **Requests the fixture's answers do not lead to.** Each operation runs once against a backend that answers with a small success body; a request sent only after an error, on a second page, after a non-empty answer (GitHub's sub-issue request follows an issue that reports sub-issues), for an input shape the driver does not use, or only once the client holds loaded data (Plane's `Reader.ProbeIssueExists` asks the server only about an issue row it has already loaded, and each operation runs on a fresh client) is not recorded. An operation that sends nothing is recorded as `sends-no-request`, so one that starts to send is caught. Of a multipart body only the parts are recorded (name, filename, content type), not their bytes. The headers the HTTP library adds to every request (`User-Agent`, `Host`, `Accept-Encoding`, `Content-Length`, `Connection`) are left out, and path and query are recorded decoded, so a change in percent-encoding alone is not seen.
- **The MCP protocol envelope** (`initialize`, resources, the order of `tools/list`) and **the standalone command-line flags**.

These are tracked in [`docs/self-improvement/categories/test/2026-12-26-contract-snapshots-full-feature-profile.md`](../../docs/self-improvement/categories/test/2026-12-26-contract-snapshots-full-feature-profile.md).
