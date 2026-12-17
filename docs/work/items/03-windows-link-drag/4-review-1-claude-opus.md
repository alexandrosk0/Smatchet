# 03 · Drag a Jira link onto the Windows window — Pre-implementation review (pass 1)

Problems only. Reviewed commit `69d1a3d` (`03-windows-link-drag`) against `1-specification.md`,
`2-design.md`, and `3-plan.md` as a set. No praise, no restatement.

Run solo (user-invoked `/pre-implementation-review 03`, no launcher): round 1, harness `claude`, model
`opus`; the output path came from the invocation.

---

## 1. The drop's kind comes from the cache filled at `DragEnter`, which breaks A11 or A8

Design C2 caches the kind at enter ("the kind is cached for the drag") and the text drop uses "the cached
offer". Today's `Drop` (`Source/Core/src/Win32FileDropTarget.cpp:188-217`) ignores `hasFiles_`: it calls
`GetData(CF_HDROP)` whenever copy is allowed. Three S6b cases call `Drop` with no `DragEnter` first:
"Drop takes nothing from a bad medium…" (expects `GetDataCalls == 1`), "Drop skips an entry that does not
convert…" (expects `Drops == 1`) and "A drop from a source that offers no copy…"
(`tests/Core/Win32FileDropTarget.test.cpp:339-400`). That leaves two readings of the design, and each one
fails a criterion:

- `Drop` dispatches on the cached kind. That kind is None when `DragEnter` never ran, so the file read is
  skipped and the first two cases fail. A11 breaks.
- `Drop` keeps today's file branch for every kind that is not Text. Then a `CF_TEXT`-only or `HTML Format`-only
  object still gets a `GetData(CF_HDROP)` call at the drop. A8 ("nothing read") and the plan's
  `OnlyAnsiOrHtmlOffered_IsRefused` break.

The plan also says `Drop` is barely touched: plan item 4 says "The file path is not edited beyond calling the
shared hover step". But `Drop` has to change in two places. It needs a kind dispatch, and its final
`CallLeave` (lines 213-216) has to become conditional, because spec B3.5 and design C2 forbid a leave for a
text kind.

- **Disposition:** fix. Design C2: at `Drop`, work out the kind again from the `data` argument with the same
  three `QueryGetData` calls. That reads no data, works when `DragEnter` never ran, and lets a None kind read
  nothing. State the edits to `Drop` (kind dispatch, leave only for the file and None kinds). Plan item 4:
  drop the "not edited" claim and list these edits.

---

## 2. Design C2 caps the size before calling the decoder, which breaks the decoder's handling of the cap

C2 calls `DecodeUtf16TextBlock(bytes, min(size, kMaxDropTextBlockBytes), …)` and sets
`truncatedAtSource = decodeTruncated || size > kMaxDropTextBlockBytes`. The decoder already applies the cap
itself (`Source/Core/src/DroppedTextPure.cpp:105-117`). Its cut-in-half-surrogate rule and its
truncation flag only take effect when it is given the real `size > kMaxDropTextBlockBytes`. Capping the
size first causes two failures:

- If a surrogate pair straddles the 65,536-unit cap, the high surrogate is no longer dropped, so
  `Utf16ToUtf8Strict` fails and the whole text is refused. Spec B3.3 and A7 say a larger block posts its
  first 64 KiB.
- A short NUL-terminated text in a block over 128 KiB (a source that over-allocates; `GlobalSize` can also
  round up) gets `truncatedAtSource == true` even though nothing was cut. That contradicts spec B3.3
  ("Anything cut sets `truncatedAtSource`"). Downstream, `ParseLinkText` drops a link that ends at the end of
  a truncated text (`Source/Core/src/Tracker/JiraLinkGesturePure.cpp:389`). A `UniformResourceLocatorW`
  block is one URL with nothing after it, so the dragged link is silently lost and the toast warns "Only
  the first 64 KiB of the text was read."

- **Disposition:** fix. Design C2: pass the real `GlobalSize` (safe, because the decoder reads at most
  `min(size, cap)` bytes of the locked block) and use the decoder's `outTruncated` alone. Plan § Verification:
  add Windows cases for "surrogate pair across the cap → first 64 KiB, truncated" and "NUL-terminated URL in
  an oversized block → exact URL, not truncated".

---

## 3. A text drop from a source that allows neither copy nor link is read and posted

The file drop checks the allowed effect before reading: today's `Drop` takes nothing when copy is not
allowed, and the S6b case pins this with `GetDataCalls == 0`. For text, spec B3.2 and design C2 check only
`textAcceptable` before the one `GetData`, and choose the effect (`ChooseDropEffect(offered, Text)`) after
posting. A move-only `Drop` call therefore reads the other process's data and opens the view, while telling
the source "none". Spec A5 covers move-only only at hover.

- **Disposition:** fix. Spec B3.2 and A5: a text drop whose `ChooseDropEffect` is 0 reads nothing and answers
  none. Design C2: choose the effect before `GetData`. Plan § Verification: give A5 a drop-side case.

---

## 4. `HoverDecision` cannot tell the shell "send leave" apart from "send nothing", so that branch stays in the COM shell

Design C2 needs three file-seam outcomes at hover:

| Kind | Call to the file seam |
|---|---|
| File that answers copy | `Over` |
| File without copy, or None kind | `Leave` (today's calls) |
| Text kind | nothing (spec B2.2, B3.5) |

`HoverDecision` carries only `PostFileHover`, which is false for both of the last two rows. The shell
therefore has to branch on the kind again to decide between leave and nothing. The same branch appears at
the end of the drop (finding 1). Both branches pin spec behaviour, but the Linux table cannot reach them,
which goes against spec Priority 3 and design § "Why a pure unit". Only the Windows-only test
`TextHover_PostsNoFileSeam` would catch a slip.

- **Disposition:** fix. Design C1: replace `PostFileHover` with a seam call (`enum class FileSeamCall { None,
  Over, Leave }`), and give the end of the drop the same treatment (a pure `FileSeamCallAfterDrop(kind)` or a
  field on a drop decision). Plan item 2 and A10: add the seam call to the table.

---

## 5. The plan has no test-first mapping or characterization step, though behaviour changes that no test pins

work-items.md § Test-first and ship-loops.md § Test-first require the plan to start with a mapping from each
changed behaviour to its test, or with a characterization slice that lands before any product commit. The
plan has neither: its first slice, S1, is already a product commit (`src/DroppedTextPure.cpp`). These
behaviours of `Win32FileDropTarget` change and no test pins them today:

- **A text-format object at hover.** Today it answers none and calls `Leave` on every enter and over. Nothing
  can pin this yet, because `FakeDataObject`'s `QueryGetData` answers only `CF_HDROP` and its `GetData`
  refuses every other format (`tests/Core/Win32FileDropTarget.test.cpp:169-186`).
- **An object with no `CF_HDROP` at drop, copy allowed.** Today it makes one `GetData(CF_HDROP)` call; A8 makes
  that zero.
- **`Leave` calls for a non-file drag**, at hover and at the end of the drop. The S6b hover-none case asserts
  `Overs == 0` but never checks `Leaves`.

- **Disposition:** fix. Plan: add a first slice, S0, that (a) gives `FakeDataObject` a set of offered formats
  and a block for each format, and (b) adds characterization cases that pin the three behaviours above as
  they are today. S0 lands before S1. Because the Windows cases can only be shown green against the unchanged
  product on Windows CI, S0 must say how: push S0 and read the Windows `SmatchetTests` lane before the S1
  commit. The PR body then carries `test-first: characterization <sha> — …`.

---

## 6. Plan item 5 edits an S6b test that A11 says passes unchanged, and the test does not cover what the plan says it does

Plan item 5 splits the S6b case "Hover answers none for text, a link-only or a move-only source" because "text
now answers copy or link". That case's `text` object only sets `OffersFiles = false`
(`tests/Core/Win32FileDropTarget.test.cpp:290-291`). Because the fake offers no other format, it is a
**None-kind** object, which still answers none after this change. The split is unnecessary. It contradicts
A11 ("pass unchanged") and gives the rewrite as the reason when there is none. The plan also lists "the
synthetic `IDataObject` helpers" under § Existing utilities reused as if they work as they are. They do not
(finding 5).

- **Disposition:** fix. Plan item 5: leave the S6b case unchanged, put the new text-hover expectations in new
  cases, and list the `FakeDataObject` extension as work in S0.

---

## 7. QA step 4's setup "Open any dialog" does not always block a drop

`LinkTextDropAcceptable()` blocks only for a gesture in progress or an ImGui popup modal
(`Source/Core/src/Ui/SmatchetLinkGestureUi.cpp:877` → `AnyModalDialogOpen()` =
`ImGui::GetTopMostPopupModal() != nullptr`). A tester who opens a window that is not modal sees the copy
cursor and reports a false failure. The design's trust item 8 (the gesture's own consent dialog refuses a
second drop, so dialogs never stack) also has no manual step, though only a real drag exercises it on
Windows.

- **Disposition:** fix. Plan § QA step 4: name a popup-modal dialog. Better: drag a link to an Atlassian Cloud
  site you have not set up so that **Open Jira links** shows, then drag a second link over the window: the
  cursor shows "no drop" and releasing it does nothing.

---

## 8. QA step 6 cannot be reached as written and does not say what the tester should see

"Drag a file from Explorer onto a Plan Docs viewer or a drop zone => it behaves as before this change." No
`FileDropZone(` caller exists anywhere in `Source/`, so "a drop zone" cannot be set up. "Behaves as before" is
not something the tester can observe.

- **Disposition:** fix. Plan § QA step 6: "Drag a `.md` file from Explorer onto the window => it opens in the
  Plan Docs viewer. Drag a `.png` => the 'File not opened' notice appears."

---

## 9. One A6 case has no test in the plan

A6 lists "an empty text **and** a block with no text" as two cases, for example `GlobalSize` 0 and a block
whose first unit is NUL. The plan's `TextDrop_BadMedium_PostsNothing` variants list only "empty".

- **Disposition:** fix. Plan § Verification: name both variants.

---

## 10. The design says it replaces item 02's C8 but drops C8's P9 obligation without saying so

The closed summary's C8 says "The follow-up also carries P9 (refuse a drop of more than 256 files and the
pre-Unicode `DROPFILES` form)". S6b takes the first 256 files (`truncateExtra=true`,
`Source/Core/src/Win32FileDropTarget.cpp:110-119`) instead of refusing the drop. Spec Priority 2 forbids
changing that. Design § Risks explains dropping C8's `Blocked` member but says nothing about P9.

- **Disposition:** fix. Design § Risks and residuals: one line recording that P9 is superseded by S6b's
  take-the-first-256 behaviour, and that the parser already refuses the pre-Unicode form (UTF-16 list only).
  This item does not change either.
