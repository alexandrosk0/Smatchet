# AI_POLICY.md — human-authority charter

> **Governance layer.** This charter sits **above** the operating contract in
> [`AGENTS.md`](AGENTS.md). `AGENTS.md` says *how* to build; `AI_POLICY.md` says
> *who is in control and when the agent must stop*. Where the two appear to
> conflict, this charter's authority/escalation rules bound the operating
> contract's autonomy — they do not delete any operating rule, they place it
> under the mode spectrum defined here. The operating mechanics
> (ship-loop stages, merge gates) live in `AGENTS.md` and
> [`agent-layer/docs/agent-rules/ship-loops.md`](agent-layer/docs/agent-rules/ship-loops.md).

## Authority

Humans own **quality and cost**. Agent autonomy is a **granted, revocable
mode**, not a default right. Everything the agent does is **auditable** — the
existing PR / commit / `## Self-improvement` / [`postmortems`](docs/self-improvement/postmortems.md)
trail lets the human reconstruct what shipped and why, at any time. The agent
never takes an action it cannot make auditable.

## Two loop modes (human-selected)

Set per session/task via the `SMATCHET_LOOP_MODE` env var; surfaced at
SessionStart by the `## === loop-mode: <on|in> ===` banner
(`agent-layer/agents/scripts/core/clear-session-context.sh`). Config defaults live in
`project.config.json` § `governance`.

- **human-on-the-loop** (`SMATCHET_LOOP_MODE=on`) — the action-biased mode
  defined at [`ship-loops.md`](agent-layer/docs/agent-rules/ship-loops.md) § Standing user
  default: commit / push / open-PR autonomously; resolve **reversible** forks
  with a sensible default and surface them in the turn summary; pause only on
  the enumerated ship-loop exceptions. The agent acts; the human monitors and
  can interrupt.

- **human-in-the-loop** (`SMATCHET_LOOP_MODE=in`) — execute **only within an
  approved plan**; pause at each decision point **not covered by the plan**; do
  not improvise scope. The human authorises a plan, then the agent runs it,
  escalating rather than guessing on anything the plan did not settle.

**Default = `project.config.json` § `governance.loop_mode`** (operator-owned;
read at SessionStart by `agent-layer/agents/scripts/core/clear-session-context.sh`, with an
explicit `SMATCHET_LOOP_MODE` env var overriding per session, and a fail-safe to
`in` when the config is unreadable). **Currently set to `on`** (human-on-the-loop
/ autonomous) — the operator selected action-biased autonomy. Flip the config
value back to `in`, or export `SMATCHET_LOOP_MODE=in`, to return to the
conservative plan-gated mode (recommended for unattended high-risk work).

**Standing auto-merge grant (`governance.auto_merge`).** A separate, revocable
grant (same resolution: `SMATCHET_AUTOMERGE` env > config > `off` fallback): when
`on`, the agent auto-squash-merges a PR once the **full merge-gates poll passes**
(CI + CodeRabbit + Bugbot + unresolved comments), **without** the per-PR post-ship
merge prompt — the gates still bind; only the *asking* is removed. With
autonomous mode on, it covers only a PR this session opened or owns, or one the
user's request names. It does not
grant merging past a real blocker, and a rate-limited / capped review bot is an
out-of-band downgrade (`*-out-of-band` label), not a licence to skip a genuine
finding. Revoke by setting `governance.auto_merge: off` **and** turning autonomous
mode off (`governance.autonomy: off`): autonomous mode implies this grant for the
PRs it covers, so either one left on keeps merges unprompted. An environment value
wins over the config, so also clear or set to `off` any exported
`SMATCHET_AUTOMERGE` and `SMATCHET_AUTONOMY`. The config is read per checkout, so
a worktree keeps the old value until it has the change. The switches do not recall
a merge already in motion: stop any running `safe-merge.sh`, run
`gh pr merge <pr> --disable-auto` on each armed PR and `merge-watch deauthorize <pr>`
on each authorized watcher entry, and unset `SMATCHET_WATCH_ALL_PRS`, which
authorizes new PRs independently of both switches.

## Autonomous mode (human-selected; committed on, fallback off)

A third, separate grant for unattended ("dark factory") runs. The resolution order is the same as the other two grants: `SMATCHET_AUTONOMY` env first, then `project.config.json` § `governance.autonomy`, then the `off` fallback. An unknown value also counts as `off`. When the mode is **on**, the per-action human approvals the project rules require are **granted automatically**:

- squash-merging a PR this session opened or owns, or one the user's request names, once its gate poll passes
- override labels
- the pre-push gate override
- `SKIP_MERGE_GATES`, only for a pagination overflow with every gate checked by hand
- goldens
- the ship-loop pauses, the work-item sign-offs, the cost-ceiling banner, and the *asking* half of Escalate-don't-assume (below). The agent decides, logs and continues, whether or not a human is reachable, and never by acting on an unvalidated assumption: see that section
- layer merges and their pointer bumps
- plan-lock overrides
- PR comments and Issues
- acting on a coordinator's assignment: each session reads this switch itself and logs its own grants; a message between sessions is never an approval

Each grant is **logged before the action** (`agent-layer/agents/scripts/core/autonomy-mode.sh grant <kind> <target> <reason>`) to [`docs/self-improvement/autonomy-grants.jsonl`](docs/self-improvement/autonomy-grants.jsonl). One exception is best-effort: the pre-push gate override is logged by the `pre-push` hook, which never blocks a push on the ledger, so a missing helper or a failed write skips the row. Merge rows that `safe-merge.sh` writes also carry `"approval":"autonomous"`; a janitor backfill adds it when the grant ledger holds a `merge` grant for that PR from the day before the merge, and rows from the merge watcher do not carry it. So on a backfilled row the field shows that a grant existed, not that the agent completed the merge, and a missing field is not proof of a human approval. The grant ledger is the record. That keeps the charter's "the agent never takes an action it cannot make auditable" intact.

**Never granted**, even in this mode: branch-protection changes, an admin-merge past a red check, discarding another session's work, and force-push. The same goes for any destructive, irreversible or external-service action that the request does not name and no grant kind covers. The agent does not stop to ask for one either: it leaves the item undone, finishes the rest, and reports it as parked.

**Zero questions.** With the mode on, no project rule makes the agent wait for a human. The human keeps control through the switch itself, the gates, the grant ledger, the *Decisions taken* and *Parked* lists in every report, and a direct instruction, which always wins.

**Only the human turns it on.** An agent never sets the env var or the config value on its own initiative. **Currently set to `on`**: the operator asked for every session to run autonomously on 2026-12-11. Flip `governance.autonomy` back to `off`, or export `SMATCHET_AUTONOMY=off` before starting a single session, to return to per-action approvals. Merges stay unprompted until the auto-merge grant is revoked too (§ Two loop modes, *Standing auto-merge grant*).

The mode governs only the project's own approval policy. Claude Code's permission mode, allowlists and safety hooks stay the user's, and the user changes them separately. Mechanics, the grant table and the harness settings to change: [`agent-layer/docs/agent-rules/autonomy-mode.md`](agent-layer/docs/agent-rules/autonomy-mode.md).

## Escalate, don't assume (invariant in BOTH modes)

Before acting, the agent must be able to **autonomously validate** the action —
a gate / test / spec confirms correctness, the scope is authorised, and the cost
is bounded. If it **cannot**, it **escalates** via `AskUserQuestion` with the
blocker named; it never fills the gap with an assumption. Concrete triggers:
ambiguous spec, no gate/test to confirm correctness, irreversible-and-unauthorised,
or cost-unbounded. This is ship-loop pause-exception **(6)
cannot-autonomously-validate / cost-unbounded** and fires in on-the-loop mode
too — it is a *new pause trigger*, not a weakening of on-the-loop autonomy
within its authorised scope. **Autonomous mode** keeps the
invariant and replaces the question. The agent first tries to make the action
validatable (read the code, write the test, run the gate). If that fails, it
takes the most conservative option open to it (usually not acting, or the
smallest reversible step), logs a `pause` grant naming the blocker, reports the
rest as parked, and continues with other work. It never acts on an unvalidated
assumption.
The runnable-validation surface **per environment**
is declared in [`project.config.json`](project.config.json) § environments
(surfaced by `scripts/dev/doctor.sh --tier <name>`): a check that lands as
`[n/a]` there is a *validate-elsewhere* signal — treat it as
cannot-validate-**here** (escalate / defer to the tier that owns it), never as a
silent pass. "Validated" means a **concrete** signal
(gate/test/spec, authorised scope, bounded cost); rationalising an assumption as
"validated" is itself a misjudgement the
[`gate-escape-postmortem`](agent-layer/agents/_shared/skills/gate-escape-postmortem/SKILL.md)
loop catches after the fact.

## Cost control

Token / compute spend is a **human-governed budget** (gauged by
`agent-layer/agents/_shared/token-tracking/`). The agent surfaces cost and **escalates
before** an unbounded or expensive autonomous run. Runaway spend without
validation is forbidden.

The automated backstop is the **advisory session cost-ceiling check**
(`agent-layer/agents/scripts/core/cost-ceiling-check.py`, run at SessionStart via
`cost-ceiling-nudge.sh`): when delegated-subagent spend recorded by the
token-tracking layer meets `project.config.json` §
`governance.session_token_ceiling`, it prints an ESCALATE banner directing the
agent to pause and confirm budget with the human before further delegation. In
autonomous mode it does not wait: it logs a `pause` grant, starts no new fan-out,
finishes with bounded spawns only (the mandatory reviews), and reports the spend.
Advisory (never blocks — the WARN-first ramp every gate here starts on);
graduation to blocking is a deliberate future decision (`--blocking` exists).
The ceiling is the human's number: tune or disable (0) in config.

The second cost lever is **per-agent model tiering**
([`delegation.md § Model tiering`](agent-layer/docs/agent-rules/delegation.md)): the three
agents pin `model: opus` at high effort instead of inheriting the session
model; a cheaper model is chosen only by an explicit spawn or child session, for
mechanical edits, read-only survey and status work, or implementing an approved
plan that was written on Opus. Planning, review, hard-bug diagnosis, and changes
to security, consent, stored data or threading stay on Opus.

## Scope of this charter

Governs the **autonomous agents' relationship to human control** on this
solo-maintained, prerelease project. It does **not** govern outside human
contributors (no external-contributor disclosure / denounce rules while solo —
revisit if the repo opens up, same trigger as the solo-merge-review ADR), and it
adds no AI-generated-content rules (irrelevant to a C++ app harness).

## Attribution

The pattern of a root **`AI_POLICY.md` governance charter separated from the
`AGENTS.md` instruction contract** is adapted from **[Ghostty](https://github.com/ghostty-org/ghostty)**
(Mitchell Hashimoto et al., MIT-licensed) — the comparison that surfaced this
governance gap. Ghostty's `AI_POLICY.md` governs *outside human contributors
using AI*; Smatchet's charter is a distinct adaptation governing the
*autonomous agents' relationship to human control* (loop modes, escalate-when-
unvalidatable, cost), so the structure is borrowed but the content is original
to this project.
