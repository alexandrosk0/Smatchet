# 02 · Open dragged or pasted Jira links as a view — Pre-implementation review (pass 1)

Problems only. Reviewed commit `e9397e4` (`02-jira-link-drop-paste-view`) against `1-specification.md`,
`2-design.md`, and `3-plan.md` as a set. No praise, no restatement.

Solo-launched leg (no launcher): the filename `4-review-1-claude-opus.md` was derived per
review-panels.md § Reviewer identity (round 1, harness `claude`, model `opus`).

---

## 1. Nothing checks how real Jira answers a `key in (…)` query that holds an unknown or hidden key, and the spec's "simply do not appear" and auth-dialog paths depend on that answer

Spec B4.5 says keys the site does not have, or that the account may not see, "simply do not appear",
and the second toast reports "found N of M" (P8; design C7 `Answered` with fewer rows). Jira's JQL
validation normally rejects the whole query when a literal in `key in (…)` names an issue that does
not exist or that the caller cannot see ("An issue with key 'X-9' does not exist for field 'key'"),
which gives an HTTP 400 and no rows. The tree has no handling for this. `BuildKeyInJql`
(`src/Tracker/JiraIssueSearch.cpp:271`) is fed only keys the server already returned, and no
`validateQuery` setting or invalid-key fallback exists anywhere in `src/Tracker/`. If Jira behaves as
described, one stale link in a pasted batch empties the whole view (`InvalidRequest`), and the "found
N of M" toast never fires. The same applies to QA § Second site step 4 ("a Cloud site where your
account has no access … the dialog says the key was not accepted"): an API token is per account, so
on a site the account cannot use, the search may also come back as a 400 for invisible keys and not
as a 401/403. The B5.2 dialog would then never appear. The plan's § Probes covers only the fake
(probe 1). Nothing settles this against a real site. This finding rests on known Jira behaviour; the
tree cannot confirm or refute it.

- **Disposition:** fix. Add a probe against a real Cloud site for (a) one missing key and (b) an
  account with no access to the site. If either gives a 400, design how a link view should behave:
  for example, treat `InvalidRequest` on a link pane's first fetch as its own outcome with its own
  message, or drop the unseen keys and run the query again. Then cascade into B4.5/B5.2, C7's
  `ResolveFirstFetch` table and QA step 4.

---

## 2. A3, its bucket-E case and a Windows QA step assume attachment drop zones that do not exist in the tree

Spec A3 says "a file dropped on an attachment zone is still staged". The plan maps this to E
`Drop_FileOnAttachmentZone_Staged`, and QA § Windows drag says "Drag a file from Explorer onto the
new-issue draft row or the comments window: it is staged as an attachment as before". No code calls
`ui::FileDropZone`: the only hits are its declaration (`include/Ui/SmatchetFileDrop.h:41`) and its
definition (`src/Ui/SmatchetFileDrop.cpp:76`). The zones belong to the attachments plan's S7a and
S7b, which are not built (design C8 says so: "hover outlines … appear by themselves once S7a/S7b
register zones"). So the criterion has no current behaviour to protect, the E test has no zone to
drop onto, and the QA precondition cannot be reached. Once drained, that QA step will sit in the
Windows drag scenario as a step nobody can perform.

- **Disposition:** fix. Reword A3 to cover today's routes (Plan Docs, plus the router's
  unclaimed-drop path). Either drop `Drop_FileOnAttachmentZone_Staged` or rewrite it as a test that
  registers a zone through `FileDropZone` and checks that the zone claims the path. Remove the QA step
  or make it depend on S7a/S7b having landed.

---

## 3. The edit-drain wait is 120 frames in the design, but the spec and P4 say two seconds

Spec B2.3 and P4 say the gesture "gives up with a message if they have not [gone out] after two
seconds". Design C4 stage 3 bounds the wait at "at most 120 frames". The standalone loop is paced by
vsync (`glfwPollEvents` in `Source/Standalone/main.cpp` `PumpPlatformEvents`; it waits at 30 Hz only
when the window is minimised), and the Unreal host's rate is the editor's. So 120 frames is 0.83 s at
144 Hz and several seconds on a slow or throttled host. The design already uses clock time elsewhere
(`dialogOpenedAt` for the 250 ms arm; `Deadline` for the watch). The plan's A13 test
(`…_WaitsThenGivesUp`) will pass at the CI frame rate whatever the real timeout is.

- **Disposition:** fix. Change stage 3 to an `ImGui::GetTime()` deadline of 2.0 s, with a
  `drainDeadline` field in `linkgesture::Session` in place of `waitFrames`. Make the A13 test assert
  on time, not frames.

---

## 4. Copying `HideParents` from the focused view can hide the issues the user just asked for

Spec B4.1 lists what the new view takes from the focused view: "the columns, widths and sort". Design
C5 also copies `HideParents` and `StoryGroupSort`. `HideParents` "drop[s] rows that are a present
parent of another row" and skips the missing-parent top-up (`include/Config/ConfigManager.h:687-691`).
So pasting an epic link together with one of its stories, from a pane whose view hides parents,
leaves the epic out of a view the user built by naming it. C7's count of "fewer of the watch's keys
in the pane's rows" then shows a false "found N of M" toast. This goes beyond what the spec asked for,
and the spec does not record it as a proposal.

- **Disposition:** fix. In C5, set `HideParents = false` on the prototype. `StoryGroupSort` can stay,
  since it only reorders. If copying is intended, record it as a proposal in the spec table.

---

## 5. B4.5/P8's second toast and B3.5's row reveal and **Copy host** have no automated test and no QA step

The Verification table maps every acceptance criterion, but three behaviours the spec states, which
can be checked by hand, appear in neither the automated column nor § QA:

- the "found N of M" toast when the first answer holds fewer issues (B4.5, P8, design C7);
- **Open Preferences** bringing an existing row into view (B3.5, design C6 `ConsumePreferencesRevealRow`);
- the dialog's **Copy host** button (B3.5, C9).

`link-gesture-basic.json` could return fewer issues than were asked for, and a bucket-E case could
assert both the toast and the reveal. The QA steps only check that the add-site box stays empty.

- **Disposition:** fix. Add E cases (`FirstAnswerFewerKeys_ToastsFoundNofM`,
  `OpenPreferences_KnownHost_RevealsRow`, `ConsentDialog_CopyHost_PutsAuthorityOnClipboard`). If
  finding 1 changes B4.5, adjust the first of these to match.

---

## 6. Most of § QA Paste and § Second site repeats bucket-E cases already in the plan

The skill treats a QA step that only repeats an automated test as under-coverage. Each of these has
an E case with the same steps and the same expected result:

- Paste 1 → `Paste_TwoFirstSiteLinks_CreatesViewAndFocusedPane`
- Paste 2 → `SameKeysOtherOrder_ReusesView`
- Paste 3 → `Paste_WithActiveCell_DoesCellPaste_NoView`
- Paste 4 → `Paste_InTextField_InsertsText_NoView`
- Paste 5 → `Paste_NoJiraLink_NoChange`
- Second site 1 → `ConsentDialog_EnterEsc_Cancel_EarlyClickIgnored`
- Second site 2 → the "before" half of `UnknownCloudHost_Consent_…`
- Second site 5 → `UnknownNonCloudHosts_NoAddSite_NoConfigWrite`, `OpenPreferences_FromUnknownHost_NoPrefill`

Only a few steps add anything a test cannot do: a real browser clipboard, a real Jira site's answer
(Second site 3 and 4), and the real OS drags.

- **Disposition:** fix. Cut § Paste down to the real-clipboard check: copy links from a browser
  address bar and from a rendered chat or e-mail message, which may carry rich-text formats. Keep
  Second site 3 and 4 as real-site checks, and drop the rest.

---

## 7. A13's bucket-E case cannot hold an edit unsent with the planned fixture, and it is not stated which edits count as unsent

E `KnownSiteSwitch_WithPendingGridEdits_WaitsThenGivesUp` needs a Jira field edit to stay queued or
in flight for more than the drain timeout. The plan adds only a `fetchErrorKind` fixture key (item
31). `JiraFakeTrackerFixture.cpp`'s `mutations.updateIssueFields` entries take only `ok` and `error`,
and the one in-flight hold that exists (`FakeTrackerClient.h:703`) is for comment posts. Separately,
design C4 stage 3's "a Jira-target grid edit is queued or in flight" does not say whether rows in the
offline pending-action queue count. If they count, every site-changing gesture made offline with
queued edits times out. If they do not count, those rows replay later against whichever site is
active by then, which is the hazard P4 exists to prevent.

- **Disposition:** fix. Add a fixture key that holds `updateIssueFields` (on the model of the comment
  hold) to item 31. In design C4 stage 3, say which queues `linkGestureSiteSwitchSafe` inspects. If
  offline-queue rows are left out, record that as a residual risk; it is the same exposure today's
  "+ ▾" site pick already has.

---

## 8. Under the plan's PR split, PR A would mark the attachments-plan work done before the code exists

§ Implementation handoff puts S8 in PR A (S1–S5 + S8) and S6–S7 in PR B. S8's item 35 marks contract
20 and items 38, 40 and 41 of `input-ux-w3-attachments-drop-paste.md` as "implemented by this item",
retires item 39, and shrinks the S6b handoff. All of that code lands in PR B. If the split happens,
`develop` carries a plan that calls unmerged work shipped. Item 36's keyboard-shortcut doc has no such
problem.

- **Disposition:** fix. When the split applies, move item 35 into PR B (S6–S7), or state that PR A
  leaves the attachments plan untouched.

---

## 9. `linkGestureSiteSwitchSafe` is called from another TU but has no declaration, and "four private members" does not add up

Design C4 places `linkGestureSiteSwitchSafe(app, d)` and `serviceLinkGestureWatches(app, d)` in
`SmatchetGridPaneWindows.cpp`, so the gesture TU never includes `AppController.h`. Stage 3 calls the
first from `applyPendingLinkGesture` in `SmatchetLinkGestureUi.cpp`, which is a different TU, so it
needs a declaration that both can see. Plan item 15 adds "four private members" to `SmatchetUI.h`:
C4's three plus `addOrReuseLinkView`. That leaves no room for the two helpers, and no other header
in § Files to modify declares them. The slice that writes them (S5) would have to make up an
interface the `app-controller-fan-in` gate was planned around.

- **Disposition:** fix. Name the two helpers as `SmatchetUI` members (item 15 becomes six), or name
  the header that declares them as free functions and add it to § Files to modify.

---

## 10. The design adds a refusal reason (`AmbiguousSite`) that the spec neither defines nor lists as a proposal

The spec's "Known site" means the authority equals exactly one configured site's authority. Design C1
also refuses a match when another row shares the host with a different port, giving
`PreferencesOnly / AmbiguousSite`, because `switchActiveJiraSite` selects by port-less host. That is
a user-visible narrowing of B2 (a dialog offering only Preferences for a site that is configured).
The spec's "Decisions proposed by the design" table claims to list every such narrowing for sign-off,
and P1–P9 do not include it. It also has no row in C1's decision table and no QA or E case.

- **Disposition:** fix. Add a P10 to the spec table and a row to C1's decision table, and give the
  plan an A-table entry (already implied by "A plan table") plus a localized string for the dialog.
