# Contract snapshots: owner decisions on enforcement, and the surfaces still not covered

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-26
- **Status**: open
- **Last-reviewed**: 2026-12-28 (steps 1 and 2 done: the full application's entries are in the `*-app.snap` files, the UI-side Lua names in `lua-api-ui.snap`; what is left needs an owner decision)

## What happened

Release gate R6 ([plan](../../../plans/shipped/release-gate-r6-contract-snapshots.md)) freezes the command list, the MCP tools, the config keys, the tracker requests and the Lua API as files under [`tests/contracts/`](../../../../tests/contracts/README.md). What the snapshots do not hold:

- data members of bound Lua types (`Ticket.id`);
- config keys that `Load` accepts and `Save` never writes, and the views, panes and recents files;
- tracker requests sent only on an error path, a second page, or an input shape the driver does not use;
- the MCP protocol envelope and the standalone command-line flags.

Two things that make a snapshot change "a deliberate, reviewed act" are also convention only: the `contract-change:` line in the pull request body is not checked by CI, and `Mobile — POSIX core compile gate (Linux clang)`, the job that runs most of the tests, is not a required check in branch protection (merges are blocked on any red check by the merge-gate poller, not by GitHub).

## Concrete next action

1. Done: `test-ui-contract-app-profile.sh` compares the running application's commands, MCP tools and settings keys with the `*-app.snap` files.
2. Done: `RegisterLuaUiApi` (`AppController_LuaBindings_UiApi.cpp`) holds the UI-side names, ImGui-free, and `SmatchetLuaTests` walks it.
3. Owner decision: make `Mobile — POSIX core compile gate (Linux clang)` a required check, and add a CI step that fails a pull request which changes `tests/contracts/*.snap` without a `contract-change:` line.
