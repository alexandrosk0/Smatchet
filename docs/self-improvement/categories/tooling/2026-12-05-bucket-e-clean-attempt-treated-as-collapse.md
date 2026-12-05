# Bucket-E: a fully passing attempt is treated as a collapse when the --spawn parent prints no JSON envelope

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-12-05
- **Observed on**: PR #2596, run 47114232479, job attempt 1 (job 144305139161), head `e7f5f23a0c38`.
- **Status**: open

## What happened

In-step attempt 1 of the `Bucket-E UI tests (Mesa headless GL)` run step ran the whole suite: the spawned child's log ends `[ui_test] Tests Result: OK (396/396 passed)`. The step then logged `bucket-E transient collapse on attempt 1/3, retrying`, because the parent's output held no parsable `ui_test.run` JSON envelope (the parse-miss branch in `.github/workflows/build-and-test.yml` sets `status=broken`). The parent's log shows only `[spawn] sending app.quit ...` after `scenario running`, then the child log.

That false collapse is what causes the retry at all. The retry is where the shared-profile hazard fires (fixed in #2615 by a fresh per-attempt `SMATCHET_USER_DATA`), but each false collapse still costs a full extra attempt (about 4.5 minutes of a 45-minute job cap) and can turn one clean pass into a failure on the retry.

Unknown: why the parent printed no envelope. Candidates (none checked): the `app.quit` POST racing the result write, the 30 s ready/quit waits in the spawn path, or output interleaving between the parent and the child log capture.

## Concrete next action

- Reproduce or find the cause in the spawn parent (`CliSpawn.cpp`, the `app.quit` and result path) from a run that shows the miss; the failing job's parent output is in the run log.
- Make the lane accept an attempt whose child log reports a full pass (`Tests Result: OK (N/N passed)`) even when the envelope is missing, or fail it with a message that names the real cause. Keep the broken-harness teeth: a run with no child log and no envelope must stay `broken`.
- Same hazard, not checked: the `Bucket-E Jira fixture-backend` and bucket-C steps have their own retry loops and may share one profile across attempts.

## Open items from #2615

- Evidence is still missing that the fresh per-attempt profile cures the retry failure: the one Bucket-E run on the merged head passed on attempt 1, so no in-step retry has run. Archive `tooling/2026-11-17-bucket-e-windowexpand-dock-flake` and `infra/2026-11-18-bucket-e-retry-reuses-profile` after a run shows an in-step retry passing and no recurrence over the following runs. `imgui-attempt-N.ini` is now uploaded with the child log for diagnosis.
- Two Low review nits were left open: the `DragSplitter` comment says the settle wait can pass "one frame after the release" when it can pass one frame after the first wait times out (up to `kSettleFrames`); the workflow header and upload-step comments, and the dock-flake entry's "failed attempt's imgui.ini", still describe the artifact as the child log only, while every attempt's `imgui-attempt-N.ini` is uploaded.

Last-reviewed: 2026-12-05
