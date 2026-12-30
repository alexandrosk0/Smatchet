# The Linux test loop leaves out most of the unit suite

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-30
- **Observed on**: #3541, `tests/Core/KeybindingsConfig.test.cpp`
- **Status**: open

## What happened

The keyboard guide got a new text for one fixed key, `FixedShortcuts.h` did not. The test that compares the two is only in `SmatchetTests`, and the presets used for a Linux check (`ninja-test-linux`, `posix-core-check` with `SmatchetCommandsTests`) do not build that target. Lint, docs and about 4,000 local cases passed; the Windows coverage job failed an hour later.

`SmatchetTests` does build on Linux: `cmake --build --preset posix-core-check --target SmatchetTests`. It runs 6,928 cases in a few minutes. One fails there and passes on Windows: the UTF-16 environment block in `SubprocessCapturePure.test.cpp`, because `wchar_t` has 32 bits on Linux.

The same push failed the bats job: a new `tests/support/` header was not in the list of `scripts/dev/lib/ui-test-driver.sh`. The suite that checks it was not run before the push either.

## What would close it

Make that one case Windows only or independent of the size of `wchar_t`, then name the target in the build guide as part of the check before a push.

Three smaller gaps:

- Name `tests/bats/ui_test_driver_lib.bats` as a check for changes under `tests/support/` and `tests/ui/`.
- That suite misses a header included by a relative path: `tests/ui/ai_prefs_autosave_flow.test.cpp` includes `../support/DrainDispatcher.h`, which is not in the list.
- MSVC with `/W4` and `/WX` stops at an unused parameter (C4100); the Clang build leaves that warning out on purpose. One in `tests/ui/tracker_link_gesture.test.cpp` stopped the Windows UI build of the same PR. Compiling only the changed files with `-Wunused-parameter` finds it in a minute.
