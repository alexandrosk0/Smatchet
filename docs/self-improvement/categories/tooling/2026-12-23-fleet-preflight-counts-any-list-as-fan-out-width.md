# fleet-preflight reports a false fan-out width for any list in the script

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-23
- **Observed on**: the Batch 33 historical review, preflighting its review workflow script.
- **Status**: open

## What happened

`agent-layer/agents/scripts/core/fleet-preflight.sh` (check 6) takes the longest array literal anywhere in the script as the fan-out width. A JSON-schema `required` list or a list of allowed values with more entries than there are slots therefore raises the width warning, and `--strict` fails, although the script never runs that many agents at once. A script that bounds its own concurrency is reported the same way. The review script had to build its lists from a split string to get past it.

## Concrete next action

- Count only arrays passed to `parallel(` or `pipeline(`, directly or through a named constant, and skip arrays that hold only string literals inside a schema object.
- Add bats cases: a long `required` list with a small fan-out passes, and a long item list passed to `pipeline(` still warns.
