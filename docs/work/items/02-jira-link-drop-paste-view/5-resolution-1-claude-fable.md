# 02-jira-link-drop-paste-view — Review resolution (round 1, post)

Resolves `5-review-1-claude-opus.md` and `5-review-1-claude-sonnet.md`, which reviewed commits
`a1547a3` (S1–S4) and `e3794b3` (S5, S8). Neither leg vetoed. Three findings after dedup, all
verified against the working tree; all `fix`.

---

## R1 — A URL that touches the cut of a truncated text is reported as "not a Jira link"
- **Raised by:** 5-review-1-claude-sonnet §1; 5-review-1-claude-opus §1 (the toast line it produces)
- **Disposition:** fix
- **Resolution:** verified at `Source/Core/src/Tracker/JiraLinkGesturePure.cpp`, `ParseLinkText`:
  a token with `reachesCut` fell into the `else` branch and was counted in `NotJira`, which the
  result toast prints as "N link(s) were not Jira issue links". The token is still dropped (its
  end is unknown) but is no longer counted; `TextTruncated` already reports the loss. Header
  comment updated (`Tracker/JiraLinkGesturePure.h`). Tests: `tests/Core/JiraLinkGesturePure.test.cpp`,
  "ParseLinkText: the text cap drops the URL it cuts" now expects `NotJira == 0` for the cap cut
  and for a sender-cut text.

## R2 — A drop cut at the 64 KiB cap loses its last whole link
- **Raised by:** 5-review-1-claude-opus §1
- **Disposition:** fix
- **Resolution:** verified: `SplitDroppedEntries` (`Source/Core/src/DroppedTextPure.cpp`) cuts on
  an entry boundary and sets `Truncated`; `PostFileDrop` passes that as `truncatedAtSource`; the
  parser then treated the last kept entry, which ends exactly at the end of the text, as a cut
  URL and dropped it. The split now keeps one byte of the cap in reserve and ends a cut
  `LinkText` with a newline, so the last entry no longer touches the end. The paste path and a
  future UTF-16 decode cut mid-text and are unchanged. Header comment updated
  (`DroppedTextPure.h`). Tests: `tests/Core/DroppedTextPure.test.cpp`, "link text stops at 64 KiB
  on an entry boundary" (size, closing newline, last entry whole);
  `tests/Core/JiraLinkGesturePure.test.cpp`, a sender-cut text that ends with a newline keeps its
  last link. Both fuzz targets re-run clean (about 1.3 M inputs each).

## R3 — The design's code-editor check is not recorded
- **Raised by:** 5-review-1-claude-sonnet §2
- **Disposition:** fix (the record); the bucket-E case stays deferred
- **Resolution:** `3-plan.md` § Verification (actual) now records the check and its result
  (`TextEditor::HandleKeyboardInputs`, `Source/Core/ThirdParty/ImGuiColorTextEdit/TextEditor.cpp:612-613`,
  sets `io.WantTextInput` whenever its window has the focus; the paste hook reads it at
  RenderPre). `Paste_InCodeViewer_KeepsViewerPaste_NoView` is already in `Spawned.md` § Backlog
  with the other four unwritten cases; no new entry.

---

## Not findings

- **Residual verification gap** (5-review-1-claude-opus): bucket E, `ViewsAddOrFindInBucket.test.cpp`
  under the real rig and the Windows / DX12 builds have not run for the author. Already recorded in
  `3-plan.md` § Verification (actual); Windows CI is the check of record and its result is added
  there when it settles.
- **Spawned-work sweep** (both legs): nothing missing from `Spawned.md`.

## Panel verdict

Both legs ran on the authoring harness (`claude`); no other harness is installed in this
environment, so there is no independent sample to score. Recorded as a presence-only ack.
