- 2026-11-22 · input-ux-w2-tolerant-parsing · [debt] · P3 — Tolerant parsing leftover: a bare-number preference

Details:
`docs/plans/input-ux-w2-tolerant-parsing.md` (Wave 2 piece 4.5, PR #2441) left these out:

- **Bare-number unit preference (#38):** `BareNumberUnit` is a parser parameter, and every caller passes
  `Minutes`; a Preferences row would let a user pick hours.

Already tracked elsewhere: the inline line under the grid search box (#63) is in
`docs/plans/input-ux-w3-filter-without-jql.md`; the annotate checked-field UI cases are
in place (group `TolerantParse`, archived 2026-12-22).

Concrete next action:
The p4 probes as their own PR (worker thread, no UI-thread `p4`); the bare-number preference when a user asks for it.

Status: open
Last-reviewed: 2026-12-06
