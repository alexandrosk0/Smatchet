# No test covers the transitions prune call in `AppController::PruneEditMetaCacheToActiveTickets`

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Observed on**: PR #2537, merged under `tests-out-of-band`; see the 2026-11-28 entry in [`postmortems.md`](../../postmortems.md).
- **Status**: open

## What happened

#2537 made `AppController::PruneEditMetaCacheToActiveTickets` also call `IssueTransitionsCacheService::PruneLiveToActiveTickets`. The callee has tests in `tests/Core/IssueTransitionsCacheService.test.cpp`. Nothing under `tests/` calls the `AppController` method, so removing the new call would leave the suite green. The authoring host could not build an `AppController` posix test.

## Concrete next action

Add an `AppController` posix test that seeds a live transitions entry for an issue outside the active tickets, calls the prune hook, and asserts the entry is gone while an active issue's entry stays.
