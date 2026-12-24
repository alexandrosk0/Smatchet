# Two small gaps where `--spawn` meets the local-user-only commands

- **Category**: security
- **Priority**: P3
- **Date**: 2026-12-24
- **Observed on**: review of #2925 merged with #3021 and #3026, by reading
- **Status**: open

## What happened

- A local-user-only command run with `--spawn` uses an open window when one answers on the configured port. That window refuses it and says to use `--spawn`, which the user already did. Nothing is exposed, but the hint leads nowhere (`CliHelpAndAttach.cpp`, `CommandRegistry.cpp`, `docs/guides/cli.md`).
- The "launched by the local command line" flag lasts as long as the process, but the one-time token lasts only as long as the MCP server object. If someone changes the MCP settings by hand in a spawned app, the new server accepts the saved token, and its holder has command-line trust until that app exits. This is narrower than before #3021, when it was always so.

## What would close it

Skip the attach step for these commands, or change the hint. Clear the flag when the MCP server is replaced, with a test.
