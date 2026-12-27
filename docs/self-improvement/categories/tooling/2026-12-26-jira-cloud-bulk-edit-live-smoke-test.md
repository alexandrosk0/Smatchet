- 2026-12-26 · orchestrator · [tooling] · P2 — Jira Cloud's bulk edit request can be proven only against a real site, and nobody but the user can sign in to one
  Details: Slice S4 of `docs/plans/active/bulk-edit-one-request.md` sends one bulk edit for many Jira Cloud issues. Its
    request shape, its permission and its task states are read from the API's documentation, so tests with recorded
    replies cannot show that Jira accepts them. The plan does not merge S4 before one real run.
  Concrete next action: with S4, add the bulk edit to `tests/live/tracker_live_writes.cpp` (opt-in, never in CI): edit
    three issues of a throwaway project, read them back, and print the time against three single saves. The user runs it
    once with their own site and sign-in; then S4 can merge and this entry can close.
  Cross-ref: `docs/plans/active/bulk-edit-one-request.md` § Verification; `docs/guides/tracker-live-writes.md`
  Status: open
  Last-reviewed: 2026-12-26
