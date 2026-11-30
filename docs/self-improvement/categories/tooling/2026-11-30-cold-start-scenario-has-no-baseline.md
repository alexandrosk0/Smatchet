# The cold-start perf scenario has no baseline, so its map rule reports MISSING_BASELINE

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-30
- **Status**: open

## What happened

Cache-hardening follow-ups W2 (`docs/plans/cache-hardening-followups.md`) added the `cold-start` perf scenario and a `scripts/dev/perf-scenario-map.json` rule that maps nine globs to it, among them the often-edited `Source/Standalone/main.cpp`, `Source/Core/src/Ui/SmatchetImGuiHost.cpp` and `Source/Core/src/AppController_Init.cpp`. `docs/perf/baselines/` has no `cold-start.*` file for any host, so until one is captured the perf-gatekeeper skill (Workflow step 5) gives every PR that touches those files a `MISSING_BASELINE` verdict. The CI PR-fast gate does not read the map, so CI is unaffected; plan Q-A (should `cold-start` join `perf-pr-fast-set.json`?) is left to the user.

## Concrete next action

On a machine with a standalone build (Windows MSVC and Linux GL), run `bash scripts/dev/perf-run.sh cold-start` a few times per host, capture the baseline into `docs/perf/baselines/` with the perf-gatekeeper skill's baseline step, and record the three timings (process start → cache-open begin, → cache published, → first frame) in the follow-up plan's § Verification (actual). Then decide Q-A.
