- 2026-12-26 · orchestrator · [tooling] · P2 — Jira Cloud's bulk edit request can be proven only against a real site, and nobody but the user can sign in to one
  Details: Slice S4 of `docs/plans/active/bulk-edit-one-request.md` sends one bulk edit for many Jira Cloud issues. Its
    request shape, its permission and its task states are read from the API's documentation, so tests with recorded
    replies cannot show that Jira accepts them. The owner decided on 2026-12-29 to merge S4 without a real run, so it is
    still unproven.
  Concrete next action: when a Jira Cloud site is at hand, the user runs one bulk edit by hand in the app, on 10 or more issues of their
    own site, and checks the values in Jira. Later, add it to `tests/live/tracker_live_writes.cpp` (opt-in, never in CI,
    Linux only): edit some issues of a throwaway project, read them back, and print the time against single saves. Then
    this entry can close.
  Cross-ref: `docs/plans/active/bulk-edit-one-request.md` § Verification; `docs/guides/tracker-live-writes.md`
  Status: open
  Last-reviewed: 2026-12-29
