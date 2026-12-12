# 02 · Open dragged or pasted Jira links as a view — Post-implementation review (pass 2)

Against `1-specification.md`, `2-design.md` and `3-plan.md`, at `b2d1a3e` (the implementation
`a1547a3`..`b2d1a3e`, with the round-1 fixes `f5d25aa`, `b2d0ee2`, `0b8e5db`, `6b60039`, `b2d1a3e`).

Nothing actionable: no finding clears the bar in this pass.

Scope read (read-only, code inspection only; no builds or test runs):

- `JiraLinkGesturePure` (parser caps, authority grammar, `PlanGesture` table vs spec P1/P2/P10,
  B2), `DroppedTextPure::SplitDroppedEntries` (the R2 reserve byte and closing newline) and
  `PostFileDrop`'s URL/file split (A3).
- `SmatchetLinkGestureUi.cpp`: stage machine, re-plan against the live configuration at commit,
  `KnownSiteDomain`'s host-lookup cross-check, the 0.25 s Add-site arm, Cancel-on-outside-close,
  the RenderPre paste hook (`WantTextInput` + modal check), and the call order in `SmatchetUI::Draw`
  (the view add runs in the top-of-Draw latch block, per the Ui `ViewState` resize rule).
- `Views::AddOrFindInBucket` / `addOrReuseLinkView` (reuse by exact JQL, `HideParents` forced off).
- The first-fetch watch (`ResolveFirstFetch`, baseline on first poll) and the recycled-pane-id
  reset (`resetLeftoverPaneContext_`, `PaneKickCapture::LastSessionRequestId`): the cancelled
  session's queued batches are cleared by `DiscardSupersededSessionIfNeeded` before any drain, and
  work captured for the closed pane (row saves via `liveContextForTarget_`, catalog results via
  `DecidePaneCatalogApply`) is dropped or re-fetched by the generation move rather than wedged.
- `Spawned.md`: the recycled-id bug for "+" / `pane.add`, the in-flight-write redirect on a site
  switch, the five unwritten bucket-E cases and the Windows follow-up are all recorded.

## Verdict

```json
{"criteria": {"task_satisfaction": 0.85, "correctness": 0.85, "evidence_quality": 0.75,
  "regression_risk": 0.8, "security": 0.9, "project_invariants": 0.9,
  "scope_discipline": 0.9, "verification_completeness": 0.7},
 "confidence": 0.65, "hard_veto": false, "veto_reason": ""}
```
