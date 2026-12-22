- 2026-12-05 · W3 filter S5 review (CodeRabbit, PR #2629) · [debt] · P3 — the query autocomplete's user search asks the focused pane's tracker, not the pane that launched it

Details:
`TrackerQueryAcp_TickDebouncedUserSearch` and `TrackerQueryAcp_TickAccountIdResolve`
(`Source/Core/src/Ui/SmatchetAutocompleteUi.cpp`) start a worker that calls the `IAppUsers` facet
(`SearchUsersByQuery`, `FetchUsersByAccountIds`). `AppController` answers both from the focused context
(`SearchUsersByQueryTyped` through `callFocusedCollaboration_`), which it reads when the worker runs. Both
hosts of the shell inherit that: the Views editor (since S4) and the grid search box (S5). The box with the
caret is in the focused pane, so the trackers agree in practice. The gap is the moment between the launch and
the worker's read: if focus moves to a pane on another tracker instance then, that tracker answers, and the
first box's state keeps the rows when the caret comes back (its owner key did not change). A pick there could
put the other instance's account id in a query sent to the first one. Same class as
`2026-10-04-pane-display-value-resolution-uses-focused-backend.md` and
the 2026-11-13 dropdown-recents entry (fixed, in [`applied.md`](../applied.md)).

Concrete next action:
- Give `IAppUsers` a pane-scoped form (the pane's cache backend key or context, captured at launch on the UI
  thread) and have both ticks pass the owner's pane; the Views editor passes the focused pane, as now.
- Add a doctest on the captured target, or a bucket-E case with two panes on different tracker instances.
