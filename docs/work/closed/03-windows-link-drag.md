# 03-windows-link-drag — closed

> Status: Closed (2026-12-17)

**Item:** user-gated feature, the follow-up of [02-jira-link-drop-paste-view](02-jira-link-drop-paste-view.md): take up its deferred
Windows link drag (DEF-02 (retired), resolved here). Goal: dragging a Jira issue link, or text holding Jira issue links or issue keys, onto
the Windows window does what pasting it does. **Shipped in:** PR #2756 (squash commit `a28e74d`; authored as `4ef4d0a` S0,
`989f33d` S1, `b3728af` S2+S3, `606e238` the pending-text fix). The spec / design / plan used labels (`B1–B4`, `A1–A12`, `C1–C4`,
`S0–S3`) that source comments may cite; the decisions behind them are below. The full text of the specification, design, plan and the
pre-implementation review and resolution is in git history (the folder `docs/work/items/03-windows-link-drag/` before this close); the
post-implementation round is **not** (see the note under Key decisions).

## Shipped

**Behaviour.** On the standalone Windows window, a data object that offers `UniformResourceLocatorW` or `CF_UNICODETEXT` and no
file list is a **text drop**: the cursor shows copy (else link, never move) while the link gesture can take it, nothing is read
while hovering, and at the drop one `GetData` is decoded and handed to `ui::PostLinkTextDrop`, so the same `Links:` view, consent
dialog, caps and toast as a paste follow. The cursor refuses (and the drop reads nothing) while a modal is open, a gesture is
running, the window is mid-frame, or a text is already waiting for the next frame. A file list still wins over any text form, and
file drops behave as before.

**Units.**
- `DroppedTextPure.{h,cpp}` (`droptext`): `ChooseTextFormat` (URL form, else Unicode text, else none), `DecideHover` and
  `DecideDrop` with `HoverDecision`, `DropDecision`, `DropRead` and `FileSeamCall { None, Over, Leave }`. They decide the effect,
  what the drop reads and the one call made into the file-drop seam, and they are tested on Linux against an exhaustive oracle
  table (kind × effect mask × text-acceptable flag).
- `Win32FileDropTarget.{h,cpp}`: the sink gains `Text(std::string, bool truncatedAtSource)` and `TextBlocked()` (unset members keep
  today's behaviour: a text drop is refused). `ClassifyOffer` asks `QueryGetData` for `CF_HDROP`, `UniformResourceLocatorW`, then
  `CF_UNICODETEXT` at enter and **again at the drop**; the hover and drop go through `DecideHover` / `DecideDrop`; `TakeText` does
  the one `GetData`; `kind_` and `overPosted_` carry the hover state; effect bits are tied to droptext's by a `static_assert`.
  `UniformResourceLocatorW` is registered lazily in a function-local static and a failed registration counts as "not offered".
- `StandaloneBoot_detail.cpp` (`InstallFileDrop`): `sink.Text = PostLinkTextDrop`, `sink.TextBlocked = !LinkTextDropAcceptable() ||
  LinkTextPending()`. `docs/CONTEXT.md` (*link gesture*) names the drag.
- Tests: `DroppedTextPure.test.cpp` (the oracle table and `ChooseTextFormat`), `Win32FileDropTarget.test.cpp` (the fake data object
  serves a block per offered format and refuses `GetData` for what its `QueryGetData` refuses; fourteen new text-drop cases, the S0
  characterization cases replaced by their new-behaviour equivalents, and the ten S6b cases unchanged).

**Verification.** Linux: `SmatchetTsanTests` 2,209 cases passed (18 in `DroppedTextPure`); `posix-core-check` links. The two Windows
files compile cleanly against the MinGW Windows headers (`-fsyntax-only -Wall -Wextra`, negative control confirmed); Wine aborted
at startup in the authoring container, so the Windows doctests were first run by CI: the full rig passed (5,356 cases) on the final
head, and the S0 characterization cases passed against the unchanged target on the S1 head. Reviews: pre-implementation round 1
(10 findings, all `fix`), `code-review` of S0 (2), S1 (3), S2+S3 (4) and the pending-text change (1 Low), `security-review` of the
branch diff (3 Lows), post-implementation round 1 (5, below). **Manual QA was not run** (acceptance A12): see Spawned work.

## Key decisions & reasons

- **Pure decisions, thin COM shell.** The Windows code could not be built or run where it was authored, so every branch that can
  be a function is one: what a hover or drop answers and which seam call it makes live in `droptext` and are tested on Linux; the
  Windows doctests pin only the COM plumbing. The seam call is part of the decision (`FileSeamCall`) so the table reaches the rule
  "a text drop never touches the file-drop seam" (pre-review R4).
- **Classify again at the drop.** Today's drop ignored the cached hover kind and three S6b cases call `Drop` with no enter, so
  the kind is recomputed from the data object at the drop (`QueryGetData` only, no data read) (pre-review R1). The one deliberate
  change at the file path's edge: an object offering none of the three formats is no longer asked for `CF_HDROP` (A8). A
  hover posted for files is still ended with a `Leave` when the drop turns out to be text (`overPosted_`; S1 review).
- **Effect before any read.** The decision chooses the effect first: a source that allows only move gets none and is not read
  (pre-review R3); the answer is copy, else link, never move (a move answer lets the source delete what was dragged).
- **The decoder gets the real block size.** `DecodeUtf16TextBlock` reads at most its own cap but only judges the cap, a surrogate
  pair the cap cut and truncation when it sees the full size; passing a pre-capped size would refuse a text a pair straddled and
  flag a short NUL-terminated URL in an oversized block as truncated (pre-review R2). `truncatedAtSource` is the decoder's flag alone.
- **Only three formats are ever asked for or read:** never `CF_TEXT`, the ANSI URL form, `HTML Format`, `FileGroupDescriptorW` or
  `text/x-moz-url`. Logs carry byte counts and the medium type, never the text. One `GetData`, `TYMED_HGLOBAL` and a non-null handle
  required, `GlobalSize` 0 refuses, the medium is released on every path, no exception crosses COM.
- **`TextBlocked` is the host's call, evaluated at enter, over and drop** so the cursor and the drop agree, and it also refuses while
  a text is pending in the one-slot (the slot keeps the first text; security review). No `Blocked` member for files: file drops
  post into a queue that is safe at any time, so adding it would only change S6b's behaviour.
- **P9 of item 02 is superseded:** S6b takes the first 256 files (`truncateExtra`) and the shared parser reads UTF-16 lists only,
  so neither the "refuse over 256 files" nor the old-form rule was carried; this item changes neither.
- **Slice order.** Characterization first (S0: the fake learns the text offers, two cases pin today's text-only hover and drop),
  pushed before any product commit so the Windows lane ran it against the unchanged target; S1 (Linux) ran while it did.
- **A fake data object must refuse in `GetData` what its `QueryGetData` refuses** (S0 review), and only `TYMED_HGLOBAL` and
  `TYMED_GDI` are safe to fake with a counting `pUnkForRelease`: for `TYMED_ISTREAM` `ReleaseStgMedium` releases `pstm` whatever
  `pUnkForRelease` holds, so a stream variant would have crashed the Windows run (S2 review, High).
- **Post-implementation round: this summary holds its only record.** The round ran on the **merged** commit `a28e74d`, after the
  squash-merge (the user asked for the merge directly), as one solo `claude-opus` leg. Its review and resolution files were written
  during the close and never committed on their own, so the five dispositions in the bullet below are the whole record. The round
  therefore reviewed the shipped code but did not gate the merge.
- **Accepted: a drag source that hangs freezes the UI thread.** `GetData` at the drop (and, now, `QueryGetData` at enter and at the
  drop) is a call into another process on the UI thread. It was accepted for files in S6b and is accepted here on the same
  reasoning: a browser hands a link over from memory, and a hostile native process at the same integrity level has stronger means.
  The `est-latency:` comment and the slow-source log on `GetData` are kept; IDEA-10 would time the `QueryGetData` calls too. A drag
  from an elevated browser onto this (non-elevated) window is refused by Windows before the target runs; paste still works there.
- **Review conclusions (binding dispositions).** Pre round 1: all ten findings `fix` (R1 classify at the drop, R2 decoder size, R3 move-only
  not read, R4 seam call in the decision, R5 an S0 characterization slice, R6 S6b cases left unchanged, R7 the consent dialog as the
  QA's modal, R8 an observable step 6, R9 two A6 variants, R10 P9 recorded). Post round 1: R1 manual QA not run → deferred to a
  `categories/test/` entry; R2 the A8 test does not model `CF_TEXT` / `HTML Format` and R4 an S6b test title now contradicts the
  text rules → deferred (BL-04); R3 the lazy format registration → accepted and recorded above; R5 the PR body's finding count and
  an unticked box → accepted (the counts above are the real ones). Security review: no Critical, High or Medium; the three Lows —
  a pending text refuses the drop (fixed), the extra `QueryGetData` calls (IDEA-10), a one-frame-old modal flag of item 02's seam
  (IDEA-11). Every round ran on the authoring harness, so there is no independent score (presence-only acks).
- **A plan-lock overlap held one sentence back.** `docs/guides/keyboard-shortcuts.md` was locked by `grid-undo-claims-ctrl-z`; the
  push gate refused the overlap, the item did not reuse item 02's push override, and the sentence became DEF-07.
- **CodeRabbit waiver.** The repository is under CodeRabbit's star threshold, so the `CR findings` status is red until waived; the
  `cr-out-of-band` and `cr-disposition:cr-auto-review-disabled` labels were applied on the user's yes, and a Test-delta gate run
  cancelled by the label-triggered workflows was re-run once.

## Spawned work

- Deferred: [DEF-07](../DEFERRED.md) the dragging sentence in the keyboard guide (trigger: the lock on that file is released);
  [DEF-05](../DEFERRED.md) (an in-process `DoDragDrop` source for the Windows UI lane) is now ready, its prerequisite shipped here.
  DEF-02 (retired): the Windows link drag, resolved by this item.
- Backlog: [BL-04](../BACKLOG.md) tidy the Windows drop-target tests (rename one S6b case, offer `CF_TEXT` / `HTML Format` in the
  fake).
- Ideas: [IDEA-10](../IDEAS.md) time `ClassifyOffer` or reuse the enter's classification; [IDEA-11](../IDEAS.md) re-check
  `AnyModalDialogOpen()` in `StartGesture`.
- Manual-QA residue: `docs/self-improvement/categories/test/2026-12-17-windows-link-drag-manual-qa-not-run.md` (the real drag from
  Chrome, Edge and Firefox, and what it settles); automation of a real drag stays in
  `docs/self-improvement/categories/tooling/2026-12-11-native-drag-drop-ui-lane.md` (now with a text variant).
- Bugs: none.
