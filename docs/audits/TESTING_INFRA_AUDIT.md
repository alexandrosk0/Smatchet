# Smatchet — Testing-Infrastructure Audit

**Date:** 2026-12-25
**Branch:** `claude/brave-mayer-tcv53x` (develop at `0968404`)
**Scope:** every test asset under `tests/`, the test drivers under `scripts/dev/` and `scripts/publish/`, all 41 workflows under `.github/workflows/`, the release pipeline, and one real CI coverage report (run `51825391049`, PR #3251, 2026-12-25). Nothing was built or run locally. Not read: the agent-layer's own gate scripts beyond what the workflows call, and the live branch-protection settings (only `project.config.json` was read).
**Companions:** [`TEST_COVERAGE_GAP_MAP.md`](TEST_COVERAGE_GAP_MAP.md) (2026-07-14, TU reachability), [`MUTATION_PILOT.md`](MUTATION_PILOT.md) (2026-07-05, assertion strength), [`../guides/testing-surface.md`](../guides/testing-surface.md) (standing map; several numbers there are stale, see finding 24), [`../plans/active/testing-surface-roadmap.md`](../plans/active/testing-surface-roadmap.md), [`../security/VERIFYING_RELEASES.md`](../security/VERIFYING_RELEASES.md), and Batch 39 (2026-12-24) of [`../self-improvement/historical-review-findings.md`](../self-improvement/historical-review-findings.md), which lists defects inside the gate scripts themselves. Those are not repeated here except where they change a number (findings 26–28).

This report answers four questions: what the testing infrastructure is today, where its gaps are, how to reach 100% coverage, and what it would take for a release to carry no regressions, including options outside GitHub.

## Summary

- **The suite is large and well gated per pull request.** About 6,270 doctest cases, about 640 in-app UI tests, 21 fuzz targets, 7 golden images, sanitizer lanes and 23 required checks stand between a change and `develop`.
- **The coverage number describes about 40% of the product.** The gate reports 77.2% line coverage, but it only sees 213 of the 509 first-party `.cpp` files (76.7K of 193.5K lines). All of `Ui/`, `Standalone/`, the plugins, the Android bridge and the Unreal plugin are outside it, and so are 17 tested non-UI files that a filter pattern drops by accident. Much of the unmeasured code is executed by the UI lanes, but nothing measures it.
- **The binary that ships is not the binary that is tested.** Tests run on a RelWithDebInfo build with the OpenGL renderer on a software rasterizer. Users get a Release/LTO build that defaults to DX12. The release workflow rebuilds, signs and publishes without running a test or checking that the tagged commit was green.
- **Nothing compares a release with the one before it.** No lane installs an earlier release, opens data written by one, or compares the new build's behaviour or contents with the old one. This is the largest gap against the "no regressions in a release" goal, and it has already cost one: `v0.7.0` shipped without the Lua scripts that `v0.6.9` contained (Issue #3288, still open).
- **A literal 100% guarantee is not achievable**, for reasons in [§ 6](#6-what-no-regressions-in-a-release-can-and-cannot-mean). What is achievable is a release that cannot be published unless the signed binaries, and a test build made with the same compiler settings, pass a written behaviour contract, with staged exposure covering what the contract misses. [§ 6](#6-what-no-regressions-in-a-release-can-and-cannot-mean) lays out that gate.

## 1. What exists

Counts are from the tree at `0968404`.

| Layer | Size | Where it runs | Gates a merge? |
|---|---|---|---|
| Unit and service tests (doctest) | 492 files in `tests/Core`, 5 in `tests/Commands`, 8 in `tests/Lua`, 12 in `tests/Plugins`; 6,270 `TEST_CASE`, 1,450 `SUBCASE` | `SmatchetTests` + `SmatchetLuaTests` on windows-2022 (`ninja-test-msvc`) | yes, required (`Windows + MSVC`) |
| Real-`AppController` tests | 25 `.posix.test.cpp` files in `SmatchetCommandsTests` | Linux clang only (`posix-core-check`) | yes, required |
| Loopback HTTP tests | about 230 cases driving the real cpr clients at an in-process `httplib` server (Jira, GitHub, Plane, Linear, retry, redirects) | inside `SmatchetTests` | yes |
| UI tests (ImGui Test Engine, bucket E) | 97 files, 642 registered tests | real exe, OpenGL on Mesa llvmpipe | yes, through lane-integrity |
| Screenshot goldens (bucket C) | 7 images | same | yes, blocking since 2026-12-11 |
| CLI probes (bucket A) | 140 `scripts/dev/test-*.sh`, 48 of them UI drivers | windows-2022 and ubuntu | partly: scripts that need the exe skip where it is absent |
| Perf scenarios (bucket B) | 31 registered scenarios; 7 in the PR-fast set, 6 of them compared with a committed baseline | windows-2022, llvmpipe | yes for the 6; the nightly re-runs the same 6 and files an issue; the other 24 scenarios have no perf gate |
| Sanitizers (bucket D) | ASan (MSVC), ASan+UBSan (clang-cl), TSan subset (Linux) | per PR when Core changes, plus nightly | yes, required (TSan through the aggregate) |
| Fuzzing | 21 libFuzzer targets with seed corpora | Linux, nightly; PRs only on listed paths | corpus replay yes, timed run nightly only |
| Monkeys | command monkey (2M steps nightly), UI monkey (2,500 steps nightly) | Linux / windows-2022 | nightly, issue only |
| Mutation smoke | fixed corpus of 38 hand-written mutants in 21 files (34 that must die, 4 known equivalents) | Linux TSan nightly, floor 80% | nightly only |
| Live API | Linear sandbox: fetch, create, update, comment, archive | nightly | no |
| Mobile | 14 Robolectric JVM tests; emulator boot smoke on x86_64 | ubuntu | yes |
| Installer | x64 and ARM64: build, silent install, `app.version` launch on DX12/WARP, uninstall entry registered | push to `develop` only; the ARM64 lanes also need a repository variable | after merge |
| Tooling tests (bats) | 888 tests in 60 host files; 2,429 in 91 agent-layer files | ubuntu | yes, required |

The merge gate itself is strict: 23 required contexts with `enforce_admins`, plus an aggregate `All checks green` status that blocks on any red check whose name does not contain `advisory`.

## 2. Measured coverage

Source: the Cobertura XML from coverage run `51825391049`. The tool is OpenCppCoverage over two Windows executables.

| Measure | Value |
|---|---|
| Line rate the gate compares with its floor of 70 | **77.2%** (43,027 of 55,754; the two executables are summed, so shared lines count twice) |
| Line rate with each source line counted once | 76.5% (37,790 of 49,404) |
| Same, first-party files only | 80.4% (37,370 of 46,458) |
| Branch coverage | not measured (the tool reports lines only) |
| First-party `.cpp` files in the report | 213 of 509 (76.7K of 193.5K raw lines, 39.6%) |

By subsystem, for the code the report does see:

| Subsystem | Line rate | Uncovered lines |
|---|---|---|
| `Core/src/Tracker` | 84.5% | 2,579 |
| `Core/src` (root) | 81.0% | 2,000 |
| `Core/include` (root headers) | 58.1% | 1,850 |
| `Core/src/Sync` | 81.6% | 606 |
| `Core/src/Persistence` | 86.0% | 584 |
| `Core/src/Config` | 91.0% | 311 |
| `Core/src/Commands` (9 of 67 files) | 62.1% | 264 |
| `Core/src/Diagnostics`, `Privacy`, `Vcs`, `Imaging` | 93–100% | 56 |
| `Core/include` subsystem headers | 63.2% | 838 |

Of the 213 measured `.cpp` files, 32 are at 100%, 86 are between 90% and 100%, and 95 are below 90%. The least covered product files are `GitHubActivityFeed.cpp` (20.7%), `AttachmentAppUpdateService.cpp` (21.5%; this is the in-app updater), `PlaneActivityFeed.cpp` (33.0%) and `Commands/Command.cpp` (40.1%); `TrackerFieldCatalog.cpp` (54.4%), `AnthropicClient.cpp` (54.8%) and `P4Annotate.cpp` (57.7%) follow. By uncovered lines the updater is first with 372 of 474, and `Sync/OfflineQueueService.cpp`, the offline write path, is second with 359 of 1,093.

What the report does not contain at all:

| Code | Files | Raw lines | Why it is absent |
|---|---|---|---|
| `Core/src/Ui` | 134 | 59,424 | excluded by policy. 35 of these are `*Pure` and `_detail` units with doctest suites; the UI lanes run the rest unmeasured |
| `Core/src` outside `Ui/`, tested but dropped by the filter | 17 | 4,070 | linked into `SmatchetTests`, then excluded because the file name contains "ui" (finding 26) |
| `Core/src` outside `Ui/`, not linked (`AppController*`, field editors, grid pipeline, 45 command files, 7 in `Tracker` and `Diagnostics`) | 96 | 34,822 | not compiled into the measured executables; the Linux rig runs them unmeasured |
| `Plugins` (Whisper, Mcp, LuaConsole) | 19 | 8,641 | outside the `Source*Core` filter, although 12 test files exist |
| `Standalone` | 15 | 6,118 | outside the filter; four CLI units have tests that are not counted |
| `UnrealPlugins` | 10 | 2,218 | no tests |
| `Mobile/Android` (native) | 5 | 1,527 | no tests |

## 3. Findings

Numbered so later work can cite them. The numbers are identifiers, not a ranking.

### Measurement

1. **The coverage gate covers about 40% of first-party C++.** See [§ 2](#2-measured-coverage). The 70% floor is a floor on the best-tested part of the product. Whole-product coverage is unknown.
2. **Only line coverage is measured.** There is no branch, condition or MC/DC figure anywhere, so a line with an untested `else` or short-circuit counts as covered.
3. **A vendored header is in the denominator.** `Source/Core/ThirdParty/stb/stb_image.h` contributes 2,946 lines at 14.3%. Excluding `ThirdParty` moves the gate's number from 77.2% to 80.7% with no new test.
4. **Tests that run are not measured.** The 642 UI tests, the Linux real-`AppController` rig, the CLI probes, the fuzz corpora and the Java tests produce no coverage data, so nobody can say which lines of the unmeasured 60% they reach.
5. **The per-file floor protects 11 files.** `coverage-perfile-gate.sh` pins 11 named units at 90% and passes when a unit is missing from the report. Changed-line coverage is report-only.
6. **The updater has more untested lines than any other measured file.** 372 of its 474 lines never run in a test. A broken updater is the one defect a later release cannot repair for the affected users. *Status 2026-12-29: the update check (channel choice, broken and hostile listings, HTTP errors, redirect, size limit), the download guards and, on Windows, the download failures and the verify-and-launch step are tested against stand-ins (`tests/Core/AppUpdateCheck.test.cpp`, `tests/Core/AppUpdateListing.test.cpp`); the wrong-typed-field throw (F83) is fixed. Still untested: a download that succeeds from GitHub's hosts, a signed installer accepted by the publisher pin, and the dialog that drives both.*
7. **Assertion strength is sampled, not gated.** The mutation pilot planted 68 bugs in covered code. Leaving out 5 equivalent mutants and 1 that only the Windows rig kills, 10 of 62 survived because an assertion was missing, about one in six; those ten were fixed or backlogged afterwards. The nightly gate replays a fixed corpus on the Linux subset, so its 100% shows only that known mutants stay dead (and see finding 28). Of the 31 scenarios, 8 drive the app and emit timings without a verdict and 7 set `ok_*` flags that no script or workflow reads. Six of those fifteen are still judged by the perf baseline comparison; the other nine have no judge.

### What is tested is not what ships

8. **The x64 Release/LTO build never runs the test suite.** `ninja-publish-msvc` builds the tests (`SMATCHET_BUILD_TESTS=ON`), but no workflow runs `ctest` on it. Its only checks are a silent install, an `app.version` launch and the uninstall registry entry, after merge. The ARM64 publish build does run `ctest` natively after merge, on a runner enabled by a repository variable; it ran on the `develop` push inspected for this report.
9. **DX12 is the default renderer and is barely exercised.** `build-and-test.yml` sets `SMATCHET_RENDERER=gl` for the whole workflow. Every gating UI, golden and perf lane runs OpenGL on llvmpipe. DX12 is reached only on WARP and only after merge: by the `app.version` launches, and by an ungated ARM64 pass over the PR-fast perf scenarios that captures baselines and compares nothing. No lane uses a real GPU or driver.
10. **The release workflow runs no tests.** `release.yml` checks that the tag is on the default branch and matches `HEAD`, then builds, signs, attests and publishes. It does not look at the commit's check results. `scripts/publish/test-release-smoke.sh` and `test-installer-smoke.sh` exist and are called by no workflow.
11. **After-merge lanes are cancelled by the next merge.** `build-and-test.yml` uses `cancel-in-progress` keyed on the ref. Three of the six most recent `develop` runs on 2026-12-25 were cancelled, so the x64 installer smoke did not complete for those commits. A release tag can land on one of them.
12. **The light build is compiled and never launched.** No workflow names `ninja-publish-light-msvc`, the preset the released light zip is built from.
13. **Feature and sanitizer combinations are missing.** Lua and Whisper are off in every sanitizer lane. The UI tests and the UI monkey never run under a sanitizer, although `ninja-ui-test-asan-*` presets exist. *Status 2026-12-28: the nightly sanitizer workflow now has three more jobs. Both instrumented rigs run with Lua and Whisper on under MSVC ASan (39 to 50 minutes), and the full UI suite plus two UI monkey walks run under MSVC ASan. The rigs passed on three runs; the UI job failed on the first (the app quit mid-walk) and passed on the next two (35 to 43 minutes). The same UI job under Clang ASan + UBSan builds but the app stops at start on a UBSan report inside sol2 (Issue #3481), so no Lua-on code has run under UBSan yet. These jobs stay nightly and release-time, not per PR, because of their length. Not covered: the Whisper plugin library is built in the UI sanitizer jobs but is not itself instrumented (nothing applies the sanitizer flags to it), and TSan runs with Lua off.*
14. **The Unreal plugin has no tests.** Its 10 files are not compiled against Unreal in CI (the packaging lane is a Ninja dry run) and it is released by hand.
15. **Android is built for arm64 and run only as an x86_64 boot smoke.** The native bridge (IME, secret store, EGL) has no unit tests, and there are no instrumented tests.
16. **One operating system image.** Everything runs on windows-2022 Server, plus a Windows 11 ARM runner. No Windows 10 or 11 client image, high-DPI display or second locale is in the matrix.

### Test kinds that do not exist

17. **No upgrade or data-compatibility test against a real release.** Config fixtures pin layout schema 4 and 5 while the current version is 10. The cache database has no `user_version`, and old schemas are recreated by inline SQL in tests. No fixture was written by a released build, and no lane installs an old version and upgrades it. *Status 2026-12-26: closed in part by release gate R4. Sets written by the published v0.6.9 and v0.7.0 builds are under `tests/fixtures/releases/`, `ReleaseFixturesCompat.test.cpp` opens each with current code, and the cache carries `PRAGMA user_version`. Closed by release gate R3: `scripts/publish/upgrade-matrix.py` installs each published release, creates data with it, upgrades in place with the candidate installer and checks the data, the queue replay and the layout, then uninstalls, with one downgrade row. It runs in `release.yml` (job `verify-upgrade`, before publish), in the `Windows x64 installer smoke` lane of `build-and-test.yml`, and in `release-upgrade-matrix.yml` on pull requests.*
18. **No contract check against real trackers except Linear.** Jira, GitHub and Plane are tested against synthetic fixtures. The Linear live smoke passes when its key is absent and files no issue when it fails.
19. **Fault injection is partial.** Seams exist for `fsync` results, network up/down/503, GPU texture faults and a few clocks. The loopback HTTP fixtures can script status codes and malformed bodies, and the AI fixture can stream slowly. There is no seam for open/write/rename/disk-full, allocation failure, a connection dropped mid-body, a slow response on the tracker fixture, or SQLite I/O errors.
20. **Fuzz coverage has holes.** The PR trigger for the fuzz lane names one product file, so a change to any other fuzzed parser does not run it. MCP request handling beyond the bounded JSON parse, config loading, `p4` output, WAV files and cache-database files have no fuzz target.
21. **Seven goldens.** None shows the ticket grid with data, Preferences, the comments modal, the AI chat, a second theme or a second DPI scale.
22. **Scheduled lanes do not gate anything.** Nightly sanitizer, TSan, fuzz, monkey, perf and mutation failures open an issue. A UI-monkey finding leaves its run green. CodeQL alerts and cppcheck never fail a check. Nothing stops a release while such an issue is open. *Status 2026-12-28: the release gate now lists the open issues the scheduled lanes filed and refuses the release while one is open, unless the person starting the run writes a reason (`allow_open_findings`). A UI monkey finding has failed its run since #3371; R7 added that a walk that sent no input is a finding too. CodeQL alerts and cppcheck still fail nothing.*
23. **Skips read as passes.** There are 239 `SKIP:` sites in the UI tests. A skipped case counts as passed; a run in which every case skipped fails only under the drivers that set `SMATCHET_UITEST_FAIL_HOLLOW_RUN`. Each UI run prints its own skipped count, and path-filtered lanes report `skipped`, which the gates accept. No report adds up, per commit, how many tests ran, skipped or were filtered out across all lanes.
24. **The standing map is stale.** `testing-surface.md` still gives 156 unit files, 58 UI test files, a floor of 65 and advisory goldens.
25. **Releases are far apart.** `v0.7.0` was published on 2026-08-18. `develop` is 979 commits ahead of it. Seven of the last twelve `release.yml` runs failed. A release that carries four months of change through a pipeline that rarely runs is the condition under which regressions are most likely and hardest to bisect.

### Already on record, and changing the numbers above

26. **The UI exclusion also removes 17 tested non-UI files.** `coverage.sh` excludes `Source*Core*src*Ui`. The pattern is a case-insensitive substring match with a wildcard, so it also matches "B**ui**ltin", "B**ui**lder" and `UiThreadAffinity`. It drops 12 `BuiltinCommands_*` handler files, `AiContextBuilder`, `AiRequestBuilder`, `UiThreadAffinity`, `UiPerfMonitor` and `UiTestOutcomeFormat` (4,070 lines), all of which are linked into `SmatchetTests`. The same exclusion removes the 35 unit-tested `*Pure` and `_detail` files under `Ui/` along with the draw code.
27. **`v0.7.0` shipped without its Lua scripts.** `v0.6.9` packaged four; the publish presets turned the `Scripts` folder into a directory junction that the packaging step did not follow (Issue #3288, fixed by #3350; recorded as a release escape in `tests/release-escapes/3288.json`). `test-release-smoke.sh` checks only that a `Scripts` directory exists, so running it would not have caught this. It is a regression between two releases that no check compares.
28. **Some blocking checks can pass without checking anything.** The 2026-12-24 review ledger records, among others: the bucket-E lane passing with zero tests run; test drivers that judge by assertion count, so a test that throws counts as passed; and the nightly mutation gate skipping mutants whose search text no longer matches the source. This audit re-counted the last one: 11 of the 34 must-die mutants match nothing and are skipped as `SPEC-ERROR`, so the nightly result covers 23. These need fixing before any figure or gate in this report can be relied on.

## 4. Reaching 100% coverage

### 4.1 Decide which 100%

| Kind | What it proves | State today |
|---|---|---|
| Line | each line ran once | 77% of 40% of the code |
| Branch / condition | each decision went both ways | not measured |
| Mutation score | a test fails when the line is wrong | sampled once: 10 missing assertions in 62 mutants |
| Feature | each command, Lua binding, MCP tool, preference and tracker operation has a test | `command-contract-sweep` enumerates commands; no matrix for the rest |
| Configuration | each shipped build, renderer and platform ran the tests | findings 8–16 |
| Data compatibility | each released data format still opens | finding 17 |

Line coverage is the cheapest to reach and proves the least. The recommendation is 100% line and branch coverage of every non-excluded line, where each exclusion is written down and counted, plus a mutation floor. That is also what projects known for "100% coverage" mean by it.

### 4.2 Steps, in order

**Step 1. Make the number honest (days).**
Exclude `ThirdParty` (finding 3). Anchor the UI exclusion on the directory separator so it stops matching file names, and keep the `*Pure` and `_detail` files under `Ui/` in the measured set (finding 26). Widen the source filter from `Source*Core` to all of `Source/`. Count each line once. Publish a per-surface table in the job summary: measured, covered, not compiled. Re-measure before touching the floor: the first two changes move the number in opposite directions. Keep the blocking floor on today's surface and report the rest, so the change adds information and blocks nothing new.

**Step 2. Measure what already runs (one to two weeks).**
- Capture coverage of `Smatchet.exe` during the bucket-E, bucket-C and CLI-probe lanes. The CLI probes start the app with `--spawn`, so the capture has to follow child processes.
- Capture `SmatchetCommandsTests` and the fuzz corpus replay on Linux with `llvm-cov`.
- Add JaCoCo to the Gradle unit-test task.
- Merge the results per source line.

This will probably move whole-product coverage further than any amount of new tests, because the UI lanes already execute most of the 59K lines of draw code. It also removes the stated reason changed-line coverage is not gated ("it would misfire on every UI, Standalone and DX12 line the Windows test build never compiles").

**Step 3. Add branch coverage (one week).**
The repository already builds with clang-cl: the UBSan lane uses it, a `ninja-test-clang` preset builds the unit and Lua test rigs, and CI pins LLVM 22. Clang's source-based coverage (`-fprofile-instr-generate -fcoverage-mapping`) gives region and branch data on Windows and Linux with one tool, and that LLVM version also supports MC/DC. Make it the authority and keep OpenCppCoverage as a cross-check until the two agree.

**Step 4. Ratchet (days).**
- A committed per-file baseline that may only rise, replacing the 11-name list (the lint gates already work this way).
- A blocking floor on changed lines.
- 100% required for new files.
- Exclusions only through a `SMATCHET_DEVIATION(rule=coverage; …)` marker, so they are owned, dated and counted by the existing deviation tooling.

**Step 5. Close the gaps by kind of code.**

| Kind of code | Size | Approach |
|---|---|---|
| Pure logic below 100% | 95 measured files below 90% | Ordinary unit tests. Start with the updater, the offline queue and the two activity feeds. |
| Error paths | most of the uncovered lines in `Sync`, `Persistence`, `Tracker` | New seams: a file-system interface behind `FileIo` (open, write, rename, disk full), a SQLite VFS shim returning I/O errors and `SQLITE_BUSY`, a mid-body disconnect and a response delay on the tracker loopback fixture, a test executable with a failing `operator new`, one injectable clock. |
| `AppController` family | 48 files, 22K lines | Already run by the Linux rig; measure it (step 2), then build the same rig on Windows so the `_WIN32` branches run too. Continue the facet extraction the gap map describes. |
| UI draw code | 134 files, 59K lines | Measure bucket E. Extend the headless ImGui pattern that seven `tests/Core` files already use (a context with no renderer can run `NewFrame`/`Render`) to draw functions that only need state. Keep extracting `_detail` units. |
| Platform shims (Win32 clipboard, drop target, hotkeys, audio capture, DX12 bootstrap, crash handler) | about 4K lines | Integration tests against the real API where it works headless (clipboard, COM drop target, DX12 on WARP, a child process that crashes on purpose). The remainder becomes the exclusion list. |
| Standalone CLI | 15 files, 6K lines | Covered once the exe is measured under the CLI probes. |
| Plugins | 19 files, 8.6K lines | Widen the filter (tests exist). Fake audio device and hotkey seams for Whisper. |
| Unreal plugin | 10 files, 2.2K lines | Move the pure part of `SmatchetImGuiInputProcessor` (701 lines) into Core where doctest reaches it. Run Unreal Automation tests on a machine with the engine ([§ 5](#5-options-outside-github)). |
| Android bridge and Java | 5 native files, 2 Java classes | JaCoCo for Java, instrumented tests on the emulator, NDK clang coverage for the native side. |
| Defensive code that cannot run | unknown | One macro for "unreachable", excluded by rule and listed in the report. |

**Step 6. Then raise the standard.**
Branch coverage at 100% in the strict zones (`Tracker`, `Sync`, `Persistence`, `Config`, `Commands`, `Plugins/Mcp`). Make a mutant that no longer matches the source fail the gate (finding 28), then replace the fixed corpus with generated mutants on the lines each PR changes, with a nightly full sweep and a score floor.

### 4.3 Cost

About 117K raw lines are outside the measured surface, and 9K measured lines are uncovered. Steps 1 to 4 are infrastructure and are small. Step 5 is the bulk: the error-path seams are roughly a week each, and the test writing scales with the uncovered lines. A reasonable sequence of targets is whole-product union line coverage above 90% first, then 100% line and branch in the strict zones, then 100% of non-excluded lines everywhere. For scale, SQLite reaches 100% MC/DC with a test suite several hundred times larger than its source.

## 5. Options outside GitHub

Grouped by the gap each closes. Pricing and terms were not checked for this report and need confirming before adoption.

| Gap | Option | What it adds |
|---|---|---|
| No real GPU, no Unreal Engine, one OS image (findings 9, 14, 16) | A self-hosted runner: the development machine or a cloud GPU VM (Azure NV-series, AWS G4/G5), driven from GitHub Actions or from Buildkite, TeamCity or Jenkins | DX12 on a real driver, goldens for the DX12 path, stable perf hardware, an Unreal install for plugin build and Automation tests. Because the repository is public, such a runner must run only on pushes, tags and schedules, never on a fork's pull request. |
| Unreal plugin untested (finding 14) | Epic's Horde with BuildGraph, or `RunUAT BuildPlugin` plus the Automation framework on the runner above; Fab's own review when the plugin is listed | A compile against each supported engine version and in-editor tests. |
| Android never run on arm64 (finding 15) | Firebase Test Lab, AWS Device Farm, BrowserStack App Automate | Physical arm64 devices and manufacturer variants. |
| Fuzzing a few CPU-minutes a night (finding 20) | OSS-Fuzz if the project qualifies, otherwise ClusterFuzzLite or a dedicated machine | Continuous fuzzing with corpus growth and automatic regression cases. |
| Static analysis limited to CodeQL and lint (finding 22) | Coverity Scan and SonarCloud (free for public projects), PVS-Studio (free open-source licence), MSVC `/analyze`, Clang Thread Safety Analysis | A second and third opinion on defect classes tests do not reach: lock order, lifetime, unchecked returns. |
| No coverage trend or PR annotation (findings 1–5) | Codecov or Coveralls, fed from `llvm-cov` | History, per-PR changed-line view and merging of reports across lanes without custom scripts. |
| No branch or MC/DC data on MSVC (finding 2) | BullseyeCoverage or Coco, both commercial | Condition coverage on the MSVC build itself, if clang-cl coverage proves insufficient. |
| Mutation by hand (finding 7) | Mull (LLVM-based), dextool mutate, universalmutator | Generated mutants in place of a curated list. |
| Synthetic tracker fixtures (finding 18) | Sandboxes: a free Jira Cloud site, a GitHub test repository, Plane self-hosted in a container, the existing Linear workspace; `p4d` in a container for Perforce | Nightly contract runs against the real services, and recorded responses that are re-recorded on a schedule and diffed so API drift shows up as a diff. |
| No signal from the field (finding 25) | Opt-in crash reporting with a symbol server (Sentry, BugSplat or Backtrace over Crashpad), in line with the opt-in stance in `PRIVACY.md` | Crash-free rate per version, the only evidence about regressions no test anticipated. |
| Install paths checked only by this repository (findings 10, 17) | winget and Chocolatey packages, Microsoft Store | Each runs its own automated install validation on submission. |
| Concurrency and protocol reasoning (finding 19) | TLA+ or P for the offline queue and conflict merge; RapidCheck for property tests; deterministic simulation (seeded scheduler plus fault-injecting fakes) for `Sync`; CBMC or ESBMC for small pure parsers | Exhaustive checking of a model, or of the code within a bound. These are the only items here that give a proof and not a sample, and only over the model or bound they cover. |
| GitHub as a single point of failure | A mirror with an independent second build of each release, comparing hashes | Detects a tampered or non-reproducible release. It does not find regressions. |

Recommended first: the self-hosted GPU runner. It closes three findings at once and unlocks the Unreal tests. Second: the tracker sandboxes, because a tracker changing its API is a regression users see that no in-repository test can catch.

## 6. What "no regressions in a release" can and cannot mean

### 6.1 Why a literal guarantee is out of reach

- **Coverage does not mean a test would fail.** About one planted bug in six survived in code that was covered (finding 7).
- **The space of inputs, states and timings is unbounded.** Tests sample it.
- **The environment changes without a release.** Tracker APIs, Windows updates, GPU drivers and Unreal versions move while a published build stays the same.
- **Behaviour nobody wrote down cannot be checked.** A regression is a difference from intended behaviour, and intent that exists only in someone's head has no oracle.

### 6.2 The guarantee that can be made true

*A release is published only if every check in a written behaviour contract passes on every supported configuration: against the exact signed binaries where a check can drive them from outside, and against a test build with the same compiler and linker settings where it needs test code compiled in. Anything the contract does not cover is exposed to a small audience first and can be withdrawn.*

The guarantee is then exactly as wide as the contract. The work is to widen the contract, measure its width honestly ([§ 4](#4-reaching-100-coverage)), bind the release to it, and limit exposure.

### 6.3 The release gate

In order of value for effort. The first two need no new tests.

| # | Gate | Closes |
|---|---|---|
| R1 | **Release only a proven commit.** `release.yml` refuses a tag unless every other check on that exact commit is present and successful, including the after-merge lanes (a cancelled or skipped lane does not count), and unless the nightly lanes have been dispatched against the tag and passed. Stop cancelling after-merge lanes on `develop`. | 10, 11, 22 |
| R2 | **Test the bits that ship.** The workflow already creates the release as a draft. Before un-drafting: run the CLI probes, scenarios, screenshots and install smoke against the exact signed exe on DX12, and launch the light build. The UI test engine is not compiled into the shipped exe, so run the UI suite and `ctest` on a sibling Release/LTO build with the test code enabled. Extend the two smoke scripts to compare each package's file list with the previous release, which is the check that would have caught finding 27. | 8, 9, 10, 12, 27 |
| R3 | **Upgrade matrix.** For each of the last N releases: download it, install it, create data through the CLI (config, layouts, cache, an offline queue with pending writes, drafts), upgrade with the new installer, then assert that the data is intact, the queue replays and the layout loads. Also run the uninstaller, and one downgrade. | 17 |
| R4 | **Release fixtures kept forever.** At each release, store the config, cache database, field-catalog cache and layout files that build produced under `tests/fixtures/releases/<version>/`. A unit test opens every stored set with the current code. Add `PRAGMA user_version` to the cache so the format is explicit. *Status 2026-12-26: in place (`tests/fixtures/releases/README.md`); the capture is a dispatched workflow, not yet a step of the release workflow, and the v0.6.9 and v0.7.0 sets hold no field-catalog cache because the fixture backend publishes none.* | 17 |
| R5 | **Differential run against the previous release.** Drive the previous release's exe and the candidate with the same script (every CLI command, MCP tool and Lua binding against the fixture backends, plus the screenshot scenarios) and diff the JSON, the outgoing HTTP requests, the resulting database and the images. Each difference must match an entry in an approved-changes file reviewed with the release. This is the mechanical form of "existing functionality did not change". *Status: built (`scripts/publish/differential-run.py`; job `verify-differential` of `release.yml`, which `publish` waits for; lane `Release differential` on v0.7.0 against v0.6.9; a draft run on every develop commit). All four trackers, each against a local stand-in; the interface, the command line and the pictures with Jira only. Its first runs found two regressions in the published v0.7.0: no Lua scripts in the packages (fixed on develop, #3350) and the History and Comments fields missing from the Jira field list (#3482; fixed on develop, #2452 and #2476). All seven screenshot scenarios differ; they are held as effects of the missing scripts (the Scripting window opens with a Lua error), checked against the repository's golden pictures of v0.7.0 and not against the pictures of the run, which nobody has opened.* | the oracle problem |
| R6 | **Frozen contract surfaces.** Snapshot tests for the command list and argument schemas, MCP tool schemas, the Lua API, config keys, the database schema and per-backend request shapes. Changing a snapshot is a deliberate, reviewed act. | accidental interface breaks |
| R7 | **Soak the candidate.** Sanitizer rigs, both monkeys, the fuzzers and full perf run against the candidate commit for a fixed time with zero findings, and the release waits for them. *Status 2026-12-28: in place. `prove-commit` dispatches the command monkey, the UI monkey, the fuzzers and full perf at release size (`soak=release`; sizes and minimums in `scripts/publish/release-gate.json`) and counts a lane only when its newest release-size run ended with a passing proof job that compared what ran with the minimum. The sanitizer jobs of finding 13 are required too. First release-size runs: command monkey 73 minutes, fuzzers 1 h 53 min, perf 32 minutes, UI monkey 68 minutes (12 walks, 34,605 steps) on its fourth attempt; the first three attempts each found something (Issues #3469, #3479). Open: as things stand `prove-commit` refuses every release. Issue #3481 keeps the required Clang UI sanitizer job red, which `allow_open_findings` does not waive, and the lane-filed Issues #3400 and #3469 are open. #3479 (the app does not exit after a walk) is located by a dump, an unlimited wait in the DX12 frame wait, and not fixed; until it is, roughly every second UI monkey soak fails.* | 13, 22 |
| R8 | **Staged exposure.** Publish as a prerelease first; the updater already has an `includePrerelease` switch. After a set number of days without a regression report, promote the same binaries under the same tag without rebuilding: the updater's version comparison ignores a `-prerelease` suffix and it reads only the ten most recent releases, so a separate `-rc` tag would not behave as a channel. Keep the previous installer available, and test both the update and the rollback path first, since the updater is the recovery mechanism (finding 6). *Status 2026-12-29: in place, not yet exercised by a real release. `publish` makes a prerelease unless a manual run gives a written reason (`allow_full_release`); the workflow `release-promote.yml` later changes the flag of that one release and nothing else, after `release-gate.py promote` proved the tag, the publishing run, the files (`SHA256SUMS.txt`, build provenance, no change since publication), the minimum age (7 days), no open issue naming the version and no open lane finding. No workflow or publish script may delete or replace a public release (workflow lint). The updater's check, download guards and launch step are tested against stand-ins, and the upgrade matrix has two rows per published release that take an update back (#3487; they also fixed and now guard #3454). Not proven: the two workflows on GitHub itself and `gh attestation verify` against a real attestation, until the first release goes through; the updater's modal and the installer wizard end to end inside the app. Details: `scripts/publish/SIGNING.md`, "Staged exposure".* | whatever R1–R7 missed |
| R9 | **Every escape becomes a permanent test.** A regression found after release gets a postmortem naming the gate that should have caught it and a test added to the contract. The repository already does this for merge-gate escapes; extend it to releases. *Status 2026-12-30: in place, not yet exercised by a real release. The records are in `tests/release-escapes/`, one per issue: the versions, what escaped, the root cause as far as it is verified (otherwise "not established"), the gate that should have caught it and the test. `release-escapes.py check` proves on every pull request that each named test exists, cannot skip and is run by a lane a release reads, and that no record or test was taken away. `prove-commit` refuses while an issue names a published version (R8's rule, closed issues included since 2026-08-05) and has no record, while a record is open, and when the proof fails on the tagged commit; a manual run can waive the first two with a reason that names each issue (`allow_owed_escapes`). Seeded with the eleven issues the rule finds against 0.6.9 and 0.7.0: eight closed with fourteen tests (#3482 since its test of the command's answer), two decided by the owner as not escapes (#3454, #3535), one owed (#3168, whose fix is in review). A vulnerability has a private record: a reference and a state, closed on a named person's word. Issues that a scheduled lane filed stay with R7. Not proven: that a recorded test fails on its defect (the script reads sources, it does not run them); a regression reported without a version number, in a comment or outside GitHub; a defect that returns under an issue that already has a closed record, unless the issue is reopened; the workflow on GitHub itself until the first release goes through. Details: `scripts/publish/SIGNING.md`, "Release escapes".* | recurrence |

Releasing more often belongs with these. With R1 and R2 automated, a release every week or two carries tens of commits and not 979 (finding 25), which makes R5's diff reviewable and any regression quick to bisect.

### 6.4 What remains after all of it

Behaviour outside the contract, on configurations outside the matrix, triggered by an environment change after release. R8 limits how many users meet it and R9 ensures it is met once. That is the honest ceiling: no known regression can ship, and unknown ones are contained.

## 7. Suggested order of work

| # | Slice | Size | Findings |
|---|---|---|---|
| 1 | Fix the checks that can pass without checking anything, starting with the ledger's list | small | 28 |
| 2 | R1 + R2: bind the release to green checks, test the published binaries, compare package contents with the previous release; stop cancelling after-merge lanes | small to medium | 8–12, 27 |
| 3 | Coverage step 1: exclude `ThirdParty`, anchor the UI exclusion, widen the filter, per-surface report | small | 1, 3, 26 |
| 4 | R4: release fixtures and `user_version`; back-fill from `v0.6.9` and `v0.7.0` | small | 17 |
| 5 | Coverage step 2: measure the UI lanes, the Linux rig, fuzz replay and Java | medium | 4 |
| 6 | R3: upgrade matrix lane | medium | 17 |
| 7 | Updater tests (download, verify, install, rollback) and R8 prerelease channel. *Done 2026-12-29 except the in-app dialog and the installer wizard end to end (backlog: `docs/self-improvement/categories/test/2026-12-29-updater-in-app-end-to-end.md`).* | medium | 6 |
| 8 | Coverage steps 3–4: `llvm-cov` branch data, per-file ratchet, changed-line floor | medium | 2, 5 |
| 9 | R5 + R6: differential harness and contract snapshots | large | oracle |
| 10 | Self-hosted GPU runner: DX12 UI lane, Unreal build and Automation tests | medium, needs hardware | 9, 14, 16 |
| 11 | Fault-injection seams and the error-path tests they enable | large | 19 |
| 12 | Tracker sandboxes and scheduled contract runs | medium | 18 |
| 13 | Generated mutation testing on changed lines | medium | 7 |
| 14 | Refresh `testing-surface.md` from this report | small | 24 |

Slices 1 to 4 change workflows, scripts and test fixtures only. Each larger slice needs its own plan document before code, as the testing-surface roadmap prescribes.

## Method and limits

- The inventory was produced by two read-only sweeps (workflows; test tree). A separate reviewer then tried to refute the draft against the tree, and its corrections are folded in (findings 7, 9, 19, 23, 26–28 and gates R1, R2, R8). The claims this report relies on were re-checked against the files: goldens blocking, the renderer pin, the fuzz path filter, the UI-monkey mask, the mutation corpus size, the config fixture versions, the coverage floor and the unconsumed `ok_*` flags.
- Coverage figures come from one pull-request run, not from `develop` itself; `coverage.yml` does not run on pushes. Raw line counts include comments and blank lines, so the 39.6% share is an approximation of executable code.
- Run history (nightly results, the cancelled `develop` runs, release runs) was read through the GitHub API on 2026-12-25.
- Not determined: whether live branch protection matches `project.config.json`; whether the `release` environment has a required reviewer; whether the Linear secret is configured; which of the 239 UI-test skip sites fire in CI; how much of the unmeasured code the UI lanes reach (step 2 of [§ 4.2](#42-steps-in-order) answers this).
