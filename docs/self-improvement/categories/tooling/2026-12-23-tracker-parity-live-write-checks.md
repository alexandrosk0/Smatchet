- 2026-12-23 · orchestrator · [tooling] · P2 — writes to Plane, Linear and GitHub are tested only against recorded replies, so a field name the service ignores passes every test
  Details: The parity audit (`docs/plans/active/tracker-parity.md`) read Plane writes that use names its
    API does not list (`assignee`, `cycle`, `properties`); the fixture tests pin those same names. Four
    checks need a real account: Plane field writes (S2), Linear uploads (S10), Plane uploads (S11), and
    GitHub and Linear mentions that notify the person (S8).
  Concrete next action: extend the opt-in lane proposed in `2026-08-03-credentialled-setup-smoke.md` with
    one write-then-read-back case per check, skipped unless developer-local credentials for a throwaway
    account are set. Never enabled in CI.
  Cross-ref: `docs/plans/active/tracker-parity.md` § Verification; `tests/Core/PlaneIssueMutationHttp.test.cpp`
  Status: open
  Last-reviewed: 2026-12-23
