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

- `droptext::TextFormat`, `ChooseTextFormat(bool hasUrlW, bool hasUnicodeText)`, `HoverDecision`,
  `DecideHover(DropKind, std::uint32_t allowed, bool textAcceptable)` — `DroppedTextPure.h` (design C1).
- `FileDropTargetSink` gains `std::function<void(std::string, bool)> Text` and `std::function<bool()> TextBlocked` —
  `Win32FileDropTarget.h`. A host that sets neither gets today's behaviour. Callers: `StandaloneBoot_detail.cpp` and
  `tests/Core/Win32FileDropTarget.test.cpp` only (grep-checked at implementation start; zero others expected).
- No other interface changes. `PostLinkTextDrop` and `LinkTextDropAcceptable` are used as they are.

## Files to modify

### Pure unit (Linux-built)
1. `include/DroppedTextPure.h`, `src/DroppedTextPure.cpp` — `TextFormat`, `ChooseTextFormat`, `HoverDecision`, `DecideHover`.
2. `tests/Core/DroppedTextPure.test.cpp` — tables for A10 (every combination of offered formats, allowed effects and the
   text-acceptable flag).

### Windows shell
3. `include/Win32FileDropTarget.h` — the two sink members; header comment names the text kind.
4. `src/Win32FileDropTarget.cpp` — register `UniformResourceLocatorW`, three-format offer at enter, `DecideHover` in the hover
   step, the text drop path (design C2). The file path is not edited beyond calling the shared hover step.
5. `tests/Core/Win32FileDropTarget.test.cpp` — new cases for A1–A9; the S6b case "Hover answers none for text, a link-only
   or a move-only source" is split: text now answers copy or link, files keep the old expectations (A11).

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

One PR, one branch (`claude/windows-link-drag`). Slices in order: **S1** (items 1–2), **S2** (items 3–5), **S3** (items 6–8
and `QA.md`). Authoring tier: `cmake --build --preset ninja-test-linux` and `SmatchetTsanTests` for S1; `posix-core-check`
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
  `TextDrop_BadMedium_PostsNothing` (non-HGLOBAL, null handle, failed GetData, lone surrogate, empty), `TextDrop_Oversize_
  CutAt64KiB_Truncated`, `OnlyAnsiOrHtmlOffered_IsRefused`, `TextDrop_FromOtherThread_IsIgnored`, `TextHover_PostsNoFileSeam`.
- **Seam to view** (already covered): item 02's bucket-E cases `TextDropThroughSeam_*` exercise `PostLinkTextDrop` through the
  gesture; no new bucket-E case, because a real OLE drag cannot be automated (DEF-05).
- **Fuzz:** N/A — no new parser; `DecodeUtf16TextBlock` and the split are already fuzzed (`fuzz_dropped_text`).
- **Manual:** § QA (a real drag from three browsers needs a real source).

### Probes (before the first edit)

1. `grep` for every user of `FileDropTargetSink` — expect only the host and the Windows test.
2. `locks-show.sh`: no held lock covers items 3–6.

## QA

### Windows drag

- **1.** Drag the address-bar link of a Jira issue from Chrome onto the Smatchet window and release => a `Links: …` view opens in a new pane and the toast names the issue and your site.
- **2.** Repeat from Edge and from Firefox => the same result in each.
- **3.** Select a sentence that mentions `BLOOP-109` (a project you have opened) in a chat window or web page, drag it onto the window => the view opens for the key.
- **4.** Open any dialog in Smatchet, then drag a Jira link over the window => the cursor shows "no drop" and nothing happens on release.
- **5.** Drag a link to a non-Jira page onto the window => nothing opens and no "File not opened" message appears.
- **6.** Drag a file from Explorer onto a Plan Docs viewer or a drop zone => it behaves as before this change.

## Open questions

None.

## Out of scope (flagged, not designed)

The spec's Out of scope list. Captured in `Spawned.md` when implementation starts: nothing expected.

## Implementation log

*(not started)*

## Deviations from plan

*(none yet)*

## Verification (actual)

*(not run yet)*
