# A compile error in a post-merge job waits for the daily sweep before it gets an Issue

- **Category**: infra
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open (a decision for a human)

## What happened

`develop-red-sweep.yml` opens an Issue for a check after three red runs on `develop`, and runs once a day. `Windows x64 installer smoke` failed there with a compile error at 02:06, 02:28 and 02:53 UTC on 2026-12-29. So the three runs took 47 minutes, and the rest of the wait was for the next sweep. The schedule says 07:37 UTC, but GitHub started the four runs from 2026-12-25 to 2026-12-28 between 14:26 and 18:07 UTC.

## Concrete next action

Decide whether the sweep should run more often, or also start when a post-merge job fails. The three-run rule can stay: it keeps a flaky lane from opening an Issue.
