- 2026-12-17 · shortcut-parity · [debt] · P3 — `issue.new_draft` ignores the tracker-error banner

Details:
`issue.new_draft` (`Ctrl+N`, **File → New Issue**, palette, CLI, MCP, Lua) checks only the Read-only preference. A
tracker-error banner hides the **+ New Issue** button, but the command still opens the draft row. Moved out of the shortcut-parity audit entry, which closed with `docs/plans/shipped/shortcut-fixed-keys-help.md`.

Concrete next action:
Decide whether the command should follow the button's gate (refuse with a message while the banner shows), then make
both read one predicate.

Status: open
Last-reviewed: 2026-12-22 (waits for a user decision: should the command refuse while the banner shows?)
