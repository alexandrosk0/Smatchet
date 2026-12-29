# A compile error in a post-merge job waits for three red runs and the next morning

- **Category**: infra
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open (a decision for a human)

## What happened

`develop-red-sweep.yml` runs once a day, and opens an Issue for a check only after three red runs on `develop`. `Windows x64 installer smoke` failed on `develop` with a compile error from 02:06 UTC on 2026-12-29, and the next sweep was hours away. A compile error does not go away by itself, so waiting for three runs gains nothing there.

## Concrete next action

Decide whether such a failure should open its Issue at the first red run, and whether the sweep should run more often than daily. A flaky lane should keep the three-run rule.
