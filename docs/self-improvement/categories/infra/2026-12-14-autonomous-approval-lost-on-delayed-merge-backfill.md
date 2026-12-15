# An autonomous merge that lands late loses its `approval` stamp on the backfilled merge row

- **Category**: infra
- **Priority**: P3
- **Date**: 2026-12-14
- **Observed on**: CodeRabbit on alexandrosk0/Smatchet#2721 (thread on the `agent-layer` pointer), deferred from that PR as a heavy lift.
- **Status**: open

## What happens

With autonomous mode on, `safe-merge.sh` exports `SNAPSHOT_APPROVAL=autonomous` and logs a `merge` grant before it arms the merge. It then waits about 120 seconds for the merge to land and writes the merge row. If the merge lands after that wait, the script exits without writing a row. A later `git-janitor.sh` backfill writes the row instead, but it runs in a different process that never saw `SNAPSHOT_APPROVAL`, so the row has no `approval` field. `merge-snapshot-append.sh`'s idempotency guard then stops any later correction.

The audit trail itself survives: the `merge` grant row in `docs/self-improvement/autonomy-grants.jsonl` is written before the arm and names the PR. Only the convenience stamp on the merge row is lost. `AI_POLICY.md` and `autonomy-mode.md` already say a missing `approval` field is not proof of a human approval.

## Concrete next action

1. When the janitor backfills a merge row, look up a `merge` grant for the same PR in the grants ledger and set `approval: autonomous` from it. Alternatively, persist the approval next to the merge obligation that `safe-merge.sh` already files.
2. Add a bats case: arm under autonomy, let the merge land after the wait, backfill, and assert that the row carries `approval`.
