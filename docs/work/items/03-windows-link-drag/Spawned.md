# 03-windows-link-drag — Spawned work

Ungated capture sheet; drained into the ledgers at close. No canonical ids here.

## Ideas

- **Time `ClassifyOffer` like `GetData`, or reuse the enter's classification at the drop** — the OLE drop target now makes up to three `QueryGetData` calls at an enter and again at a drop, and only `GetData` carries the slow-source log, so a source slow in `QueryGetData` is invisible. Source: security review of S2 (Low).
- **Re-check `AnyModalDialogOpen()` in the gesture's `StartGesture` before it takes the text slot** — the end-of-`Draw` flag can be one frame old for a modal a plugin window opens after `Draw` returns, so a drop or paste in that frame can start the gesture beside the plugin's modal (two dialogs stack; consent is still required). Existing seam of item 02, reached by the drop path too. Source: security review of S2 (Low, pre-existing).
