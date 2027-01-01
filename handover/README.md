# Wave S handover

Temporary. This directory carries finished work between sessions and is never part of a pull request.
The commits below are parents of the commit that adds this file, so a fetch of the branch brings all of them.

| Group | Order | Branch topic | Commits to cherry-pick, oldest first | Description |
|---|---|---|---|---|
| A | 1 | grid-edit-burst | `0e3d9ffea4e1` `463503a9bb49` `04c2b10bc483` `e825c1065517` `7e3cfac264c2` | [body](bodies/grid-edit-burst.md) |
| A | 2 | scenario-local-default | `0145b687c6f0` `d8dc0e7a2003` | [body](bodies/scenario-local-default.md) |
| A | 3 | spawn-ready-proof | `d4778bb4a33c` `9fc13867db3a` | [body](bodies/spawn-ready-proof.md) |
| B | 1 | bug-report-privacy | `111281eedf8b` `f3c4fdf7a13e` `a0ba33065250` | [body](bodies/bug-report-privacy.md) |
| B | 2 | report-image-redaction | `fccc9a251818` `a271288786ad` | [body](bodies/report-image-redaction.md) |
| B | 3 | log-redaction-shapes | `c56e466a4d6f` | [body](bodies/log-redaction-shapes.md) |
| C | 1 | update-installer-trust | `cc112221b7ff` | [body](bodies/update-installer-trust.md) |
| C | 2 | dll-search-path | `9c129c1252ce` | [body](bodies/dll-search-path.md) |
| D | 1 | icon-asset-policy | `a0cf1a6466a5` `b58ab4b61a31` | [body](bodies/icon-asset-policy.md) |
| D | 2 | audit-utf8 | `7fbe150354c5` `3ac391c072f3` | [body](bodies/audit-utf8.md) |
| D | 3 | color-view-cache | `7604e917d31a` | [body](bodies/color-view-cache.md) |

**Reference tree:** `989202e1e7b2` has every item applied on develop as of #3573 plus #3601, with the conflicts resolved. On
Linux it passes 7,115 core and 618 command tests. Compare with it when a conflict comes up; do not merge it.

## Known conflicts

- `docs/security/attack-surface.md`: neighbouring list entries. `python3 handover/linemerge.py <file>` merges line by
  line where both sides have as many lines; otherwise keep both sides' changes.
- `docs/guides/cli.md` (scenario-local-default after grid-edit-burst): keep `debug.grid.edit-burst` in the Commands row
  and add the new scenario row.
- `BuiltinCommandsDispatch.test.cpp` (scenario-local-default after grid-edit-burst): keep both include lines.
- `CellEditBurstScenario.cpp`: scenario-local-default makes `LocalUserOnly()` true by default, so it also removes the
  override that grid-edit-burst adds.
- `TextRedaction.h` (log-redaction-shapes after bug-report-privacy): the new comment, plus the `[user]` line after the
  UUID line. Pass order in `TextRedaction.cpp`: URLs first, folders directly before long tokens.
- `AttachmentAppUpdateService.cpp` (update-installer-trust after #3601): neither line of the conflict stays.
- audit-utf8 overlaps #3593 in `BackendAuditTrail.cpp`; #3573 in `OfflineQueueService.cpp` is on develop and merges clean.

## Ledger rows

`ledger/*.append.jsonl` holds one row for each of two logs. Group A appends them to
`docs/self-improvement/autonomy-grants.jsonl` and `docs/self-improvement/merge-snapshots.jsonl` in its first pull
request.
