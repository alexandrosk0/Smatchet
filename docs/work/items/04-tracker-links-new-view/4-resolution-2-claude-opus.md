# 04-tracker-links-new-view — Review resolution (round 2, pre)

Sources: `4-review-2-claude-opus.md` (R) and the security re-check of the same commit, `b0b6f3f0e` (S; veto lifted, H1 and
H2 closed). Both ran on the authoring harness.

---

## R1 — Offline, a named view in an existing pane loses rows and does not show its own
- **Raised by:** R §1 (blocking)
- **Disposition:** fix
- **Resolution:** design C1, "Which rows a pane with a named view shows": the pane is filled from the cache on a switch, and
  the recorded ids change only after an answer. Plan S1, offline case.

## R2 — Completeness does not reach the message
- **Raised by:** R §2
- **Disposition:** fix
- **Resolution:** `SyncSessionStats::Completed` carries it, so there is no new field and `sync.stats` stays truthful.

## R3 — The keys do not reach the sync on refusal or exception
- **Raised by:** R §3
- **Disposition:** fix
- **Resolution:** the service calls `ReadNamedView` itself.

## R4 — Files of S1
- **Raised by:** R §4, §5
- **Disposition:** fix
- **Resolution:** notes and chips move to S7; S1 uses the public host grammar as it is.

## R5 — Cached rows bypass the place and workspace check
- **Raised by:** S N1, R §6
- **Disposition:** fix
- **Resolution:** one rule in `ReadPaneRosterFromCache_` for all three trackers, against the current place; a named view
  always syncs in full mode.

## R6 — The monitor can delete a cached row
- **Raised by:** S N2
- **Disposition:** fix
- **Resolution:** `FetchIssueKeysForView` answers with an error for a named view, so there are no removal verdicts. The
  remembered repository spelling is no longer needed and is gone from the design.

## R7 — Recognition, second guard, place details, masking wording, leftovers
- **Raised by:** S N3 to N7, R §7
- **Disposition:** fix
- **Resolution:** design C1 (recognition, guard, order of rows), C4 (`PlaceId`), C5 and C6 (masking), plan (reviews, risks).
