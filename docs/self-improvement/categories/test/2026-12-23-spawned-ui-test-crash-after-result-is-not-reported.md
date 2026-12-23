# A spawned UI-test run that crashes after writing its result still passes

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-23
- **Observed on**: a filtered `ui_test.run --spawn` (`DialogContract`) on Linux, and the code review of the fix.
- **Status**: open

## What happened

Filtered bucket-E runs crashed on the frame after the last test, because destroying the test engine left the ImGui item hook on. The fix is `DestroyUiTestEngine` in `Source/Core/src/Commands/Scenarios/UiTestScenario.cpp`. In a build without MCP the run is in-process, so the drivers saw the missing result and failed. Two gaps remain, the first read from the source only, the second reproduced in a small harness but not in the app:

1. **The `--spawn` parent does not look at the child again once the result file exists.** `AwaitSpawnResultFile` returns `kExitOk` and the caller sends `app.quit` and returns `kExitOk` (`Source/Standalone/CliDispatch.cpp`). A child that dies in between is reported as a pass.
2. **Cancelling in the middle of a test can assert before the teardown.** `UiTestScenario::OnCancel` calls `ImGuiTestEngine_GetResult`, which asserts while a test is running. In a build with asserts on, the timeout path then loses the partial results it exists to print.

## Concrete next action

- After `app.quit`, wait a bounded time for the child and report a crash exit code as a failure, with a test that makes the child exit non-zero after its result is written.
- In `OnCancel`, stop the engine (or count the finished tests from the test list) before reading the result, with a run cancelled mid-test.

Last-reviewed: 2026-12-23
