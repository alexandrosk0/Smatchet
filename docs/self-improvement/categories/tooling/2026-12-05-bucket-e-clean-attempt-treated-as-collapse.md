# Bucket-E: a fully passing attempt is treated as a collapse when the --spawn parent prints no JSON envelope

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-12-05
- **Observed on**: PR #2596, run 47114232479, job attempt 1 (job 144305139161), head `e7f5f23a0c38`.
- **Status**: open (mitigated in the fix PR; root cause unconfirmed. Do NOT archive to `applied.md` until a CI run proves the fix, see Still open)

## What happened

In-step attempt 1 of the `Bucket-E UI tests (Mesa headless GL)` run step ran the whole suite: the spawned child's log ends `[ui_test] Tests Result: OK (396/396 passed)`. The step then logged `bucket-E transient collapse on attempt 1/3, retrying`, because the parent's output held no parsable `ui_test.run` JSON envelope (the parse-miss branch in `.github/workflows/build-and-test.yml` sets `status=broken`). The parent's log shows only `[spawn] sending app.quit ...` after `scenario running`, then the child log.

That false collapse is what causes the retry at all. The retry is where the shared-profile hazard fires (fixed in #2615 by a fresh per-attempt `SMATCHET_USER_DATA`), but each false collapse still costs a full extra attempt (about 4.5 minutes of a 45-minute job cap) and can turn one clean pass into a failure on the retry.

## Evidence (job log 144305139161, read back in the fix PR)

- Attempt 1 parent output: `launching ephemeral instance`, `child stdout/stderr -> <path>`, `waiting for MCP ready`, `scenario running`, `sending app.quit ...`, then nothing. No envelope, no `terminate` / `handler-error` line.
- Attempt 2 parent output: the same five lines, then the single-line `{"command":"ui_test.run","data":{...},"ok":true}` AFTER `sending app.quit ...`. The envelope reaches the captured output only at process exit.
- Why: `EmitEnvelope` wrote with `fprintf(stdout)` and never flushed, while every `[spawn]` line goes to stderr. Under `out="$(... 2>&1)"` stdout is fully buffered, so the envelope sat in the stdio buffer until exit. `SpawnAndRun` printed `sending app.quit` only after `SpawnAndRunHandleAsync` returned `kExitOk`, which is after the envelope was formatted and `fprintf`ed. So in attempt 1 the envelope existed in the parent's buffer and never reached the pipe.
- Non-flushing exits in the parent: `CliTerminateHandler` (`_Exit(4)`) and `SmatchetCrashHandler.cpp` (`_Exit(3)` on terminate, `_Exit(2)` on SIGSEGV/SIGABRT). `_Exit` does not flush stdio. `CliTerminateHandler` prints a handler-error line to stderr first and attempt 1 shows none; the crash handler's output is not in the captured log, so a teardown crash after `app.quit` stays the leading hypothesis. The new `rc=` line would read 2, 3 or 4.
- The inline parser took the span from the FIRST `{` to the LAST `}` of the whole captured output, so any JSON error object or `}` around the envelope would also have failed `json.loads`. Not observed in the real output (its non-envelope lines hold no braces); closed anyway.

## Fixed in the fix PR

- Parent: `EmitEnvelope` flushes stdout once after every branch (moved with the `Safe*` readers into `Source/Standalone/CliEnvelope.cpp` so `tests/Core/CliEnvelopeEmit.test.cpp` can pin it without linking `CliArgs.cpp`). Error envelopes go to unbuffered stderr and need nothing.
- Lane: counts are read by `scripts/ci/bucket-e-parse-counts.py` (tests: `tests/bats/bucket_e_parse_counts.bats`). It finds the envelope by its `{"command":"ui_test.run"` marker; with no envelope it falls back to the child log's last `[ui_test] Tests Result: OK|Errors (P/T passed)` line and prints a `::warning::` so the miss stays visible. `OK (0/0)`, contradictory lines, no log and no result line stay `status=broken`.
- Diagnostics: each attempt logs `parent rc=<n> captured_bytes=<n>`.

## Still open

- Root cause of attempt 1 is UNCONFIRMED. A flush that was missing explains why an envelope could be lost, but not what stopped the parent from flushing it at exit. The parent exit status was never logged. Next miss: read `bucket-E: attempt N/3 parent rc=...` plus the `::warning::` line. A non-zero rc (e.g. an access-violation code) means the parent died in teardown after `app.quit`; `rc=0` with captured bytes but no envelope points elsewhere (the result-file race, the 30 s waits, interleaving).
- Prove the fix: a CI run in which a parse miss occurs and is recovered (or no longer occurs over several runs). Then archive this entry.
- Not checked, same hazard: the `Bucket-E Jira fixture-backend` (`bucket-e-jira-fixture-mesa-gl`) and bucket-C steps have their own retry loops and may share one profile across attempts; other steps parse a `ui_test`/scenario envelope with the same greedy `re.search(r'\{.*\}', ...)` (`test-theme-roundtrip.sh`, `test-lua-error-log.sh`, `test-screenshot-diff.sh`, the mobile-texture-guard step).

## Concrete next action

- When a run shows the `::warning::bucket-E: no ui_test.run envelope` line, read that attempt's `parent rc=` line and settle the root cause (see Still open); until then keep this entry open.

## Open items from #2615

- Evidence is still missing that the fresh per-attempt profile cures the retry failure: the one Bucket-E run on the merged head passed on attempt 1, so no in-step retry has run. Archive `tooling/2026-11-17-bucket-e-windowexpand-dock-flake` and `infra/2026-11-18-bucket-e-retry-reuses-profile` after a run shows an in-step retry passing and no recurrence over the following runs. `imgui-attempt-N.ini` is now uploaded with the child log for diagnosis.
- Two Low review nits were left open: the `DragSplitter` comment says the settle wait can pass "one frame after the release" when it can pass one frame after the first wait times out (up to `kSettleFrames`); the workflow header and upload-step comments, and the dock-flake entry's "failed attempt's imgui.ini", still describe the artifact as the child log only, while every attempt's `imgui-attempt-N.ini` is uploaded.

Last-reviewed: 2026-12-05
