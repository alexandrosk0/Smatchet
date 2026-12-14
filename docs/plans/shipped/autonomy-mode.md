# Plan — Autonomous mode (auto-granted human approvals)
<!-- plan-date: 2026-12-14 -->

> **Slug**: `autonomy-mode` (matches this file's basename without `.md`).
>
> **Status**: `shipped`
>
> **Mandatory rules cross-link**: see `AGENTS.md` § Project rules § Plan location, § Plan-doc safety, § Plan revision after implementation, § Plan stress-test, § Plan template, § Plan-doc perf-gate section.

## Context

Smatchet's coordination is split between a local coordinator session and a cloud coordinator that merges PRs. Today several actions stop and wait for the user's OK in that session's own chat. The user wants an optional "dark factory" mode where those per-action approvals are granted automatically, so the sessions can run unattended.

The approvals live in two places:

- **The project's own rules (this plan changes them):**
  - Override labels: `ship-loops.md` § Persistent standing grant lets an agent apply `cr-out-of-band` and `bugbot-out-of-band` only.
  - Pre-push gate override: `SMATCHET_SKIP_PRESHIP_GATE=1` in `scripts/git-hooks/pre-push`. It is documented as "sanctioned, logged", but nothing logs it.
  - Golden sign-off: `golden-image-approval.md` Recipe step 3.
  - Ship-loop pauses: exception 5 (visual-validation verdict), exception 6 (escalate / cost) and exception 7 (work-item sign-offs), plus the cost-ceiling banner in AI_POLICY.md § Cost control.
  - Gate skips: `SKIP_MERGE_GATES` (git-janitor's "skip gates and merge anyway").
  - Plan-lock overrides: `plan-lock-out-of-band`, and releasing or editing under another session's lock.
  - Layer PR merges and their pointer bumps.
  - Posting PR comments and filing Issues.
  - Approvals relayed by a coordinator to the sessions it started.
- **The Claude Code harness (this plan does not change it):** the "each merge needs the user's OK in that session's own chat" rule and the rule that approvals are never relayed between sessions. Both come from the Claude Code app's session prompt and its auto-mode permission classifier. No repo file states either rule. Per-PR merges are already granted project-side by `governance.auto_merge: on`.

The user settled the scope on 2026-12-11:

- The mode grants all of the project-side approvals above.
- It also lets the agent use `SKIP_MERGE_GATES`.
- It is switched by `governance.autonomy` in config, with `SMATCHET_AUTONOMY` overriding it from the environment. The committed default is `on` (the operator's decision of 2026-12-11); the code fallback when the value is unset, unknown or unreadable is `off`.
- Merge rows that `safe-merge.sh` writes record `"approval":"autonomous"`, and every other grant is logged to a new grants ledger. The pre-push override is logged best-effort: the hook never blocks a push on the ledger, so a missing helper or a failed write leaves no row.
- Four actions are never granted: branch-protection changes, admin-merge past a red check, discarding another session's work, and force-push.

After this lands, turning on `governance.autonomy` (or exporting `SMATCHET_AUTONOMY=on`) lets every project-side approval proceed without asking, and each such action leaves a ledger row.

## Approach

**One resolver and grant logger in the layer**, `agent-layer/agents/scripts/core/autonomy-mode.sh`:

- `status` prints `on` or `off`. The env var `SMATCHET_AUTONOMY` wins, then the config's `governance.autonomy`, then `off`. Any unknown value or an unreadable config falls back to `off`.
- `grant <kind> <target> <reason>` appends one JSONL row to `docs/self-improvement/autonomy-grants.jsonl`. It refuses with exit 3 when the mode is off, and with exit 4 for an excluded kind (`branch-protection`, `admin-merge-red`, `discard-others-work`, `force-push`). An unknown kind is refused with exit 2.
- Sourcing the script defines `autonomy_mode` and `autonomy_grant`.

Agents call `grant` *before* they take the auto-granted action. Logging first means a crash between the two calls leaves a row with no action. The reverse, an action with no row, would be an audit hole.

**Merge rows.** `merge-snapshot-append.sh` gains an optional `approval` field, driven by `SNAPSHOT_APPROVAL`. It is additive: a row written without it is unchanged. When the mode is on, `safe-merge.sh` logs a `merge` grant before it arms the merge (plus a `merge-gates-skip` grant when `SKIP_MERGE_GATES=true` bypassed the poll) and sets `SNAPSHOT_APPROVAL=autonomous`. When the mode is off it clears any stale `SNAPSHOT_APPROVAL`. The grant row is the durable record, because the merge row may be written later by another actor.

**Banner.** `clear-session-context.sh` prints an `## === autonomy: on ===` banner. The banner lists what is granted, what is excluded and the rule to log first. When the mode is off, nothing prints.

**Rules.** A new rule doc, `agent-layer/docs/agent-rules/autonomy-mode.md`, holds the grant table, the exclusions, the audit contract and the harness settings the user changes themself. Each existing approval site gets a one-line "in autonomous mode: …" pointer to it.

**Host side.**

- `project.config.json` gets `governance.autonomy: "on"`, and the schema enum gets the matching entry.
- AI_POLICY.md gets an § Autonomous mode section.
- The pre-push hook logs a `preship-skip` grant when the override is used in autonomous mode. Logging is best-effort and never blocks the push.
- The agent-layer pointer is bumped to the layer change.

**Trade-off, chosen by the user:** granting `SKIP_MERGE_GATES` weakens the gate set. It stays auditable because the merge row already records `GATES_SKIPPED`, and the grants ledger names the reason.

## Interface contracts

- New CLI and library: `autonomy-mode.sh status|grant <kind> <target> <reason>|--selftest`. When sourced it defines `autonomy_mode` and `autonomy_grant`.
  - Grant kinds: `override-label`, `preship-skip`, `golden`, `pause`, `merge-gates-skip`, `layer-merge`, `plan-lock-override`, `pr-comment`, `issue`, `relayed-approval`, `merge`.
  - Excluded kinds: `branch-protection`, `admin-merge-red`, `discard-others-work`, `force-push`.
  - Exit codes: 0 logged, 2 usage or unknown kind, 3 mode off, 4 excluded.
- Grants ledger row: `{"ts":"<iso8601Z>","kind":"<kind>","target":"<free text>","reason":"<free text>","session":"<CLAUDE_SESSION_ID or empty>","branch":"<git branch>","source":"env"|"config","schema":1}`.
- Ledger path: env `AUTONOMY_GRANTS_LEDGER`, otherwise `$PROJECT_ROOT/docs/self-improvement/autonomy-grants.jsonl`.
- Config path: `PC_CONFIG_FILE`, otherwise `$PROJECT_ROOT/project.config.json`. `PROJECT_ROOT` comes from `scripts/dev/project-config.sh` with `PC_ROOTS_ONLY=1`.
- Merge snapshot row: optional `"approval":"autonomous"|"user"`, set only when `SNAPSHOT_APPROVAL` is set. The schema number is unchanged and readers key on whether the field is present.
- Config: `governance.autonomy` takes `"on"` or `"off"` (host schema enum).

## Files to modify

**Layer** (`the-unwilling-agentic-bunch`, PR to `develop`):

1. `agents/scripts/core/autonomy-mode.sh` — new: resolver, grant logger and selftest.
2. `agents/scripts/core/clear-session-context.sh` — autonomy banner, next to the auto-merge banner.
3. `agents/scripts/core/merge-snapshot-append.sh` — optional `approval` field, plus a selftest case.
4. `agents/scripts/core/safe-merge.sh` — sets `SNAPSHOT_APPROVAL` and logs a `merge-gates-skip` grant when the mode is on.
5. `docs/agent-rules/autonomy-mode.md` — new rule doc: grant table, exclusions, audit, harness settings.
6. `docs/agent-rules/ship-loops.md` — pointers at the pause exceptions (5 / 6 / 7) and at § Loop modes.
7. `docs/agent-rules/golden-image-approval.md` — pointer at Recipe step 3.
8. `docs/agent-rules/merge-gates.md` — pointer at the override labels.
9. `docs/agent-rules/ci-local-parity.md` — pointer at the pre-push override.
10. `AGENTS.md` — one routing line to the new doc.
11. `tests/bats/autonomy_mode.bats` — new tests.
12. `agents/scripts/core/test-autonomy-mode-bats.sh` — the wrapper that the orphan-bats gate requires, so `test-all.sh` runs the suite in CI.

**Host** (Smatchet):

1. `project.config.json` — `governance.autonomy: "on"` and its `_doc` text.
2. `project.config.schema.json` — `autonomy` enum.
3. `AI_POLICY.md` — § Autonomous mode.
4. `scripts/git-hooks/pre-push` — log a `preship-skip` grant when the override is used.
5. `docs/self-improvement/autonomy-grants.jsonl` — new, empty ledger.
6. `docs/plans/shipped/autonomy-mode.md` — this plan (archived post-ship).
7. `agent-layer` — the gitlink bump.

## Existing utilities reused

- `scripts/dev/project-config.sh` (`PC_ROOTS_ONLY=1`): resolves `PROJECT_ROOT` across host, submodule and standalone checkouts.
- The `_gov` pattern in `clear-session-context.sh`: the same env → config → fallback resolution order.
- `merge-snapshot-append.sh`'s `SNAPSHOT_CR_STATE` optional-field pattern: the model for `SNAPSHOT_APPROVAL`.

## Extraction sizing (when this plan EXTRACTS or SPLITS code/docs)

N/A — nothing is extracted. The new rule doc holds new content. `AGENTS.md` gains one routing line, so it stays under its cap; this is checked by `test-agent-size`.

## UX Pillar callouts

- **Pillar 1 (perf)**: no impact. The change touches agentic shell and docs only, no `Source/`.
- **Pillar 2 (UI-thread)**: no impact, same reason.
- **Pillar 3 (never crash)**: no impact, same reason.
- **Pillar 4 (accessibility)**: no impact, same reason.

## Perf-review-system gates (mandatory when diff touches `Source_Core/`; else `N/A — <reason>`)

N/A — the diff is pure agentic shell, config and docs. Nothing under `Source/` changes, so PR-fast, the Pillar-2 scanner, dispatcher drain, bucket-E and the marker inventory do not fire.

## Risks / non-goals

- **Autonomy turned on by mistake.** Mitigated: the fallback is off and an unknown value counts as off. The committed setting is `on` by the operator's decision of 2026-12-11, so an unset session override enables it; the banner prints at every SessionStart, and flipping the committed config is a visible PR.
- **An agent sets `SMATCHET_AUTONOMY` for itself.** Accepted. The rule doc says only the human sets it, and agents already must not self-escalate autonomy (ship-loops.md § "deliberate autonomy escalation"). The harness permission layer still binds.
- **`SKIP_MERGE_GATES` lets a red change merge.** Accepted by the user. The row records `GATES_SKIPPED`, `postmortem-owed.sh` already treats it as an escape candidate, and the grant row records why.
- **Grant row written but the action is never taken.** Accepted: a row without an action is a harmless over-report.
- **Grants ledger merge conflicts.** Mitigated: the ledger is append-only JSONL, the same model as `merge-snapshots.jsonl`.
- **Non-goal:** changing Claude Code's permission mode, the `settings.json` allowlists or the safety hooks. The user changes these. The rule doc lists which settings.
- **Non-goal:** the merge-watcher daemon (Python) writing the `approval` field. It merges only already-authorized PRs, and its rows stay unchanged.

## Implementation handoff

N/A — single slice, orchestrator. The layer PR lands first, then the host PR bumps the pointer to the layer's merge commit.

## Verification

- **Bats (layer CI `Agentic self-tests (bats)`)**: `tests/bats/autonomy_mode.bats` covers:
  - Resolution: env beats config, config beats fallback, an invalid value gives `off`, a missing config gives `off`.
  - Grant refused when off (exit 3, no row).
  - Grant with the mode on writes one valid JSON row.
  - Each excluded kind refused even with the mode on (exit 4).
  - Unknown kind refused (exit 2).
  - The banner is present when on and absent when off.
  - `merge-snapshot-append` writes `approval` only when `SNAPSHOT_APPROVAL` is set.
  - `--selftest` exits 0.
- **Shell lint**: shellcheck clean on the new and changed scripts.
- **Host config**: the schema validation test passes with `governance.autonomy`.
- **Build gate**: N/A — no C++ changes.
- **Doc validation (blocks plan-doc PRs — keep this bullet)**: the canonical `scripts/dev/test-docs.sh` suite is green.
- **Plan stress-test — `grill-with-docs` (keep this bullet)**: run 2026-12-11 against AI_POLICY.md and ship-loops.md.
  - "Standing grant" stays the term for `auto_merge`. Autonomous mode is a third, separate switch, not a third loop mode, so `loop_mode` keeps its two values and the docs say the mode "sits on top of both loop modes".
  - "Out-of-band" stays the label family. The new verb is "grant", and its kinds are the ledger's `kind` tokens.
  - The ledger records an *approval*; `gates` records the *verdict*. They are kept apart, so `approval: autonomous` never reads as a gate result.
  - Clash found and fixed: merge-gates.md implied every override label needs the user. It is now worded "outside the auto-merge out-of-band cases".
- **Manual residue**: none.

## Open questions

None. The user settled the scope on 2026-12-11.

## Out of scope (flagged, not designed)

**Deferral residue-sweep (keep this note)** — per `AGENTS.md` § Process rules § Scope-reduction edits: before finalising, grep `**/CONTEXT*.md`, `docs/adr/`, `agents/*.md`, and `docs/self-improvement/categories/` for stray references to anything deferred here, and revise or delete them.

- Harness settings (permission mode, allowlists, the auto-mode classifier): the user changes these. They are documented in the rule doc and are not edited here.
- The merge-watcher writing `approval` on its rows: a follow-up if the watcher becomes an autonomous-merge path.
- A SessionStart nudge that summarises the last day of grants: a follow-up after the ledger has data.

## Implementation log
- Layer [#34](https://github.com/alexandrosk0/the-unwilling-agentic-bunch/pull/34) (`b6adc20`): `autonomy-mode.sh` (`status` / `grant` / `--selftest`), the grants ledger, the `safe-merge.sh` `approval: autonomous` stamp, the SessionStart banner, `docs/agent-rules/autonomy-mode.md`, `tests/bats/autonomy_mode.bats`.
- Layer [#36](https://github.com/alexandrosk0/the-unwilling-agentic-bunch/pull/36) (`085241a`): standing `governance.auto_merge: on` for the layer repo; the governance banner resolves Python via `resolve_py` (a bare `python3` was the Windows Store stub, so every banner silently showed defaults); merge-path bats pin autonomy off and isolate the grants ledger.
- Layer [#37](https://github.com/alexandrosk0/the-unwilling-agentic-bunch/pull/37) (`83efbfd`): the mode and every banner read the config the caller selected (`PC_CONFIG_FILE`, then `SMATCHET_PROJECT_CONFIG`, then the project root).
- Smatchet #2721 (`9fa0862`): `governance.autonomy: on` committed (operator decision 2026-12-11), `AI_POLICY.md` § Autonomous mode, the pre-push override grant, the layer pin.

## Deviations from plan
- The host commits `on`, not the planned default `off`; the layer default stays `off`.
- Escalate-don't-assume is not waived: a reachable human still gets the question; only an unattended run takes the most conservative option and logs a `pause` grant (CodeRabbit on #2721).
- Two items deferred to the backlog: grant rows the ledger write leaves uncommitted, and the `approval` stamp lost when a delayed merge is backfilled (`docs/self-improvement/categories/infra/2026-12-14-autonomous-approval-lost-on-delayed-merge-backfill.md`).

## Verification (actual)
- Bats: `autonomy_mode.bats` 26/26, `governance_banner.bats` 7/7, `safe_merge.bats` 30/30 (also with a stray `FOO_AUTONOMY=on`), merge-watcher 140/140; `autonomy-mode.sh --selftest` PASS; shellcheck clean.
- CI green on every merged head; CodeRabbit threads resolved (11 on #2721, 7 on the layer PRs); independent reviewer over four rounds, all findings fixed.

## Archive (post-ship — DO IN THIS PR, never a follow-up)
1. *flip the § Status header to `shipped`,*
2. *`git mv docs/plans/active/<slug>.md docs/plans/shipped/<slug>.md`,*
3. *regen the index: `bash agent-layer/agents/scripts/core/test-plan-index.sh --fix` (the submodule must be initialised).*
