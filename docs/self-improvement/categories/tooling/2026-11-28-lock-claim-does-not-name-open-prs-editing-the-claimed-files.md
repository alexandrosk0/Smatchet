# A plan-lock claim does not name open PRs that already edit the claimed files

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-28
- **Observed on**: PR #2528, which opened on 2026-11-27 and by its merge on 2026-11-28 recorded waivers for two locks claimed that day over files it already edited, in the 2026-11-28 entry in [`postmortems.md`](../../postmortems.md).
- **Status**: open

## What happened

`lock-claim.sh` records a write set without asking which open PRs already change those files. The older PR learns of the claim when its own gate next judges it, and then needs a waiver or has to wait for work that started after it.

## Concrete next action

After a successful claim, list the open PRs whose changed files intersect the write set (`gh pr list --state open --json number,headRefName,files`), excluding the claiming branch, and print them as a WARN with the overlapping paths. Keep it advisory, and skip it with a notice when `gh` is unavailable.

Bats coverage: a fake `gh` reporting one open PR with an overlapping file yields the WARN and a zero exit; a disjoint one yields no output.
