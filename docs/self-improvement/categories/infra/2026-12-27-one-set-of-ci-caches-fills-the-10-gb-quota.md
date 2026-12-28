- 2026-12-27 · coordinator · [infra] · P2 — One full set of CI caches nearly fills the 10 GB quota, so each merge evicts caches that are still in use
  Details: sizes read from the restore logs of 2026-12-26/27. Compiler objects: x64 installer 1.6 GB, ARM64 native 1.0,
  "Windows + MSVC" 0.5 to 0.7, ASan 0.7, UBSan 0.5, the other three lanes under 0.1 each. Dependency sources: four copies,
  2.2 GB. Also `avd-30-x86_64` 1.1 GB, two Gradle entries 1.2 GB, LLVM 0.4 GB. Together about 9.5 GB, without the
  sources that seven nightly jobs save under keys of their own (ASan twice, TSan twice, two monkey runs, fuzzing; sizes
  not measured). Every merge to develop saves all objects again under its own commit, about 4.5 GB, also when the build
  compiled 3 files.
  Seen: the x64 installer job restored nothing in 8 of 15 runs; three coverage runs and one "Windows + MSVC" run on
  develop started cold on 2026-12-27 (that one hit its 45-minute limit). The sources no longer get new copies when a test
  file is added, which removes one cause; the objects remain.
  Concrete next action: save a lane's objects only when `sccache --show-stats --stats-format=json` counts enough
  misses, or none were restored. `develop-cache` then needs a separate save step, and `workflow_build_caches.bats`
  must allow that guard. Let the nightly jobs restore a shared copy of the sources where they can. Then count cold
  starts for a week.
  Status: open
  Last-reviewed: 2026-12-27
