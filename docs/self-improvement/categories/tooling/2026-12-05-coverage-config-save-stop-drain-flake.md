# Coverage lane: the config_save "flushes on Stop" test failed once on identical code

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-05
- **Observed on**: 2026-11-20, PR #2440, head `ccc653a`, check `Coverage (windows-2022 + OpenCppCoverage)`, workflow run 44751074667, job 136338805874. A re-run of the failed job on the same head passed (job 136345458491). The same test passed on the earlier heads of that PR.
- **Status**: open (1 occurrence)

## What happened

1 of 4,351 doctests failed under OpenCppCoverage; the other 4,350 and the 55 Lua tests passed:

- `tests/Core/ConfigSaveConcurrency.test.cpp:99`, `config_save worker persists both config kinds and flushes on Stop`.
- `ConfigSaveConcurrency.test.cpp:118`: `CHECK( ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries == 256 )` read back `512`, the default. The check before it, `ConfigManager::Load().TrackerType == "Plane"` (line 117), passed. So the tracker write landed and the annotate write did not.

The failed job produced no `coverage.xml`, so the Coverage check went red and the "All checks green" roll-up with it. The PR changed nothing in the config-save worker.

## Likely cause (not observed)

`Source/Core/src/ConfigSaveWorker.cpp` `Stop()` waits at most `kStopDrainBudget` (250 ms, polled every 5 ms) for queued writes, then drops whatever is still pending and logs `config_save: drain budget exhausted; dropping pending config write(s)` (`LOG_WARN`). The worker writes the slots one after another. A binary instrumented by OpenCppCoverage runs much slower (the whole suite took about five minutes), so the annotate write may have been still queued when the 250 ms elapsed. That matches "tracker written, annotate default".

Unverified: the job log was read only for the assertion text; the warning line was not searched for in the failed run's output, so the budget-exhaustion hypothesis rests on the code and the symptom only.

## Why this is backlog, not a GitHub Issue

The test passed on re-run and no user-visible defect was observed, so per ADR-0014 this is a non-deterministic test verdict. One adjacent question is a product one and is flagged for a human: on a heavily loaded machine, a config write queued shortly before quit can be dropped after 250 ms (with only a `LOG_WARN`). Whether that deserves an Issue depends on how realistic it is for users; ambiguous, so it stays here.

## Concrete next action

- On the next occurrence, search the failed job's log for `drain budget exhausted` before re-running, and record the result here (confirms or rules out the hypothesis).
- If confirmed, make the test independent of wall-clock time: wait until the worker is idle (or poll for the saved value with a bounded timeout) before asserting, instead of relying on `Stop()` to finish inside 250 ms. Do not raise the product budget just to quiet a test.
- If the cause is something else, add it here with the failing assertion.

Last-reviewed: 2026-12-05
