# The merge gates honour an override label on an `agent-layer` pointer bump, which the rule does not sanction

- **Category**: tooling
- **Priority**: P2
- **Date**: 2026-11-28
- **Observed on**: PR #2538 (merged 2026-11-28T15:58:34Z under `cr-out-of-band`), in the 2026-11-28 entry in [`postmortems.md`](../../postmortems.md). Earlier gitlink-only merges under the same label: #2378, #2495.
- **Status**: open

## What happened

`agent-layer/docs/agent-rules/merge-gates.md` § Bump-PR gate profile says no `*-out-of-band` label and no `SKIP_MERGE_GATES` is sanctioned on a bump PR, because the bump is the only thing that binds layer changes to the host. #2538 changed the gitlink only. A comment on it said the waiver was not available. The labels were added nine hours later and the PR merged.

## Why

The rule is prose. `merge-gates.sh` and `merge-gates.d/` do not refuse an override label when the diff is the gitlink.

## Concrete next action

In `merge-gates.sh`, when the PR's changed files are exactly `agent-layer`, ignore every `*-out-of-band` label and print that a bump PR takes none. Apply the same rule where the `CR findings` status is computed, so the status does not turn green from the label. If a bump with no obtainable CodeRabbit review should be mergeable, change the documented rule instead and say what replaces the review.

Bats coverage: a gitlink-only fixture with `cr-out-of-band` stays blocked on the CodeRabbit gate; the same label on a fixture that also changes a second file still downgrades.
