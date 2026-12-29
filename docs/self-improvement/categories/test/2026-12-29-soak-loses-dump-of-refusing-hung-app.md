# The UI monkey soak gets no dump of an app that changed its MCP token and then hung

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

When a walk times out, the CLI asks the app to quit. An app whose token changed refuses, and the CLI stops it before `scripts/ci/ui-monkey-soak.sh` can take the dump. The run still fails and keeps its seed, but the stacks are lost.

Found in the review of #3504.

## Proposed change

An environment switch, set only by the soak script, that makes the CLI leave a refusing app alone after a timeout; the script then takes the dump and ends the app, as it does for other hangs.
