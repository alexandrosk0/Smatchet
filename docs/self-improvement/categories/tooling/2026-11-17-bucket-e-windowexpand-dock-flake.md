# Bucket-E headless lane: two WindowExpand dock-node cases fail intermittently on identical code

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-17
- **Observed on**: PR #2440, `Bucket-E UI tests (Mesa headless GL)`, workflow run 44003734158, head `4adb75f`. First attempt 249 of 251; a re-run of the failed job on the same head passed. The previous head, `933b940`, has the same code and passed 251 of 251.
- **Status**: fix merged in #2615; archive after a Bucket-E run shows an in-step retry passing and no recurrence (see § Diagnosis 2026-12-05 and `2026-12-05-bucket-e-clean-attempt-treated-as-collapse`)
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

- Frame-count dependence under Mesa llvmpipe: after the drag and minimize steps the case waits a fixed number of frames, `ctx->Yield(3)` after `MouseUp` and `ctx->Yield(4)` after the minimize (both in `tests/ui/window_expand.test.cpp`, replaced on the fix branch), before reading the dock node, while the expand and minimize waits themselves use bounded `YieldUntil`.
- Ordering or state dependence on minimize/restore, or on a profile left by an earlier attempt: `2026-11-18-bucket-e-retry-reuses-profile` records this case failing after a killed attempt, and `.github/workflows/build-and-test.yml` has no `SMATCHET_USER_DATA` per-attempt profile (grep 2026-12-04), so the retry-profile entry's cause is not fixed as far as that grep shows (unverified in a run).

## Diagnosis 2026-12-05

Read from the Actions logs of PR #2596 (run 47114232479, head `e7f5f23a0c38`; job attempt 1 failed, job attempt 2 passed):

- The failing assertion is `window_expand.test.cpp:696 'anyMoved'`, three times in one test run (Log control sweep, Log post-minimize sweep, Views post-minimize sweep). `swept`, `docked`, `StillDocked` and the node-id check passed. Three separate sweeps failing the same way points at state, not a one-frame race, and the `Yield(3)`/`Yield(4)` counts do not gate that assertion.
- The "attempts" are the workflow's in-step retry loop. In-step attempt 1 ran the whole suite (child log `396/396 passed`) but the parent logged "transient collapse on attempt 1/3, retrying" (no parsable JSON envelope). In-step attempt 2 then failed 395/396. In the job-attempt-2 run, in-step attempt 1 was accepted at 396/396.
- The retry loop gave attempt 2 the profile attempt 1 persisted (no per-attempt `SMATCHET_USER_DATA`): the same mechanism as `../infra/2026-11-18-bucket-e-retry-reuses-profile.md`. The sweeps in the failing run had a different split count from the passing run.

Scope of the evidence: `anyMoved` was observed failing on in-step retries (#2596, develop run 44917896468). #2440 failed different assertions (`swept`, `win->DockNode != nullptr`) on what may have been a first attempt, and whether that run was an in-step or a job attempt is unverified, so the profile mechanism may not explain it.

Fix on the branch: a fresh `SMATCHET_USER_DATA`/`SMATCHET_DB_PATH` per in-step attempt; the splitter case waits on settled dock geometry and the observed node resize (bounded `YieldUntil`) instead of `Yield(3)`/`Yield(4)`, and counts either drag direction toward `anyMoved`. Not reproducible locally (Windows lane, software GL, ImGui test engine), so confirmation is CI evidence: a Bucket-E run where an in-step retry happens and the case passes, and no recurrence over subsequent runs.

Remaining (not fixed here): a fully successful attempt is treated as a collapse when the parent prints no JSON envelope (child log says 396/396, parent says collapse), which is what triggers the retry at all. Find why the `--spawn` parent loses the envelope after `app.quit` and make the lane accept a child log that reports a full pass, or fail with a clear reason.

## Concrete next action

Done on the fix branch (confirm with CI evidence, then archive): the per-attempt profile, and the two fixed `Yield` counts replaced by bounded `YieldUntil` waits. The failed attempt's `imgui.ini` is now uploaded with the child log, so a recurrence can be checked against profile state.

Still open:

- On the next occurrence, capture the child log and the `imgui-attempt-N.ini` artifact (which assertion, the `SplitterDrag[...]` `moved=` and `docked=` lines) before re-running; add the failing assertion here.
- Find why the `--spawn` parent loses its JSON envelope on a fully passing attempt (see § Diagnosis).
- `bucket-e-jira-fixture-mesa-gl` and bucket-C have their own retry loops and were not checked for the same shared-profile hazard (unverified).
- If a case still fails on a head that did not touch docking after this lands, give the two cases the same headless precondition skip `reset_layout_docking.test.cpp` uses (a logged skip when no dock node is realised). Do not widen it beyond the dock-node precondition: the cases still guard real regressions on a real-GL run.

Last-reviewed: 2026-12-05
