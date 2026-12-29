# No test covers the kept frame-latency signal in `Dx12Bootstrap::BeginFrame`

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-29
- **Status**: open
- **Last-reviewed**: 2026-12-29

## What happened

After a failed `Present` the renderer keeps the latency signal and must not wait for a new one. Removing the `!HoldsPacingSignal` condition fails no test; drawing could then stop again after repeated `Present` failures.

Found in the review of #3504.

## Proposed change

Add `grep -q '!CheckDeviceLost() && !HoldsPacingSignal' <<<"$all"` to `tests/bats/dx12_bounded_waits.bats`, or move the condition into `DecideFrame` and test it there.
