# Comment-cache persistence still writes SQLite on the UI thread

- **Category**: debt · **Priority**: P2 · **Filed**: 2026-08-18 (PR #2123 CodeRabbit finding)
- **Where**: `AppController::UpdateCachedCommentsFromThread` → `UpdateTicket` → `Cache->SaveTicket`
  (`Source/Core/src/AppController_CatalogAndFieldEdit.cpp`), reached from the comments modal's
  main-thread post-back (`SmatchetCommentsModalUi.cpp`) and the Comments-cell lazy tooltip
  post-back (`SmatchetActiveProjectGridCells.cpp`).

## Problem

`UpdateTicket` runs its SQLite `SaveTicket` synchronously on the UI thread. Under cache
contention, `LocalCacheManager::RunTxn_` (formerly `RunWriteTxnWithBusyRetry`; the connection is also
serialized behind `connMutex_`, so this write can wait behind any worker operation, and a UI-thread wait
over 2 ms is logged by `ConnGuard`) can stall the frame pump (worst case ~25s + sleeps —
the #1894 ledger entry in `docs/self-improvement/historical-review-findings.md`,
batch-20-redo, HIGH, `LocalCacheManager.cpp` RunWriteTxnWithBusyRetry, now `RunTxn_`). This PRE-DATES
PR #2123: the replaced `UpdateCachedCommentCount` used the identical call chain. PR #2123
added a second caller (the tooltip's lazy fetch) but no new write mechanics.

## Why not fixed in PR #2123

`UpdateTicket`'s key/generation latch (`issue #1081`) is deliberately UI-thread-coupled
(capture + check + apply on the same latched context). Splitting persistence onto a worker
while keeping the swap-race guarantees is a threading-contract refactor across
AppController + LocalCacheManager — out of scope for a tooltip PR (drive-to-green: raise
larger asks, don't widen).

## Proposed shape

Bound the write by a wall-clock deadline and/or route `SaveTicket` through
`LaunchBackgroundTask` with the latched key + generation captured at dispatch, posting only
the ActiveTickets republish back to the UI thread — per the #1894 entry's proposed fix.
Applies to every `UpdateTicket` UI-thread caller, not just comments.

## Folded duplicate (2026-10-04)

The offline-first sweep filed the same defect from the field-edit side (debt/2026-09-24-updateticket-savesticket-on-ui-thread,
now in [applied.md](../applied.md)): `ApplyFieldEditResult` reaches `UpdateTicket` → `Cache->SaveTicket` through the grid
pipeline's main-thread post-back, and every queued offline edit applied locally takes the same path. Its proposed
shape: post only the `SaveTicket` to a worker, keep the issue-#1081 key/generation latch ahead of it and pass the
latched key into the worker; the in-memory ticket update and `RefreshLocalData()` stay on the UI thread. Note from the
2026-10-04 triage: `RefreshLocalDataCheckedImpl_` also reads `Cache->GetAllTickets` on the UI thread per edit, so the
save cannot move alone without that read moving too.

Note (2026-12-22): still true: `UpdateTicket` saves on the calling thread. Moving the save means moving the
whole-cache read in `RefreshLocalDataCheckedImpl_` too, and it changes which thread may touch what in
`AppController`. That needs a plan first; `AppController.h` is also held by the plan-lock `att-w3-s7b-comments`.

Status: open
Last-reviewed: 2026-12-22
