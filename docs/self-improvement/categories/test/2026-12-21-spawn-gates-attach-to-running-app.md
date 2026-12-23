# `--spawn` scripts can run against the developer's running app and real profile

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-21
- **Observed on**: the PR that isolated `scripts/dev/test-command-contract.sh`.
- **Status**: open

## What happened

Two separate hazards, both seen on `test-command-contract.sh`:

1. **Attach instead of spawn.** `cmd <name> --spawn` first talks to whatever answers on the resolved port (`--mcp-port`, `SMATCHET_MCP_PORT`, `instance.json` under the user-data dir, else the default) and launches its own instance only when nothing answers. With a Smatchet already running, a script that passes no `--mcp-port` drives that instance. `SMATCHET_TEST_PORT=<n>` in front of the command does nothing: the binary never reads it.
2. **Real profile.** Without `SMATCHET_USER_DATA`, `main.cpp` dispatches `cmd` before it resolves the platform profile, so the CLI parent reads no saved MCP token and mints a spawn token, while the `--ephemeral` child loads the saved one: the handshake fails (HTTP 401) and the child is left running. App startup also writes config migrations into the profile. The log sink follows `LOCALAPPDATA`, not `SMATCHET_USER_DATA`.

## Other scripts with the same gap (read from the source, not run)

| Script under `scripts/dev/` | Profile isolated | `--mcp-port` |
|---|---|---|
| `test-ai-assistant.sh` | no | no (sets `SMATCHET_TEST_PORT`) |
| `test-whisper-ai-assistant-autosend.sh` | no | no (sets `SMATCHET_TEST_PORT`) |
| `test-whisper-roundtrip.sh` | no | no (sets `SMATCHET_TEST_PORT`) |
| `test-ai-prefs-validator.sh` | no | no |
| `test-grid-edit-perf-baseline.sh`, `test-grid-edit-perf-postfix.sh` | no | no |
| `perf-run.sh` | no | no |
| `test-callstack-tooltip-hover.sh` | no | yes |
| `test-lua-error-log.sh` | no | yes |
| `test-theme-roundtrip.sh` | no | yes |
| `test-spawn-mcp-default-auth.sh` | yes | no |

`local/manual-*.sh` also pass neither; the AI ones need the real profile's provider keys by design. `test-ui-automation-reload-hooks-race.sh` opts out of isolation with a stated reason.

The bucket-E drivers isolate without moving `LOCALAPPDATA` (only `test-ui-window-expand.sh` passes `--shadow-platform-dirs`), so their app logs still land in `%LOCALAPPDATA%\Smatchet`.

## What would close it

Give each script the two things `test-command-contract.sh` now has: `ui_test_isolate_home` and an explicit `--mcp-port`. Extend the `tests/bats/ui_driver_filters.bats` preamble ratchet to every script that passes `--spawn`. Product side, worth a GitHub Issue: `cmd --spawn` should work on a machine with a saved token, a failed spawn handshake should stop the child it launched, and `--spawn` attaching to a running instance should say so.
