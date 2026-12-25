- 2026-12-25 · ci · [infra] · P3 — The Windows app build stays slow with a full object cache, because sccache cannot cache precompiled-header compiles
  Details: in the "Windows + MSVC" job 470 app compiles use `/Fp` and one uses `/Yc`; sccache counts all of them as not
  cacheable. In the one job with a nearly complete hit (run 51714644777, 1379 of 1380) the test build took
  37 s and the app build still 631 s.
  Concrete next action: once develop has saved the new caches (#3347), run CI once with `SMATCHET_USE_PCH=OFF` for the app
  build and compare a warm and a cold run. Without the header a cold build gets slower, so keep it only if the usual PR gains.
  Status: open
  Last-reviewed: 2026-12-25
