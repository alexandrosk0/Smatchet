# 02 · Open dragged or pasted Jira links as a view — Post-implementation review (pass 1)

Against `1-specification.md`, `2-design.md` and `3-plan.md`, for the implementation commits
`a1547a3` (S1–S4) and `e3794b3` (S5, S8) on `claude/jira-link-drop-paste-view`. Read-only pass:
code inspection only, no build or test run.

## Findings

### 1. [P3] A drop cut at the 64 KiB cap drops its last complete link and calls it "not a Jira link" — disposition: **fix**

`Source/Core/src/DroppedTextPure.cpp:139-146` → `Source/Core/src/Ui/SmatchetFileDrop.cpp:60-62` →
`Source/Core/src/Tracker/JiraLinkGesturePure.cpp:388` (`reachesCut`).

`SplitDroppedEntries` stops on an **entry boundary**: the entry that would not fit is left out
whole, `Truncated` is set, and `LinkText` ends with the last entry that did fit. `PostFileDrop`
passes that flag on as `truncatedAtSource`. `ParseLinkText` cannot tell a boundary cut from a
mid-text cut. It sets `TextTruncated`, and because the last token ends exactly at `len`
(`end == len && out.TextTruncated`), it discards that token as cut and counts it in `NotJira`.

Scenario: on X11, drop a selection of http(s) URLs totalling more than 64 KiB (each entry is at
most 8192 bytes, so nine or more long `…/browse/KEY-n?…` links). The last link that fitted, which
is complete, is not opened. The result toast then says "1 link(s) were not Jira issue links" next
to "Only the first 64 KiB of the text was read". The first line is false, and spec B1.4 says
what was left out must be reported, never misreported.

The paste path is not affected: `CutToLimit` really does cut mid-text there, so dropping the
touching token is correct. The follow-up OLE decode cuts mid-text too.

Fix (smallest): in `SplitDroppedEntries`, keep one byte in reserve (cap the joined text at
`kMaxDroppedTextBytes - 1`) and end a truncated `LinkText` with `'\n'`, so the last entry no longer
touches the end. Or pass the split's cut to the slot as "cut on a boundary" and do not set
`truncatedAtSource` from it. Add a `DroppedTextPure` / `JiraLinkGesturePure` case: entries that
overflow the cap, where the last kept entry is a Jira link, must yield that link in `Links`.

## Checked and found sound

These are not findings. They are recorded so the addresser can see what this pass covered.

- **Trust decisions:**
  - `ParseHttpsAuthority` grammar, `IsAtlassianCloudAuthority`, and the `PlanGesture` decision
    table, including P2 extended and P10 `AmbiguousSite`.
  - Consent bound to the exact authority (`consentedAuthority`), with a re-plan at Commit.
  - `AddConsentedSite` is the only config write, and it runs after consent and after the drain.
  - The OpenOnActive live-`Domain` cross-check, which also catches an `ActiveIndex` misresolved by
    `FindByHost`'s port-less match.
  - `KnownSiteDomain`'s `FindByHost(row.Domain) == &row` guard.
  - No link-derived string other than the checked authority reaches config, a dialog, a toast or
    the log.
- **JQL:** keys enter only through `QuoteLiteral` inside literal quotes. `KeyInJqlBytes` matches
  `BuildKeyInJql`'s output exactly.
- **Frame order:**
  - Grid panes draw (and set `paneWindowFocusedThisFrame`) before `noteLinkGesturePasteChord`.
  - The RenderPre read of `WantTextInput` gives the right answer for both the code editor and
    `InputText`. The code editor writes it in the same frame, even when read-only. `InputText` is
    one frame behind, which no realistic chord sequence exposes.
  - `IsKeyChordPressed` uses `ImGuiKeyOwner_Any`, and the grid does not claim `V`.
  - A grid with no selection treats Ctrl+V as a silent no-op (`RunPaste` with no cell).
- **Ordering at the end of the frame:** guarded switch, then `ApplyPaneAddAndCloseRequests`, then
  the seed with the post-switch `cfg`, then the watches. `Views::Save` copies the slice into
  `Disk` before `ResolveNewPaneView` reads `GetDiskBackends()`.
- **First-fetch watch:**
  - `sessionQuery_` is the view's `Jql` verbatim, so `ResolveFirstFetch`'s query match can resolve.
  - `CachedTicket::id` is the Jira key, so `CountKeysInPane` is meaningful.
- **Retry and failure paths:**
  - A site added on a failed attempt is re-planned as a known site and reported on give-up.
  - A dropped switch ends with the pending-writes message.
  - Dialog Cancel closes its popup (`ConfirmFooter`).
- **Spawned work:** the Windows follow-up, the five unwritten bucket-E cases and the in-flight-write
  site-switch bug have all reached `Spawned.md`.

## Residual verification gap (no disposition; already recorded)

The 30-case bucket-E group, `ViewsAddOrFindInBucket.test.cpp` under the real rig, and the
Windows/DX12 builds were never run by the author (plan § Verification (actual)). Windows CI is the
check of record for them. Until it is green, A1–A4, A8, A9, A12 and A13 are proven only by unit
tests and by reading the code.

## Verdict

```json
{"criteria": {"task_satisfaction": 0.88, "correctness": 0.86, "evidence_quality": 0.75,
  "regression_risk": 0.85, "security": 0.92, "project_invariants": 0.9,
  "scope_discipline": 0.9, "verification_completeness": 0.6},
 "confidence": 0.7, "hard_veto": false, "veto_reason": ""}
```
