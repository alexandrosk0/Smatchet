# The ledger's override-label projection drops `bugbot-out-of-band`

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-28
- **Observed on**: the merge-snapshot rows for PR #2559 and #2562. Both PRs carried `cr-out-of-band` and `bugbot-out-of-band`; the projection returned only `cr-out-of-band`. Again on 2026-11-29 for #2572 and #2574, corrected the same way.
- **Status**: open

## What happened

`override_labels_csv` in `agent-layer/agents/scripts/core/safe-admin-merge.sh` keeps the labels listed in `merge_gates.override_labels` of the resolved config, plus a hardcoded fallback set. In the backfill run `MERGE_GATES_CONFIG_FILE` pointed at the host `project.config.json`, whose list has no `bugbot-out-of-band`. The fallback set has none either. The layer's own `project.config.json` does list it.

`postmortem-owed.sh` resolves the host list too, through `scripts/dev/project-config.sh`, with no fallback set. So for a merge with no snapshot row it does not see this label.

`merge-gates.sh` honours the label, and `safe-merge.sh` and `git-janitor.sh` build their rows with this projection, so their rows can lose a waiver. The two rows above were corrected by hand to match the labels on GitHub.

## Concrete next action

Add `bugbot-out-of-band` to the fallback set in `override_labels_csv` and to `merge_gates.override_labels` in the host `project.config.json`.

Bats coverage: a view carrying `bugbot-out-of-band` keeps it with the config unreadable and with a config that omits it. Also assert that every label the gate filter honours is in the fallback set, so the next new label cannot be dropped the same way.
