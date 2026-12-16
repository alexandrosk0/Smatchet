# 03 · Drag a Jira link onto the Windows window — Design

Implements `1-specification.md`. Builds on S6b's `Win32FileDropTarget` (merged as #2738) and item 02's text seam
(`Ui/SmatchetLinkGesture.h`, design C8 of the closed summary, which this file replaces).

## Shape

Three changes, smallest first:

1. **A pure decision unit** (`DroppedTextPure`, Core root, no Win32, built and unit-tested on Linux) gains the three
   decisions the COM shell would otherwise make inline: which text format to read (`ChooseTextFormat`), what a hover
   answers and which file-seam call it makes (`DecideHover`), and what a drop reads, answers and calls (`DecideDrop`). `ChooseDropKind`, `ChooseDropEffect` and `DecodeUtf16TextBlock` already exist and are tested
   (item 02, C2).
2. **The OLE target** (`Win32FileDropTarget`) learns the text kind. The file path is not touched. The sink grows two
   members, `Text` and `TextBlocked`.
3. **The standalone host** (`StandaloneBoot_detail.cpp`, `InstallFileDrop`) connects the two members to the existing
   seam (`ui::PostLinkTextDrop`, `ui::LinkTextDropAcceptable`).

Why a pure unit: the Windows code cannot be built or run in the authoring environment; CI is the check of record. Every
branch that can be a plain function is one, so Linux tests pin the decisions and the Windows doctests only have to pin the
COM plumbing around them.

## Components

### C1. Pure decisions (`Source/Core/include/DroppedTextPure.h`, `src/DroppedTextPure.cpp`, namespace `droptext`)

```cpp
enum class TextFormat : unsigned char { None, UrlW, UnicodeText };

// UniformResourceLocatorW when offered (one URL, no markup), else CF_UNICODETEXT, else None.
TextFormat ChooseTextFormat(bool hasUrlW, bool hasUnicodeText);

// The one call a step makes into the file-drop seam (Ui/SmatchetFileDrop.h): nothing, a hover point, or a leave.
enum class FileSeamCall : unsigned char { None, Over, Leave };

struct HoverDecision {
    std::uint32_t Effect = 0; // the effect to answer: 0 (none), kEffectCopy or kEffectLink
    FileSeamCall Seam = FileSeamCall::None;
};

// What a hover (enter or over) answers and which seam call it makes. kind from ChooseDropKind; allowed is the
// source's effect mask. Files: copy when allowed (Over), else none (Leave). The none kind: none (Leave), as today.
// Text: copy else link while textAcceptable, else none; never a seam call, so no file outline or stray leave.
HoverDecision DecideHover(DropKind kind, std::uint32_t allowed, bool textAcceptable);

enum class DropRead : unsigned char { None, Files, Text };

struct DropDecision {
    DropRead Read = DropRead::None; // which GetData the drop makes, if any
    std::uint32_t Effect = 0;       // the effect to answer when the read yields something (0 when Read is None)
    FileSeamCall SeamAfter = FileSeamCall::None; // the call that ends the gesture: Leave for files and none, None for text
};

// What a drop does. Files: read only when copy is offered (today's rule), answer copy, end with Leave. Text: read only
// while textAcceptable and ChooseDropEffect(offered, Text) != 0, answer that effect, no seam call. The none kind reads
// nothing, answers none and ends with Leave (the hover it may have started still ends).
DropDecision DecideDrop(DropKind kind, std::uint32_t offered, bool textAcceptable);
```

`ChooseDropEffect` stays the single owner of "copy, else link, never move"; both decisions call it. For
`DropKind::Files` they reproduce today's `Hover` and `Drop` logic exactly (copy offered → copy; the seam calls are `Over`
at hover and `Leave` at the end of a drop), so the file behaviour is pinned by a table that includes the cases S6b's
doctests already cover. Putting the seam call in the decision, not in the shell, is what lets the Linux table reach the
"text posts no leave" rule (spec B3.5).

### C2. The OLE target (`Win32FileDropTarget.{h,cpp}`)

Sink:

```cpp
struct FileDropTargetSink {
    std::function<void(std::vector<std::string>, float, float)> Drop;   // unchanged
    std::function<void(float, float)> Over;                              // unchanged
    std::function<void()> Leave;                                         // unchanged
    std::function<void(std::string, bool)> Text;  // new: UTF-8 <= 64 KiB, truncatedAtSource
    std::function<bool()> TextBlocked;            // new: true -> refuse text (modal, gesture, mid-frame)
};
```

A host that sets neither new member gets exactly today's behaviour (a text drop is refused), so the 02-era tests and any
host keep working.

- **Formats.** `UniformResourceLocatorW` is `RegisterClipboardFormatW(L"UniformResourceLocatorW")`, registered once when the
  target is installed and stored in the installed entry (a failed registration installs nothing for text; files still
  work).
- **Enter.** A helper `ClassifyOffer(data)` makes `QueryGetData` for `CF_HDROP`, then `UniformResourceLocatorW`, then
  `CF_UNICODETEXT`, each with `TYMED_HGLOBAL`, short-circuiting, and returns the kind from `ChooseDropKind` plus which text
  format is offered. The kind is cached for the hover (`kind_` replaces `hasFiles_`); no data is read. Then the hover step.
- **Over / enter hover.** `DecideHover(kind, *effect, textAcceptable)` where `textAcceptable = sink_.Text &&
  !(sink_.TextBlocked && sink_.TextBlocked())`, re-evaluated at every call (the flag can change while the pointer is held
  over the window). Effect answered is the decision's. A file kind and the none kind keep today's calls exactly (`Over` when
  copy is answered, else `Leave`); a text kind makes no call into the file seam at all.
- **Drop.** Does not rely on the hover cache: it calls `ClassifyOffer(data)` again, so a drop with no preceding enter (as
  three S6b cases make) is classified like any other. Then `DecideDrop(kind, offered, textAcceptable)`, and:
  - `Read::Files`: today's `TakePaths` path, edited only to be reached through the decision. The end-of-drop leave follows
    `SeamAfter` (Leave for files and the none kind, nothing for text) in place of today's unconditional `CallLeave`.
  - A text decision has `SeamAfter == None`, but the shell remembers whether it posted an `Over` during this drag (a source can
    answer `CF_HDROP` yes at enter and no at the drop) and, if it did, sends the `Leave` that ends that hover whatever the
    kind at the drop is: the router keeps a hover until a leave or a drop arrives, so skipping it would strand the outline.
  - `Read::Text`: `ChooseTextFormat` over the offer; one `GetData` (timed, same slow-source log as files);
    `TYMED_HGLOBAL` and a non-null handle required; `GlobalSize` read once (0 refuses); the block is locked through the
    existing RAII guard and `DecodeUtf16TextBlock(bytes, size, …)` gets the **real** size, because the decoder reads at most
    `min(size, kMaxDropTextBlockBytes)` bytes itself and only judges the cap, a surrogate cut by it and truncation when it
    sees the real size; `truncatedAtSource` is its `outTruncated` alone. Empty or failed decode posts nothing (log: byte
    counts only). Non-empty → `sink_.Text(std::move(utf8), truncated)` and the answer is the decision's effect.
  - `Read::None`: nothing is read and the answer is none.
- **File drop reading, install, remove, thread rule, elevated rule**: unchanged. The edits to `Drop` are the kind
  dispatch and the decision-driven leave named above; the hover is the shared step. A text kind never reaches the file seam.
- **Medium release and exceptions**: the existing `StgMediumGuard` and `Guarded` wrapper cover the new path; no exception
  crosses the COM boundary.

### C3. Host wiring (`Source/Standalone/StandaloneBoot_detail.cpp`)

```cpp
sink.Text = [](std::string utf8, bool truncated) { smatchet::ui::PostLinkTextDrop(std::move(utf8), truncated); };
sink.TextBlocked = []() { return !smatchet::ui::LinkTextDropAcceptable(); };
```

`TextBlocked` is `!LinkTextDropAcceptable() || LinkTextPending()`: the second term refuses while a pasted or dropped text waits for the next frame, because the slot keeps the first text (security review, Low). `LinkTextDropAcceptable()` reads only plain flags the end of the last Draw wrote and the "inside Draw" mark; it calls no
ImGui function, so it is safe from an OLE callback (item 02 decision "Modal predicate read from the OLE callback").
`MarkdownFileDropCallback` is unchanged: while the OLE target is installed it ignores GLFW drops.

### C4. Docs

`Ui/SmatchetLinkGesture.h` comment "a future OS drop target" becomes "the Windows OLE drop target
(`Win32FileDropTarget`) and any other host"; the link-paste paragraph of `docs/guides/keyboard-shortcuts.md` gains one sentence on
dragging; `docs/CONTEXT.md` term *link gesture* names the drag.

## Trust boundary checklist

Carried into the plan's verification and the `security-review` pass.

1. The data object belongs to another process. `QueryGetData` at enter reads nothing; one `GetData` at drop, on the UI
   thread, under `Guarded`, `StgMediumGuard` and `GlobalLockGuard`.
2. Only `UniformResourceLocatorW` and `CF_UNICODETEXT` are read, as UTF-16, through `DecodeUtf16TextBlock` (aligned copy,
   128 KiB read cap, NUL stop, lone surrogate refuses, UTF-8 cut at 64 KiB on a code point). No ANSI format, no HTML.
3. Medium type and handle are verified before use; `GlobalSize` 0 refuses; nothing is written into the medium.
4. The text reaches the gesture only through `PostLinkTextDrop`, which cuts again, keeps one pending text, and never logs
   the content; from there the item 02 trust model applies unchanged (strict grammar, consent for unknown hosts, no
   request to a host the user did not configure).
5. Move is never answered: the source cannot delete the dragged text.
6. A source that hangs inside `GetData` freezes the UI thread at the drop. Inherent to OLE drop targets and already
   accepted for files (S6b); a browser holds a link in memory. The `est-latency:` comment and the slow-source log are kept.
7. The elevated rule, the thread rule and the apartment rule of S6b are untouched.
8. A refusal while `TextBlocked` also covers the gesture's own modal: a second drop cannot stack dialogs.

## Risks and residuals

- **What a browser offers is from general knowledge, not from this tree.** Chrome, Edge and Firefox are expected to offer
  `UniformResourceLocatorW` and `CF_UNICODETEXT` for a dragged link and no `CF_HDROP`; if one offers `CF_HDROP` for a
  link (a `.url` file), the drag is a file drop and takes today's path. Manual QA checks the three browsers.
- **A drag from an elevated browser** onto a non-elevated window is refused by Windows before our code runs.
- **One URL per link drag.** A selection of several links drags as text (`CF_UNICODETEXT`), which the parser reads as
  several links.
- **No Windows build here.** The authoring tier is the Linux build of the pure unit and its tests plus a syntax-level read
  of the Windows files; the Windows doctests (`Win32FileDropTarget.test.cpp`) and the MSVC build run on CI, which is the
  check of record, and the drag itself is manual QA on a Windows machine.
- **More calls into the source process.** An enter makes up to three `QueryGetData` calls (it made one) and a drop three plus one `GetData`; a source that hangs in `QueryGetData` freezes the UI the way a hung `GetData` does, and only `GetData` is timed. Accepted with the same reasoning as files (a browser answers from memory; a hostile native process at the same integrity level has stronger means), recorded in `Spawned.md` as an idea (security review, Low).
- **P9 of item 02 is superseded, not carried.** Item 02's C8 proposed refusing a drop of more than 256 files and the
  pre-Unicode `DROPFILES` form. S6b took the first 256 files instead (`truncateExtra`) and the shared parser reads UTF-16
  lists only, so it already refuses the old form; this item changes neither.
- **`Blocked` for files is not added.** Item 02's C8 proposed a sink member that refuses every kind while Core is inside a
  frame. File drops post into a queue (`FileDropRouter`) that is safe at any time, so adding it would change S6b's behaviour
  for no gain; text needs it because `PostLinkTextDrop` is refused mid-frame.
