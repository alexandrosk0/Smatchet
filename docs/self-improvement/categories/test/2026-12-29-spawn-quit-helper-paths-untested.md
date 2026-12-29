# Three paths of `QuitSpawnedChild` have no test

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

`scripts/dev/test-spawn-outcome.sh` covers a refused `app.quit` after a good run and after a timeout. The retry after `rate-limited`, the poll that keeps the exit code of a child that ended by itself, and the calls from the two `catch` blocks in `CliDispatch.cpp` were checked by reading only.

Found in the review of #3504.

## Proposed change

Put the decision (refusal, child state → retry, leave or stop) in a pure function in `Source/Standalone/CliSpawnExit.cpp` and test it in `tests/Core/CliSpawnExit.test.cpp`.
