# Two OfflineConflictModalPanes cases fail under Mesa in CI

- **Category**: test
- **Priority**: P2
- **Date**: 2026-11-27
- **Observed on**: the `Bucket-E Jira fixture-backend (Mesa GL, hard)` job of PR #2531 (run 46066840748), driver `scripts/dev/test-ui-offline-conflict-modal.sh`, both attempts.
- **Status**: open (in progress on `claude/b28fu-modal`, 2026-11-28; the driver stays out of the hard gate until a CI round with it in the loop is green)

## What happened

With `SMATCHET_UITEST_WITH_LOCAL_CACHE=1` the group runs for real. Locally (hardware GL, Windows) all 20 cases pass. On the Windows llvmpipe runner 18 of 20 pass and the same two fail on both attempts:

- `Text_CancelKeepsWhatWasTyped`: the `Cancel` click lands while a toast window (`##toast_hit_1`) covers it — the engine logs `Failed to move window '##toast_hit_1'! While trying to make space to click … over window 'ResolveMergeConflict'` and `Window 'ResolveMergeConflict' is not active (after aiming)`. The reopen succeeds, but the typed draft is not restored (`SmatchetOfflineConflictDraftRestoredForTest()` false; the text is the untouched conflict instead of `X` + conflict).
- `ConflictRow_ClickAndSpaceDoNotOpen`: `ItemClick '**/Conflict'` cannot hover the row — hovered id is 0 in `Smatchet - Active Project` although the row is found at the targeted position.

Both point at window state the driver does not control: the wrapped `test-ui-jira-deterministic-backend.sh` starts an unseeded profile (a fresh profile's toasts, and possibly its first-run banners, stay up; the log shows only the toast), unlike the `--seed` click-driving siblings. Whether the draft-not-restored result is only a consequence of the misdirected click, or a real Cancel-path bug when the modal is not the active window, is not established.

## Concrete next action

- Run the group under Mesa locally or in a scratch CI run with the profile seeded (or toasts dismissed before each case) and see whether both cases pass.
- If `Text_CancelKeepsWhatWasTyped` still fails with the modal not active, treat it as a product bug (Cancel through an inactive modal loses the draft) and file a GitHub Issue.
- Then add `test-ui-offline-conflict-modal` to the hard-gate loop of the `bucket-e-jira-fixture-mesa-gl` job.

## Progress 2026-11-28

- `Text_CancelKeepsWhatWasTyped`: root cause found, and it was a product bug. The engine moves the covering toast with `WindowMove` → `WindowFocus` → `ImGui::FocusWindow(toast)`, which runs `ClosePopupsOverWindow` and closes the resolver without Cancel, so the typed draft was dropped. The product's own `SetWindowFocus` (MCP `pane.focus` / `pane.next` / `pane.prev`) closes it the same way. `DrawOfflineConflictModal` now keeps the draft on the open-to-closed transition; the new case `Text_ClosedFromOutsideKeepsWhatWasTyped` covers both paths. `RunKeyboardCase` dismisses live toasts before each case.
- `ConflictRow_ClickAndSpaceDoNotOpen`: not fixed. The case now logs `row-diag` lines (row and window rects, the host clip and scroll, and every window under the aim point with the reason the hover search passes over it) so the next CI run names the cause. The CI log points at geometry, not a held ActiveId: the hovered window is the root host, not the table child.

