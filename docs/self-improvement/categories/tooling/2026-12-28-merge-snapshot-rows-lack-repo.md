# Merge-snapshot rows for layer pull requests do not name the repository

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-28
- **Observed on**: two independent reviews of the pointer bumps to 54dd96d and 58d2edd
- **Status**: open

## What happened

`safe-merge.sh`, run from a layer checkout with `MERGE_SNAPSHOT_LEDGER` set to the host ledger, appends a row with the layer pull request's number and no repository. In `docs/self-improvement/merge-snapshots.jsonl` the rows for layer pull requests 78 to 81 therefore read as host pull requests with those numbers. Nothing reads the rows wrongly today; a later audit that joins rows to host pull requests would.

## Concrete next action

Have the layer's merge-snapshot append step write a `repo` field (`owner/name` of the checkout it runs in) on every row, and treat a row without it as a host row. Do not hand-edit the existing rows.
