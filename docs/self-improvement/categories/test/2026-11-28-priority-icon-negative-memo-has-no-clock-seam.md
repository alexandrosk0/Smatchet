# The priority-icon negative memo and failure backoff cannot be tested across their five-minute window

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Status**: open

## What happened

`tests/ui/priority_icon_bad_bytes.test.cpp` covers the bad-bytes path of the grid priority icon (corrupt cache file removed, the cell falls back, one fetch per URL). The plan's row also asked for the negative memo expiring after a faked five minutes. `SmatchetFieldIconRender.cpp` reads `std::chrono::steady_clock` directly (`kIconFetchNegativeBackoff`, the memo's `NegativeAtMs`, the DR28 failure map), so a test cannot advance time and a real five-minute wait is not acceptable. The decision function `ShouldAttemptIconResolve` is covered with explicit timestamps; the wiring that feeds it the real clock is not.

## Concrete next action

Route the three clock reads through one `NowMs()` function with a test override (same shape as `SetIconFetchFnForTest`), then extend the bucket-E test: after the first failure, advance the fake clock past the window and assert exactly one more fetch.
