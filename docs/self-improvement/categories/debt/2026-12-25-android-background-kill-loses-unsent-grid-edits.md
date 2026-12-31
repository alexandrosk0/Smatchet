- 2026-12-25 · code-review · [debt] · P2 — Android: grid edits not sent yet are lost when the system kills the backgrounded app

  Details: `PersistSavedState` (`Source/Mobile/Android/android_main.cpp`, `APP_CMD_SAVE_STATE`) saves the layout and waits
  for queued cache writes, but not for grid edits. Frames stop on pause and `StashUnsentGridFieldEditsForShutdown` runs
  only on a clean exit, so a kill in the background drops `UiDrawSession::queuedFieldEdits`. Since a tick-box dropdown
  sends its ticks as one edit when it closes (`GridListEdit.h`), ticks in a dropdown left open are dropped too; before
  that, each tick was queued at once and usually sent while the app was still open. Found by reading the code, not run
  on a device.

  Concrete next action: on `APP_CMD_SAVE_STATE`, finish the open lists (`gridlist::FinishNow`) and write the unsent edits
  to the offline queue, bounded in time like `FlushPendingCacheWrites`. The app may resume instead of being killed, so
  an edit written there must leave `queuedFieldEdits`, and one whose request already started must not be queued twice.
  Needs a check on an Android device or emulator: tick two labels, press Home, kill the process, reopen.
  Status: applied (2026-12-30, plan `android-touch-first-run`: `SmatchetUI::SaveBeforeSuspend` finishes the open
  lists and writes the waiting edits to the offline queue from `APP_CMD_SAVE_STATE`. An edit whose request is in
  flight at the kill is still not written; that part is the open entry
  `2026-12-30-android-kill-loses-the-edit-being-sent.md`.)
  Last-reviewed: 2026-12-30
