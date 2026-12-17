- 2026-12-17 · shortcut-parity · [debt] · P3 — `issue.new_draft` ignores the tracker-error banner

Details:
`issue.new_draft` (`Ctrl+N`, **File → New Issue**, palette, CLI, MCP, Lua) checks only the Read-only preference. A
tracker-error banner hides the **+ New Issue** button, but the command still opens the draft row. Moved out of
`2026-12-14-shortcut-parity-audit-findings.md`, which keeps the audit findings.

Concrete next action:
Decide whether the command should follow the button's gate (refuse with a message while the banner shows), then make
both read one predicate.

Status: open
Last-reviewed: 2026-12-17
