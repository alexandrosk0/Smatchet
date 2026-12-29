<!-- tier: portable -->
# Agent token tracking

## Context

Smatchet's 18-agent system delegates work across Opus / Sonnet / Haiku tiers. Cost visibility today: zero. Caveman reports compression savings, but per-agent token spend per session is invisible. Need a way to see which agents burned the most tokens, what the session cost, and whether the delegation routing actually saves money vs running everything in the orchestrator.

Three layers, smallest viable subset first:

1. **B** — `SubagentStop` hook that appends one line of usage to a per-project JSONL.
2. **D** — `/agent-tokens` slash-skill that reads the JSONL and emits a session + lifetime report with dollar estimates.
3. **C** — statusline badge showing per-session running totals next to the existing caveman badge.

Skip **A** (agent self-report) — agents guess ±30%; B's transcript-derived numbers are authoritative.

## Layer B — JSONL log via `SubagentStop` hook

### File

`$CLAUDE_PROJECT_DIR/.claude/.agent-tokens.jsonl` — one JSON object per line, append-only.

One row per subagent stop. The row format is defined in one place, the layer's [`token-tracking/README.md` § Row format](https://github.com/alexandrosk0/the-unwilling-agentic-bunch/blob/develop/agents/_shared/token-tracking/README.md#row-format) (in a checkout: `agent-layer/agents/_shared/token-tracking/README.md`); this guide does not copy it. What a reader needs to know:

- Every row carries `"v": 2`. The report, the statusline and the cost-ceiling check skip rows without it: rows written before version 2 counted the parent session's transcript and each message more than once, so their totals were too high.
- `in` / `out` / `cache_create` / `cache_read` are the tokens added since the previous stop of the same subagent, so a resumed subagent is not counted twice. `cache_create_1h` is the 1-hour-TTL part of `cache_create` and has its own price. `long`, when present, is the part of these totals that came from requests with a prompt over 100k tokens; only models with a long-prompt rate (today Haiku 5.5) price it differently.
- `agent` is the hook payload's `agent_type`; `model` / `model_full` come from the counted messages.

### Hook

`agent-layer/agents/_shared/token-tracking/agent-token-log.py` is the canonical Python hook source. `agent-layer/agents/scripts/core/setup-harness.sh claude-code` links it to `.claude/hooks/agent-token-log.py`; re-run `setup-harness.sh` after a layer update, which replaces a stale copy.

Wired to `SubagentStop` event with `matcher: ""` (all subagents) in `.claude/settings.json`:

```json
"SubagentStop": [
  {
    "matcher": "",
    "hooks": [
      { "type": "command", "command": "python \"$CLAUDE_PROJECT_DIR/.claude/hooks/agent-token-log.py\"", "timeout": 5000 }
    ]
  }
]
```

Hook responsibilities:

1. Read stdin JSON from Claude Code.
2. Take `session_id`, `agent_id`, `agent_type` and `agent_transcript_path` from it. The parent session's `transcript_path` is never read.
3. Read the subagent's own transcript and sum `usage.input_tokens`, `usage.output_tokens`, `usage.cache_creation_input_tokens` and `usage.cache_read_input_tokens` once per assistant `message.id` (one message is written to the transcript several times while it streams).
4. Append one JSONL line to `$CLAUDE_PROJECT_DIR/.claude/.agent-tokens.jsonl`.
5. Silent on success; stderr on parse failure (don't block the user).

Safety: one short JSON line per hook invocation, and the hook never fails the session. When the payload has no `agent_transcript_path`, or the file is missing, the row is all zeros with `note:"no-agent_transcript_path"` or `note:"agent-transcript-missing"`, so a hook problem is visible in the log.

### Gitignore

Add `.claude/.agent-tokens.jsonl` — per-machine usage data, not for the repo.

## Layer D — `/agent-tokens` slash-skill

### Skill file

`.claude/skills/agent-tokens/SKILL.md` — Claude Code project-scoped skill.

When the user types `/agent-tokens` (optionally `/agent-tokens --all` or `/agent-tokens --since 7d`), the skill runs `agent-layer/agents/scripts/core/agent-tokens-report.py` and emits its stdout into chat.

### Report script

`agent-layer/agents/scripts/core/agent-tokens-report.py` — pure Python, no `jq` dependency. Inputs:

- `--all` — lifetime (default: current session only, matched by latest `session` id in the JSONL).
- `--since <N>{h|d|w}` — time-bounded window (e.g. `--since 24h`).

Logic:

1. Detect current session id (read most-recent `session` from JSONL, OR pull from environment if Claude Code exposes it).
2. Filter rows: session-only by default, lifetime with `--all`, time-window with `--since`.
3. Group by `agent` + `model`. Sum `in` / `out` / `cache_*` / call count.
4. Resolve pricing from `model_full` when present, falling back to the `model` family, and multiply by the pricing table in `agent-layer/agents/scripts/core/agent-tokens-report.py` (per million tokens; `agents-statusline.py` imports the same table). The prices live only there. Each report prints a `Pricing cutoff:` line with the date they were last checked.
5. Emit a fixed-width table:

   ```
   Session 2026-05-13 (4h 22m, 11 agent calls)

   Agent              Model    Calls   In       Out     Cache    Est. USD
   code-review        opus     2       24.0k    4.2k    36.4k    $0.21
   architect          opus     1       8.1k     1.4k    12.0k    $0.07
   general-purpose    sonnet   4       18.0k    3.2k    52.0k    $0.05
   Explore            haiku    3       9.5k     1.1k    14.0k    $0.01
   ...
   Total                              59.6k    9.9k    114.4k    $0.34

   Lifetime: 247 calls, $12.81 across 12 sessions.
   ```

6. Exit 0 with the table on stdout. Skill captures stdout as the assistant message.

## Layer C — statusline badge

The existing caveman statusline may provide `~/.claude/hooks/caveman-statusline.{sh,ps1}`. The Smatchet wrapper invokes it best-effort first, then appends the agent-token badge. Canonical file:

`agent-layer/agents/_shared/token-tracking/agents-statusline.py` (mirror at `.claude/hooks/agents-statusline.py`):

1. Read the last N lines (`MAX_TAIL_LINES`, currently 200) of `$CLAUDE_PROJECT_DIR/.claude/.agent-tokens.jsonl`.
2. Filter to current session (by id).
3. Sum tokens per agent; pick the top 2-3 by spend.
4. Emit: `[AGENTS] <top agents> · total <tokens> · <cost>`.
5. Concat with caveman's existing output (which the wrapper invokes first).

Update `~/.claude/settings.json` (user-scope) to point `statusLine.command` at `python "<repo>/.claude/hooks/agents-statusline.py"`. The repo's `.claude/settings.json` is project-scope and doesn't carry `statusLine` — keep it that way; statusline is per-user.

Caveats: statusline runs on every refresh — keep parsing under 100ms. Tail the JSONL, don't full-scan. Skip silently if the JSONL is missing.

## Files added

- `docs/guides/agent-token-tracking.md` — this doc.
- `agent-layer/agents/_shared/token-tracking/agent-token-log.py` — canonical hook source (Python; linked into `.claude/hooks/agent-token-log.py` by `setup-harness.sh`).
- `agent-layer/agents/_shared/token-tracking/agents-statusline.py` — canonical statusline source (linked into `.claude/hooks/agents-statusline.py`).
- `agent-layer/agents/_shared/token-tracking/SKILL.md` — canonical slash-skill source (linked into `.claude/skills/agent-tokens/SKILL.md`).
- `agent-layer/agents/_shared/token-tracking/README.md` — README for the canonical dir.
- `agent-layer/agents/scripts/core/agent-tokens-report.py` — harness-agnostic CLI report. Lives in `agent-layer/agents/scripts/core/`, invoked the same way from any harness.

## Files modified

- `.claude/settings.json` — `SubagentStop` hook entry pointing at `.claude/hooks/agent-token-log.py` (hardlinked to canonical).
- `.gitignore` — ignore `.claude/.agent-tokens.jsonl`.
- `agent-layer/agents/scripts/core/setup-harness.sh` — links the canonical `agent-layer/agents/_shared/token-tracking/` tree into `.claude/hooks/` + `.claude/skills/agent-tokens/`; re-run it after a layer update, which replaces a stale copy.
- `AGENTS.md` — § Agent file locations documents the dual-location convention for both `agents/*.md` and `agent-layer/agents/_shared/`.

## Migration / commit order

1. **Commit 1 — Design doc** (this file, `wip:` per Project rules § Plan-doc safety).
2. **Commit 2 — Layer B**: hook + settings.json wiring + gitignore. Test: spawn any subagent, confirm one new JSONL line.
3. **Commit 3 — Layer D**: skill file + report script. Test: `/agent-tokens` shows the line from commit 2.
4. **Commit 4 — Layer C**: statusline wrapper. Test: badge appears after the next status refresh.

## Verification

After each layer:

```bash
# B
cat .claude/.agent-tokens.jsonl | jq .   # well-formed JSON per line
wc -l .claude/.agent-tokens.jsonl        # ≥ 1 after first subagent call

# D
python agent-layer/agents/scripts/core/agent-tokens-report.py                 # session report
python agent-layer/agents/scripts/core/agent-tokens-report.py --all           # lifetime report
python agent-layer/agents/scripts/core/agent-tokens-report.py --since 24h     # time window

# C
# (visual — restart Claude Code or trigger a refresh)
```

End-to-end check: invoke `code-review` once. Confirm a JSONL row appears, `/agent-tokens` shows the row in the session report, statusline updates next refresh.

## Open assumptions

- `SubagentStop` passes `agent_transcript_path` and `agent_type`. If many rows carry a `note`, the payload shape has changed: capture one payload and compare it with what the hook reads.
- Pricing accuracy: prices change. Reports print the `Pricing cutoff:` date so stale prices are visible. Quarterly review.

## Out of scope

- Per-tool token attribution inside a subagent (e.g. how much did this `Read` cost). Subagent-grain is enough.
- Cross-machine aggregation. Each machine writes its own JSONL.
- Anthropic API direct billing reconciliation. Local estimates are good enough for "is delegation paying off" questions.
- Export to CI / external dashboards. JSONL stays human-readable for now.
