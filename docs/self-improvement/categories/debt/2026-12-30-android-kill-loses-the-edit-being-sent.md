- 2026-12-30 · code-review · [debt] · P2 — Android: the grid edit being sent when the system kills the backgrounded app is lost

  Details: `SaveUnsentGridFieldEditsBeforeSuspend` (`Source/Core/src/SmatchetGridFieldEditPipeline.cpp`) writes the
  waiting edits to the offline queue on `APP_CMD_SAVE_STATE`, but leaves an edit whose request has started to its
  worker, so that it is not queued a second time. If the process is killed before that request ends, the edit is in
  no queue. A newer edit of the same cell also stays in memory until the request ends (the save returns false and the
  host logs it), so it is lost with it. Desktop differs: its clean exit cancels the send and queues it. Seen on the
  emulator on 2026-12-30 with a held PUT: the waiting edit of another row survived the kill, the held one did not
  reach the queue (the fake tracker answered it after the hold was lifted only because the request was already on
  the wire).

  Concrete next action: make the in-flight request safe to queue at suspend. Either the commit worker writes its
  queue row before it sends and removes it on success (the write-ahead form), or the save queues the in-flight edit
  with a marker that the replay skips when the request is later seen to have succeeded. Both need the replay to
  tolerate a write the tracker already has.
  Status: open
  Last-reviewed: 2026-12-30
