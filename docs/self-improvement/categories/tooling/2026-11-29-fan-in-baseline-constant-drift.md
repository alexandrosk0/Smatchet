# `BASELINE_FAN_IN` (70) and the AGENTS.md fan-in row disagree with the measured includer count (71)

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-29
- **Observed on**: closing `docs/plans/deferred/ui-panels-iapp-facets-reopen.md`; `appcontroller_fan_in_audit.py` on `origin/develop` @ `061a7d7`.
- **Status**: fix in review — layer PR alexandrosk0/the-unwilling-agentic-bunch#30 deletes `BASELINE_FAN_IN` (owner chose: derive the cap from the merge-base includer set, no hard-coded count). The `agent-layer` gitlink bump follows once that PR is squash-merged to the layer's develop (`scripts/dev/check-layer-pin.sh` requires a develop commit).

## What happened

`BASELINE_FAN_IN = 70` in `agent-layer/agents/scripts/core/appcontroller_fan_in_audit.py` and the `app-controller-fan-in` row in `AGENTS.md` ("currently 70") say 70, but the tree has 71 `AppController.h` includers. The gate passes because the ratchet is a merge-base delta, not the constant, so the number is descriptive only.

## Concrete next action

- Decide whether the constant becomes explicit historical-floor wording or tracks the count down. Do not raise it: the rule is ratchet-down only. The fix lands in the agent-layer repo, not in the Smatchet tree.
