- 2026-12-30 · ci-watch · [infra] · P2 — A stalled dependency download holds a CI job until its time limit
  Details: three jobs in two days printed nothing for 26, 26 and 55 minutes after `FetchContent: sources under ...` in the
  configure step: `High-integrity narrowing (clang)` twice on develop (runs 52278768983 and 52376060182, cut at 30 minutes)
  and `CodeQL analyze` (run 52527550441, which then went on and was cut at 90). A normal configure takes about 2 minutes.
  The log names no dependency, because the per-dependency output is off. That it is a download is inferred from the
  place, not seen. Longer job limits only make such a job wait longer.
  Concrete next action: let git give up on a dead transfer in the CI configure steps (`GIT_HTTP_LOW_SPEED_LIMIT` and
  `GIT_HTTP_LOW_SPEED_TIME`, so that FetchContent's own retry runs), and set `SMATCHET_FETCHCONTENT_VERBOSE=ON` there so
  that the next stall names its dependency.
  Status: open
  Last-reviewed: 2026-12-30
