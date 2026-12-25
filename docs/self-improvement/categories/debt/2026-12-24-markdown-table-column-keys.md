- 2026-12-24 · orchestrator · [debt] · P3 — tables inside a Markdown preview have no keyboard column resize
  Details: `RenderTableBlock` (`Source/Core/src/Ui/MarkdownPreviewRender.cpp`) draws a resizable table with no header row,
  and its cells are plain text that cannot take the keyboard. The only focusable item is the hit box around the whole
  text block, so `ui.table.column_grow` / `ui.table.column_shrink` cannot tell which column is meant. The table
  carries a `drag-without-command` deviation for `scripts/dev/test-drag-keyboard-equivalent.sh`.
  Concrete next action: give the first row's cells a focusable item (without breaking text selection across cells), call
  `ResizeTableColumnFromKeys` after `EndTable`, replace the deviation with a marker, and add a bucket-E case.
  Or decide these columns do not need resizing and drop `ImGuiTableFlags_Resizable`.
  Status: open
  Last-reviewed: 2026-12-24
