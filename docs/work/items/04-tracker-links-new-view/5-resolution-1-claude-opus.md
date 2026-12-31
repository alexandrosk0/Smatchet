# 04-tracker-links-new-view — Review resolution (round 1, post)

Source: `5-review-1-claude-opus.md`, commit `5da0bb95b`. It ran on the authoring harness, so no independent score exists. Each
finding was checked in the code.

---

## R1 — Plane: a status picked for an issue of the second project is refused
- **Raised by:** 5-review-1-claude-opus, Medium
- **Disposition:** defer (→ Spawned.md, Bugs)
- **Resolution:** nothing wrong is written, and the check is older than this item. QA step 7 says what happens now.

## R2 — A link to `<name>.ghe.com` is dropped without a word
- **Raised by:** 5-review-1-claude-opus, Low
- **Disposition:** defer (→ Spawned.md, Bugs)
- **Resolution:** the fix belongs in `GitHubWebHost`, which also builds the browser links.

## R3 — Offline, a repository spelled in another case gives an empty pane
- **Raised by:** 5-review-1-claude-opus, Low
- **Disposition:** defer (→ Spawned.md, Backlog)
- **Resolution:** accepted in the design; now also recorded where it survives the close.

## R4 — No sheet for the live checks
- **Raised by:** 5-review-1-claude-opus, Low
- **Disposition:** fix
- **Resolution:** `QA.md` is written from the plan, and its steps are copied into the backlog entry, which `Spawned.md` names.

## R5 — Three planned UI cases are missing
- **Raised by:** 5-review-1-claude-opus, Low
- **Disposition:** accept
- **Resolution:** recorded under § Deviations; the A4 and A13 cases are in `Spawned.md`.
