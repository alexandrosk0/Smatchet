# 02 · Open dragged or pasted Jira links as a view — Pre-implementation review (pass 1)

Problems only. Reviewed commit `e9397e4` (`02-jira-link-drop-paste-view`, wip(item) plan) against `1-specification.md`, `2-design.md`, and `3-plan.md` as a set. No praise, no restatement.

Solo-launched leg (no launcher): harness `claude`, model tag `sonnet`, round 1; filename derived per review-panels.md § Reviewer identity.

---

## 1. A3, a bucket-E case and a QA step depend on attachment drop zones that do not exist in the tree

Spec A3 says "a file dropped on an attachment zone is still staged". The plan's Verification lists E `Drop_FileOnAttachmentZone_Staged`, and § QA > Windows drag has "Drag a file from Explorer onto the new-issue draft row or the comments window: it is staged as an attachment as before".

The zones are not shipped. `FileDropZone` (`Source/Core/src/Ui/SmatchetFileDrop.cpp:76`) has no caller in `src/` or `include/`. The attachments plan (`docs/plans/active/input-ux-w3-attachments-drop-paste.md`) is `active`, with S7a (draft row) and S7b (comments) still to land. Its own S6b text says "until S7a and S7b register zones, the target runs and outlines nothing". Design C8 repeats that the hover outlines appear "once S7a/S7b register zones".

So the precondition of this QA step and of the E test is unreachable on the branch this item builds on. "As before" has nothing to refer to, and the QA step would fail for a reason unrelated to this item. The design also never says what A3's attachment-zone clause means while no zone is registered.

- **Disposition:** fix. Reword A3 and the plan so that the zone claim is verified at the router seam: a file drop still goes to the claimant router and the Plan Docs fallback, with a test-registered zone. Drop the QA step, or gate it on S7a/S7b having merged. State the dependency in the plan's Risks.

---

## 2. P4 "two seconds" is implemented as "120 frames"

Spec B2.3, A13 and P4 say the switch gives up if edits are still unsent "after two seconds". Design C4 stage 3 waits "at most 120 frames" (`waitFrames`) and the plan's A13 test follows the design. Frame count is not time. The standalone loop idles with `glfwWaitEventsTimeout(1.0 / 30.0)` (`Source/Standalone/main.cpp:809`), so 120 frames is about 4 s when idle. At 144 Hz it is about 0.83 s, shorter than the spec says and shorter than the edit drain may need. Under the Unreal host the frame rate is whatever the editor gives. The drain also needs frames to elapse at all while the app sits idle.

- **Disposition:** fix. Deadline on the session clock (`dialogOpenedAt`-style double, already used by `FirstFetchWatch`), 2.0 s, and have the A13 test advance time rather than count frames.

---

## 3. Preferences-only dialog: design says "Open Preferences becomes the primary", spec and checklist say Enter cancels

Spec B3.1: "Cancel has the keyboard: Enter and Esc both cancel". Trust checklist item 8 repeats it with no variant exception. Design C9 says that for the `PreferencesOnly` variants "Open Preferences becomes the primary, Cancel keeps the keyboard".

"Primary" in `ConfirmFooter` (`include/Ui/SmatchetDialogScope.h:84-106`) is the button that `SafeByDefault` pulls the keyboard away from. A footer with no primary action and an alternate button is also not a shape the existing helpers describe. The text does not say which button Enter fires in the variant, and an implementer can reasonably make Enter open Preferences. That would break B3.1's "Enter cancels" for exactly the dialog shown for hostile or non-Atlassian links. Spec B3.2 says only "offers only Open Preferences and Cancel".

- **Disposition:** fix. Design C9 should say the variant keeps Enter and Esc on Cancel and that Open Preferences is a plain button. Add a bucket-E assertion for the variant, since the existing `ConsentDialog_EnterEsc_Cancel_EarlyClickIgnored` is stated only for the Add site dialog.

---

## 4. `AmbiguousSite` exists in the design but not in the spec, the decision table or the tests

Design C1 invents `PreferencesReason::AmbiguousSite` (a host configured twice with different ports) and routes it to `PreferencesOnly`. The "Decision table" under it has no `AmbiguousSite` row. The spec's "Known site" definition ("equals exactly one configured site's authority") and B2 do not cover this behaviour, and neither A5 nor A12 nor any named plan test exercises it. The plan's plan table only mentions "incl. first site not Cloud". A behaviour that opens a dialog and withholds a switch is unspecified and untested.

- **Disposition:** fix. Add the row to the design table, one sentence to B2, and a plan-table case in the Verification table. If the owner would rather not add it, drop the enum value.

---

## 5. Slices own test files but not the CMake registration that makes them build

Item 28 (`tests/CMakeLists.txt`) is listed in no slice's write set except S6 ("`tests/CMakeLists.txt`") and S1 ("the CMake lists"). S3 (item 6 "and its test", `ViewsAddOrFindInBucket.test.cpp`), S4 ("its test and fuzz target") and S5 ("the session test", `LinkGestureSession.test.cpp`) do not name it. Item 29's `tests/fuzz/CMakeLists.txt` is named only for S1. A slice that "ends with the gates this tier can run" cannot run a test that is not registered, and each slice is meant to be committed and code-reviewed separately. The plan's ordering reads as buildable, but the write sets are not complete as stated.

- **Disposition:** fix. Add items 28 and 29 to the S3, S4 and S5 write sets (the part each slice needs).

---

## 6. If the PR splits, PR A's docs claim work only PR B delivers

Implementation handoff: PR A = S1–S5 + S8, PR B = S6–S7. S8 includes item 35, which marks the attachments plan's contract 20 and items 38, 40 and 41 "implemented by this item". Those are the Windows drop target, host helpers and `needUninit` change, all in PR B. Merging PR A alone would leave `develop` with a plan that says they are done. S8's `QA.md` also generates the Windows drag steps in PR A.

- **Disposition:** fix. Say that item 35 and the Windows QA sections ride with PR B when the split happens (or that S8 is split the same way).

---

## 7. § QA does not cover several manually visible behaviours of the spec

Spec B5.1 requires one toast per gesture naming the count, host, reuse, site added or switched, and what was left out. B2.3 requires a result message when the active site changes. Neither appears in any QA step: the "Paste" and "Second site" steps check views and dialogs, never the toast. These are visible, not automatable beyond string presence, and the localised French text is new in this item. There is also no QA step for the known-but-inactive additional site, so the site-switch gesture (B2.3, the only path that changes the active site without a dialog) and its toast are never seen by a human. Spec B4.4 (offline: the view and pane exist and show cached rows) has no QA step either, yet it is the Pillar 6 behaviour this item stresses.

- **Disposition:** fix. Add to § Paste or § Second site: read the toast on a first paste (count, host), on a reuse, and on a link with an other-site link; paste a link to a known inactive site and see the site switch and message; one offline paste showing cached rows with the freshness cue. File them under the scenario each one belongs to so the close-time drain stays correct.
