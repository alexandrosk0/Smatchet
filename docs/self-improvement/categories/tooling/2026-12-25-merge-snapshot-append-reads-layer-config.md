- 2026-12-25 · code-review · [tooling] · P2 — merge-snapshot-append.sh writes wrong facts when it backfills from a mounted layer

Details:
`agents/scripts/core/merge-snapshot-append.sh` writes the ledger under `$PROJECT_ROOT`, but reads `requiredContexts` from
`$_msa_root/project.config.json`. From the mounted layer that is the layer's own config, so a row lists its 3 checks
instead of the project's 23. Override labels are also stripped seconds after a merge, so a backfill that reads the
current labels records none. `postmortem-owed.sh` trusts a ledger row over live data, so a wrong row hides an escape.
Check names hold commas, which the red-checks CSV argument splits.

Concrete next action:
Read the config from `$PROJECT_ROOT` first; give a backfill the labels from the issue events at `mergedAt`; accept the red
checks as a JSON array. Then check the older rows that list 3 contexts. Until then set `MERGE_SNAPSHOT_CONFIG_FILE`.

Status: open
Last-reviewed: 2026-12-25
