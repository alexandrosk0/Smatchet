# The standalone drop target calls `GetData` on the UI thread at a drop

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-11
- **Observed on**: slice S6b of `docs/plans/active/input-ux-w3-attachments-drop-paste.md`, raised by both the opus `code-review` and the `security-review` passes as a Medium (Pillar 2).
- **Status**: open

## What happened

`Source/Core/src/Win32FileDropTarget.cpp` (`FileDropTarget::TakePaths`) calls `IDataObject::GetData(CF_HDROP)` synchronously inside `Drop`. `Drop` runs inside `glfwPollEvents` on the UI thread.

Under GLFW's old `WM_DROPFILES` path, the drag source's own process did that work and then posted the message. Now our UI thread waits on the source:
- a few milliseconds for a plain folder;
- seconds for a zip folder or a cloud placeholder, because the source extracts or hydrates the file inside `GetData`;
- without bound for a hung source.

No frame is drawn while it waits, and the only cue is the OS drag cursor, which belongs to the source.

The plan accepted this as a risk ("A slow or hung drag source blocks the UI thread at a drop"): it is one call per drop, there is none while hovering, and the work after it is bounded. S6b logs a `GetData` that takes longer than 100 ms, so a slow source shows in the log.

## Proposed fix

When the data object offers `IDataObjectAsyncCapability` and `GetAsyncMode` is TRUE:
1. Call `StartOperation`.
2. Marshal the data object to a worker, using `CoMarshalInterThreadInterfaceInStream` or the GIT.
3. On the worker, run `GetData` and `clipboard::ParseDropFilesBlock`, then post the paths back to the UI thread through the drop seam.
4. Call `EndOperation(hr, nullptr, DROPEFFECT_COPY)`.

Keep the synchronous path for sources that do not offer async mode.

Before building it, run `spike-hunter` with the slow-source test double from `docs/self-improvement/categories/tooling/2026-12-11-native-drag-drop-ui-lane.md`, to measure the real stall.

**Done when**: a drop from an async-capable source never blocks the UI thread for longer than a frame (the bucket-A test double asserts `GetData` runs off the owner thread), and the synchronous fallback still logs when it is slow.

Last-reviewed: 2026-12-22 (needs Windows: the stall is measured with a native OLE drag first)
