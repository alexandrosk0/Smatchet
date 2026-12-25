# Agent self-improvement — applied (archive partition 2026-10)

> Rotated slice of [`applied.md`](applied.md) (see its header for format /
> categories / workflow). Entries whose original surface date falls in
> 2026-10, sorted latest first. Append-only via
> `agents/scripts/core/rotate-applied-md.sh`; do not file new work here.
>
> **Deleted-runtime banner (2026-05-21)** — entries below that reference the
> agentic-flow C++ runtime (`AgenticHandoffController`, `AgenticTriageController`,
> `AgentProposalStore`, `ClaudeCodeLocalRunner`, `PrCommentWatcher`,
> `PrCheckRunWatcher`, `HarnessRunState`, `CoderabbitCommentClassifier`,
> `CiFailureClassifier`, the `dispatch_source` enum, the sentinel-file protocol,
> `agent/<proposalId>` worktrees, the `coderabbit-react-loop` design,
> `agents/handoff-implementer.md`, `agents/pr-iterator.md`) refer to code
> removed 2026-05-21 (v1 PR1 of `../../plans/shipped/github-tracker-backend.md`,
> merge sha `b1d241bc`). Preserved as historical record of what was tried.

<!-- Latest first. Appended by rotate-applied-md.sh only. -->

- 2026-10-06 · agent-surface flip review · [debt] · P3 — two command help strings still name `agents/scripts/core/dump-triage.sh` at the host root

Details:
After the flip the dump triage script lives in the `agent-layer/` mount, so it is at
`agent-layer/agents/scripts/core/dump-triage.sh` from the host root. Two help strings in
`Source/Core/src/Commands/Builtin/BuiltinCommands_Debug.cpp` (`debug.thread_dump`'s note and
`debug.dump_self`'s description) still give the old path, and so does a comment in
`Source/Core/include/Diagnostics/SelfDump.h`. `docs/guides/cli.md` already names the new one. The flip
PR kept product C++ out of its diff, because any `Source/Core/` change trips the test-delta gate.

Concrete next action:
- Change both strings and the `SelfDump.h` comment to `agent-layer/agents/scripts/core/dump-triage.sh`.
  In `tests/Commands/BuiltinCommandsDispatch.test.cpp`, the `debug.dump_self` case already looks the
  command up; add a check that its `Description` names the new path. That test satisfies the test-delta
  gate, so no override label is needed.

Resolution: both help strings and the `SelfDump.h` comment name `agent-layer/agents/scripts/core/dump-triage.sh`;
`tests/Commands/BuiltinCommandsDispatch.test.cpp` pins the path in both.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-10-06 · orchestrator · [test] · P3 — Field-catalog race tests never run under TSan, and the failure handler's lock re-checks have no injection seam

  `tests/Core/AppControllerFieldCatalog.posix.test.cpp` drives the real `AppController` catalog paths
  (refresh supersede, the grid's latched catalog apply, pane kind and site matching). It links only into
  `SmatchetCommandsTests`, because only the posix-core-check archive provides a headless `AppController`.
  `SmatchetTsanTests` runs other catalog cases, but none of these, so the TSan lane never exercises
  `RefreshFieldCatalog` racing `SetFieldCatalog`.

  Separately, `HandleFieldCatalogErrorInto` (`Source/Core/src/AppController_CatalogAndFieldEdit.cpp`) loads
  the offline snapshot unlocked, then re-checks under the catalog mutex:
  - the write guard;
  - whether the catalog is still empty;
  - the banner decision on the live catalog.

  No test can land a write inside that window. The "superseded failure" case is caught earlier by the
  caller's own pre-check, so reverting the in-handler checks leaves every test green (adversarial review
  of the backlog sweep, round 4).

  The grid's own catalog apply now runs through `AppController::ApplyGridFieldCatalogResult` (#2359), which
  the posix test drives directly: the latched pane, the fetch's configuration and project, and an offline
  failure after a clear restoring that project's snapshot. Only the UI glue around it (`SmatchetUI.cpp`'s
  `fieldCatalogFuture` handling and `StartFieldCatalogFetchAsync`'s worker) stays unlinked. The old two-call
  path (`SetCurrentCatalogProject` then `SetFieldCatalog`) is gone.

  Concrete next actions:
  1. Give the TSan rig a headless `AppController` (link the posix-core-check archive, or a reduced one) and
     add `AppControllerFieldCatalog.posix.test.cpp` to it.
  2. Done (#2359): the grid's result apply is `AppController::ApplyGridFieldCatalogResult`, and
     `AppControllerFieldCatalog.posix.test.cpp` tests clear, then a failed result for FOO, then FOO's
     snapshot restored.
  3. Done 2026-12-22, no seam needed: the snapshot read runs on a queue now, so `AppControllerFieldCatalog.posix.test.cpp`
     applies a live catalog after the failure queued its restore and before the restore lands. The live catalog stays
     and the banner is decided on it; dropping the "still empty" check in `FinishCatalogError` makes the test fail.

  Left: action 1, the TSan rig.

  Status: applied (2026-12-22)
  Last-reviewed: 2026-12-22

  Applied 2026-12-22. Action 1: `cmake --preset posix-core-check -DSMATCHET_BUILD_TESTS=ON -DSMATCHET_SANITIZER=tsan` now builds `SmatchetCommandsTests` with ThreadSanitizer, and the nightly TSan workflow runs its field-catalog cases in a job of their own. On Linux the 74 cases ran with no race reported; with the catalog mutex removed from the apply, the same run reports data races and use-after-free.

# `postmortem-owed.sh`'s batched GraphQL fetch times out at the default window, and the failure reads as "last 20 merges clean"

- **Category**: tooling
- **Priority**: P1
- **Date**: 2026-10-04
- **Observed on**: PR #2286 (merged 2026-10-04T01:59:46Z past a red `Bucket-E UI tests (Mesa headless GL)`). PR #2280 (merged with `Plan-lock gate` red under `plan-lock-out-of-band`) was hidden by the same blind spot. Reproduced from worktree `gracious-kilby-73a454` at `c9479274d`, which is the `origin/develop` tip on 2026-10-04.
- **Status**: open

## What happened

At SessionStart, `postmortem-owed.sh --list` printed `postmortem-owed: no gate escapes owed a postmortem (last 20 merges clean).` and the `--nudge` hook stayed silent. Both were wrong: #2286 had merged past a red check earlier the same day.

Trigger 1+2 reads every merged PR's checks in a single batched call (the `gh pr list --state merged --limit "$FETCH_N" --json …statusCheckRollup` read into `ROWS` in `agent-layer/agents/scripts/core/postmortem-owed.sh`):

```bash
done < <(gh pr list --repo "$REPO" --base develop --state merged --limit "$FETCH_N" \
            --json number,labels,mergedAt,mergeCommit,statusCheckRollup --jq "$JQ_ROWS" 2>/dev/null \
            | tr -d '\r' || true)
```

`FETCH_N` defaults to `SCAN_N * 3` = 60 (the `FETCH_N=` assignment). Each develop PR now carries about 52 check runs, and at `--limit 60` the GraphQL query returns `HTTP 504: 504 Gateway Timeout (https://api.github.com/graphql)`. That reproduced 3 times out of 3 on 2026-10-04. `--limit 20`, `30` and `40` all succeed.

`2>/dev/null` drops the error and `|| true` drops the exit code, so `ROWS` stays empty. With no rows, every trigger-1/2 check is skipped. The script then reaches the success branch (the `merges clean` echo) and reports the 20-merge window as clean, even though it read 0 merges.

With the fetch inside the timeout, the same script on the same tree reports both owed escapes:

```text
$ POSTMORTEM_FETCH_N=30 bash agent-layer/agents/scripts/core/postmortem-owed.sh --list
postmortem owed: PR #2280 — red-check: Plan-lock gate; override: plan-lock-out-of-band
postmortem owed: PR #2286 — red-check: Bucket-E UI tests (Mesa headless GL)
```

## Why it matters

This script is the post-merge safety net for every merge path that skips the poller (see the companion entry, [`2026-10-04-native-auto-merge-merges-past-a-red-non-required-check.md`](infra/2026-10-04-native-auto-merge-merges-past-a-red-non-required-check.md)). When it fails, it says "clean", which is the one output that tells the reader nothing needs doing. Its header calls the default modes advisory and fail-open when `gh` is missing. But a missing `gh` prints a "skipped (advisory)" notice (the two `skipped (advisory)` echoes near the top of the script). A failed fetch prints a clean bill of health instead. The silence grows as rollups grow, so every new check context added to develop moves the detector further past the timeout. Nothing in the window was ever going to be caught.

## Concrete next action

1. **Fail loud, not clean.** Keep the fetch's exit status and stderr. If the fetch fails, or returns zero rows when the window should contain merges, print `postmortem-owed: merged-PR fetch failed (<first stderr line>) — window NOT scanned`. Print it on stderr in `--list` and `--nudge`, and exit non-zero in `--blocking`. Never fall through to the "merges clean" line. The `merges clean` echo should only be reachable when `${#ROWS[@]} -gt 0`.
2. **Fit the fetch under the timeout.** Page the window in chunks of at most 20, either with `gh api graphql --paginate` and `first: 20`, or with a loop of 20-PR `gh pr list --search "merged:<…"` calls. Alternatively, drop `statusCheckRollup` from the batch and read check runs per PR over REST (`commits/{sha}/check-runs`) only for the `SCAN_N` merges kept. Either way the cost scales with checks per PR, not the window size.
3. **Bats regression.** Run with a stub `gh` on `PATH` that exits 1 with `HTTP 504` for `pr list`. Assert the output does **not** contain `merges clean` and does contain `NOT scanned`. Also assert `--blocking` exits non-zero.

**Enumerator + replay**: the enumerator is the `gh pr list --state merged --limit $FETCH_N` row set (`ROWS`). Replayed on 2026-10-04 at the default `FETCH_N=60`, the call 504s and `ROWS` is empty, so action 1 prints `window NOT scanned` instead of `clean`. With action 2's 20-row chunks, the first chunk contains #2286 with `Bucket-E UI tests (Mesa headless GL)` as its curated red check, and it is flagged. That is the `POSTMORTEM_FETCH_N=30` output above.

Triggered-follow-up: when=pr-count:base=develop;since=2026-10-04;n=10; action=re-run postmortem-owed.sh --list at the default window and confirm it either scans or says NOT scanned, never a false clean; baseline=HTTP 504 at --limit 60 (3/3) and a false "last 20 merges clean" hiding #2280 + #2286, 2026-10-04; fired=2026-10-18
Follow-up check (2026-10-18): verified in code, live run not possible here. The 8 `fetch:` cases in the layer's `tests/bats/postmortem_owed.bats` pass: a 504 on every attempt, a non-transient failure and zero rows all print NOT scanned and never the clean line, and `--blocking` exits non-zero. A live `--list` in a cloud session had no gh auth and printed its advisory skip.
  Resolution: applied 2026-10-05 (backlog-sweep-2026-10, PR #2296) — postmortem-owed.sh keeps the fetch's rc + first stderr line, retries a 5xx/timeout at a halved --limit (60→30→15), prints 'merged-PR fetch failed (…) — window NOT scanned' and exits 3 under --blocking; the clean line is reachable only when rows were read and reports the real count. Not done (optional): ≤20-per-page chunking, so a degraded retry scans fewer merges.
  Status: applied (2026-10-04)

- 2026-10-04 · orchestrator (backlog-sweep-2026-10) · [debt] · P2 — a non-focused grid pane resolves display values through the FOCUSED pane's backend reader
  Details: residue split out of the archived 2026-06-08 "per-pane catalog VALUE-read routing" entry (now in applied.md). Per-pane catalog population and value routing shipped (`ChoosePaneCatalogSource` + `resolvePaneCatalog`, `populatePaneCatalogAfterSync_` in `Source/Core/src/AppController_PaneCatalog.cpp`), but backend `Reader().ResolveDisplayValue` stays focused-backend-routed — the only tracking is the comment at `Source/Core/src/Ui/SmatchetGridPaneWindows_detail.cpp:203-206` ("remains focused-backend-routed (separate follow-up)"). With two panes on different trackers, a value the catalog cannot render (user / option ids resolved by the reader) would be looked up against the wrong backend.
  Concrete next action: confirm whether it is user-observable (two panes, different backends, a reader-resolved field visible in the unfocused pane). If it is, file a GitHub Issue per ADR-0014 and delete this entry; if not, route the reader per pane alongside the catalog.
  Resolution: Fixed: a grid cell asks the tracker of the pane that draws it for the text of a value
  (`ResolveDrawingPaneDisplayValue`), so an unfocused Plane pane beside a Jira one shows names, not ids. Pinned by
  the bucket-E case `DurationInlineEdit/DisplayValueFollowsTheDrawingPane`.
  Status: applied (2026-12-22; was: open)
  Last-reviewed: 2026-12-22

- 2026-10-03 · deviation renewal (markers expiring 2026-12-31) · [debt] · P3 — the HTML and ADF Markdown engines each keep their own copy of the image-span and text-skip logic

Details:
md4c reports an image's alt text as ordinary text events between the image span's enter and leave
callbacks, so both engines collect it instead of emitting it. `MarkdownToHtml.cpp` and
`MarkdownToAdf.cpp` each repeat that logic:
- the `MD_SPAN_IMG` enter (push the src, raise the depth, clear the alt buffer);
- the leave tail (pop the src, clear the alt, lower the depth);
- the text-callback preamble (skip NUL chars, skip and log once on raw HTML under `MD_FLAG_NOHTML`,
  route text inside an image span into the alt buffer).

`dup_audit.py` reports these as clones, exempted by three markers in `MarkdownToHtml.cpp`. The markers
used to say that folding would couple two independent engines. It would not: both engines already
share `MarkdownConvert_Internal.h`, which holds their builder structs and `MdAttrToString`.

Concrete next action:
In `MarkdownConvert_Internal.h`:
- Add a `MdImageSpan` struct (depth, alt, src stack) and give both builders one in place of
  `imgSpanDepth` / `imgAltBuf` / `imgAltAccum` / `imgSrcStack`.
- Add inline helpers to enter an image span, pop its src, leave it, and absorb alt text, plus one for
  the NUL/raw-HTML skip that takes the engine name for its debug log.

Then move both engines onto the helpers and run the MarkdownConvert tests. Delete the three exemptions
(`revisit=2027-08-31`).

Applied 2026-10-03:
- Both builders now derive from `MdEngineState` (code-block depth, `MdImageSpan`, raw-HTML log flag).
- The engines call `EnterImageSpan` / `PopImageSrc` / `LeaveImageSpan`, `MdLinkHref` and
  `ConsumeNonEmittedMdText`, all in `MarkdownConvert_Internal.h`. Text events also build their string
  only after the line-break early returns.
- The three dated exemptions are gone. One `revisit=never` marker remains for the md4c callback
  skeleton (the end of the span switch and the start of the text callback), which both engines
  implement in the same order.
- A differential run of 16 image cases gives byte-identical HTML and ADF before and after. New
  `MarkdownToHtml: images` goldens pin the correct cases.
- The run also exposed three pre-existing alt-text bugs, filed as alexandrosk0/Smatchet#2284: empty
  `<em></em>` before an image, double-escaped entities, and nested images.

Status: applied
Last-reviewed: 2026-10-03

- 2026-10-03 · deviation renewal (markers expiring 2026-12-31) · [debt] · P3 — the AI provider clients each keep their own copy of the URL helpers and the chat messages build

Details:
`AnthropicClient.cpp`, `OllamaClient.cpp` and `OpenAiClient.cpp` each define the same anonymous-namespace
`JoinUrl` and a `ResolveBaseUrl` that differs only in its default base URL; OpenAI's also trims a
trailing `/v1`. Ollama and OpenAI also build the chat `messages` array the same way: an optional leading
`{role: system}` entry, then one entry per `History` item. `dup_audit.py` reports these as clones,
exempted by two markers in `OllamaClient.cpp` (`revisit=2027-05-31`). The same three files carry further
grandfathered, unmarked clones in their reachability probes and streaming loops.

The markers used to say that sharing these would couple independent provider adapters. It would not:
the three clients already share `AiErrorRedact.h` (`smatchet::ai::pure`) and `AiWireIntrospect.h`, and
the helpers are pure string and JSON work with no provider policy in them.

The per-provider wire-introspection wrappers (`<Provider>BuildChatBodyJson` / `<Provider>ResolveChatUrl`)
are not part of this. Each has to live in its own TU to reach that TU's anonymous-namespace builders, so
their markers are `revisit=never`.

Concrete next action:
- Add a pure header next to `AiErrorRedact.h` with `JoinUrl(base, path)`,
  `ResolveBaseUrlOr(cfg, defaultBase)` and `AppendChatMessages(json& messages, systemPrompt, history)`.
- Move the three clients onto it, keeping OpenAI's `/v1` trim at its call site.
- Cover the helpers with a bucket-A test, and keep the existing `ai.dump-request` wire tests green.
- Delete the two `OllamaClient.cpp` exemptions.

Resolution: applied 2026-10-06 (backlog-sweep-2026-10, PR #2296) — header-only Source/Core/include/AiWirePure.h (smatchet::ai::pure) holds JoinUrl (exactly one '/' between base and path), ResolveBaseUrlOr (trailing '/' trimmed; a configured malformed base never falls back to the default host), BuildChatMessages (system + history: Ollama, OpenAI) and BuildHistoryMessages (Anthropic); the three clients use it, OpenAI's /v1 trim stays at its call site, both OllamaClient duplication markers are gone. Request URLs are identical before/after across 55 base×endpoint cases except bases ending in '//', which now join correctly; wire bodies byte-identical. Covered by tests/Core/AiWirePure.test.cpp.
Status: applied (2026-10-06; was: open)
Last-reviewed: 2026-10-06

- 2026-10-01 · deviation renewal (markers expiring 2026-11-30 / 12-01) · [debt] · P3 — Three window-layout repair helpers duplicate one dock-repair shape

Details:
`SmatchetUI::repairTopLevelWindow` (`Source/Core/src/Ui/SmatchetUI_Layout.cpp`),
`RepairMcpWindowLayout` (`Source/Core/src/Ui/SmatchetMcpServerUi.cpp`) and `RepairLuaWindowLayout`
(`Source/Plugins/LuaConsole/LuaConsolePlugin.cpp`) all do the same thing after `Begin`:

- return early when the window is docked or expanded;
- arm the re-dock latch (`pendingReDockWindows`) unless the mouse is down or just released;
- snap a too-small or off-screen floating window back to a default rect.

They differ in data: the layout key, the minimum size, the size they grow to, and the fallback
position. `repairTopLevelWindow` also differs in control flow: it arms the latch only when
`EnsureDockSlotAlive(DefaultDockSlotForLayoutKey(key))` finds a live slot, and then returns without
snapping the rect (it snaps only when no live slot exists). The MCP and Lua helpers arm with no
slot check and still snap in the same frame. `PrepareMcpWindowLayout` and `PrepareLuaWindowLayout`
repeat the same pairing before `Begin`. Three duplication markers exempt the clone today:
`LuaConsolePlugin.cpp` inside `RepairLuaWindowLayout`, and `SmatchetMcpServerUi.cpp` above
`ClampMcpWindowPos` and in `PrepareMcpWindowLayout` (all revisit 2027-03-31).

Merging them is not a mechanical refactor. The MCP repair also fires during a layout reset
(`layoutForceDefaultsFrames`) while the Lua one does not, and each window grows to a different
size. A shared helper changes window geometry unless those differences become parameters. The Lua
console is a plugin TU, but it already includes Core's `SmatchetWindowExpand.h`,
`SmatchetDockNodeIds.h` and `SmatchetUiSession.h`, so a shared helper adds no new layer edge.

Concrete next action:
Add one helper next to `repairTopLevelWindow` that takes a small spec (layout key, minimum size,
grow-to size, fallback rect, whether layout reset forces the rect, and whether the arm is gated on a
live dock slot and returns without snapping) and use it from the three call sites, keeping each
window's current numbers and control flow. Cover it with the bucket-E window-layout tests
(`tests/ui/window_expand.test.cpp`, the dock-slot tests) and check the MCP and Lua windows in the
bucket-C captures. Then remove all three duplication markers.

Resolution: `SmatchetToolWindowLayout::Prepare` / `Repair` (`Ui/SmatchetToolWindowLayout.h`) take a small spec and
serve the MCP and Lua windows, each with its own numbers; the three duplication markers are gone.
`repairTopLevelWindow` stays separate: its rect rule comes from a table of windows and it returns without snapping,
so sharing it would couple two different rules. Covered by `WindowExpand/FloatedToolWindowReturnsToBottomPanel`
(written against the old code first) and `ToolWindowLayout_FloatingRect`.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-10-03 · deviation renewal (markers expiring 2026-12-31) · [debt] · P3 — Jira and Plane collect streamed batches with the same three lambdas

Details:
The non-streaming entry points in `JiraIssueSearch.cpp` and `PlaneIssueSearch.cpp` (`FetchIssues` and the
change probe behind `FetchIssuesChangedSince`) all turn the streamed fetch back into one vector the same
way. Each declares a `results` vector, an `onBatch` lambda that move-appends each batch into it, and a
`shouldCancel` lambda that never cancels. It then calls the backend's streamed fetch and fills the same
out-params from the summary. `dup_audit.py` reports these as clones, exempted at
`JiraIssueSearch.cpp` (`FetchIssues`, the change probe) and `PlaneIssueSearch.cpp` (the change probe).

Concrete next action:
Add one `Tracker/` helper that runs a streamed fetch to completion and returns the tickets with its
summary. Take the fetch as a callable, so each backend still passes its own streamed implementation.
Move the three call sites onto it with their HTTP-fixture tests, then delete the three exemptions
(`revisit=2027-07-31`).

Resolution: `Tracker/StreamedFetchCollect.h` has `CollectStreamedTickets` and the `StreamedIssueReader` base, which
implements `FetchIssues` over `FetchIssuesStreamed`. `JiraClient` and `PlaneClient` derive from it, and their
changed-since probes use the collector. The role interface is unchanged.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-10-03 · deviation renewal (wrapped-marker sweep) · [debt] · P3 — two UI translation units sit well past the 1,200-line advisory ceiling

Details:
`Source/Core/src/Ui/SmatchetUI.cpp` (1,628 lines) and `Source/Core/src/Ui/SmatchetViewsDashboardUi.cpp`
(1,351 lines) are the only first-party TUs that silence `tu-line-ceiling` with a marker. Both markers used
to be wrapped across lines and carried slug revisits ("next dedicated SmatchetUI.cpp file-split pass",
"next touch of this file") that nothing enforced. The Views file has been touched by several PRs since
its marker said "next touch", and has grown from about 15 lines over the ceiling to 151. Both markers
are now one line with dated revisits (`SmatchetViewsDashboardUi.cpp` 2027-04-30, `SmatchetUI.cpp`
2027-06-30), so `deviation-overdue` brings them back.

Concrete next action:
- `SmatchetViewsDashboardUi.cpp`: move the view actions (`viewsApplyAndSync`, `viewsDiscardChanges`,
  `viewsActivateView`, `viewsRequestActivate`, `viewsCreateNewView`, `applyPendingViewCreate`,
  `applyPendingViewDelete`, `handleViewsDashboardShortcuts`) into a companion
  `SmatchetViewsDashboardUi_actions.cpp`. Keep the draw functions where they are, next to the existing
  `_widgets.cpp` / `_detail.h` split. Delete the marker.
- `SmatchetUI.cpp`: move the app-update check and modal (`StartAppUpdateCheck`, `DrainAppUpdateCheck`,
  `DrawAppUpdateModal`) and the keybinding block (`rebuildKeybindingCache`, `dispatchKeybindings`,
  `drawQuickBindPopup`) into companion TUs beside `SmatchetUI_Layout.cpp` / `SmatchetUI_MainMenu.cpp`.
  Delete the marker once the TU is under 1,200 lines.
- Both are moves only: no behaviour change, verified by the bucket-E UI lanes and the bucket-C captures.

Resolution: Fixed: both files are under 1,200 lines and their markers are gone. `SmatchetUI.cpp` gave its
app-update, keybinding and field-catalog blocks to `SmatchetUI_AppUpdate.cpp`, `SmatchetUI_Keybindings.cpp` and
`SmatchetUI_Catalog.cpp`; `SmatchetViewsDashboardUi.cpp` gave its view actions and its mobile hosts to
`_actions.cpp` and `_mobile.cpp`. Two settings saves in the moved code also went to the background save worker.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22

- 2026-10-03 · deviation renewal (markers expiring 2026-12-31) · [debt] · P3 — GitHub and Linear clients repeat the same fetch and edit plumbing

Details:
`GitHubClient.cpp` and `LinearClient.cpp` carry several token-identical stretches that `dup_audit.py`
reports as clones. The exemptions sit in `GitHubClient.cpp`:
- the constructor's auth logging;
- the degrade-to-warning tail of the field-catalog fetch;
- the streamed-page emit lambda in `FetchIssuesStreamed` and the summary fill around it;
- the `UpdateField` routing (build the single-field payload, then `UpdateIssueFields`), which Jira repeats too.

They are not interface boilerplate: each is logic that both backends run the same way, and a fix to one
copy has to be made in the other by hand. All of it lives in `Tracker/` beside the shared `TrackerHttpUtils`,
so a shared helper couples no independent subsystems.

Concrete next action:
1. Extract the streamed-page emitter and summary fill into a small `Tracker/` helper used by both
   `FetchIssuesStreamed` implementations.
2. Give `ITrackerIssueMutations::UpdateField` a default body that builds the payload and calls
   `UpdateIssueFields`, and drop the per-client copies that match it.

Cover both with the existing GitHub and Linear HTTP-fixture tests, then delete the five exemptions
(`revisit=2027-06-30`).

Re-scoped 2026-10-06 (backlog-sweep-2026-10): part (2) is done: ITrackerIssueMutations::UpdateField has a default body that routes through UpdateIssueFields, and the GitHub/Linear/Jira/Plane copies are gone (PR #2296). Remaining part (1): extract the streamed-page emitter and summary fill shared by the GitHub and Linear FetchIssuesStreamed, plus the constructor auth-logging and degrade-to-warning twins; four plumbing-twins markers remain in GitHubClient.cpp.
Resolution: the page emit and summary code both clients repeated is `StreamedPageEmitter` in
`Tracker/StreamedFetchCollect.h`; the duplication markers that named this entry are gone.
Status: applied (2026-12-22; was: open)
Last-reviewed: 2026-12-22
