# 02-jira-link-drop-paste-view — Review resolution (round 1, pre)

Addresser: the authoring session (harness `claude`). Round 1 had two legs, `claude-opus` and
`claude-sonnet`, launched from the authoring session with the roster's two `claude` models; the
`codex`, `cursor` and `opencode` legs were not run (their CLIs are not installed in this
environment). Every finding was checked against the current artifacts and, where it depended on
code, the tree.

---

## R1 — Jira's answer to `key in (…)` with a missing or hidden key was unchecked
- **Raised by:** 4-review-1-claude-opus §1
- **Disposition:** fix
- **Resolution:** Probed read-only against a Jira Cloud site: `key in ("<existing>", "<missing>")`
  returns the existing issue with no error, for a missing number in an existing project and for a
  project that does not exist. Recorded in spec B4.5 and design C7. The design still gains a
  `QueryRejected` outcome (kind `InvalidRequest`) with its own toast, for a site that does reject
  such a query, and the zero-found toast now points at the site's e-mail and API token, because an
  account with no access to a site may get an empty answer and not a 401 (plan probe 12; QA
  `Second site` step 3 accepts either outcome). New E cases `QueryRejectedOnFirstFetch_Toasts` and
  `FirstAnswerNone_ToastPointsAtPreferences`.

## R2 — A3, an E case and a QA step assumed attachment drop zones that are not in the tree
- **Raised by:** 4-review-1-claude-opus §2; 4-review-1-claude-sonnet §1
- **Disposition:** fix
- **Resolution:** Verified: `FileDropZone` has no caller. Spec A3 reworded to "routed exactly as
  today (to a drop zone that claims it, else to Plan Docs)". Plan: the E case becomes
  `Drop_FileOverTestZone_ZoneClaims` with a test-registered zone; the QA step is removed.

## R3 — The edit-drain bound was 120 frames, the spec says two seconds
- **Raised by:** 4-review-1-claude-opus §3; 4-review-1-claude-sonnet §2
- **Disposition:** fix
- **Resolution:** Design C4 stage 3 uses a 2.0 s `ImGui::GetTime()` deadline (`drainDeadline`
  replaces `waitFrames`; the Commit wait uses `commitDeadline`). The A13 case asserts on clock time.

## R4 — Copying `HideParents` into the new view can hide a pasted issue
- **Raised by:** 4-review-1-claude-opus §4
- **Disposition:** fix
- **Resolution:** Design C5 sets `HideParents = false`; spec B4.1 says the view never hides parent
  issues. `StoryGroupSort` is still copied (it only reorders).

## R5 — The second toast, the row reveal and Copy host had no test and no QA step
- **Raised by:** 4-review-1-claude-opus §5
- **Disposition:** fix
- **Resolution:** Plan § Verification adds E `FirstAnswerFewerKeys_ToastsFoundNofM`,
  `OpenPreferences_KnownHost_RevealsRow`, `ConsentDialog_CopyHost_PutsAuthorityOnClipboard`.

## R6 — Most of § QA repeated bucket-E cases
- **Raised by:** 4-review-1-claude-opus §6
- **Disposition:** fix
- **Resolution:** § QA rewritten to what a test cannot do (real clipboards, a real site's answers,
  real OS drags, reading the messages); the repeated steps are gone.

## R7 — The A13 case could not hold an edit unsent, and "unsent" was undefined
- **Raised by:** 4-review-1-claude-opus §7
- **Disposition:** fix
- **Resolution:** Plan item 31 adds a hold on the fixture's `updateIssueFields`. Design C4 stage 3
  and spec B2.3 say which edits count: the in-memory grid edit pipeline (queued Jira-target edits
  and the one in flight). Offline-queue rows do not: they are namespaced by site key and replay
  never sends one to another site (`Source/Core/src/Sync/AGENTS.md`).

## R8 — On a PR split, PR A's docs would call PR B's work done
- **Raised by:** 4-review-1-claude-opus §8; 4-review-1-claude-sonnet §6
- **Disposition:** fix
- **Resolution:** Plan § Implementation handoff: on a split, item 35, the Windows part of item 28
  and the `Windows drag` QA scenario ride with PR B.

## R9 — Two helpers had no declaration; "four private members" did not add up
- **Raised by:** 4-review-1-claude-opus §9
- **Disposition:** fix
- **Resolution:** Design C4 lists six `SmatchetUI` members and the TU of each; plan item 15 says six.

## R10 — `AmbiguousSite` was in the design only
- **Raised by:** 4-review-1-claude-opus §10; 4-review-1-claude-sonnet §4
- **Disposition:** fix
- **Resolution:** Spec gains proposal P10 and a B2.3 exception; design C1's decision table and the
  decisions table gain the row; plan A5's plan table names the case.

## R11 — The Preferences-only dialog could be read as Enter opening Preferences
- **Raised by:** 4-review-1-claude-sonnet §3
- **Disposition:** fix
- **Resolution:** Design C9: the variant uses `ConsentFooter("Open Preferences")` with no alternate,
  so `SafeByDefault` keeps the keyboard on Cancel; Enter and Esc cancel in every variant. New E case
  `PreferencesOnlyDialog_EnterEsc_Cancel`.

## R12 — Slices owned test files but not their CMake and fuzz registration
- **Raised by:** 4-review-1-claude-sonnet §5
- **Disposition:** fix
- **Resolution:** Plan § Implementation handoff: S1, S3, S4 and S5 each name their entries in items
  28 and 29.

## R13 — § QA missed the result toast, the known-site switch and the offline pane
- **Raised by:** 4-review-1-claude-sonnet §7
- **Disposition:** fix
- **Resolution:** § QA `Paste` reads the toast (count, host, left-outs, French once) and pastes
  offline; `Second site` covers the switch to a known inactive site and its message. New E case
  `ResultToast_NamesCountHostAndLeftOuts`.

---

## Sign-off (2026-12-11)

The user signed off the specification, design and plan at the pre-implementation gate: build as
one feature, starting now. Proposals P1–P4 and P6–P10 stand as written. **P5 was changed by the
user:** paste opens Jira links from any window with no active text field, not only while a grid
pane has focus. Cascade: spec (P5 row, B1.2, A1), design C4 (`pasteEligible`, a new residual about
text-owning widgets), plan (E cases `Paste_FromNonGridWindow_OpensView` and
`Paste_InCodeViewer_KeepsViewerPaste_NoView`, one QA step). Scaled re-review: the change touches one
predicate and removes a restriction the design had added; no other decision depends on it.

## Scope change after sign-off (2026-12-11)

While preparing implementation, `locks-show.sh` showed plan lock `att-w3-s6b-drop-target` (owner
`att-s6b`, branch `feat/att-s6b-ole-drop-target`, claimed 18:35Z, updated 19:37Z) on the write set
of slices S6 and S7 and plan item 35. That contradicts the approved plan's scope, so it went back
to the user, who chose: build everything else now, and widen S6b's target to text in a follow-up
after S6b merges. Cascade: spec (the fourth decision row, B1.1, P9, Out of scope, A10), design
(C8 banner, the shape diagram, § Risks), plan (banner, rows marked *(follow-up)*, the `Windows
drag` QA scenario removed, probes), `Spawned.md` (the deferral with its trigger). Re-review scaled
to the change: it removes two slices and adds none; C2's decoder and effect helpers stay in scope.
