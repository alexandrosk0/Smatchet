# Plan — CR finding gate: read CodeRabbit's v1 actionable-findings layout

> **Slug**: `cr-gate-v1-findings-layout`
>
> **Status**: `active`

## Context

CodeRabbit changed its review body. A review now opens with
`<!-- actionable-findings-layout:v1 -->` and a `## Actionable comments` section of
`<details>` blocks, one per severity badge, each listing findings as
`<li><!-- actionable-inline:<hash> --><a href=…>`. The body no longer carries an
`Actionable comments posted: N` line.

The server-side gate (`.github/actions/cr-finding-gate/action.yml`) reads such a
body as header-less. Shape 3 needs a nitpick section, and shape 4 rejects it
because the body carries findings vocabulary (`cr-comment:v1`, `Inline comments:`,
the autofix checkbox). decide() returns non-terminal on every pass, the poll
window ends in PENDING ("awaiting CodeRabbit on current head"), and "All checks
green (block-on-any-red)" waits until it times out. Every PR CodeRabbit reviews
with findings is wedged until a human applies `cr-out-of-band`.

Observed on #2620, head `7c1694a7a`: CodeRabbit review 6204273556 (submitted
2026-12-05T16:09:14Z) declared one Major finding as an inline comment. The author
replied and resolved the thread, and CodeRabbit's check-run finished SUCCESS.
Gate runs 47546425151 and 47546440593 still ended PENDING.

After this lands, a v1 review with 0 open actionable findings posts success, and
a v1 review with N > 0 open findings posts failure.

## Approach

A new arm in decide() runs first in the header-less branch, only when the latest
on-head review body carries the exact `actionable-findings-layout:v1` marker.

- **Declared count**: across every CodeRabbit review on SHA, the distinct
  `actionable-inline:` markers, or the sum of the severity-badge `<summary>`
  counts if that is larger.
- **Open count**: CodeRabbit-opened review threads (the first comment is
  CodeRabbit's, from a review on SHA) that are unresolved. This uses a new
  `reviewThreads` read in the GraphQL query.

The verdict:

- open > 0 → **failure**.
- declared 0 and open 0 → **success**, worded as the existing clean pass so the
  merge-only carry-forward accepts it. This needs three more things: no
  `## Actionable comments` heading without findings, no line pairing
  "actionable" with a digit, and no top-level inline comment from an on-SHA
  CodeRabbit review on an unresolved thread.
- declared > 0 and open 0 → **success** only with the H16 STALE_RESOLVED
  conjunct of `merge-gates.sh`. Every declared finding must be accounted for by
  a CodeRabbit thread on SHA, and CodeRabbit's own status or check-run on the
  head must be SUCCESS, which is its accept signal. Resolution alone could be a
  human with no CodeRabbit judgement. The pass is worded so the carry-forward
  does not take it as a clean credential.
- declared > 0 with fewer CodeRabbit threads than declared findings, or with the
  head moved, → **failure** (the pre-v1 "N > 0" semantics).
- Unreadable or incomplete data (a thread page that overflows, a thread with no
  readable first comment, a non-v1 CodeRabbit body beside a v1 one on SHA) →
  **retry**, which ends PENDING at window end.

The safe direction holds throughout: on any doubt the arm fails closed to retry
or failure, never to a false green.

Trade-off: "Additional comments" (body-only, unverified findings) are not
counted. That matches the pre-v1 semantics, where `Actionable comments posted: N`
never counted outside-diff or nitpick body sections.

## Interface contracts

N/A — CI composite action only. The posted StatusContext name is unchanged. Two
new descriptions are added: the v1 resolved pass and the v1 open-thread failure.
The failure contains "actionable finding", which the carry-forward's findings
flag keys on.

## Files to modify

1. `.github/actions/cr-finding-gate/action.yml` — the GraphQL `q` gains
   `reviewThreads(first:100){ pageInfo{ hasNextPage } nodes{ isResolved comments(first:1){ nodes{ author{login} pullRequestReview{ commit{oid} } } } } }`.
   decide() gains the v1 arm (a `v1_counts` jq program plus the verdict) ahead
   of shape 3.
2. `tests/bats/cr_finding_gate.bats` — a v1 fixture trimmed from #2620 review
   6204273556, and `real_decide` cases for every verdict above, plus
   guard-present asserts.

## Existing utilities reused

- `real_decide` / `setup_decide` / `extract_jq` (`tests/bats/cr_finding_gate.bats`)
  — run the real decide() and the real jq against fixtures.
- `cr_ctx` / `cr_desc` jq (action.yml, the no-review-node arm) — the same
  CodeRabbit status/check-run reading, reused for the resolved-pass conjunct.
- H16 STALE_RESOLVED rule (`agent-layer/agents/scripts/core/merge-gates.sh`) —
  the precedent for "resolved + CodeRabbit SUCCESS = accept".

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — extracts nothing.

## UX Pillar callouts

- **Pillar 1 (perf)**: no impact (CI-only).
- **Pillar 2 (UI-thread)**: no impact (CI-only).
- **Pillar 3 (never crash)**: no impact (CI-only).
- **Pillar 4 (accessibility)**: no impact (CI-only).

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

N/A — the diff touches no `Source/Core/` file.

## Risks / non-goals

- A human resolves a thread without a fix → accepted. The pass also needs
  CodeRabbit's head check SUCCESS (the same two signals as H16), and branch
  protection's conversation resolution is unchanged.
- CodeRabbit renames the markers → fail closed. The heading without findings
  reads as drift (retry), and open CodeRabbit threads still fail.
- `reviewThreads(first:100)` overflow → retry (PENDING), not a guess.
- Non-goal: `agent-layer/agents/scripts/core/merge-gates.sh`. It gates on
  unresolved CodeRabbit threads (`$cropen`) independently of the body count, so a
  v1 review neither wedges it nor passes open findings there. A STALE v1 review
  reads STALE_UNKNOWN unless the head check-run is clean with no open thread,
  which is the safe direction. No change, so no agent-layer PR.

## Implementation handoff

N/A — single slice, CI gate (`.github/`), owner: this session.

## Verification

- **Bucket A**: `bash scripts/dev/test-cr-finding-gate-bats.sh`, with new cases for
  every verdict: #2620 resolved + check SUCCESS → success; same review with the
  thread open → failure; resolved with the check not SUCCESS → failure; declared
  2 with one thread → failure; clean v1 → success with the carry-forward wording;
  heading without markers → retry; thread overflow or missing first comment →
  retry; mixed layouts → retry; an open thread on an old head does not count.
- **Bucket E**: N/A — no UI.
- **Bash-driver scenario / screenshot / sanitizer**: N/A.
- **Build gate**: N/A — no C++.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: stress-tested
  inline against `merge-gates.sh` H16 and the gate's shape-3/4 history. The terms
  "open" (an unresolved CodeRabbit thread on SHA) and "declared" (body markers)
  are fixed above.
- **Manual residue**: none. Live confirmation re-runs the gate on #2620 after merge.

## Open questions

None.

## Out of scope (flagged, not designed)

- `merge-gates.sh` label "COMMENTED (no Actionable header)" for v1 bodies —
  cosmetic. A follow-up could project the v1 count into field 11.
- The deferred follow-ups noted at #2414 (`reviews(first:100)` → `last:100`;
  outside-diff counted as 0) — unchanged.

## Implementation log

## Deviations from plan

## Verification (actual)

## Archive (post-ship — DO IN THIS PR, never a follow-up)
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
3. *regen the index: `bash agents/scripts/core/test-plan-index.sh --fix`.*
