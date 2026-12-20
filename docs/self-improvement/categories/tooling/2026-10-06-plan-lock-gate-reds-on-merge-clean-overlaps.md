# `Plan-lock gate` reds on a path overlap that a clean merge of the two pushed heads already shows is harmless

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-10-06
- **Observed on**:
  - PR #2313: merged under `plan-lock-out-of-band` over lock `shutdown-cancel-all-pane-syncs`, which overlapped `AppController.h`, `AppController_LocalCacheDb.cpp` and `tests/support/FakeTrackerClient.h`. See its [postmortem](../../postmortems.md#2026-10-06--pr-2313--override-plan-lock-out-of-band-over-a-live-lock-whose-three-overlapping-files-merged-clean-in-disjoint-hunks).
  - PR #2372: `fieldcatalog-snapshot`, four files, holder-agreed. See its [postmortem](../../postmortems.md#2026-11-03--pr-2372--override-plan-lock-out-of-band-over-the-live-fieldcatalog-snapshot-lock-with-the-holders-agreement).
  - PR #2375, #2385, #2389: five lock crossings (`status-bar-row-count`, `build-dir-gitignore-guard`, `fieldcatalog-snapshot`, `require-all-checks-green` twice), each disjoint-hunk; replayed `git merge-tree` against every holder's PR head is clean. See their [postmortem](../../postmortems.md#2026-11-10--pr-2375-2385-2389--override-plan-lock-out-of-band-over-path-only-overlaps-that-git-merge-tree-shows-clean-plus-a-moot-tests-out-of-band-on-2385-and-2389).
  - PR #2430, #2433: `bulk-edit-rows` crossings (#2434 open and pushed); replayed `git merge-tree` against #2434's head at each merge is clean, so #2433 would have needed no override. #2430's other crossing, `input-ux-wave1-palette`, is a real conflict and stays red, correctly. #2432 crossed `pane-picker-jira-sites` while its branch was not on origin. See their [postmortem](../../postmortems.md#2026-11-19--pr-2430-2432-2433--override-plan-lock-out-of-band-over-four-lock-crossings-two-of-them-merge-clean-against-the-holders-open-pr-plus-cr-out-of-band-on-all-three).
  - PR #2481, #2528, #2537: path overlaps waived by name; `git merge-tree` was not replayed for these, and #2537's body says its lock holder's branch was not on origin. See the 2026-11-28 entry in [`postmortems.md`](../../postmortems.md).
  - PR #2620: `input-ux-w3-filter-s5`, three files, user-approved; replayed `git merge-tree` against the holder's head (#2629, `db252cfaa`) is clean. See the 2026-12-08 PR #2620 entry in [`postmortems.md`](../../postmortems.md).
  - PR #2695: `input-ux-w3-tpl-s1-mention`, two files (`MarkdownPreviewRender.cpp`, `MarkdownPreviewPlan.test.cpp`), user-approved with a merge-second agreement; the holder had no PR yet, so `git merge-tree` could not be replayed. The holder's #2722 opened later the same day with #2695 already merged in. See the 2026-12-11 entry in [`postmortems.md`](../../postmortems.md).
  - PR #2730: `input-ux-w3-tpl-s2-mentions-flag`, one file (`AppController.h`), user-approved; replayed `git merge-tree` against the holder's head (#2762, `201b53da7`) is clean. See the 2026-12-16 entry in [`postmortems.md`](../../postmortems.md).
- **Status**: open

## What happened

Plan locks claim whole files, and `plan-lock-gate.sh` compares paths only. A lock that lists a widely shared file therefore reds every other PR that touches it while the lock lives, however far apart the two edits are. `Source/Core/include/AppController.h` (include fan-in baseline 70) and `tests/support/FakeTrackerClient.h` are such files.

#2313 added members and private methods to `AppController.h`, one line to the cache-recreate path in `AppController_LocalCacheDb.cpp` (reread the queue view from the new file), and scripted-fetch helpers to `FakeTrackerClient.h`. The lock holder, alexandrosk0/Smatchet#2291, changed other lines of the same three files. Both branches were on origin, and `git merge-tree --write-tree` of the two heads was clean in either order. That check had to be run by hand and recorded as a `plan-lock-disposition:`, and the merge still spent an override, while #2291 sat idle and red.

## Concrete next action

In `plan-lock-gate.sh`, after the path overlap is found and only for a lock whose `branch` is on origin:

- fetch that branch's head;
- run `git merge-tree --write-tree <PR head> <lock branch head>`;
- when the merge is clean, report the overlap as a WARN naming the slug, the files and both heads, and do not fail the job.

It stays red when the merge conflicts, when the lock's branch is not on origin (its edits are unseen, so the claim has to stand in for them), and when the lock is not attributable. The comparison basis stays the declared write set: the merge only relaxes an overlap the write set already found, so the gate does not start reacting to other open PRs.

Bats coverage:

- a disjoint edit to a claimed file merges clean and passes with a WARN;
- an overlapping hunk in the same file stays red;
- a claim whose branch is absent from origin stays red.

Replayed on #2313, the gate gives three WARNs and no red.

Separately, `lock-claim.sh` should drop write-set entries under `.claude/worktrees/<id>/`. `shutdown-cancel-all-pane-syncs` lists every path twice, once with that prefix, and those entries can never match a repo path.
