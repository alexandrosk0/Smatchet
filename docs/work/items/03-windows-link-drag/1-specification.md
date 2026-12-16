# 03 · Drag a Jira link onto the Windows window — Specification

Follow-up of [02-jira-link-drop-paste-view](../../closed/02-jira-link-drop-paste-view.md) (ledger entry DEF-02, trigger
fired when the attachments plan's S6b drop target merged as #2738). That item built paste, the X11 drop and the text seam
`ui::PostLinkTextDrop`; this one feeds the seam from the Windows OLE drop target.

## Goal

On Windows, dragging a Jira issue link (or text that holds Jira issue links or issue keys) from a browser, chat window or
e-mail client onto the Smatchet window does what pasting it does: a `Links: …` view opens in a new pane, a link to an
unknown Atlassian Cloud site asks for consent first, and one toast says what happened. Today the window refuses the drag
(the cursor shows "no drop") because the drop target accepts only file lists.

## Priorities

1. **Nothing another process drops may crash, hang or freeze the window, or reach the configuration unchecked.** The
   dragged data object belongs to another process; every read is bounded and every byte goes through the already reviewed
   gesture pipeline (`ParseLinkText`, the consent dialog), never around it.
2. **File drops keep working exactly as S6b built them.** No behaviour of the file path changes.
3. **The decisions are testable without Windows.** What a drop is, which effect to answer and when to refuse live in a
   pure unit built and unit-tested on Linux; the COM shell stays thin.
4. Same toast, consent and view behaviour as paste (item 02). No new user-visible wording, no new setting.

## Decisions carried from item 02 (already signed off)

- One text seam, `ui::PostLinkTextDrop(text, truncatedAtSource)`; the gesture reads dropped text like pasted text,
  including bare issue keys such as `BLOOP-109` (item 02, B6.8: "paste and the text-drop seam only").
- Text drops are accepted only while `ui::LinkTextDropAcceptable()` holds: no modal open, no gesture in progress, desktop
  mode, outside `SmatchetUI::Draw`.
- The answer to the source is **copy, else link, never move** for text (a move answer lets the source delete what was
  dragged) and copy only for files.
- A drop target is not installed in an elevated process (OLE drag and drop does not cross integrity levels) or after a
  failed registration; paste still works there.

## Terms

- **Text drop** — a drop whose data object offers `UniformResourceLocatorW` (a dragged link) or `CF_UNICODETEXT`
  (dragged text) and no `CF_HDROP`.
- **File drop** — a drop that offers `CF_HDROP`; it wins over any text form.

## Behaviour

### B1. What the target accepts

1. At drag enter the target asks the data object which of three formats it offers (`QueryGetData`, no data read):
   `CF_HDROP`, `UniformResourceLocatorW`, `CF_UNICODETEXT`.
2. `CF_HDROP` offered → a **file drop**, handled exactly as today.
3. Else `UniformResourceLocatorW` or `CF_UNICODETEXT` offered → a **text drop**.
4. Else the drop is refused (effect none), as today.
5. No other format is ever read: not `CF_TEXT`, not the ANSI URL format, not `HTML Format`, not
   `FileGroupDescriptorW`, not `text/x-moz-url`.
6. The kind is worked out again at the drop from the data object (the same three `QueryGetData` calls), so a drop that
   arrives with no preceding enter is classified like any other. A data object that offers none of the three formats reads
   nothing at the drop and answers none (today the target would try `CF_HDROP` anyway; this is the one deliberate change
   to the file path's edge, A8).

### B2. While the pointer is over the window

1. A file drop: unchanged (outline hover through the file seam).
2. A text drop while `LinkTextDropAcceptable()` holds and the source allows copy or link: the cursor shows copy (or link
   when only link is allowed). No data is read and nothing is posted: there is no zone outline for text.
3. A text drop while the gesture cannot take it (a modal is open, a gesture is in progress, the window is mid-frame): the
   cursor shows "no drop".
4. A source that allows neither copy nor link (move only) gets "no drop" for text.

### B3. At the drop

1. A file drop: unchanged.
2. A text drop: if `LinkTextDropAcceptable()` no longer holds, or the source allows neither copy nor link, nothing is read
   and the answer is none. Otherwise one `GetData` for `UniformResourceLocatorW` when offered, else `CF_UNICODETEXT`; the medium must be `TYMED_HGLOBAL` and
   non-null and is released on every path.
3. The block is decoded as UTF-16 by the shared decoder, given the block's real size (at most 65,536 units read, stops at
   the first NUL, no terminator needed, a high surrogate the cap cuts in half is dropped, any other lone surrogate refuses
   the whole text) and cut to 64 KiB of UTF-8 on a code-point boundary. `truncatedAtSource` is the decoder's own flag: it
   is set only when text was actually cut, so a short NUL-terminated URL in an oversized block is not truncated.
4. Non-empty text goes to `PostLinkTextDrop` and the answer is copy (else link). Empty or undecodable text is dropped,
   the answer is none, and a log line names byte counts only, never the text.
5. A drop always ends the hover; a text drop posts no hover or leave to the file seam.

### B4. Limits

Text cap 64 KiB of UTF-8 (the cap of `jira_links`); the read cap is 128 KiB of UTF-16 bytes; one `GetData` per drop;
UI thread only; a call from another thread is ignored.

## Out of scope

- Reading `.url` / `.webloc` / `.desktop` shortcut files dropped as files (DEF-04).
- Drop on the Unreal plugin window (Slate owns the registration there).
- An automated real OLE drag for the UI-test lane (DEF-05); the Windows doctests drive the registered `IDropTarget` with a
  synthetic data object instead.
- Uploading a dropped path (DEF-06) and any attachments behaviour.
- New hover feedback for text drops (the cursor effect is the only cue).

## Acceptance criteria

- **A1** A data object offering `UniformResourceLocatorW` (or `CF_UNICODETEXT`) and allowing copy gets a copy effect at
  enter and over, and `GetData` is not called until the drop.
- **A2** At the drop one `GetData` runs for the preferred format, the medium is released, and the sink's `Text` receives
  the exact UTF-8 and `truncatedAtSource == false`; the effect answered is copy.
- **A3** A data object offering `CF_HDROP` and text is a file drop: `Drop` gets the paths, `Text` is not called.
- **A4** A text drop while the text slot is not acceptable answers none at enter, over and drop, and reads nothing.
- **A5** A source that allows only link gets link for text and none for files; one that allows only move gets none, at
  hover and at the drop (at the drop a move-only source's data is not read at all).
- **A6** A non-`TYMED_HGLOBAL` medium, a null handle, a failed `GetData`, a lone surrogate, an empty text and a block with
  no text each post nothing, answer none and release the medium.
- **A7** A block larger than the read cap posts the first 64 KiB of UTF-8 with `truncatedAtSource == true`, also when a
  surrogate pair straddles the cap (the cut high surrogate is dropped); a NUL-terminated URL inside an oversized block
  posts exactly that URL with `truncatedAtSource == false`.
- **A8** `CF_TEXT`, the ANSI URL format and `HTML Format` alone are refused: nothing is read at hover or at the drop,
  including no `CF_HDROP` read.
- **A9** A call from another thread answers none and reads nothing.
- **A10** The pure unit passes its table on Linux: kind choice, hover decision, text-format choice and effect choice for
  every combination of offered formats, allowed effects and blocked flags.
- **A11** The file-drop cases of S6b (`Win32FileDropTarget.test.cpp`) pass unchanged.
- **A12** Manual: dragging a Jira link from Chrome, Edge and Firefox onto the window opens the view; the cursor refuses
  while the consent dialog is open (QA).

## Open questions handed to design

None.
