# The cold-start perf scenario has no baseline, so its map rule reports MISSING_BASELINE

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-30
- **Status**: open

## What happened

Cache-hardening follow-ups W2 (`docs/plans/cache-hardening-followups.md`) added the `cold-start` perf scenario and a `scripts/dev/perf-scenario-map.json` rule that maps nine globs to it, among them the often-edited `Source/Standalone/main.cpp`, `Source/Core/src/Ui/SmatchetImGuiHost.cpp` and `Source/Core/src/AppController_Init.cpp`. `docs/perf/baselines/` has no `cold-start.*` file for any host, so until one is captured the perf-gatekeeper skill (Workflow step 5) gives every PR that touches those files a `MISSING_BASELINE` verdict. Since 2026-12-04 `cold-start` is also in `perf-pr-fast-set.json` (plan Q-A, the user's decision), so PR-fast CI bootstraps a `ci-windows-latest` baseline as an artefact; it is report-only there (its rows carry `calls: 1`, below `min_baseline_calls`), so nothing gates on it yet.

## Concrete next action

On a machine with a standalone build (Windows MSVC and Linux GL), run `bash scripts/dev/perf-run.sh cold-start` a few times per host, capture the baseline into `docs/perf/baselines/` with the perf-gatekeeper skill's baseline step, and record the three timings (`launch_to_first_frame_ms`, `launch_to_cache_publish_ms`, `cache_open_ms`) in the follow-up plan's § Verification (actual). Commit the CI-bootstrapped `cold-start.ci-windows-latest.json`, then calibrate a `perScenario` entry in `docs/perf/regression-policy.json` (a `min_baseline_calls` of 1 plus a relative `lastTotalMs` threshold sized from the observed run-to-run spread) so cold start actually gates.

Update 2026-12-22: still open. A new baseline needs a person to confirm it. The numbers exist: the `perf-pr-fast-snapshots` artifact of the 2026-12-21 run at c88b9e9e holds `cold-start.ci-windows-latest.json`, with three runs of 74.77 / 75.32 / 73.77 ms to the first frame, 53.39 / 53.78 / 53.36 ms to the cache publish and 14.64 / 14.69 / 13.84 ms to open the cache. The spread is about 2 % for the first two and 6 % for the last. Artifacts expire, so take a recent run. Then add the `perScenario` entry.

Last-reviewed: 2026-12-22
