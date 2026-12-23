- 2026-05-12 · tracker-backend · [debt] · P3 · DEFERRED — `RemoteProject` POD uses lowerCamelCase (`id`, `key`, `displayName`) while most other DTOs use PascalCase
  Details: Style drift introduced in PR 1. Worth normalizing before more call sites accumulate. Architect call.
  Concrete next action: C++ rename touching every `RemoteProject` call site (Tracker + grid + bulk-import). Architect should scope the rename inside the next PR that legitimately touches `RemoteProject`. Don't open a standalone rename PR — bundle with adjacent work to minimise diff noise.
  Re-filed 2026-10-04 (backlog-sweep-2026-10): moved from process.md — this is product tech-debt, not workflow friction.
  Status: deferred
  Note (2026-12-22): still true (about 32 files name the fields). Left alone: this entry asks for the rename only as
  part of a change that needs `RemoteProject` anyway.
  Last-reviewed: 2026-12-22
