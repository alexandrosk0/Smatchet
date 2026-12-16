# 03 · Drag a Jira link onto the Windows window — Plan

Implements `2-design.md` (components C1–C4) for `1-specification.md`. Written to the shape of the plan template
(`docs/plans/active/_plan-template.md`); sections that do not apply say why. Paths are relative to `Source/Core/` unless
they start with another top-level directory.

## Context

The standalone window registers an OLE drop target (S6b, #2738) that accepts file lists only, so dragging a Jira link from
a browser shows "no drop". Item 02 built the text seam (`ui::PostLinkTextDrop`) and the helpers (`droptext::
DecodeUtf16TextBlock`, `ChooseDropKind`, `ChooseDropEffect`); nothing feeds the seam on Windows yet. After this lands a
dragged link or dragged text opens the `Links:` view exactly as a paste does.

## Approach

Add two pure decisions to `DroppedTextPure` (tested on Linux), then widen `Win32FileDropTarget` by the text kind using only
those decisions and the existing bounded decoder, then connect the two new sink members in the standalone host. The file
path is not edited. Because Windows code cannot be built here, the order is pure unit first, Windows shell second with its
doctests, wiring last; CI builds and runs the Windows parts, and the drag itself is manual QA.

## Interface contracts

- `droptext::TextFormat`, `ChooseTextFormat`, `FileSeamCall`, `HoverDecision`, `DecideHover`, `DropRead`, `DropDecision`,
  `DecideDrop(DropKind, std::uint32_t offered, bool textAcceptable)` — `DroppedTextPure.h` (design C1).
- `FileDropTargetSink` gains `std::function<void(std::string, bool)> Text` and `std::function<bool()> TextBlocked` —
  `Win32FileDropTarget.h`. A host that sets neither gets today's behaviour. Callers: `StandaloneBoot_detail.cpp` and
  `tests/Core/Win32FileDropTarget.test.cpp` only (grep-checked at implementation start; zero others expected).
- No other interface changes. `PostLinkTextDrop` and `LinkTextDropAcceptable` are used as they are.

## Files to modify

### Characterization (S0, before any product commit)
0. `tests/Core/Win32FileDropTarget.test.cpp` — extend `FakeDataObject` (a set of offered formats and a block per format;
   defaults keep every S6b case as it is) and add cases that pin today's behaviour: a text-format-only object answers none
   at enter and over and makes one `Leave` call each time; a `Drop` whose object offers no `CF_HDROP` with copy allowed
   makes one `GetData(CF_HDROP)` call; `Leave` counts for a non-file drag at hover and at the end of a drop. Only test
   files change.

### Pure unit (Linux-built)
1. `include/DroppedTextPure.h`, `src/DroppedTextPure.cpp` — `TextFormat`, `ChooseTextFormat`, `FileSeamCall`,
   `HoverDecision`, `DecideHover`, `DropRead`, `DropDecision`, `DecideDrop`.
2. `tests/Core/DroppedTextPure.test.cpp` — tables for A10 (every combination of kind, effect mask and the
   text-acceptable flag, each pinning effect, read and seam call).

### Windows shell
3. `include/Win32FileDropTarget.h` — the two sink members; header comment names the text kind.
4. `src/Win32FileDropTarget.cpp` — register `UniformResourceLocatorW`; `ClassifyOffer` (three `QueryGetData` calls) at enter
   and again at drop; `DecideHover` in the hover step; at drop `DecideDrop` dispatches the read (`TakePaths` unchanged, the new
   text read) and drives the end-of-drop leave in place of the unconditional `CallLeave`; `kind_` replaces `hasFiles_`
   (design C2). The edits to `Drop` are those dispatches and nothing in the file read.
5. `tests/Core/Win32FileDropTarget.test.cpp` — new cases for A1–A9; every S6b case stays as it is (A11); the S0
   characterization cases that pin a behaviour this item changes (text hover answers none, `CF_HDROP` read for an object
   that offers none) are updated in the product commit that changes it, and the PR body names which.

### Host and docs
6. `Source/Standalone/StandaloneBoot_detail.cpp` — set `sink.Text` and `sink.TextBlocked` (design C3).
7. `include/Ui/SmatchetLinkGesture.h` (comment), `docs/guides/keyboard-shortcuts.md` (one sentence), `docs/CONTEXT.md`
   (link gesture term) — design C4.
8. `CMakeLists` / `tests/CMakeLists.txt` — none expected (no new files); confirm at implementation start.

Not touched: any file of the plan locks that are held at implementation time (checked with `locks-show.sh` before the first
edit), the attachments plan, `FileDropRoutingPure.*`, `SmatchetFileDrop.*`.

## Existing utilities reused

`droptext::ChooseDropKind`, `ChooseDropEffect`, `DecodeUtf16TextBlock`, `kMaxDropTextBlockBytes`; `StgMediumGuard`,
`GlobalLockGuard`, `Guarded`, `OnOwnerThread` in `Win32FileDropTarget.cpp`; `ui::PostLinkTextDrop`,
`ui::LinkTextDropAcceptable`; the synthetic `IDataObject` helpers of `Win32FileDropTarget.test.cpp`.

## Extraction sizing

N/A — no code is extracted or split. `Win32FileDropTarget.cpp` grows by about 90 lines (427 → about 520), under the
1,200-line translation-unit ceiling.

## UX Pillar callouts

- **Performance:** no per-frame work; the new code runs inside OLE callbacks (enter, over, drop) only.
- **UI never freezes:** the one `GetData` at drop runs on the UI thread and can block on a hung drag source — inherent to
  OLE drop targets, accepted for files in S6b, and the slow-call log is kept; a browser hands a link over from memory.
- **Never crash:** `Guarded` keeps every exception out of COM; the medium is released on every path; reads are bounded.
- **Accessibility / Offline-first:** N/A — a drag gesture with no new persistent state; the view it opens follows item 02's
  offline behaviour unchanged.

## Perf-review-system gates

N/A — the diff touches `Source/Core/` but adds no per-frame, render or grid work: the hover answer is computed at an OLE
callback, and the pure decisions are a handful of comparisons. No perf scenario maps to these files.

## Risks / non-goals

See design § Risks and residuals. Non-goals are the spec's Out of scope list.

## Implementation handoff

One PR, one branch (`claude/windows-link-drag`). Slices in order: **S0** (item 0: characterization, test files only; pushed
first so the Windows `SmatchetTests` lane runs it against the unchanged product before S1), **S1** (items 1–2), **S2** (items
3–5), **S3** (items 6–8 and `QA.md`). The PR body carries `test-first: characterization <S0 sha> — <what it pins>`. Authoring tier: `cmake --build --preset ninja-test-linux` and `SmatchetTsanTests` for S1; `posix-core-check`
compiles the Windows TU's non-Windows branch; the Windows branch is read against the Windows SDK headers' signatures
already used in the file. A plan lock is claimed with `lock-claim.sh` where the session may push `refs/locks/*`; item 02
could not (HTTP 403), so the PR body carries the dispositions if a gate asks. `security-review` runs on the diff (trust
boundary: another process's data object).

## Verification

- **A10** (pure): `DroppedTextPure.test.cpp` tables — Linux, `SmatchetTsanTests`.
- **A1–A9, A11** (Windows bucket A): `Win32FileDropTarget.test.cpp` drives the registered `IDropTarget` with synthetic data
  objects whose media count `GetData` calls and releases; Windows CI is the check of record. Cases:
  `TextHover_AnswersCopyOrLink_ReadsNothing`, `TextDrop_PrefersUrlW_PostsExactUtf8_ReleasesMedium`,
  `TextDrop_UnicodeTextOnly`, `FilesAndTextOffered_IsAFileDrop`, `TextDrop_Blocked_ReadsNothing_AnswersNone`,
  `TextDrop_MoveOnlySource_ReadsNothing_AnswersNone`, `TextDrop_BadMedium_PostsNothing` (non-HGLOBAL, null handle, failed
  GetData, lone surrogate, `GlobalSize` 0 as the empty block, a first-unit NUL as the block with no text),
  `TextDrop_Oversize_CutAt64KiB_Truncated`, `TextDrop_SurrogatePairAtCap_FirstChunkTruncated`,
  `TextDrop_NulTerminatedUrlInOversizedBlock_ExactUrlNotTruncated`, `OnlyAnsiOrHtmlOffered_RefusedAndReadsNothing` (no
  `CF_HDROP` read either), `DropWithNoPrecedingEnter_IsClassifiedAtDrop`, `TextDrop_FromOtherThread_IsIgnored`,
  `TextHover_PostsNoFileSeam`, `TextDrop_PostsNoLeave`, `EnterAsFiles_DropAsText_StillLeaves` (a hover posted at enter is ended at the drop).
- **Seam to view** (already covered): item 02's bucket-E cases `TextDropThroughSeam_*` exercise `PostLinkTextDrop` through the
  gesture; no new bucket-E case, because a real OLE drag cannot be automated (DEF-05).
- **Fuzz:** N/A — no new parser; `DecodeUtf16TextBlock` and the split are already fuzzed (`fuzz_dropped_text`).
- **Manual:** § QA (a real drag from three browsers needs a real source). The automation of a real OLE drag is tracked as
  DEF-05 and in `docs/self-improvement/categories/tooling/2026-12-11-native-drag-drop-ui-lane.md`.

### Probes (before the first edit)

1. `grep` for every user of `FileDropTargetSink` — expect only the host and the Windows test.
2. `locks-show.sh`: no held lock covers items 3–6.

## QA

### Windows drag

- **1.** Drag the address-bar link of a Jira issue from Chrome onto the Smatchet window and release => a `Links: …` view opens in a new pane and the toast names the issue and your site.
- **2.** Repeat from Edge and from Firefox => the same result in each.
- **3.** Select a sentence that mentions `BLOOP-109` (a project you have opened) in a chat window or web page, drag it onto the window => the view opens for the key.
- **4.** Drag a link to an Atlassian Cloud site you have not set up onto the window so that the **Open Jira links** dialog shows, then drag a second Jira link over the window => the cursor shows "no drop" and releasing it does nothing.
- **5.** Drag a link to a non-Jira page onto the window => nothing opens and no "File not opened" message appears.
- **6.** Drag a `.md` file from Explorer onto the window => it opens in the Plan Docs viewer; drag a `.png` => the "File not opened" notice appears (both as before this change).

## Open questions

None.

## Out of scope (flagged, not designed)

The spec's Out of scope list. Captured in `Spawned.md` when implementation starts: nothing expected.

## Implementation log

- S0 · `Win32FileDropTarget.test.cpp`: the fake data object learns the URL and Unicode-text offers; two characterization cases pin a text-only drag's hover and drop as they were (commit `4ef4d0a`).
- S1 · `droptext::ChooseTextFormat`, `DecideHover`, `DecideDrop` (+ `FileSeamCall`, `HoverDecision`, `DropRead`, `DropDecision`) in `DroppedTextPure`; one exhaustive oracle table in `DroppedTextPure.test.cpp` (commit `989f33d`).
- S2 + S3 (one commit, `b3728af`): `Win32FileDropTarget` text path (`ClassifyOffer`, `TextAcceptable`, `TakeText`, decision-driven hover and end-of-drop leave, `overPosted_`), the two sink members, the host wiring in `StandaloneBoot_detail.cpp`, the two S0 characterization cases rewritten to the new behaviour plus thirteen new cases, the glossary term and the keyboard guide sentence; `QA.md` generated.

## Deviations from plan

- **S0 adds offer flags only to `FakeDataObject`** (`OffersUrlW`, `OffersUnicodeText`, `QueryGetData` for the three formats); the
  per-format blocks and `GetData` for the text formats are S2 work, with the text-drop cases that read them (code review of S0).
- **S1 may run while the Windows lane reads S0**: S1 is Linux-built and independent of the Windows result; only S2 waits for S0
  to be green on the Windows lane.
- **The keyboard-guide sentence is not in this PR** — another branch holds the plan lock `grid-undo-claims-ctrl-z` on `docs/guides/keyboard-shortcuts.md` and the push gate refused the overlap; the sentence is in `Spawned.md` for when that lock releases (the glossary term in `docs/CONTEXT.md` names the drag).
- **S2 and S3 are one commit** — the wiring is seven lines and the review covered both; the plan's slice order is kept in the log.
- **The fake data object serves a block per format** (`Block`, `UrlBlock`, `TextBlock`) and refuses `GetData` for any format `QueryGetData` refuses, as a real source does (S0 review, S2 review). The bad-medium variant for a non-global medium uses `TYMED_GDI`, not `TYMED_ISTREAM`: `ReleaseStgMedium` releases `pstm` for a stream medium whatever `pUnkForRelease` holds, so a fake stream medium would crash the run (S2 review, High).

## Verification (actual)

- Authoring tier (Linux): `cmake --build --preset ninja-test-linux` clean; `SmatchetTsanTests` 2,209 cases pass, including the 18 `DroppedTextPure` cases (676 assertions, the oracle table over kind × mask × text flag); `cmake --build --preset posix-core-check` links (the non-Windows branch of `Win32FileDropTarget.cpp` compiles); `clang-format --dry-run --Werror` and the lint gates pass on every changed file.
- Windows files, by compiler: `Win32FileDropTarget.cpp` and `Win32FileDropTarget.test.cpp` pass `x86_64-w64-mingw32-g++ -std=c++14 -fsyntax-only -Wall -Wextra` against the MinGW Windows headers (a negative control fails as expected). The doctest binary also linked with MinGW, but Wine aborts at startup in the authoring container, so the cases were **not run** here: the Windows lane of CI is the check of record for them, and the real drag is § QA.
- Reviews: pre-implementation round 1 (10 findings, all fixed); `code-review` of S0 (2 findings fixed), S1 (3 fixed: the oracle table, the shell-leave contract, the tracked automation entry), S2+S3 (4 fixed: the stream-medium variant, the pinned refused-drag Leaves, a long comment line, QA.md); `security-review` of the branch diff (no Critical, High or Medium; three Lows: a pending text now refuses the drop in the host's `TextBlocked`, fixed; the extra `QueryGetData` calls and the one-frame-old modal flag of item 02's seam are recorded in `Spawned.md`). The host's `TextBlocked` composition has no test of its own (it is wiring in a Windows-only host file); both predicates it combines are tested.
