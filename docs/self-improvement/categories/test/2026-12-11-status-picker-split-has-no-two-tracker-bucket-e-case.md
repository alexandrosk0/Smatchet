# No bucket-E case covers the status pickers in a split over two trackers

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-11
- **Observed on**: PR #2690 (Issue #2489). The code-review LOW finding was "the routing is tested only at the service level".
- **Blocked by**: [`2026-12-05-bucket-e-has-no-github-or-linear-grid-pane.md`](2026-12-05-bucket-e-has-no-github-or-linear-grid-pane.md)
- **Status**: open

## What happened

#2489 changed both status pickers so they ask the tracker of the row's own pane, not the focused pane's tracker:

- the bulk "Set Status for N rows..." picker: `RefreshStatusPick` in `Source/Core/src/Ui/SmatchetBulkFieldEditPopup.cpp` latches `LatchPendingActionTargetForPane(req.PaneId)` once per pass;
- the single-cell status combo: `RenderSingleSelectEditor` in `Source/Core/src/TicketFieldEditor.cpp` latches `LatchDrawingPaneTarget`.

Bucket A covers the service's routing in `tests/Core/IssueTransitionsCacheService.test.cpp`:

- the other pane's tracker is asked, and the focused one is not;
- a retired pane starts no fetch;
- a remembered workflow loads only under its own key.

Bucket A does not reach the two UI call sites. If either one latched focus again, the suite would still pass.

A bucket-E case needs two panes on two different trackers. The harness cannot build that yet:

- It has one deterministic backend, the Jira fixture. `ScriptedTrackerBackendFactory` returns a bare `FakeTrackerClient(<kind>)` for any other kind, and that client has transitions off.
- A pane's `backendKey` follows the app's tracker type, so a test cannot make one pane a GitHub pane on its own. The blocking entry above tracks this.

There is a second difficulty. A real click on the other pane moves ImGui focus, and `pane.focus` calls `FocusWindow`, which closes the bulk modal. So the case has to get "rows in pane A, focus on pane B" in some way other than a click.

## Concrete next action

Once the blocking entry gives bucket E a credentialed non-Jira pane (e.g. `pane.new {"backend":"GitHub"}` against the fixture boot), add two cases to `tests/ui/bulk_field_edit.test.cpp`, reusing its `Setup` / `SelectRows` / `OpenBulkPopup` helpers and the fixture's `env.Fake`.

1. **Bulk picker.** Primary pane on the Jira fixture, with transitions scripted for three rows as in `Status_OffersOnlyMovesEveryRowAllows`. A second pane on the bare GitHub `FakeTrackerClient` (no transitions). Open the status picker on the primary pane's rows, then make the GitHub pane the focused context without an ImGui `FocusWindow`; a small `AppController` test seam may be needed. Assert two things:
   - `env.Fake->FetchIssueTransitionsCalls()` reaches 3;
   - `StatusCache.Applicable && From == Live`.

   Before #2489 the focused GitHub tracker answered "not applicable", so the picker fell back to the catalog list and no fetch ran.
2. **Single-cell combo.** The same two panes. Open the status combo in a primary-pane cell while the GitHub pane holds focus, and assert that the Jira fixture received the fetch for that row.

Both cases must fail on a build that latches the focused pane at either call site. Check this once by reverting the call-site latch locally before landing.
