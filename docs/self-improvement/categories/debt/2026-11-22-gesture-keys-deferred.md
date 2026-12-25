- 2026-11-22 · input-ux-w2-gesture-keys · [debt] · P3 — Gesture keys leftover: mutation check of two cases

Details:
`docs/plans/input-ux-w2-gesture-keys.md` (Wave 2 piece 4.6, PR #2440) gave drags and resizes a keyboard path.
The Views-dashboard row rebind and the drag check's `--strict` mode have landed. One thing is left:

- **Mutation check of two `tests/ui/gesture_keys.test.cpp` cases.** `McpSplitter_KeysResize` needs a build with MCP on,
  and `PanelResize_KeysNudgeAVisiblePanel` could skip itself in the headless lane until its skip was removed; it runs there.
  Break the splitter's take in `SmatchetMcpServerUi.cpp` and the resize in `GestureKeyCommands.cpp` on a scratch branch and confirm each goes red.
  The other six cases were checked on 2026-12-24: each goes red when its key, command or default binding is broken.

Already tracked elsewhere: column keys for Markdown tables (`debt/2026-12-24-markdown-table-column-keys.md`,
exempted in the source with a dated deviation); #29 / #30 belong to Wave 3.

Concrete next action:
Run both cases broken and unbroken, then archive this entry. The splitter case needs a Windows desktop build with MCP
on; the panel case can use the headless bucket-E lane from a scratch branch.

Status: open
Last-reviewed: 2026-12-24 (the splitter case needs a Windows build with MCP on; the panel case needs one CI run per mutation)
