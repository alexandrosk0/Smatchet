# Two small gaps in the script that reports a red `develop`

- **Category**: infra
- **Priority**: P3
- **Date**: 2026-12-29
- **Observed on**: CodeRabbit review of #3499; confirmed by reading the code, not reproduced
- **Status**: open

## What happened

Both are in `agent-layer/agents/scripts/core/develop-tip-required-green.sh`.

1. `--sweep`: when one or two commits could not be read, an older red can be the newest result it sees. If the run history then shows that the newest push run is green, the sweep only logs that, and the lane's Issue stays open until the next sweep that reads every commit.
2. `--nudge`: it stops reading check runs 12 seconds after the script started. When the two requests before that take the whole 12 seconds, it reads none and prints nothing, as if `develop` were green.

## Concrete next action

1. After a partial read, close the Issue when the newest push run is green.
2. Count the 12 seconds from the start of the check-run read, and keep the total under the hook's 30-second limit; or print one line that says `develop` could not be read.

Add a case to `develop_tip_required_green.bats` for each.
