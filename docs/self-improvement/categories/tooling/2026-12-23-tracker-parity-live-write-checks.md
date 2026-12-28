- 2026-12-23 · orchestrator · [tooling] · P2 — writes to Plane, Linear and GitHub are tested only against recorded replies, so a field name the service ignores passes every test
  Details: The parity audit (`docs/plans/active/tracker-parity.md`) read Plane writes that use names its
    API does not list (`assignee`, `cycle`, `properties`); one test pins `properties` as correct. Four
    checks need a real account: Plane field writes (S2), Linear uploads (S10), Plane uploads (S11), and
    GitHub and Linear mentions that notify the person (S8).
  Progress: `tests/live/tracker_live_writes.cpp` (opt-in, never in CI) writes and reads back every field, both uploads,
    the mentions and the GitHub board. It has run only against stand-in servers. It does not cover parents on Linear
    (S13a): a new issue whose `parentId` is a key, and the `parent: { or: [...] }` filter that lists sub-issues.
    Nor does it cover the monitor on Linear: the cost of the history query, that a history starts with
    its latest entry, what `issue(id)` says about an issue in the trash,
    that a list goes on after its last row when that row or an earlier one has left the view, and that an archived
    issue still has a history.
    Nor the activity feed there: the `sort` of the issue list, and `actorId` as the id the assignee list gives.
    Nor does it cover Linear's bulk write (`issueBatchUpdate`, `docs/plans/active/bulk-edit-one-request.md`): if the
    real answer has another shape, every bulk edit ends as "not confirmed" or goes row by row.
  Concrete next action: add the bulk write to it, run it with throwaway accounts
    (`docs/guides/tracker-live-writes.md` lists what they must hold), fix what it finds, then close this entry.
  Cross-ref: `docs/plans/active/tracker-parity.md` § Verification; `tests/Core/PlaneIssueMutationHttp.test.cpp`
  Status: open
  Last-reviewed: 2026-12-26
