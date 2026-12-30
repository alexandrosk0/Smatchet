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
is wedged until a human applies `cr-out-of-band`.

Observed on #2620, head `7c1694a7a`: CodeRabbit review 6204273556 (submitted
2026-12-05T16:09:14Z) declared one Major finding as an inline comment. The author
replied with a disposition and resolved the thread. Gate runs 47546425151 and
47546440593 still ended PENDING.

After this lands, a v1 review with 0 open actionable findings posts success, and
a v1 review with N > 0 open findings posts failure.

## Approach

A new arm in decide() handles the v1 layout. It runs first in the header-less
branch, whenever any non-blank CodeRabbit review on SHA carries the exact
`actionable-findings-layout:v1` marker. That check runs before the
`Actionable comments posted: N` header is parsed. A v1 body has no real
header, so a parse that ran first would take one quoted in a finding's text as
the count. A later old-layout review on SHA also cannot clear an earlier v1
review this way: the arm's mixed-layout guard retries. A marker of any other
layout version retries first, even beside a v1 marker in the same body, and so
does an `actionable-inline:` marker with no layout marker.

The arm works from two counts:

- **Declared**: across every CodeRabbit review on SHA, the distinct
  `actionable-inline:` markers, or one review's severity-badge `<summary>` count
  sum if that is larger.
- **Open**: CodeRabbit-opened review threads that are unresolved, where the
  first comment is CodeRabbit's and comes from a review on SHA. It also counts
  unresolved CodeRabbit threads whose review commit cannot be read, since such a
  thread might be on SHA. These come from a new `reviewThreads` read in the
  GraphQL query.

The verdict:

- **open > 0 → failure.** The description tells the author to re-run the gate
  after resolving. GitHub Actions has no review-thread trigger, so resolving a
  thread re-runs nothing by itself.
- **declared > 0, open 0, every finding matched → success.** Each declared
  finding is matched to a CodeRabbit thread on SHA at the file and end line its
  `actionable-inline` link names. The match is per location and by count, so two
  findings on one line need two threads there. "Open" means unresolved, which is
  the same rule as `merge-gates.sh` (`$cropen`) and branch protection's
  conversation resolution. The pass is not worded as a clean review, so the
  merge-only carry-forward never takes it as a credential.
- **declared > 0 with an unmatched finding → failure**, the pre-v1 "N > 0"
  verdict. A finding with no thread at its location cannot be shown resolved.
  This covers badge counts above the markers and links that name no location.
- **declared 0 → success**, worded as the clean pass, which is a carry-forward
  credential. It needs all three of these:
  - no CodeRabbit thread on SHA;
  - no line pairing "actionable" with a digit;
  - no `## Actionable comments` heading anywhere in the body.

  A heading with nothing counted under it is a layout this gate cannot read, and
  parsing the HTML beneath it would be a guess. No clean v1 body has been seen
  yet. If CodeRabbit keeps the heading on one, the gate stays PENDING and needs a
  captured fixture, not a looser rule. Any other declared-0 shape retries.
- **Retry**, which ends PENDING, covers:
  - a review or thread page that overflows;
  - a thread with no readable resolution or first comment, or an unresolved
    one whose first-comment author is null (a deleted account; dropping it
    would shrink the open count);
  - a non-v1 CodeRabbit body beside a v1 one on SHA;
  - a review still being published. The trailer
    `coderabbit-review-publication v1 publication=<id> … batch=<i>/<n>` splits
    one review across n review objects, and the gate waits until all n are on
    SHA.

The safe direction holds throughout: on any doubt the arm fails closed to retry
or failure, never to a false green.

The existing `cr_ctx` / `cr_desc` jq reads are hoisted, unchanged, above the
no-review-node branch.

## Interface contracts

N/A: this changes a CI composite action only. The StatusContext name is
unchanged. There are new descriptions for the v1 pass and the v1 failures, and
both failures contain "actionable finding", which the carry-forward's findings
flag keys on.

## Files to modify

1. `.github/actions/cr-finding-gate/action.yml`:
   - the GraphQL `q` gains `reviewThreads(first:100){ pageInfo{ hasNextPage } nodes{ isResolved path line originalLine comments(first:1){ nodes{ author{login} pullRequestReview{ commit{oid} } } } } }`;
   - decide() gains the v1 arm (the `v1_counts` jq program plus the verdict)
     ahead of shape 3;
   - `cr_ctx` / `cr_desc` are hoisted above the `n_reviews -eq 0` branch (the
     same code, now shared with no extra caller).
2. `tests/fixtures/github/cr_review_v1_layout_pr2620.txt`: the #2620 review
   6204273556 body, verbatim.
3. `tests/bats/cr_finding_gate.bats`: `real_decide` cases for every verdict above,
   built from that fixture, plus guard-present asserts.

## Existing utilities reused

- `real_decide` / `setup_decide` / `extract_jq` (`tests/bats/cr_finding_gate.bats`)
  run the real decide() and jq against fixtures.
- The `merge-gates.sh` `$cropen` rule (`agent-layer/agents/scripts/core/merge-gates.d/10-gate-filter.sh`):
  unresolved CodeRabbit threads are what blocks, and resolution closes them.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A: nothing is extracted.

## UX Pillar callouts

- **Pillar 1 (perf)**: no impact (CI only).
- **Pillar 2 (UI-thread)**: no impact (CI only).
- **Pillar 3 (never crash)**: no impact (CI only).
- **Pillar 4 (accessibility)**: no impact (CI only).

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

N/A: no `Source/Core/` file is touched.

## Risks / non-goals

- **A human resolves a finding without fixing it → the gate passes. Accepted as
  policy.** It matches `merge-gates.sh` and branch protection, and the
  resolution is recorded on the thread (who resolved it, plus the reply). Before
  this change, a v1 review never settled at all. Before v1, N > 0 on the head
  was a terminal failure that needed the waiver. CodeRabbit's own check on SHA
  is deliberately not used as an accept signal: it ends SUCCESS in the same run
  that posts the findings.
- **Liveness: resolving the last thread re-runs nothing.** Any later event re-runs
  the gate (a CodeRabbit reply, a review, a push, a label), or the author can
  re-run it by hand. The failure description says so. A
  `pull_request_review_thread` trigger is not possible, because GitHub Actions
  does not offer that event and an unknown `on:` key invalidates the workflow.
- **Markers renamed → fail closed.** The badge count still counts. If both drift
  and a CodeRabbit thread exists, the arm retries. Open threads always fail.
- **Overflow:** a `reviewThreads(first:100)` or `reviews(first:100)` overflow
  retries (PENDING), never a guess. A PR past 100 reviews or threads stays
  PENDING for good; the `cr-out-of-band` waiver is the exit, as for any
  unsettled head. Paging was left out.
- **Non-goal: `agent-layer/agents/scripts/core/merge-gates.sh`.** It gates on
  unresolved CodeRabbit threads (`$cropen`) independently of the body count, so a
  v1 review neither wedges it nor passes open findings there. A STALE v1 review
  reads STALE_UNKNOWN unless the head check-run is clean with no open thread,
  which is the safe direction. No change is made, so there is no agent-layer PR.

## Implementation handoff

N/A: a single slice, the CI gate (`.github/`), owned by this session.

## Verification

- **Bucket A**: `bash scripts/dev/test-cr-finding-gate-bats.sh`, with the v1 cases:
  - #2620 resolved → pass; open → failure;
  - the verdict is independent of CodeRabbit's check and of a moved head;
  - declared 2 with one thread → failure;
  - markers drifted but the badge counted;
  - clean, with no `## Actionable comments` heading → clean pass; the heading
    with nothing counted under it → retry;
  - an open CodeRabbit thread under a clean body → failure;
  - uncountable drift → retry;
  - an overflowing or unreadable page → retry;
  - an orphan CodeRabbit thread counts as open;
  - mixed layouts → retry;
  - an earlier same-SHA review is not laundered;
  - a body over 64 KB;
  - a quoted `Actionable comments posted: 0` inside a v1 body is not the count;
  - a later old-layout `posted: 0` review on SHA → retry, not clean;
  - descriptions ≤ 140 chars;
  - guard-present asserts.
- **Live**: the real decide() against #2620's live GraphQL response passes.
- **Bucket E**: N/A, no UI.
- **Bash-driver scenario / screenshot / sanitizer**: N/A.
- **Build gate**: N/A, no C++.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: `scripts/dev/test-docs.sh` green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: stress-tested
  against `merge-gates.sh` (`$cropen`, H16) and the gate's shape-3/4/5 history.
  An independent code review removed two wrong premises from the first draft:
  that a `pull_request_review_thread` trigger exists, and that CodeRabbit's
  same-SHA check SUCCESS is an accept signal. Later reviews brought four more
  changes:
  - matching each finding to its own thread by file and line, not by count;
  - the batch-publication wait;
  - the strict no-heading rule for the clean pass, which replaced an HTML-depth
    parser that had holes;
  - a guard against a null first comment;
  - routing any v1 review on SHA past the header parse. A review found two
    clean-credential bypasses: a quoted `Actionable comments posted: 0` in a
    v1 finding, and a later old-layout `posted: 0` review on the same SHA.
- **Manual residue**: none.

## Open questions

None.

## Out of scope (flagged, not designed)

- **`merge-gates.sh` labels v1 bodies "COMMENTED (no Actionable header)"**: the
  label is wrong but changes no verdict. A follow-up could project the v1
  count into field 11.
- **Re-running the gate when a thread is resolved**: this would need a
  non-Actions hook, such as a CodeRabbit reply or a bot. It is not designed here.
- **#2414's deferred follow-ups** (`reviews(first:100)` → `last:100`, and
  outside-diff counted as 0) are unchanged.

## Implementation log

### 2026-12-28: the layout's second form

From 2026-12-25 a v1 review has the heading `## Review comments`, inline findings
that link to `app.coderabbit.ai/…#finding-<id>` with no file and line, and
architecture findings, which have no thread. The gate matched no inline finding, so
it stayed red with every thread resolved. It did not count architecture findings at
all: a review with nothing else passed as clean, and #3371 merged that way
(`postmortems.md`, 2026-12-28).

- An inline finding is matched by its id, which is in the first comment of its
  thread (`cr-comment:v1:<id>`). Two findings can share one thread. All 72 inline
  findings of the 39 such reviews on record match by id. A finding without an id
  keeps the match by file and line.
- An architecture finding is settled by a written answer: a line
  `cr-arch-disposition: <review id>#<n> <reason>` in a PR comment by an owner,
  member or collaborator, newer than the last edit of the review. An edited comment
  answers nothing; a changed answer needs a new comment. The gate's log
  prints the lines to fill in, and such a comment re-runs the gate.
- Only reviews of the head are read, so a push drops an unanswered architecture
  finding. An inline finding of an older head still blocks through its open thread;
  an architecture finding has none. #3251 merged after such pushes. Whether answers
  should be owed for older heads too is the owner's decision.
- An architecture row inside an inline finding ("Architecture context") belongs to
  that finding and needs no answer of its own.
- Badges `additional comments` and `nitpick` are body-only and are not counted, as
  before. Any other badge counts, so a finding outside the diff stays red.
- An unknown `actionable-…` marker retries, and so does a body that declares nothing
  but holds an unknown heading or section title, a severity marker or a link to a
  finding.

- A pass that rests on an answer is read again after it is posted, so a run that
  began before an answer was edited away or deleted corrects its own pass. Any
  verdict that cannot be written in three tries while a pass stands fails the step,
  and the workflow's fallback tries to post pending. If that write fails too, the
  old pass stands until the next run.
- A section title also counts in a quote, a list or HTML, but not in code. A title
  that is only a bold or underlined line is not seen: real reviews have bold lines
  that are no sections, such as "Failed pre-merge checks (1)".
- A comment with a code block or HTML holds no answer, and neither does a line right
  under a quote: it may be an example. Code spans on one line do not matter.
- The workflow reads the PR before the checkout and in three tries. If it cannot, the
  job fails; it used to skip the evaluation and end green, with an older pass left
  in place. If the checkout fails, the fallback posts pending.
- A review with a section the gate does not know stays pending, also when every
  finding it can count is settled.
- Only a marker at the start of a line and outside code stands for a finding with a
  thread or an answer. A quoted one, in any kind of fence, never hides a finding.

Limits, all known and accepted:

- An answer can be withdrawn. Editing or deleting it starts a run at once, but that
  run belongs to develop's head, so it does not hold the PR: the old pass stands
  until the run posts.
- A status does not say which version of the gate wrote it. A clean pass from before
  this change can still be carried to a head that only merges develop in. The open
  PRs are checked again by hand after the merge.
- Only the newest 100 PR comments are read, to keep the read bounded. An answer that
  has moved out of them no longer counts, and the gate turns red, never green. The
  log says to write it again.
- A marker of another kind quoted in the review's fix prompt keeps the head
  pending until a push or the waiver.

## Deviations from plan

## Verification (actual)

## Archive (post-ship — DO IN THIS PR, never a follow-up)
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
3. *regen the index: `bash agent-layer/agents/scripts/core/test-plan-index.sh --fix`.*
