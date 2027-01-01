<!-- Delete sections that don't apply. Keep what's useful for the reviewer. -->

## Intent

<!-- One line: the originating human ask that drove this PR (redacted). The ship-loop fills this from .session-intent/<branch>.log at `gh pr create` time; see docs/agent-rules/ship-loops.md § Intent capture. Keep it even on a hand-authored PR — a missing/empty Intent trips the advisory Intent-section CI check. -->

## Summary

<!-- 1–3 sentences: what changed, why, and what stays the same. Link the originating plan / backlog entry / issue when one exists. -->

## Test plan

<!-- Reviewer-runnable checks. Bias toward automation; flag any manual residue. -->

- [ ] `cmake --build --preset ninja-iter-msvc --target SmatchetStandalone SmatchetCore_DX12` (dual-target)
- [ ] `cmake --build --preset ninja-test-msvc && ctest --output-on-failure` from `build/ninja-test-msvc/`
- [ ] `bash scripts/dev/test-all.sh` (sidecar suite)
- [ ] Manual residue: <!-- "none" if every check is automated -->
<!-- REQUIRED (Intent-section CI check): uncomment ONE of the two lines below and
     fill it in AFTER actually running the pre-first-push self-review — recording a
     verdict you did not earn defeats the gate (ship-loops.md § [pre-first-push gate] item 5).
     `bash agent-layer/agents/scripts/core/record-review-verdict.sh "<tail>"` prints the line with
     the head= binding filled; the CI check rejects a head= that is not the PR head,
     so every push needs the verdict re-recorded for the new commit. Add
     `--sync-pr <PR number>` and the script writes the line into this body itself
     (no hand-copied hex; lock-slug / holds-lock lines are kept).
adversarial-code-review: N findings, <disposition> (head=<sha>)
adversarial-code-review: n/a — <reason the diff is trivial> (head=<sha>)
-->
<!-- REQUIRED ONLY when the diff touches the review-enforcement surface (gate and hook
     scripts, scripts/dev/, scripts/git-hooks/, scripts/ci/, scripts/publish/, .github/,
     harness hooks, project.config.json, the agent-layer pointer): uncomment and fill in the review by
     someone OTHER than the author (a separate review-agent run given only the diff, a
     review bot, or a person; self is rejected). The `Independent review (enforcement
     surface)` check enforces it. `bash agent-layer/agents/scripts/core/record-review-verdict.sh
     --independent "<reviewer>; N findings, <disposition>"` prints it head-bound.
independent-review: <reviewer>; N findings, <disposition> (head=<sha>)
-->
<!-- REQUIRED when the diff changes product code under Source/ (the `Test-first
     (characterization)` check, blocking: a missing or unverifiable line reds the PR).
     Uncomment ONE line (agent-layer/docs/agent-rules/ship-loops.md § Test-first):
     the change was already covered by tests that exist on the base branch, or
     characterization tests pinning today's behaviour landed BEFORE any product
     commit (adding/modifying tests only), or nothing behavioural changed.
test-first: covered — `tests/<existing test file>`
test-first: characterization <sha> — <what it pins>
test-first: n/a — <why no behaviour changes>
-->


## Coverage gate override (optional — read if your PR touches `Source/Core/src/*.cpp` without adding tests)

The `coverage-gate.yml` workflow blocks PRs that change `Source/Core/src/*.cpp` without a matching test delta. Apply the **`tests-out-of-band`** label to dismiss the gate when one of these applies:

- Docs-only edits inside `Source/Core/include/*.h` (inline comments, doc-strings, license headers)
- Include-shape fixes for dual-target compatibility (no runtime behaviour change)
- Sanitizer / warning / static-analysis flag flips
- Build-system PRs that touch `Source/Core/` only transitively (e.g. CMake source-property changes)
- Mechanical refactors that produce a behaviour-preserving rename / move (already covered by existing tests)

If your PR is a behavioural change, **add tests instead of applying the label** — the gate exists so that behavioural drift gets the assertion coverage it needs.

Apply the label in the PR sidebar (Labels → `tests-out-of-band`) or via `gh pr edit <N> --add-label tests-out-of-band`.

## Plan-lock release (if this PR holds a `refs/locks/<slug>`)

If this PR claimed a plan-lock via `bash agent-layer/agents/scripts/core/lock-claim.sh <slug> ...`, add the trigger line below somewhere in the PR body as a **bare line**: delete the `<!--` and `-->` around it, then replace the slug. Still inside `<!-- -->`, the line is **unarmed** — it renders as nothing and never matches. When the PR closes (merged or not), [`.github/workflows/lock-cleanup.yml`](workflows/lock-cleanup.yml) parses the bare line and deletes the corresponding `refs/locks/<slug>` ref. It also releases every lock whose claim names this PR's head branch, and it warns about a commented-out marker. A lock no PR close will release (its branch never opened a PR) goes through the [`lock-release-dispatch.yml`](workflows/lock-release-dispatch.yml) workflow.

For **stacked PR sets sharing one lock**: use `lock-slug:` only on the final cutover PR. Intermediate PRs that hold the same lock carry a bare `holds-lock:` line instead. It is not matched by the cleanup workflow regex, and it switches off the head-branch release. Otherwise the first intermediate PR to close would release the ref before the slice has fully landed.

<!-- lock-slug: your-slug-here -->
<!-- holds-lock: your-slug-here (use this on stacked-intermediate PRs that should NOT trigger release on merge) -->

## Plan revision (if this PR ships a slice from a multi-PR plan)

Per [AGENTS.md § Plan revision after implementation](../AGENTS.md), the originating `docs/plans/active/<slug>.md` should be updated in the same or next commit with:

- `## Implementation log` — `<sha> · <one-line summary>` row appended
- `## Deviations from plan` — what changed vs the plan + one-line rationale
- `## Verification` — what was tested + result

<!-- Mark "n/a" if this PR isn't part of a tracked design plan. -->

🤖 Generated with [Claude Code](https://claude.com/claude-code)
