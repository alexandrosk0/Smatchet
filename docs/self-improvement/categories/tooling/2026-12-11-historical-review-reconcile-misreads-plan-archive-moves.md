# `historical-review-ledger-reconcile.sh` reads a shipped plan as a superseded finding

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-11
- **Observed on**: the 2026-12-11 reconcile in [`historical-review-findings.md`](../../historical-review-findings.md), findings F72 (#2461) and F76, F77 (#2465).
- **Status**: open

## What happened

The reconcile marked #2461 and #2465 `LIKELY-SUPERSEDED (fully superseded at develop)`. Both cite a plan under `docs/plans/active/` that has since moved to `docs/plans/shipped/`. The cited lines are unchanged in the shipped copies, so all three findings are still open.

Every one of the 67 open rows also carried `[dedup-hint: closed-issue/develop mention — verify]`. Each PR number appears somewhere on develop, so the hint was set on every row and told nothing apart.

## Why

The supersession probe is per PR, not per finding: the reconcile runs `historical-review-survivors.sh --pr <pr>` and reports `FULLY SUPERSEDED` when no line the PR introduced survives at develop. A path missing at develop counts as gone (`gone_paths`), and only renames inside the same commit are followed (`RENAME_ADDED`). A later plan archive (`git mv` from `active/` to `shipped/`) removes the path, so every line looks gone. The dedup hint comes from `finding-already-fixed.sh "<pr>" "#<pr>"`: a closed Issue that mentions the number, or any develop commit that changed the number of occurrences of `#<pr>` (`git log -S`). The batch that records a finding writes `#<pr>` into the findings ledger, so that commit alone sets the hint for every swept PR.

## Concrete next action

- In `historical-review-survivors.sh`, follow later renames when testing survival, for example by resolving the path with `git log --follow --name-only` from the PR's merge commit to develop, or by trying the other plan tiers for a `docs/plans/<tier>/<slug>.md` path.
- Exclude commits that touch only `docs/self-improvement/historical-review-findings.md` (and other self-improvement ledgers) from the `git log -S` probe, or drop the hint when it fires on every row.
- Add a bats case: a finding on a plan that moved `active/` → `shipped/` with the line unchanged stays `OPEN`.
