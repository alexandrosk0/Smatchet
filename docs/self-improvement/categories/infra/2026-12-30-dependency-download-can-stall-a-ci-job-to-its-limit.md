- 2026-12-30 · ci-watch · [infra] · P2 — A stalled dependency download holds a CI job until its time limit
  Details: three jobs in two days printed nothing for 26, 26 and 55 minutes after `FetchContent: sources under ...` in the
  configure step: `High-integrity narrowing (clang)` twice on develop (runs 52278768983 and 52376060182, cut at 30 minutes)
  and `CodeQL analyze` (run 52527550441, which then went on and was cut at 90). A normal configure takes about
  1.5 minutes. All three stood at nlohmann/json, the first dependency `CMakeLists.txt` fetches: the next line of a normal log
  is json's own, and the CodeQL job printed it after its 55 minutes. That it is the download is inferred from the place, not
  seen, because the per-dependency output is off. Longer job limits only make such a job wait longer.
  Concrete next action: let git give up on a dead transfer in the CI configure steps (`GIT_HTTP_LOW_SPEED_LIMIT` and
  `GIT_HTTP_LOW_SPEED_TIME`, so that FetchContent's own retry runs), and set `SMATCHET_FETCHCONTENT_VERBOSE=ON` there so
  that the next stall names its dependency. json is cloned with its whole history for a header-only library: its release
  archive, pinned by hash, would be a much smaller download.
  Status: open
  Last-reviewed: 2026-12-30
