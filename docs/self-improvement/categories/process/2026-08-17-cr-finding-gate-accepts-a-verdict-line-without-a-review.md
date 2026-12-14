# Every rung of the review-assurance ladder fails open

- **Category**: process
- **Priority**: P1
- **Date**: 2026-08-17
- **Observed on**: PR #2090 — `adversarial-code-review: 4 findings, all fixed` went green; an independent pass afterwards found 11, six of them defects in the diff; PR #2395 — one-line relay config merged with CodeRabbit `skipped`, Bugbot `neutral` and an `n/a` verdict line under the documented `cr-auto-review-disabled` waiver (no review of any kind; [postmortem](../../postmortems.md#2026-11-10--pr-2395--override-cr-out-of-band--cr-dispositioncr-auto-review-disabled-on-a-one-line-relay-config-change-coderabbit-skipped)); PR #2392 — test-tooling diff merged after a manual CodeRabbit trigger came back `Review rate limited`, Bugbot `neutral`, under the `cr-auto-review-disabled` waiver (a six-round separate-context code-review agent did review it; [postmortem](../../postmortems.md#2026-11-11--pr-2392--override-cr-out-of-band--cr-dispositioncr-auto-review-disabled-after-a-manual-coderabbit-trigger-was-rate-limited)); PR #2408 — test-tooling diff merged with CodeRabbit never reviewing it (under-10-stars notice only) and Bugbot at its usage limit, under the `cr-auto-review-disabled` waiver (a two-round separate-context code-review agent did review it; [postmortem](../../postmortems.md#2026-11-12--pr-2408--override-cr-out-of-band--cr-dispositioncr-auto-review-disabled-on-a-test-tooling-diff-coderabbit-never-reviewed)); PR #2401 — UI refactor CodeRabbit did review (1 finding, fixed), merged under the same waiver because `merge-gates.sh` read the clean incremental review as `STALE_UNKNOWN` and the re-review was rate-limited ([postmortem](../../postmortems.md#2026-11-12--pr-2401--override-cr-out-of-band--cr-dispositioncr-auto-review-disabled-after-coderabbit-reviewed-the-code-but-the-gate-read-its-clean-incremental-review-as-stale)); PR #2409 — grid-header UI change CodeRabbit never reviewed (rate-limited), merged under the same waiver with a three-round code review, all findings fixed ([postmortem](../../postmortems.md#2026-11-12--pr-2409--override-cr-out-of-band--cr-dispositioncr-auto-review-disabled-on-a-grid-header-change-coderabbit-never-reviewed)); PR #2407 — large left-view feature CodeRabbit reviewed at an earlier head, with one later CI-wiring commit it did not see, merged under the same waiver as `merge-gates.sh` read the state as `STALE_UNKNOWN` ([postmortem](../../postmortems.md#2026-11-12--pr-2407--override-cr-out-of-band--cr-dispositioncr-auto-review-disabled-after-coderabbit-reviewed-an-earlier-head-and-a-ci-wiring-commit-followed)); PR #2410 — strict-zone tracker fix CodeRabbit reviewed through its last code commit, with only develop merge-ins after, merged under the same waiver as `merge-gates.sh` read the clean follow-up review as `STALE_UNKNOWN` ([postmortem](../../postmortems.md#2026-11-13--pr-2410--override-cr-out-of-band--cr-dispositioncr-auto-review-disabled-after-coderabbit-reviewed-the-last-code-commit-and-only-develop-merge-ins-followed)); PR #2430, #2432, #2433 — input-UX and picker UI changes merged under `cr-out-of-band`: #2430 rate-limited and never reviewed, #2432 reviewed through `dc588ba99` with three later code commits unseen (`STALE_UNKNOWN`), #2433 a summary only; each with a code-review agent verdict pinned to the merged head ([postmortem](../../postmortems.md#2026-11-19--pr-2430-2432-2433--override-plan-lock-out-of-band-over-four-lock-crossings-two-of-them-merge-clean-against-the-holders-open-pr-plus-cr-out-of-band-on-all-three)); PR #2443, #2451, #2454 — input-UX, pane-picker and CI-pin changes merged under `cr-out-of-band` with CodeRabbit `skipped` on every merged head: #2443 and #2454 never reviewed (under-10-stars notice only), #2451 reviewed at `2fa0a82e5f` with one later code commit unseen; each with a code-review agent verdict pinned to the merged head ([postmortem](../../postmortems.md#2026-11-20--pr-2443-2451-2454--override-cr-out-of-band-on-all-three-coderabbit-skipped-on-every-merged-head-plus-a-plan-lock-out-of-band-label-on-2443-that-its-merged-head-never-needed)); PR #2440, #2441 — input-UX Wave 2 pieces 4.6 and 4.5 merged under `cr-out-of-band` with CodeRabbit `skipped` on both merged heads, never reviewed (under-10-stars notice only); each with a code-review agent verdict pinned to the merged head ([postmortem](../../postmortems.md#2026-11-20--pr-2440-2441--override-cr-out-of-band--plan-lock-out-of-band-on-both-coderabbit-skipped-on-both-merged-heads-plan-lock-gate-green-on-both)); PR #2437, #2438, #2485, #2490, #2492, #2493, #2494, #2495, #2496, #2497 — merged under `cr-out-of-band` with no CodeRabbit review of the merged head ([postmortem](../../postmortems.md#2026-11-26--pr-2437-2438-2485-2490-2492-2493-2495-2496-2497--override-cr-out-of-band-on-all-nine-with-cr-dispositioncr-auto-review-disabled)); PR #2367, #2373, #2377, #2383, #2388, #2393, #2399, #2519 — merged under `cr-out-of-band` with CodeRabbit reporting `Review skipped` ([postmortem](../../postmortems.md#2026-11-26--pr-2367-2373-2377-2383-2388-2393-2399-2519--override-cr-out-of-band-on-all-eight-with-cr-dispositioncr-auto-review-disabled)); 24 PRs merged 2026-11-27 and 2026-11-28 under `cr-out-of-band`, 23 of them with no CodeRabbit review recorded (see the 2026-11-28 entry in [`postmortems.md`](../../postmortems.md)); PR #2547, #2552, #2555, #2556, #2557, #2559, #2562, #2565 — merged 2026-11-28 under `cr-out-of-band` with CodeRabbit `skipped` and no trigger comment (see the 2026-11-28 entry for those eight in [`postmortems.md`](../../postmortems.md)); PR #2561, #2563, #2566, #2571, #2572, #2574 — merged 2026-11-28 and 2026-11-29 under `cr-out-of-band` with no CodeRabbit review recorded — and #2567, waived although CodeRabbit had reviewed it (see the 2026-11-29 entry in [`postmortems.md`](../../postmortems.md)); PR #2569, #2575, #2576, #2578, #2581, #2582, #2583, #2584, #2586, #2587, #2588, #2593, #2594, #2599, #2610, #2612, #2613, #2616, #2618, #2619 and #2621 — merged 2026-11-29 to 2026-12-05 under the same waiver; CodeRabbit reviewed five of them on an earlier commit and none on the merged head, in the 2026-12-05 entry in [`postmortems.md`](../../postmortems.md); PR #2631, #2640, #2655, #2657, #2672, #2674 and #2675 — merged 2026-12-06 to 2026-12-08 under the same waiver; CodeRabbit reviewed #2631 and #2655 on earlier commits and none of the seven on the merged head, in the 2026-12-08 entry in [`postmortems.md`](../../postmortems.md); PR #2642, #2659, #2693 and #2695 — merged 2026-12-07 to 2026-12-11 under the same waiver with CodeRabbit `skipped` on every merged head, in the 2026-12-11 entry in [`postmortems.md`](../../postmortems.md).
- **Status**: open — action 3 (second review for gate-logic diffs) landed 2026-11-04; actions 1 and 2 remain

## What happened

PR #2090's review posture looked complete and was not. Three things combined:

1. The `adversarial-code-review:` line in the PR body was filled from a **self**-review conducted
   while authoring the diff. It was a real review — it found four genuine defects and they were
   fixed before push — but the author and the reviewer were the same pass over the same mental model.
2. **CodeRabbit had not reviewed it.** Its StatusContext reports `success` with
   `Review skipped: manual review required for this OSS repository`. A `success` that means "did
   nothing" is indistinguishable, to any consumer reading conclusions, from one that means "reviewed
   and found nothing". Note what this status does **not** mean: the review is **opt-in**, not
   unavailable — CodeRabbit requires a manual trigger on repositories with fewer than 10 stars, and
   `@coderabbitai review` obtains one on demand. Reading the skip as "no review is obtainable" is a
   second, separate error, and the author of this entry made it before re-reading the bot's own
   comment.
3. **Cursor Bugbot returned `neutral`** — also not a review, also not a failure.

So `CR finding gate` passed, and every visible signal said reviewed. An independent pass run later,
on the same diff, returned **11 findings — six of them defects in the change itself**, including two
regressions relative to base and one unsuppressable hard-FAIL shape
(`revisit=2026-roadmap` firing absolute `deviation-overdue`). None were subtle
enough to need luck: they were reachable by running the gate on eight one-line fixtures.

## Three rungs, all failing open

Chasing this on #2090 turned up not one weak check but a **ladder**, where every rung converts "not
reviewed" into something a reader scores as "reviewed, clean". Each rung was verified against the
source or observed live, not inferred.

**Rung 1 — the verdict line is a presence check.** `check-pr-intent.sh` / the `Intent section` job
regex-match `adversarial-code-review: N findings, …` and a `head=` binding. Nothing correlates that
string with a review artifact — not a run id, not a reviewer identity, not a finding count anyone else
produced. An author who self-reviews honestly and an author who types the line satisfy it identically.
The script says so itself: *"This proves a claim was RECORDED, never that the review ran."* The
head-binding half genuinely works — it invalidated the line on two pushes during this PR — but it
binds *when* the claim was made, not *whether* it is true.

**Rung 2 — the merge poller fast-passes the OSS skip.** `merge-gates.sh` field 23,
`cr_review_skipped`: true when the `CodeRabbit` StatusContext is SUCCESS with description
`Review skipped` and not the too-many-files size-skip. Its comment: *"A TERMINAL generic skip: CR
processed the PR and declined an incremental review (docs-only / path-filtered / trivial diff). The
NONE branch uses it to fast-pass."* So the skip is not merely ambiguous — it is **actively scored as a
pass**. The justification assumes the skip is *content*-based. In this repository it is **policy**-based:
CodeRabbit requires a manual trigger under 10 stars, so the identical skip lands on every PR regardless
of content. A 1030-line gate-logic change and a typo fix produce the same signal, and the fast-pass
reads both as "nothing worth reviewing" when they mean "nobody asked".

(Note for future readers: CodeRabbit's own recalled learning states merge-gates *"blocks on
review-skipped marker"*. That is inverted for the generic skip — `cr_size_skipped` is the hard block,
`cr_review_skipped` is the fast-pass. Read the script, not the learning.)

**Rung 3 — the opt-in path can fail while still looking pending.** Asking is possible, so this ladder
should end in a real review. On #2090 it did not: two invocations
(`8c278d40-fc8e-45c9-834b-840c70534e29`, `full review`, and `af5fbda5-9ea8-491d-8390-3dfea2f55af1`,
`review`) were both acknowledged and both returned only *"An error occurred during the review process."*
Worse, the first failure was published by **editing the acknowledgement comment in place** — a
collapsed `<details>Action performed — Full review triggered</details>` became
`<details>❌ Action failed — Review failed</details>` while the comment's visible first line still read
"Full review requested for #2090". The webhook is `issue_comment.edited`, which most watchers ignore.
A reader not diffing comment edits sees a review that looks in-flight, indefinitely.

So the honest coverage on #2090 was: one `/code-review` pass (11 findings, 6 real defects) plus the
author's self-review. **No external reviewer read it**, and three separate signals implied otherwise.

## Why it matters

This is the same fail-open shape #2090 exists to fix, one level up. `deviation-overdue` was green
because the parser could not see 57% of the markers; the review ladder is green because no rung can see
whether a review occurred. Both report on their own blind spot, and both fail in the reassuring
direction — and the review ladder is what let the deviation fix ship with six defects in it, two of
them regressions and one an unsuppressable repo-wide hard FAIL.

The cost is not hypothetical: it lands on whoever reads the PR next and prices "reviewed" from the
signals. On #2090 those signals were a green `CR finding gate`, a `CodeRabbit` context reading
`success`, and a Bugbot `neutral` — three greens over zero external review.

A separate mechanism, the `CR findings (0 actionable)` StatusContext posted by `cr-finding-gate.yml`,
blocks `merge-gates.sh` through the CI bucket when it sits pending (the pending count takes no
`$downgraded` subtraction, so no label reaches it). That was filed on `develop` via PR #2094 and is
**not** the same thing as `cr_review_skipped` above — do not conflate them. This entry is about the
review-assurance ladder.

## Concrete next action

1. **Distinguish "reviewed, clean" from "not reviewed".** Where the verdict line is parsed, require
   evidence naming what ran — a reviewer identity, or a tool plus run id. A self-review is legitimate
   and should stay allowed, but it should have to *say* it is one (`adversarial-code-review: self; N
   findings…`), so the next reader can price it correctly. Enumerator: every PR body on `develop`
   carrying an `adversarial-code-review:` line; today none records who reviewed.
2. **Stop fast-passing a policy skip.** `merge-gates.sh` should distinguish "CR declined *this diff*"
   from "the opt-in was never taken". The narrow fix is to exclude the
   `manual review required for this OSS repository` description from the `cr_review_skipped`
   fast-pass, so it routes through the NONE branch instead. The machinery to then obtain a review
   already exists and is switched off: `nudge_coderabbit()` posts `@coderabbitai review` once per
   HEAD, but the NONE-path counter defaults to **0 = DISABLED**. Setting it non-zero takes the opt-in
   automatically. Enumerator: `grep -n 'cr_review_skipped\|nudge_coderabbit' agents/scripts/core/merge-gates.sh`.
3. **Do not let a self-review satisfy the gate on a diff that changes gate logic.** A change to
   `lint-rules.d/**` or `agents/scripts/core/**` alters what every other gate can see, which is
   exactly where a blind spot is most expensive. Require a second pass for that path set.
4. **Treat a failed review invocation as a first-class state.** A `Review failed` that is published by
   editing a collapsed block in an older comment is indistinguishable from a review still running. If
   the merge poller consults CR at all, it should treat "requested and failed" as *not reviewed*
   rather than reading the acknowledgement as engagement.

Replaying the motivating case: #2090 touches `lint-rules.d/**`, so (3) would have required the
independent pass **before** push rather than hours after; (1) would have made the PR body say `self`
where it implied otherwise; (2) would have surfaced the missing review instead of fast-passing it; and
(4) would have caught that two requested reviews had already failed.

**Twice-corrected entry, and worth saying why.** The first draft claimed the OSS skip meant a review
was *unavailable*; the second claimed the skip *blocked* the merge poller. Both were wrong, and both
errors came from reasoning about `merge-gates.sh` and CodeRabbit's behaviour without opening either
source. That is precisely the failure mode the #2090 ledger records for its own verdicts — *an artifact
that exists is not an artifact you have read* — reproduced here by the person writing it down.

Triggered-follow-up: when=pr-count:base=develop;since=2026-08-17;n=25; action=check whether any PR carrying an adversarial-code-review line records who reviewed, and whether a lint-rules.d change has shipped on a self-review alone; baseline=0 of N record a reviewer as of 2026-08-17; fired=2026-10-18
Follow-up check (2026-10-18): unchanged. 0 of about 25 sampled merged PRs (#2325-#2349 plus 7 lint-rules.d PRs) name a reviewer on their `adversarial-code-review:` line, and #2203's lint change shipped on a self-review per its own line. The entry's fix (a reviewer or run-id field the gate requires) is still open.

Re-scoped 2026-10-04 (backlog-sweep-2026-10): action 4 landed (backlog-sweep PR #2296: in the OSS arm a CodeRabbit error reply after the human ask is a terminal failure naming the re-ask / waiver). Remaining: (1) the verdict line records no reviewer (a reviewer field in verdict_re, synced between check-pr-intent.sh and doc-validation.yml); (2) merge-gates.sh still fast-passes the OSS 'manual review required' skip via cr_review_skipped; (3) no second-pass requirement for gate-logic diffs.

Action 3 landed 2026-11-04 (the-unwilling-agentic-bunch#17, host pointer bump plus the host `independent-review.yml` job):
- A PR that touches the review-enforcement surface (`RA_ENFORCEMENT_GLOBS`) must carry an `independent-review: <reviewer>; N findings… (head=<sha>)` line. That surface covers `agents/scripts/core/**`, `agents/scripts/project/**` (so `lint-rules.d/**`), `scripts/dev/**`, `scripts/git-hooks/**`, `.github/**`, harness hooks, `project.config.json` and, in this repo, the `agent-layer` pointer.
- The line must name a reviewer other than the PR author; self, placeholders and the PR author's login are rejected.
- The line is bound to the PR head, and it is enforced by `Independent review (enforcement surface)` in both repos.
- Same honest limit as the verdict line: it proves a claim was recorded for the head, not that the review ran.
- Remaining: (1) and (2) above.
