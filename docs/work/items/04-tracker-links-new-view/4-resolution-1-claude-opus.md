# 04-tracker-links-new-view — Review resolution (round 1, pre)

Sources: `4-review-1-claude-opus.md` (R) and the security review of the same commit, `d5add4d70` (S; delivered as a
message, its findings are named here in full). Both ran on the authoring harness, so no independent score exists.

---

## R1 — A list beside other clauses changes saved views; a damaged place clause is dropped
- **Raised by:** R §1, S M2
- **Disposition:** fix
- **Resolution:** design C1. Only a query with a `place` is a named view, and it must have exactly the written form, else it
  is refused unsent. A list without a place keeps today's behaviour. Differs from both suggestions: R wanted lists without a
  place served, S wanted damaged ones refused; the place decides between the two. S0a pins the old cases for good.

## R2 — A GitHub view does not name its server
- **Raised by:** S H1 (blocking)
- **Disposition:** fix
- **Resolution:** design C1, C4: the place holds the server, is built from the address the request will use, after the check
  of `WriteAuth`. Spec B4.6, A13.

## R3 — A Linear view does not check the team
- **Raised by:** S H2 (blocking)
- **Disposition:** fix
- **Resolution:** design C1, C4: the team is part of the place.

## R4 — A named view can delete cached rows
- **Raised by:** S M1, R §3
- **Disposition:** fix
- **Resolution:** design C1: a named view never marks a row stale, no row is never a complete answer, more than 20 keys is
  refused. Spec B4.7, A13.

## R5 — Rows of the previous view stay and are reported as gone
- **Raised by:** R §2
- **Disposition:** fix
- **Resolution:** design C1, table; plan S1 with a monitor cycle after each case. Named rows stay when no row returns, unlike
  the suggestion, because a token without access gives the same answer.

## R6 — Keys spelled differently from the row id
- **Raised by:** R §4, §10, §14 (Plane case), S L2
- **Disposition:** fix
- **Resolution:** design C1: keys must be in row-id form, else the view is refused; GitHub's spelling is remembered and used
  for the read and the monitor.

## R7 — Changed-since read with an unanswered key
- **Raised by:** R §5
- **Disposition:** fix
- **Resolution:** design C1, path table: Ok with the answered rows.

## R8 — Plane cannot tell refused from missing
- **Raised by:** R §6
- **Disposition:** fix
- **Resolution:** `outRefused` in the plan's contracts; S4 invariants.

## R9 — Linear rows of another workspace
- **Raised by:** S M3, M4, R §7
- **Disposition:** fix for named views; defer (→ Spawned.md) for ordinary views, where it exists today
- **Resolution:** design C4: every row needs a `url` in the workspace; cached rows are filtered before they are shown.

## R10 — GitHub's single read trusts the repository in the answer
- **Raised by:** S M5
- **Disposition:** fix
- **Resolution:** design C2; plan S3.

## R11 — Plane's place needs port and path
- **Raised by:** S M6
- **Disposition:** fix
- **Resolution:** design C1, C4.

## R12 — Masking is under-specified
- **Raised by:** S M7
- **Disposition:** fix
- **Resolution:** design C5: every recognised link is claimed, one exception, the rule to test; plan S0b and S6.

## R13 — A4 cannot be tested with the fixtures
- **Raised by:** R §8
- **Disposition:** fix
- **Resolution:** plan S8: one fixture per tracker in `ScriptedTrackerBackendFactory`.

## R14 — Build lists and slice order
- **Raised by:** R §9
- **Disposition:** fix
- **Resolution:** plan § Slices; `TrackerWebAddressPure` moves to S1.

## R15 — Filter chips on a named view
- **Raised by:** R §11
- **Disposition:** fix
- **Resolution:** design C1, plan S1: locked. Spec B4.7.

## R16 — Pull request columns blanked for other panes
- **Raised by:** R §12
- **Disposition:** accept
- **Resolution:** every read by key does this today; design C2 now says so.

## R17 — Refused place shown as a rejected query
- **Raised by:** R §13, S L8
- **Disposition:** fix
- **Resolution:** design C7; plan S7.

## R18 — Small points
- **Raised by:** R §14, S L1, L3 to L7
- **Disposition:** fix
- **Resolution:** design C1 (one text), C6 (empty address, case, non-ASCII, closing the pane), threat model (log, key), spec
  B4.5, B5.3. L5: the API address is compared by the gesture, not stored in the query.
