# 03-windows-link-drag — Review resolution (round 1, pre)

Addresser: the authoring session (harness `claude`). Round 1 had one leg, `claude-opus` (`4-review-1-claude-opus.md`, 10
findings); the other harnesses' CLIs are not installed here. Every finding was checked against the current code and artifacts.

## R1 — The kind cached at `DragEnter` breaks A11 or A8, and `Drop` needs edits the plan denied
- **Raised by:** 4-review-1-claude-opus §1
- **Disposition:** fix
- **Resolution:** Verified: today's `Drop` ignores `hasFiles_` and three S6b cases call it with no enter. Design C2 now
  recomputes the kind at the drop with `ClassifyOffer(data)` and names the `Drop` edits (kind dispatch, decision-driven end
  leave); spec B1.6 states it and that an object offering none of the three formats reads nothing (the one deliberate change
  at the file path's edge, A8); plan item 4 lists the edits instead of "not edited".

## R2 — Capping the size before the decoder breaks its cap handling
- **Raised by:** 4-review-1-claude-opus §2
- **Disposition:** fix
- **Resolution:** Verified in `DroppedTextPure.cpp:105-117`: truncation and the cut-surrogate rule need the real size. Design
  C2 passes the real `GlobalSize` and uses the decoder's `outTruncated` alone; spec B3.3 and A7 add the straddling-pair and
  NUL-terminated-URL-in-oversized-block cases; the two Windows cases are in plan § Verification.

## R3 — A move-only text drop is read and posted
- **Raised by:** 4-review-1-claude-opus §3
- **Disposition:** fix
- **Resolution:** `DecideDrop` chooses the effect before any read (design C1); spec B3.2 and A5 say a source allowing neither
  copy nor link is not read at the drop; plan case `TextDrop_MoveOnlySource_ReadsNothing_AnswersNone`.

## R4 — `HoverDecision` cannot separate "leave" from "nothing"
- **Raised by:** 4-review-1-claude-opus §4
- **Disposition:** fix
- **Resolution:** Design C1 replaces `PostFileHover` with `FileSeamCall { None, Over, Leave }` on both `HoverDecision` and a
  new `DropDecision` (`DecideDrop`), so the Linux table reaches the seam-call rules; plan items 1–2 and interface contracts
  updated.

## R5 — No test-first mapping or characterization slice
- **Raised by:** 4-review-1-claude-opus §5
- **Disposition:** fix
- **Resolution:** Plan gains slice S0 (item 0): extend `FakeDataObject` with offered formats and per-format blocks, add
  characterization cases for the three unpinned behaviours, push first and read the Windows lane before S1; the PR body
  carries `test-first: characterization <sha> — …`.

## R6 — Plan item 5 split an S6b case that A11 says passes unchanged
- **Raised by:** 4-review-1-claude-opus §6
- **Disposition:** fix
- **Resolution:** Verified: the S6b case's "text" object only sets `OffersFiles = false`, a none-kind object. Plan item 5 now
  leaves every S6b case as it is and puts the text hover expectations in new cases; the `FakeDataObject` extension is S0 work.

## R7 — QA step 4's "any dialog" does not always block a drop
- **Raised by:** 4-review-1-claude-opus §7
- **Disposition:** fix
- **Resolution:** Verified: `AnyModalDialogOpen()` is the popup-modal test. Plan § QA step 4 now uses the **Open Jira links**
  consent dialog (which also exercises design trust item 8); spec A12 says "consent dialog".

## R8 — QA step 6 cannot be reached and has no observable
- **Raised by:** 4-review-1-claude-opus §8
- **Disposition:** fix
- **Resolution:** Verified: no `FileDropZone(` caller in `Source/` outside its own TU. Step 6 now drags a `.md` (opens in the
  Plan Docs viewer) and a `.png` ("File not opened").

## R9 — One A6 case had no test
- **Raised by:** 4-review-1-claude-opus §9
- **Disposition:** fix
- **Resolution:** Plan § Verification names both variants (`GlobalSize` 0 as the empty block, a first-unit NUL as no text).

## R10 — P9 of item 02's C8 dropped without a word
- **Raised by:** 4-review-1-claude-opus §10
- **Disposition:** fix
- **Resolution:** Design § Risks records that S6b's take-the-first-256 behaviour supersedes P9 and that the parser already
  refuses the pre-Unicode form; this item changes neither.

## Panel note

One leg ran, on the authoring harness; there is no independent sample. Round 1 is the only round so far. The changes touch
the same three artifacts and add one plan slice (S0), so the cascade is spec → design → plan, done above.
