# 04-tracker-links-new-view — Review resolution (round 3, pre)

Source: `4-review-3-claude-opus.md`, commit `7bea3f9cb`.

---

## R1 — The cache filter does not know the pane's view
- **Raised by:** 4-review-3-claude-opus, major
- **Disposition:** fix
- **Resolution:** design C1, "Where the function gets the view from": the asked view in the pane context, with the app-start,
  running-sync and threading rules. Plan S1: files, two commits, restart and switch cases.

## R2 — Minor points
- **Raised by:** 4-review-3-claude-opus, minor
- **Disposition:** fix
- **Resolution:** a malformed view returns nothing; the read uses recorded ids and named keys, so another spelling is found
  once it was answered (first-time case stays a listed risk); absent keys are remembered; missing files listed; the monitor's
  line goes to debug level.
