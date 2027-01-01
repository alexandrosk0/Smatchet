## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

A scenario drives the window, settings and data the way a test does. Scenarios are now reserved for the person at this computer unless a scenario's code says otherwise.

- **Default:** `IScenario::LocalUserOnly()` is true unless overridden. `scenario.run` and `ui_test.run` answer `forbidden` to an MCP client and a Lua script. No built-in scenario opts out.
- **Cancel:** `scenario.cancel` answers `forbidden` to those callers while such a scenario runs.
- **Unchanged:** the command palette, a command line that started its own instance (`--spawn`, `--ephemeral`), `SMATCHET_AUTORUN_SCENARIO`, and the CI and release scripts, which all use one of those.
- **Changed for developers:** `Smatchet.exe cmd scenario.run ...` attached to an already-open window is now refused, because the window cannot tell that shell from an agent's. The CLI guide's examples use `--spawn`, and the refusal says what to do.
- The commands' flags are unchanged, so the frozen command contract is unchanged.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches the scenario runner.

## Test plan

- [x] `SmatchetCommandsTests` (posix-core-check, Clang, Linux): 581 cases pass, including `scenarios: which callers may start the built-in scenarios` and `scenarios: the commands that start or cancel one refuse an MCP client and a script`.
- [x] `SmatchetTests -tc="ScenarioRunner*,scenario*,*Scenario*,screenshot scenarios*"`: 26 cases pass, including the source scan `scenarios: none overrides who may start it`, which also covers the AI and Whisper scenario sources that these builds leave out.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] Not run locally (no UI test rig or Windows toolchain in this environment): `WhisperCapture/MicrophoneCommands_AreRefusedToMcpAndScripts`, MSVC and the DX12 target. CI runs them.
- [ ] Manual residue: none.

VERDICT_LINE
INDEPENDENT_LINE
security-review: a separate security-review agent, one pass; no Critical, High or Medium; its Low findings fixed in this head
test-first: characterization 0145b68 — which callers may start each built-in scenario

## Decisions taken (autonomous mode)

- No scenario opts out. A later one that should be open to an MCP client is added to the two test lists by hand.
- The summaries of `scenario.run` and `ui_test.run` in the MCP tool list are unchanged; the guides say that both are listed and refused.
- Left for a follow-up: the same wording in the agent layer's debug reference and in `docs/CONTEXT.md` and the quality-pillars page, which still describe running a scenario against an open window.

## Plan revision

n/a

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
