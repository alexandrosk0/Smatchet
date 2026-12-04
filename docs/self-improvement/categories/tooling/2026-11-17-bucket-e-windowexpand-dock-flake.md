# Bucket-E headless lane: two WindowExpand dock-node cases fail intermittently on identical code

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-17
- **Observed on**: PR #2440, `Bucket-E UI tests (Mesa headless GL)`, workflow run 44003734158, head `4adb75f`. First attempt 249 of 251; a re-run of the failed job on the same head passed. The previous head, `933b940`, has the same code and passed 251 of 251.
- **Status**: open
- **Recurred**: 2026-12-04, PR #2596 (see § Recurrence 2026-12-04). Priority raised P3 to P2: the case has now failed on code-identical heads in at least three separate runs (#2440, develop run 44917896468 via the retry-profile entry, #2596), each costing a manual re-run of a blocking lane.

## What happened

Two cases failed on the first attempt, both on a dock-node or window-sweep precondition:

- `WindowExpand/SplitterDragAfterMinimizeKeepsDocking`, `window_expand.test.cpp:708`, `'swept'` (the helper that sweeps the splitter did not report a sweep).
- `WindowExpand/ScriptingWindowContributesTabBarToggle`, `window_expand.test.cpp:792`, `'win != nullptr && win->DockNode != nullptr'`.

Neither case touches the piece-4.6 code. `SmatchetRegisterWindowExpandTests` is registered before `SmatchetRegisterGestureKeysTests` in `tests/ui/ui_tests_registry.cpp`, so the gesture-key cleanup cannot have leaked state into them, and every `GestureKeys` case passed in the same run. The identical code passed twice (the earlier head, and the re-run), so the cause is timing or dock realisation in the headless software-GL lane, the same property that stops the panel-resize case from running there (see `2026-11-17-bucket-e-headless-lane-realises-no-edge-panel`).

A first-attempt failure on a code-identical head makes the lane's per-test verdicts, which are blocking, cost a manual re-run each time it recurs.

## Recurrence 2026-12-04

- **PR #2596**, head `e7f5f23a0c38`, check `Bucket-E UI tests (Mesa headless GL)`. The PR changes one `agent-layer` gitlink line (a docs/pin-only change), so it cannot affect a UI test.
- 1 of 396 UI tests failed: `WindowExpand/SplitterDragAfterMinimizeKeepsDocking` (log line `[0122] ... test failed.`).
- Reported sequence on identical code: one attempt passed 396/396, a later attempt failed 1/396, and one `rerun-failed-jobs` then passed. Unverified: whether the "attempts" are the in-step retry loop (`attempts=3` in `.github/workflows/build-and-test.yml`) or GitHub job attempts.
- No base comparison: the develop commit's Bucket-E run was skipped.
- Unverified: which assertion failed (`swept`, `anyMoved`, `docked` or the node-id check). The child-log artifact could not be downloaded from the sandbox (the proxy blocks that host), so only the log line above is known.
- Not a product bug per ADR-0014: no user-observable defect is evidenced, only a non-deterministic test verdict on unchanged code, so this stays backlog rather than a GitHub Issue. No open Issue names the case (searched 2026-12-04).

Hypotheses (not observed):

- Frame-count dependence under Mesa llvmpipe: after the drag and minimize steps the case waits a fixed number of frames, `ctx->Yield(3)` after `MouseUp` (`tests/ui/window_expand.test.cpp:623`) and `ctx->Yield(4)` after the minimize (`:715`), before reading the dock node, while the expand and minimize waits themselves use bounded `YieldUntil`.
- Ordering or state dependence on minimize/restore, or on a profile left by an earlier attempt: `2026-11-18-bucket-e-retry-reuses-profile` records this case failing after a killed attempt, and `.github/workflows/build-and-test.yml` has no `SMATCHET_USER_DATA` per-attempt profile (grep 2026-12-04), so the retry-profile entry's cause is not fixed as far as that grep shows (unverified in a run).

## Concrete next action

- On the next occurrence, capture the child log (which assertion, and the `SplitterDrag[...]` `moved=` and `docked=` lines) before re-running; add the failing assertion to this entry.
- Replace the two fixed `Yield` counts with bounded `YieldUntil` on the state they wait for (the dock node's size settled, the window back in its node), so the case waits on state instead of time.
- Land the per-attempt profile from `2026-11-18-bucket-e-retry-reuses-profile` and re-measure.
- Count recurrences: if either case fails again on a head that did not touch docking, give the two cases the same headless precondition skip `reset_layout_docking.test.cpp` uses (a logged skip when no dock node is realised), or make them wait on dock realisation with a bounded `YieldUntil`.
- Do not widen the skip beyond the dock-node precondition: the cases still guard real regressions on a real-GL run.

Last-reviewed: 2026-12-04
