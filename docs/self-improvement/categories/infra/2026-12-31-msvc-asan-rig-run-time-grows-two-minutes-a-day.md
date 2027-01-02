- 2026-12-31 · issue-3400 · [infra] · P2 — The MSVC ASan doctest rig grows about two minutes a day, and why is not established
  Details: as one process the instrumented rig of `sanitizer-nightly.yml` (job `sanitizer-nightly-rig`, preset
  `ninja-msvc-asan`, a Debug build) took 7.9 minutes on 2026-12-16, 13.3 on 12-20, 19.6 on 12-25, 28.5 on 12-29 and 30.7 on
  12-30, while the case count went from 5172 to 6966. Its 20-minute step limit stopped it on three nights (Issue #3400).
  The Clang rig (`ninja-clang-asan`, RelWithDebInfo) runs the same cases in 12 to 14 minutes. #3564 runs the MSVC rigs as 16
  ranges, 4 processes at a time (`scripts/ci/run-doctest-shards.py`): 12.9 minutes of a 35-minute limit for 7096 cases, and
  11.2 of 40 for the all-features rig (run 52853247320). That buys time and explains nothing. In that run the test time
  summed over the ranges was 39.9 minutes, and ten cases took 17 of them (seconds under four-way load): `RedactLogLine scans
  agree with the regex pipeline they replaced (differential)` 290, `CodeColorView::Tokenize — one very long token neither
  overflows the stack nor stalls` 168, `ParseCallstackText scans agree with the regex parser they replaced (differential)`
  140, `config.set survives the UI's next whole-config save for every allowlisted key` 78, two `Plane fetch — … (#3008)`
  cases 78 and 75 (not among the slowest on 12-28), `TextMerge::DiffSide gives up on texts too different to compare in a
  frame, not on long ones` 59, `Load never leaves an image from before a write in the cache` 44, `the roster is capped at
  the stored-user bound and stays parseable` 42, `RegexFirstBytes: never rules out a byte that a vendored language's
  pattern matches` 39. Between 12-26 and 12-30 the one-process time between `FrameLoopException.test.cpp` and
  `SmatchetAgentDebug.test.cpp` (file order) went from 5.5 to 14.1 minutes; no case was named for that growth, because the
  one-process runs printed no per-case times. Each run now lists its 15 slowest cases in the job summary and warns when a
  passed run used three quarters of its limit.
  Update 2027-01-02: the per-PR job `Sanitizer (ASAN via MSVC)` still ran the rig as one process. On 2027-01-01 and 01-02
  that step took 28 to 45 minutes in every run that ended, after a build of up to 25, and the 70-minute job limit cancelled
  job 164826199691 with no test failed. It now uses the same runner (16 ranges, 4 at a time, limit 35). The job limit
  stays 70. The lists of three nightlies answer part of the question: one new case is the largest growth, `AdfToMarkdown:
  no order of text, code, emoji and cards comes back as a mention` (#3560, 12-30), which converts all 20,412 orders of two
  and three pieces in three documents. It took 272, 296 and, on a slow runner, 620 seconds, more than the regex
  differential above; `CommentHtmlToMarkdown stays fast on hostile input (#3168)` adds 49 to 65. The sixteen ranges are
  equal in cases, not in time: 7 to 434 seconds in run 53135646133. Two checks in
  `MarkdownConvertAdf.test.cpp` still have a limit in seconds (10 and 20, the second for about 7 in this build); if one
  fails under the four-way load, move it to `tests/support/TimeGrowth.h`, as the cases beside it are.
  Concrete next action: make the regex-against-scanner differential cases cheaper under `_DEBUG` with
  `__SANITIZE_ADDRESS__` (fewer inputs, same properties; the Clang rig keeps the full set), or measure the MSVC lane as
  RelWithDebInfo and decide whether Debug iterator checks are worth more than twice the run time. No longer time limit
  without such a measurement.
  Status: open
  Last-reviewed: 2027-01-02
