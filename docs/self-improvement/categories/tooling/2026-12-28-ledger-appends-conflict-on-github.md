# Two PRs that each append a ledger row conflict on GitHub

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-28
- **Observed on**: #3472 and #3480
- **Status**: open

## What happened

`autonomy-grants.jsonl` and `merge-snapshots.jsonl` get their new rows at the end of the file, so two open PRs that each append one conflict. When the first merges, the second needs develop merged in, and its CI starts again. On 2026-12-28 that hit #3472 and #3480.

`merge=union` in `.gitattributes` makes the local merge automatic. It does not prevent the conflict: GitHub ignores the attribute. #3476 showed it on the same day, blocked as conflicting with `applied.md` as its only conflicting file, which has had `merge=union` for months.

## Concrete next action

Store new rows in files that no two PRs share, for example one file per branch or per row in a folder, as the backlog entries do. The writers (`autonomy-mode.sh`, `merge-snapshot-append.sh`) and the readers (`merge-snapshot-holes.sh`, `postmortem-owed.sh`, `git-janitor.sh`, the merge watcher) live in the agent layer, except `verifier-labels.py` and the check for unsaved rows in `worktree.sh`, which are in `scripts/dev/` here. They must read the old file and the folder together. Until then, keep ledger rows out of feature PRs and ship them in one log PR per round.
