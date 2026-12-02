# Agent self-improvement — applied (archive)

> Format / categories / workflow / priority / triage: see
> [`../AGENT_SELF_IMPROVEMENT.md`](../../../agent-layer/docs/self-improvement/AGENT_SELF_IMPROVEMENT.md) (index + spec).
> Sibling categories: bug · process · tooling · infra · test · security · external-blockers · applied.
> Closed entries. Archive moves immediately on Status → applied. Sorted by original surface date, latest first.
> **Bounded head**: this file holds the current + previous month only; older months are
> rotated into flat `applied-YYYY-MM.md` siblings by
> [`rotate-applied-md.sh`](../../../agent-layer/agents/scripts/core/rotate-applied-md.sh)
> (run automatically by `archive-backlog-entry.sh`).
>
> **Deleted-runtime banner (2026-05-21)** — applied entries below that reference the agentic-flow C++ runtime (`AgenticHandoffController`, `AgenticTriageController`, `AgentProposalStore`, `ClaudeCodeLocalRunner`, `PrCommentWatcher`, `PrCheckRunWatcher`, `HarnessRunState`, `CoderabbitCommentClassifier`, `CiFailureClassifier`, `dispatch_source` enum, sentinel-file protocol, `agent/<proposalId>` worktrees, `coderabbit-react-loop` design, `agents/handoff-implementer.md`, `agents/pr-iterator.md`) refer to code that **no longer exists** in the tree. The runtime was removed by v1 PR1 of [`../../plans/shipped/github-tracker-backend.md`](../../plans/shipped/github-tracker-backend.md) (merge sha `b1d241bc`, 2026-05-21). The future [`../../plans/shipped/smatchet-merge-watcher.md`](../../plans/shipped/smatchet-merge-watcher.md) revives a subset of the underlying needs in a different (host-daemon) shape; concepts there are NOT identity-mapped to the deleted runtime. Entries here are preserved as historical record of what was tried.

<!-- Latest first. Append on archival. -->

- 2026-11-26 · legacy-find-field-by-id-pinned-accessor · [debt] · P3 — `AppController::FindFieldById` survives as a per-thread pinned raw-pointer accessor for callers in four files

Details:
The fix for #2501 moved every caller that goes through `IAppFields`, `IAppTicketMutations` or `IEditMetaDeps` to
`FindFieldSnapshotById`, which returns a handle that shares the lifetime of the catalog generation the field lives
in. The raw-pointer `AppController::FindFieldById` could not be removed in the same change: two of its callers sit in
files another branch held a plan-lock on (`Source/Core/src/Ui/SmatchetGridUiSupport.cpp`,
`tests/ui/grid_spreadsheet_keys.test.cpp`). It stays as a non-virtual accessor backed by a `thread_local` pin
(`Source/Core/src/AppController_CatalogAndFieldEdit.cpp`), so the pointer is valid until the calling thread's next
call. That guarantee is a documented rule, not something the type enforces, and the pin keeps one superseded
generation alive per calling thread. Two more test files were left on it to keep the change small:
`tests/ui/bulk_field_edit.test.cpp` and `tests/ui/offline_first.test.cpp`. Every remaining caller reads or copies
the field at once.

Concrete next action:
When the `input-ux-w3-grid-s4` lock lifts, move the callers in those four files to `FindFieldSnapshotById`, delete
`AppController::FindFieldById` and its pin, and drop the legacy-pin case from
`tests/Core/AppControllerFieldCatalog.posix.test.cpp`.

Resolution: applied 2026-11-28 (batch28-grid-drafts PR, branch `claude/batch28-grid-drafts`). The callers in
`SmatchetGridUiSupport.cpp`, `grid_spreadsheet_keys.test.cpp`, `bulk_field_edit.test.cpp` and `offline_first.test.cpp`
moved to `FindFieldSnapshotById`; `AppController::FindFieldById`, its `thread_local` pin and the legacy-pin case in
`AppControllerFieldCatalog.posix.test.cpp` are deleted.
Status: applied (2026-11-28; was: open)
Last-reviewed: 2026-11-28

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

# dup_audit delta gate false-flags a clone in UNCHANGED files (winnow boundary drift)

**Category**: tooling · **Priority**: P2 · **Status**: applied (fixed in the N12 slice-3 PR)

## What happened

N12 slice-3 (a Tracker-only refactor) tripped `dup_audit.py --diff origin/develop` with:

```
[dup] FAIL CodeColorView.cpp:97 <-> CppSyntaxLex.cpp:113 — 74-token copy-paste clone
```

Neither file was in the diff. Probe of the module confirmed both files were **byte-identical**
at the merge-base and at HEAD, yet `find_clones` surfaced an *extra* maximal-clone boundary
`(97,113)` ntok 74 at HEAD that it did not surface at base `(98,124)` ntok 71. Winnowing is
corpus-sensitive: adding tokens in an unrelated changed file shifts which shingles seed the
extension for a pre-existing clone between two unchanged files, so the drifted boundary gets a
base-absent `content_hash` and slips past the hash-only grandfathering.

## Impact

A blocking DRY gate can fail a PR over duplication in files the author never touched, keyed on the
happenstance of what other files the diff perturbs. Every "gate, don't trust" property assumes the
gate flags the author's own new duplication; this violated it.

## Fix (applied)

`new_clones_vs` now grandfathers a clone whose **every** occurrence is in a file unchanged (by
normalized token stream) vs the base — you cannot duplicate code *into* a file without changing it,
so an all-unchanged-files clone is definitionally pre-existing, whatever boundary the winnow drift
selected. Sound: it cannot mask a genuinely-new clone (a new clone has ≥1 occurrence in a changed
file). Pinned by a `--selftest` case that stubs `find_clones` to emit a drifted base-absent hash for
an unchanged pair and asserts it stays grandfathered (fails on the old code, passes on the new).

## Preventing recurrence

The selftest locks the invariant. A stronger follow-up (not done — low value): make winnowing seed
selection deterministic w.r.t. corpus so boundaries don't drift at all; deferred as the guard fully
closes the false-positive class.
  Resolution: verified-in-tree 2026-10-04 (backlog-sweep-2026-10) — dup_audit.py grandfathers clones between files whose normalized token streams are unchanged at base and head (the boundary-drift case), with selftest coverage; nothing left to do.
  Status: applied (2026-10-04)

# The grid search box still inlines the Esc-clears-search block

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-18
- **Observed on**: PR #2443 (input UX 4.4 action keys), DRY gate after its develop merge.
- **Status**: applied (2026-11-20; was: open)

## What happened

The settings search (`SmatchetPreferencesUi.cpp`, #2443) and the grid search (`SmatchetGridHeaderUi.cpp`, #2435) each had the same block that makes Esc clear the query and leave the box (clear the buffer, `ClearActiveID`, drop `InputTextDeactivatedState`). #2443 moved it to `SmatchetInput::ClearSearchOnEscape` and the settings search calls it, but `SmatchetGridHeaderUi.cpp` was held by plan-lock `pane-picker-jira-sites`, so the grid copy stayed inline and the helper carries a `SMATCHET_DEVIATION(rule=duplication)` marker (revisit 2027-01-31).

## Concrete next action

Once `pane-picker-jira-sites` is released, replace the inline block before `##GridFilter` in `SmatchetGridHeaderUi.cpp` with `SmatchetInput::ClearSearchOnEscape(pane.gridSearchInputId, pane.gridSearchBuf);` (add `#include "Ui/SmatchetInput.h"` if missing), then delete the deviation marker above `ClearSearchOnEscape` in `Source/Core/src/Ui/SmatchetInput.cpp`. The `GridSearch` bucket-E tests cover the Esc behaviour.

## Resolution

Applied 2026-11-20 (input UX Wave 2 lock deferrals, branch `claude/vigorous-khayyam-8e2d16`): the grid search box calls `SmatchetInput::ClearSearchOnEscape(pane.gridSearchInputId, pane.gridSearchBuf)` and the inline block is gone; the `SMATCHET_DEVIATION(rule=duplication)` marker above the helper is deleted. Behaviour unchanged, covered by the existing `GridSearch` bucket-E Esc cases.

- 2026-11-19 · input-ux-w2-action-keys · [debt] · P2 — Archive the `input-ux-w2-action-keys` plan (move to `shipped/` and add the INDEX row) once `docs/plans/INDEX.md` is free

Details:
PR #2443 (Wave 2 piece 4.4) left its plan under `docs/plans/active/` although the Implementation log, Deviations and
Verification (actual) are filled in. Plan-lock `pane-picker-jira-sites` (branch `claude/plus-dropdown-two-jira-261a42`)
holds `docs/plans/INDEX.md`, and both the pre-push gate and the CI `Plan-lock gate` refuse a diff that touches it, so
the index row and the `git mv` were taken out of the PR (owner instruction) instead of overriding the lock.

Concrete next action:
After #2443 merges and the lock is released: in a docs-only change, flip the plan's Status to `shipped`,
`git mv` it from `docs/plans/active/` into `docs/plans/shipped/` (same basename), delete its
`## Archive` block, run `bash agent-layer/agents/scripts/core/test-plan-index.sh --fix`, and ship it as a pure-docs PR.

Resolution: applied 2026-11-20 (input UX Wave 2 lock-deferrals PR, branch `claude/vigorous-khayyam-8e2d16`). The
plan's Status is `shipped`, it moved to `docs/plans/shipped/input-ux-w2-action-keys.md` with its `## Archive` block
deleted, and `test-plan-index.sh --fix` regenerated `docs/plans/INDEX.md`. It went in alongside the row-14 code it was
waiting on, not as a separate docs PR, so the plan's last open item and its archive land together.
Status: applied (2026-11-20; was: open)
Last-reviewed: 2026-11-20

# ConfigSaveConcurrency "flushes on Stop" can fail under the coverage lane

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-26
- **Observed on**: PR #2496 (input UX Wave 2 leftover), `Coverage (windows-2022 + OpenCppCoverage)`, attempt 1 (job 139447158443, 2026-11-25). The PR does not touch config code. Attempt 2 failed on a Chocolatey 504 while installing OpenCppCoverage; attempt 3 passed.
- **Status**: applied 2026-11-27: the cause is confirmed from the code; the test now waits for the worker's writes on disk before `Stop()`, and the product exposure is tracked as alexandrosk0/Smatchet#2529

## What happened

`tests/Core/ConfigSaveConcurrency.test.cpp`, case "config_save worker persists both config kinds and flushes on Stop", failed at line 118:

```
CHECK( ConfigManager::LoadAnnotateAnalysis().ChangelistCacheMaxEntries == 256 ) is NOT correct!
```

The case enqueues a tracker config and then an annotate config, calls `smatchet::config_save::Stop()`, and expects both on disk. The tracker check on the line before it passed. 4437 of the 4438 cases passed in that run. Locally the case passed 3 runs out of 3.

The likely cause, not confirmed: `Stop()` (`Source/Core/src/ConfigSaveWorker.cpp`) waits at most `kStopDrainBudget` (250 ms) for queued writes. After that it logs `config_save: drain budget exhausted; dropping pending config write(s)` and drops them by design. Under OpenCppCoverage instrumentation two config writes can take longer than 250 ms, so the annotate write is dropped and the test sees the old value. The test treats a best-effort drain as a guarantee.

## Concrete next action

- Confirm it: run the case in a loop under OpenCppCoverage, or with an artificial delay in the worker's write. Check whether the drain-budget warning is logged on the failing run. The failing job's log has no `drain budget exhausted` line, but that does not rule the cause out until it is known whether the test binary's `LOG_WARN` output reaches the job log at all.
- If confirmed, make the test independent of the budget. For example, wait until the worker has written both configs (poll the files, or add a test-only "queue empty" query) before calling `Stop()`. Or add a test-only override of the budget. Do not raise the shipping budget for the test's sake.
- If the warning is not logged, the cause is something else, such as write ordering between the two kinds: raise a GitHub Issue instead, since a lost config write is user-observable.

## Resolution

The cause is the `Stop()` drain budget, not write ordering between the two kinds. `Stop()` sets its deadline once, at entry (`Source/Core/src/ConfigSaveWorker.cpp:195`, `kStopDrainBudget` of 250 ms at `:31`), so the time of a write already in flight counts against the budget. The sequence that fits the failing run: the worker took the tracker slot on its own and started the whole-image tracker write (`ConfigManager::FlushPendingTrackerSave`, `:123`); the test thread then queued the annotate config and called `Stop()`. The tracker write ran past 250 ms under OpenCppCoverage, so `Stop()` cleared the still-queued annotate slot (`:210-216`) and the worker returned without writing it (`:157-159`). The value the test saw, 512, is the `AnnotateAnalysisConfig` default that `LoadAnnotateAnalysis` returns when no `annotate_analysis` section is on disk, which confirms the write never happened.

The job log had no `drain budget exhausted` line because the logger has no stdout, stderr or debugger sink (`Source/Core/src/Logger.cpp`). In the unit-test binary no file sink is set either (`SetFileSinkPath` is called only by the Standalone and Android mains), so the warning lands only in the in-memory ring buffer and is never visible in the job log.

Fix: `tests/Core/ConfigSaveConcurrency.test.cpp` no longer treats the bounded drain as a guarantee. A helper, `WaitForConfigOnDisk`, polls until the worker has written what the case expects (30 s deadline, then a clean `REQUIRE` failure), and only then calls `Stop()`. The raw-keys case had the same exposure and gets the same wait. The stale comments that promised `Stop()` flushes everything are corrected, in the test and at `Source/Core/src/Ui/SmatchetUI_Layout.cpp` (the quit-time prefs enqueue). The shipping budget is unchanged.

The same mechanism can drop a settings change made just before quit, when another config write is in flight for longer than the budget at shutdown. That is user-observable, so it is tracked as a GitHub Issue: alexandrosk0/Smatchet#2529.
Status: applied (2026-11-27; was: open)
Last-reviewed: 2026-11-27

# Field-icon bucket-E test (priority_icon_bad_bytes) deferred; LaunchIconResolve has no UI-side test

- **Category**: test
- **Priority**: P2
- **Date**: 2026-11-28
- **Observed on**: the FI (file, icon and attachment caches) workstream of `docs/plans/cache-hardening.md`, FI-5 slice.
- **Status**: applied (tests/ui/priority_icon_bad_bytes.test.cpp; memo expiry split into the negative-memo-has-no-clock-seam entry)

## What happened

The plan's Verification section lists a bucket-E test `tests/ui/priority_icon_bad_bytes.test.cpp` (one launch, a bad cached icon file removed, the fallback drawn, the negative memo expiring after a faked 5 minutes). It was not written: the Linux build environment has no GLFW/X11 and no UI test engine, so it could not be run or even linked. The disk-cache half (`SmatchetFieldIconDiskCache`) and the pure rules are covered by doctest cases that do run.

`SmatchetFieldIconRender::SetIconFetchFnForTest` was added for that test and has no caller yet. The UI-side logic in `LaunchIconResolve` (mark before launch, release exactly once, a throwing launch, one completion post, memo expiry) therefore has no automated test.

## Concrete next action

Write the bucket-E test (or a rig doctest that drives `LaunchIconResolve` through the hook with a fake fetch and a fake clock), run it where the full rig builds, and give `SetIconFetchFnForTest` its first caller.

# Shutdown tail flush: "no grid re-read" and the roster bucket-E test are not asserted

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Observed on**: the cache-hardening RP-3 / EM-4 follow-up PR (shutdown flush, user-roster latest-wins queue).
- **Status**: applied

## What happened

`docs/plans/cache-hardening.md` § Verification asks for two checks the follow-up PR does not carry:

1. `AppControllerShutdown.posix` should assert that the tail flush runs a stranded `UpdateTicket` save **without** a grid re-read. The `shuttingDown_` early return in `AppController::SaveTicketThenRefresh_` is exercised by the existing case `~AppController's tail flush saves an UpdateTicket posted after the shutdown flag` (the row reaches the file and nothing crashes), but nothing counts re-reads, so a regression that re-read at quit would not fail a test.
2. EM-4's bucket-E case `UsersRoster_SavesInOrder` in `tests/ui/offline_first.test.cpp` is replaced by the bucket-A cases `~AppController leaves the newest user roster in the cache file and never an older one` and `AppController::FlushUsersRosterSaves waits for a queued roster save`, which pin the same order and flush contract without the ImGui rig.

## Concrete next action

- Give `RefreshLocalDataCheckedImpl_` (or the posix test seam) an observable re-read counter, then assert `0` re-reads across the tail flush in the posix case above.
- Add `UsersRoster_SavesInOrder` to `tests/ui/offline_first.test.cpp` only if a roster-in-the-grid behaviour is found that the bucket-A cases cannot reach; otherwise close this half as covered.

Resolution: applied 2026-11-28 (cache-hardening wave, follow-up PR to #2548). (1) `AppController::SetLocalDataRefreshCounterForTest` counts each grid re-read the cache refresh makes; `AppControllerShutdown.posix` now asserts `0` re-reads after the tail flush runs a stranded `UpdateTicket` save. Mutation-checked: with the `shuttingDown_` early return in `SaveTicketThenRefresh_` disabled the case fails (`1 == 0`). (2) Bucket-E case `OfflineFirst/UsersRoster_SavesInOrder` added to `tests/ui/offline_first.test.cpp` (twenty stale rosters then the fixture roster; the restored roster is the newest and no stale account appears). It does not build or run in the Linux container; CI's bucket-E lane is its proof.

# The plan CI-proof gate reads the `_*.md` meta-files in `docs/plans/active/` as plans

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-25
- **Observed on**: independent review of the agent-layer bump 75e1728 -> 4334c2b (the-unwilling-agentic-bunch#23, the plan CI-proof gate). Latent: nothing has fired yet.
- **Status**: applied — host side applied: `plan-ci-proof-check.sh` excludes `docs/plans/{active,shipped}/_*` from its pathspecs and filters through `_mg_planproof_is_plan`. Layer side in the-unwilling-agentic-bunch#27 (`_mg_planproof_is_plan` skips `_*`); reached the host with the agent-layer bump in #2538.

## What happened

`_mg_planproof_is_plan` in `agent-layer/agents/scripts/core/merge-gates.d/30-plan-proof.sh` accepts any `docs/plans/active/*.md` or `docs/plans/shipped/*.md` one level deep. That glob also matches the three meta-files in `docs/plans/active/`, which are not plans:

- `_plan-template.md` has a real `## Verification` heading (line 99).
- `_plan-locks.generated.md` is bot-rendered.
- `_plan-locks-archive.md` is the archive of released locks.

Placeholder names such as `<check>` are already filtered out. But a docs-only edit to the template that adds a real check name as an example (`CI: "Sanitizer (UBSan via Clang)" green on this PR`) would be read as a proof. A docs-only PR skips that lane, so the gate would block the merge with `BLOCK: plan CI-proof skipped …`.

The host's pre-push predictor, `scripts/dev/plan-ci-proof-check.sh`, has the same scope. Its pathspecs (lines 141-143) are `docs/plans/active/*.md` and `docs/plans/shipped/*.md`, which also match `_*.md`, so it would predict the same false skip.

## Concrete next action

Make both copies skip a basename that starts with `_`:

- In the layer, add `docs/plans/active/_*|docs/plans/shipped/_*) return 1 ;;` ahead of the accepting arm in `_mg_planproof_is_plan`. Add a fixture to `agent-layer/tests/bats/merge_gates.bats` where an added `CI:` line in `_plan-template.md` is ignored.
- In the host, add the exclude pathspecs `':(exclude)docs/plans/active/_*'` and `':(exclude)docs/plans/shipped/_*'` to the three `git diff` / `git ls-files` calls in `plan-ci-proof-check.sh`.

The fix in [`2026-11-25-plan-proof-parser-hand-copied-host-vs-layer.md`](applied.md) would let the host take the layer's `_mg_planproof_is_plan` and fix both at once.

# The plan CI-proof gate turns a failed commit-status read into a final "never ran" block

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-25
- **Observed on**: independent review of the agent-layer bump 75e1728 -> 4334c2b (the-unwilling-agentic-bunch#23, the plan CI-proof gate). Latent: nothing has fired yet.
- **Status**: applied — fixed in the-unwilling-agentic-bunch#27 (a failed commit-statuses read prints UNDECIDED and holds the poll); reached the host with the agent-layer bump in #2538.

## What happened

`_mg_plan_proof_verdict` in `agent-layer/agents/scripts/core/merge-gates.sh` looks up each proof check on the PR head in two steps:

1. It reads the check runs for that name. A failed read prints `UNDECIDED` and sets `undecided=1`, so the poll holds and retries.
2. When no check run of that name exists (`absent`), it falls back to the head's commit statuses (around line 607):

   ```bash
   contexts="$(gh api "repos/${owner}/${repo}/commits/${sha}/statuses?per_page=100" --paginate \
       --jq '.[].context' 2>/dev/null || true)"
   ```

   The `|| true` swallows a failure. A transient REST error leaves `contexts` empty and `concl` stays `absent`, which the gate treats as a skip.

So a REST blip in step 2 is reported as `BLOCK: plan CI-proof skipped …`, with the proof check listed as never having run. That is rc 1, which ends the poll at once. Step 1 handles the same kind of failure as a retry.

`merge-watcher.py` re-polls every cycle, so it recovers on the next poll. An orchestrator `poll_merge_gates` call halts immediately and names the wrong cause, which sends the session hunting for a skipped lane that does not exist.

## Concrete next action

Make step 2 match step 1: drop the `|| true`, and when the `statuses` read fails, print `UNDECIDED\t the commit statuses for "<check>" (<path>) could not be read`, set `undecided=1` and `continue`. Add a fixture to `agent-layer/tests/bats/merge_gates.bats` with a stubbed `gh` whose `check-runs` call returns an empty list and whose `statuses` call fails. Assert rc 2 (undecided), not rc 1.

# The plan CI-proof parser is hand-copied between the host's pre-push check and the layer's merge gate

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-25
- **Observed on**: independent review of the agent-layer bump 75e1728 -> 4334c2b (the-unwilling-agentic-bunch#23, the plan CI-proof gate).
- **Status**: applied — `scripts/dev/plan-ci-proof-check.sh` now sources the layer's `merge-gates.d/30-plan-proof.sh` and delegates to `_mg_planproof_checks` / `_mg_planproof_is_plan`, failing closed (exit 2) when the module or a function is missing; its own copy of the parser is gone. Its bats suite now runs the layer's parser, so it is the cross-copy test.

## What happened

Two scripts decide which `CI: "<check>" green on this PR` lines in a plan's `## Verification` section count as proofs:

- the host's pre-push predictor, `scripts/dev/plan-ci-proof-check.sh` (parser around lines 85-110);
- the layer's merge-time gate, `agent-layer/agents/scripts/core/merge-gates.d/30-plan-proof.sh` (`_mg_planproof_checks`, around line 98).

The parser is the same code in both: the fence-tracking awk, the `## Verification` section awk with its added-line filter, and the `grep -oE` / `sed -E` / `grep -vE '^<[^>]*>$'` pipeline. The host copy carries a comment saying it is kept in step with the layer's, but nothing checks that. No test in the host or the layer runs both copies on the same fixtures. A search of `tests/`, `scripts/` and `.github/` for `30-plan-proof` and `_mg_planproof` finds no shared test.

If they drift, pre-ship predicts one verdict and the merge gate applies another. The point of the pre-push check is to catch at push time the skip the gate would block on at merge.

## Concrete next action

Have the host source the layer module instead of keeping its own copy. `plan-ci-proof-check.sh` sources `"$AGENT_LAYER_ROOT/agents/scripts/core/merge-gates.d/30-plan-proof.sh"`, which only defines functions and is safe to source, then calls `_mg_planproof_checks <file> <added>` and `_mg_planproof_is_plan`. Delete the host's copy of the awk/grep pipeline.

Resolve `AGENT_LAYER_ROOT` the way the other host wrappers do, through `scripts/dev/project-config.sh`, and fail closed when the mount is missing. Keep the existing host bats cases for `plan-ci-proof-check.sh`. They become the cross-copy test, because they now run the layer's parser.

Doing this also lets the `_*.md` fix in [`2026-11-25-plan-proof-gate-reads-plans-dir-meta-files-as-plans.md`](applied.md) land in one place.

# Whisper model download checks consent against the disk copy of the config

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-29
- **Status**: applied — superseded by GitHub Issue #2577 (a user-observable Pillar 2 violation lives in the Issue per ADR-0014; the concrete next action below is carried in the Issue body)

## What happened

`ModelDownloader::Start` (`Source/Plugins/Whisper/ModelDownloader.cpp`) decides whether the user consented by reading `ConfigManager::Load()`, which is the file on disk, not the live config. The banner's `DispatchDownload` and the Preferences page's Download button therefore each call `ConfigManager::Save(cfg)` synchronously from a button click, so the fresh consent timestamp is on disk before `Start` runs. That is synchronous file I/O on the UI thread (a Pillar 2 site), and the `ModelDownloader::Start` read is a second synchronous disk read.

The `whisper-prefs-plugin-surface` plan moved both buttons into the plugin unchanged, and a review found that deleting the banner's Save breaks the download (consent is refused). The Save stays until `Start` takes the live config.

## Concrete next action

Give `ModelDownloader::Start` a `const TrackerConfig&` parameter and run `CanDownloadModel` against it instead of `ConfigManager::Load()`. Then delete both `ConfigManager::Save(cfg)` calls (the callers already report the config change, and the host persists it through `MarkPrefsDirty`), and update the comment in `ModelDownloader.h` that says the buttons save first. Cover it with a bucket-E test that clicks "Download + enable" against a fake downloader that only asserts `Start` was accepted.

# `SettleCatalogRestore` assumes one `Drain()` empties the dispatcher queue

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Observed on**: the dispatcher drain deflake PR (`claude/dispatcher-drain-flake`).
- **Status**: applied — `SettleCatalogRestore` now calls `smatchet_tests::DrainAll`; the file's other two `Drain()` calls (`PumpUntil`, `PumpFor`) sit inside polling loops and need no change

## What happened

`MainThreadDispatcher::Drain()` defers the queue tail once its wall-clock budget is spent. The deflake PR replaced single-`Drain()` assumptions in the dispatcher tests with `smatchet_tests::DrainAll` (`tests/support/DrainDispatcher.h`), but left one site: `SettleCatalogRestore` in `tests/Core/AppControllerFieldCatalog.posix.test.cpp` still drains once after `FlushFieldCatalogSnapshotIo()`, and its 13 callers assert on the restored catalog. The plan-lock `batch28-grid-drafts` held that file, so the pre-push hook refused the change.

The failure needs other tasks queued ahead of the catalog install and a pass that runs over budget, on a slow Linux or coverage runner. It has not been observed.

## Concrete next action

Once `batch28-grid-drafts` releases the file, include `../support/DrainDispatcher.h` there and call `smatchet_tests::DrainAll(app.mainThreadDispatcher)` in `SettleCatalogRestore`.
