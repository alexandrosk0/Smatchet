# `IAppFields.h` / `IAppSync.h` Pillar-1 comments claim concrete-`AppController&` callers keep "static binding", which is wrong

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-11-29
- **Observed on**: CodeRabbit review of PR #2567 (closing `docs/plans/deferred/ui-panels-iapp-facets-reopen.md`); verified against `Source/Core/include/AppController.h`.
- **Status**: open

## What happened

The Pillar-1 notes in `Source/Core/include/Interfaces/IAppFields.h` and `IAppSync.h` say per-frame callers bound to the concrete `AppController&` "keep static binding". `AppController` is non-final and `GetAvailableFields`, `GetFieldCatalogError`, `GetLastTicketSyncWarning` and `GetLastTrackerConnectivityState` are declared `override`, so a call through the concrete type is still virtual unless the compiler devirtualizes it. The claim is wrong, and a reader may draw a wrong conclusion about call cost.

## Concrete next action

- Correct both comments in the next C++-touching PR: state the accepted cost (one virtual call per getter per frame; header-inlined `GetAvailableFields` cannot inline unless devirtualized) and that concrete-type callers avoid depending on a facet header, not that dispatch is static. Do not edit the headers in a docs-only PR.
