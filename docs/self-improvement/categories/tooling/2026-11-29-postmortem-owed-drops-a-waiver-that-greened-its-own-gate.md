# `postmortem-owed.sh` drops a `cr-out-of-band` waiver that turned its own gate green

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-29
- **Observed on**: PR #2561, #2563, #2566, #2567, #2571, #2572 and #2574, in the 2026-11-29 entry in [`postmortems.md`](../../postmortems.md). Again on 2026-12-05: `postmortem-owed.sh --list` named only #2618 of the twenty-one waived merges in the 2026-12-05 entry in [`postmortems.md`](../../postmortems.md), including #2616, #2619 and #2621, which have rows carrying `cr-out-of-band`. Again on 2026-12-08: after a GitHub 502 the fallback to the last 30 merges no longer reached #2620, merged 2026-12-05 past a red `Plan-lock gate` with no ledger entry (see the 2026-12-08 PR #2620 entry in [`postmortems.md`](../../postmortems.md)). Again on 2026-12-11: a GitHub 504 sent the fetch to the last 30 merges, which no longer reached #2642 or #2659, both merged under `cr-out-of-band` with no ledger entry (see the 2026-12-11 entry in [`postmortems.md`](../../postmortems.md)).
- **Status**: open

## What happened

All seven merged under `cr-out-of-band`. On each head the newest `CR findings (0 actionable)` status was `success` with the description `cr-out-of-band + cr-disposition set — gate overridden`.

Run at `agent-layer` `4b71217`, against `postmortems.md` as `develop` had it:
- with merge-snapshot rows for the seven, the script listed #2566, #2567, #2572 and #2574, and not #2561, #2563 or #2571;
- with an empty snapshot ledger (`SNAPSHOT_LEDGER` pointed at an empty file), it reported no gate escape over the window.

The SessionStart nudge reads the checkout's ledger, which often has no row yet for a recent merge.

## Why

Two places in `agent-layer/agents/scripts/core/postmortem-owed.sh` read a `success` on `CR findings` as the gate ruling green on its own:
- the Core-scoped de-noise branch in the trigger-1 loop, which drops a sole `override: cr-out-of-band` trigger on a PR with no `Source/Core/src/*.cpp` change;
- the `cr-out-of-band` arm of `override_is_moot`, on the live-fallback path, whatever the diff touches.

The waiver is what posts that `success`. So in the normal case, where the label works, the script concludes that it dismissed nothing. #2561, #2563 and #2571 fit the first place. The empty-ledger run fits the second.

## Proposed fix

Treat the status as the gate's own ruling only when the label did not cause it: a `success` whose description ends `gate overridden` is load-bearing. Read the description with the conclusion, in both places, and keep the trigger when it cannot be read.

Bats cases, each with a PR that has no Core source change and the same PR with one:
- label present, status `success` overridden: listed, on the snapshot path and on the live path;
- label present, status `success` from a real clean review: not listed.

**Enumerator + replay**: the rows of `docs/self-improvement/merge-snapshots.jsonl` whose `overrideLabels` contains `cr-out-of-band`. On the seven above, the fixed script lists all seven with and without their rows.
