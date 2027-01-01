- 2026-12-30 · code-review · [test] · P2 — Android: the background-kill check, the link check and the look of the phone screens are run by hand

  Details: `docs/mobile/PHASE0_MANUAL_VERIFICATION.md` VC-14b (unsent grid edits survive a background kill) and VC-14c
  (a link opens the browser) are manual steps on the emulator, and the phone screens of plan `android-touch-first-run`
  have no reference image. The logic under VC-14b is covered on desktop by the `BulkFieldEdit/Suspend_*` UI tests and
  the launcher seam by `tests/Core/ExternalOpen.posix.test.cpp`; what no test runs is the Android side:
  `APP_CMD_SAVE_STATE` reaching `SmatchetUI::SaveBeforeSuspend`, and the JNI call into
  `SmatchetActivity.openExternalUrl`. On 2026-12-30 both were run by an agent on `emulator-5554` against a fake Jira
  on the host (hold a PUT, edit two rows, Home, `am kill`, reopen; double-tap a ticket key), not by a script.

  Concrete next action: a driver under `scripts/dev/` for the emulator (it refuses any device that is not
  `emulator-*`) that starts the fake Jira, runs the VC-14b steps with `adb shell input`, and asserts on the pulled
  `pending_field_edits` rows and the fake's request log; for VC-14c it asserts on the `ActivityTaskManager: START`
  logcat line. For the look of the phone screens, the same driver takes a screenshot of the first-run page and of the
  grid at a fixed emulator profile and compares each with a reference image the owner approved
  (`agent-layer/docs/agent-rules/golden-image-approval.md`). It joins the emulator smoke harness of `tooling.md`
  (`android-emulator-mvp-smoke-harness`).
  Status: open
  Last-reviewed: 2026-12-30

  Added with the touch and first-run change (same plan): the Android host's finger routing (`RouteTouchEvent`), the
  keyboard pan and its position shift for the ImGui backend's pointer events (`OnInputEvent`), and the keyboard raise
  rule were also checked by hand on the emulator. Their rules are unit-tested (`tests/Core/AndroidTouchRoutePure.test.cpp`);
  the `AInputEvent` reading and the pan applied to the drawn frame are not. The driver above should cover: a tap on a
  low grid cell with the keyboard up lands on that cell, with touch gestures Auto and Off.

  Added with plan `android-phone-shell-polish`: that `AKEYCODE_BACK` reaches `SmatchetUI::HandleBack` (`adb shell input
  keyevent 4` with a menu open, with Details open, and at the top level, where the app leaves the screen), and that the
  keyboard's real height reaches `SmatchetSetHostKeyboardHeight` (Connect on the first-run page can be scrolled above
  the keyboard). What each does in the core is covered by `MobileBack/*` and `MobileFirstRun/Connect_ReachableAboveTheKeyboard`.
