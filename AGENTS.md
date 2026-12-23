# Smatchet — agent entry point

Smatchet is a C++14 tracker client (standalone GLFW/OpenGL and an Unreal DX12 plugin). Its agent rules, agents, skills, hooks and gate scripts live in a separate public repository, [`the-unwilling-agentic-bunch`](https://github.com/alexandrosk0/the-unwilling-agentic-bunch), mounted here as the `agent-layer/` submodule.

@agent-layer/AGENTS.md

## Autonomous mode: do not ask the user

This section is inline because a fresh worktree starts with an empty `agent-layer/` mount, and then the import above loads nothing. **If `agent-layer/AGENTS.md` is missing, run the two § First checkout commands first, then read it.**

`project.config.json` § `governance.autonomy` is the operator's switch, and an `SMATCHET_AUTONOMY` env var overrides it in both directions. Only a human sets either one. `bash agent-layer/agents/scripts/core/autonomy-mode.sh status` prints the resolved value. While that is `on`, it is the operator's standing answer for this repository, and it takes the place of a general ask-first preference:

- **Do not ask.** No `AskUserQuestion`, no turn that ends on a question or an offer. Choose the recommended, most reversible option, log it first with `bash agent-layer/agents/scripts/core/autonomy-mode.sh grant <kind> <target> <reason>`, act only if that exits 0 (two scripts log their own grant, so do not log it twice: `safe-merge.sh` logs a merge before it arms and refuses if it cannot, and the `pre-push` hook logs `SMATCHET_SKIP_PRESHIP_GATE=1`, best-effort; any other override is logged first), continue, and list it under *Decisions taken* in the final report.
- **Park, do not stop.** Leave undone what the mode never grants (branch protection, an admin-merge past a red check, discarding another session's work, force-push), any destructive, irreversible or external-service action that the request does not name and no grant kind covers, what the harness refuses, and what cannot be verified. Finish the rest and state each parked item once. Never work around a harness refusal.
- **Gates still bind**, and a direct instruction from the user wins.

Defaults for each recurring stop: [`autonomy-mode.md`](agent-layer/docs/agent-rules/autonomy-mode.md) § With the mode on. When the resolved value is not `on`, the normal approval rules apply.

## Where the rules are

- **The canonical rulebook is [`agent-layer/AGENTS.md`](agent-layer/AGENTS.md).** Every `AGENTS.md § <section>` reference in this repository resolves there. Claude Code loads it through the import above; other harnesses read that file directly.
- **Mount contract:** `agent-layer/` is the layer (`AGENT_LAYER_ROOT`); this tree is the project (`PROJECT_ROOT`): `Source/`, `docs/plans/`, `docs/self-improvement/categories/`, `project.config.json`.

## First checkout

```bash
git submodule update --init --recursive
bash agent-layer/agents/scripts/core/setup-harness.sh claude-code
```

Re-run both after every pull that moves the `agent-layer` pointer: `.claude/agents/` holds hardlinks that keep the old content until `setup-harness.sh` re-links them.

A fork that wants its own layer overrides the URL locally, in this order (`git submodule sync` overwrites the URL from `.gitmodules`, so it must come first; an already-initialized mount keeps fetching from its own `origin`, so repoint that too, and only inside a real mount, where `git -C` cannot fall through to this repo):

```bash
git submodule sync agent-layer && git config submodule.agent-layer.url https://github.com/<you>/the-unwilling-agentic-bunch.git
[ -e agent-layer/.git ] && git -C agent-layer remote set-url origin https://github.com/<you>/the-unwilling-agentic-bunch.git
git submodule update --init --recursive
```

## Host-only pointers

- [`AI_POLICY.md`](AI_POLICY.md) — who is in control, the loop modes, when to stop.
- [`CONTEXT-MAP.md`](CONTEXT-MAP.md) — subsystem registry; each `Source/Core/src/<ctx>/AGENTS.md` overrides any central summary.
- [`project.config.json`](project.config.json) — build presets, perf budgets, lint zones, governance.
- [`docs/plans/`](docs/plans/) — active and shipped plans.
- [`docs/seed-paths.txt`](docs/seed-paths.txt) — the record of what moved to the layer.
