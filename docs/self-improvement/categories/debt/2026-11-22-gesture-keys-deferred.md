- 2026-11-22 · input-ux-w2-gesture-keys · [debt] · P3 — Gesture keys leftover: mutation check of two cases

Details:
`docs/plans/input-ux-w2-gesture-keys.md` (Wave 2 piece 4.6, PR #2440) gave drags and resizes a keyboard path.
The Views-dashboard row rebind and the drag check's `--strict` mode have landed. One thing is left:

- **Mutation check of two `tests/ui/gesture_keys.test.cpp` cases.** `McpSplitter_KeysResize` needs a build with MCP on,
  and `PanelResize_KeysNudgeAVisiblePanel` skips under headless software GL. Break the splitter's take in
  `SmatchetMcpServerUi.cpp` and the resize in `GestureKeyCommands.cpp` on a scratch branch and confirm each goes red.
  The other six cases were checked on 2026-12-24: each goes red when its key, command or default binding is broken.

Already tracked elsewhere: column keys for Markdown tables (`debt/2026-12-24-markdown-table-column-keys.md`,
exempted in the source with a dated deviation), the headless edge-panel gap
(`tooling/2026-11-17-bucket-e-headless-lane-realises-no-edge-panel.md`), the WindowExpand dock flake
(`tooling/2026-11-17-bucket-e-windowexpand-dock-flake`); #29 / #30 belong to Wave 3.

Concrete next action:
Run the two cases on a Windows desktop build with MCP on, broken and unbroken, then archive this entry.

Status: open
Last-reviewed: 2026-12-24 (needs a real-GL desktop session: the headless Linux lane has no dock panel to resize)
