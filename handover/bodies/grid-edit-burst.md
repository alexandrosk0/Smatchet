## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

`debug.grid.edit-burst` ran every edit it was asked for inside one UI-thread task. It now gives the frame back.

- **From a worker** (the command line's spawned instance): one posted UI-thread pass per frame, 2 ms of edits each, until every edit is timed. The answer has the same shape as before.
- **On the UI thread** (the `cell-edit-burst` scenario, the one-shot command line): one pass of at most 50 ms. An answer that was cut short carries `truncated: true` and `requested`.
- **Local user only:** the command and the `cell-edit-burst` scenario are refused to MCP clients and Lua scripts, like the other reserved debug commands. `--spawn` runs are unaffected, so the perf scripts and the perf lane keep working.
- **Waiting edits:** the command refuses to run while the grid holds an edit that is waiting to be sent, and leaves it alone.
- **Tests for the text-limit message:** two tests pin that it names the limit in the active language, and that a translation file with other conversion specifiers does not change the number. The message itself moved to the checked format helper in #3580; this adds the tests only.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches the perf commands or the contract snapshots.

contract-change: commands — breaking — `debug.grid.edit-burst` gains the `localUserOnly` flag; an MCP client or Lua script that called it is now refused
contract-change: mcp-tools — breaking — `debug.grid.edit-burst` is listed only to the command line's own instance

The two regenerated snapshot lines are *not checked by a human*.

## Test plan

- [x] `SmatchetCommandsTests` (posix-core-check, Clang on Linux): 576 cases pass, including the six `debug.grid.edit-burst` cases (answer shape, local-only, passes and shutdown, time limit, waiting edit). The reviewer repeated the burst cases 25 times and in 8 random orders.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] Not built locally (no Windows toolchain in this environment): MSVC, the DX12 target and the Perf PR-fast lane. CI runs them.
- [ ] Manual residue: none.

VERDICT_LINE
security-review: a separate security-review agent, one pass; no Critical or High; its Medium (the scenario route) and its Low on waiting edits are fixed in this head
test-first: characterization 04c2b10 — what the command answers for a given count, from a worker and on the UI thread

## Decisions taken (autonomous mode)

- Contract snapshots regenerated with `scripts/dev/update-contract-snapshots.sh --only commands` (logged `golden` grant). The `*-app.snap` files do not change: the command is in every build.
- The scenario is made local-only here, not left for the scenario-wide item, because it is the one route that reaches this command.
- A caller on the UI thread is cut short, not sliced: it cannot give the frame back between edits.
- Left as they are: the 2 ms pass budget has no test of its own, and the own-edit check can misjudge an edit left by an earlier burst for a different issue (the command then answers with a refusal).

## Plan revision

n/a

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
