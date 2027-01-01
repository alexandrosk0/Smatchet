## Intent

Carry out the security-hardening wave of the first-party quality campaign (`docs/plans/active/first-party-quality-campaign.md`, wave S), one item per pull request.

## Summary

An icon that a script names is read from the app's own asset folders, or requested from the configured tracker site, and from nowhere else. The interface thread no longer reads the disk or the settings to decide it.

- **Changed behaviour:** a script icon URL works only on the configured Jira site (or as a reference relative to it). An address on another site is refused with one log line, and the fallback icon is drawn.
- **Changed behaviour:** an icon path is judged from its text first and then again on the worker after links are followed. It has to lie inside the app's asset folders. Text over 4096 bytes is refused, and on Windows device names are too.
- **Paths:** the rule is in the new `FieldIconPathConfine.h`, which is tested on its own on every system.
- **Site changes:** a worker reads the site from the settings. While it is not known, icons that are already loaded stay on screen and nothing is requested.
- **Docs:** the Lua guide, the sample hooks and the attack-surface page describe the rule.

pr-split: one wave S item of the first-party quality campaign per pull request, as the plan requires; no other open pull request touches field icons.

## Test plan

- [x] `SmatchetCommandsTests` built whole on Linux: 587 cases pass on the version before the last review fixes; on this head the icon cases (6 cases, 606 assertions) were rebuilt and pass.
- [x] `tests/Core/FieldIconPathConfine.test.cpp`: 9 cases pass on Linux, and as a Windows program (cross-compiler, Wine).
- [x] `tests/ui/priority_icon_bad_bytes.test.cpp` compiles against the pinned UI test engine. It first runs in CI.
- [x] `bash scripts/dev/pre-ship.sh origin/develop`: pass.
- [ ] Not built locally: MSVC.
- [ ] Manual residue: none.

VERDICT_LINE
INDEPENDENT_LINE
security-review: a separate security-review agent, on the final design; no Critical or High, its Medium and two Lows are fixed in this head; two Lows are left as they were (letter case in folder names on Linux, and the log line for an address that a script may not use)
test-first: characterization a0cf1a6 — where an icon that a script names may be loaded from

## Decisions taken (autonomous mode)

- Icon URLs on other sites are refused outright, not behind a setting: no shipped script uses one.

## Plan revision

None.

🤖 Generated with [Claude Code](https://claude.com/claude-code)

https://claude.ai/code/session_0187paZ1sifgzaFDVtjnbWNA
