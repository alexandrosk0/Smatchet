# 03-windows-link-drag — Spawned work

Ungated capture sheet; drained into the ledgers at close. No canonical ids here.

## Ideas

- **Add the dragging sentence to `docs/guides/keyboard-shortcuts.md` § Pasting Jira issue links** — one sentence: on Windows the same gesture works by dragging a link, or selected text holding links or issue keys, onto the window, and the cursor shows "no drop" while a dialog is open or the gesture is running. Held back from the item's branch because another branch holds the plan lock `grid-undo-claims-ctrl-z` on that file; add it once the lock is released. Source: the item's push gate.

- **Time `ClassifyOffer` like `GetData`, or reuse the enter's classification at the drop** — the OLE drop target now makes up to three `QueryGetData` calls at an enter and again at a drop, and only `GetData` carries the slow-source log, so a source slow in `QueryGetData` is invisible. Source: security review of S2 (Low).
- **Re-check `AnyModalDialogOpen()` in the gesture's `StartGesture` before it takes the text slot** — the end-of-`Draw` flag can be one frame old for a modal a plugin window opens after `Draw` returns, so a drop or paste in that frame can start the gesture beside the plugin's modal (two dialogs stack; consent is still required). Existing seam of item 02, reached by the drop path too. Source: security review of S2 (Low, pre-existing).
