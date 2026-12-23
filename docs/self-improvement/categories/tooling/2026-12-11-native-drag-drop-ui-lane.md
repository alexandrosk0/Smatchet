# No automated test drags a real file from another process onto the standalone window

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-11
- **Observed on**: slice S6b of `docs/plans/active/input-ux-w3-attachments-drop-paste.md` (the standalone Win32 OLE drop target).
- **Status**: open

## What happened

S6b replaced GLFW's `WM_DROPFILES` path in the standalone app with an OLE `IDropTarget`, so a drop zone is outlined while a file is held over the window. Both halves on our side are tested:
- bucket A: the target against a synthetic `IDataObject` (`tests/Core/Win32FileDropTarget.test.cpp`);
- bucket E: the seam from a posted drop through to a zone and the Plan Docs fallback (`tests/ui/plan_doc_viewer_external_open.test.cpp`).

The cross-process path is not tested by anything:
- Explorer's `DoDragDrop`, the OS drag cursor, `RegisterDragDrop` on a real GLFW window, and the frame loop waking for OLE calls while in `glfwWaitEventsTimeout`;
- the timing of a drop from a zip folder or a cloud placeholder, where `GetData` blocks the UI thread while the source extracts or hydrates the file.

The plan's probes for these could not run in an agent session, which has no interactive desktop drag.

## Proposed fix

A Windows UI-lane case:
1. Start the app with `--spawn`.
2. In a helper process, create an `IDataObject` holding `CF_HDROP` for a temp `.md` file, and call `DoDragDrop` from a thread that moves the pointer over the window with `SendInput`.
3. Assert, in order: a hover frame shows the outline (`FileDropRouter::HoverActive`); after the drop the Plan Docs viewer has the file open; and the log holds exactly one delivery, which proves `WM_DROPFILES` did not also deliver it.

Then time the same drop with a source whose `GetData` sleeps, to pin the slow-source `LOG_WARN`.

A second variant covers a text drop (work item 03-windows-link-drag): the helper's `IDataObject` holds `UniformResourceLocatorW` (and again `CF_UNICODETEXT`) with a Jira issue link, and the case asserts that a `Links:` view opens in a new pane through the text seam, with no file-drop hover or leave posted.

**Done when**: the case runs in the Windows UI lane, and it is green on a hosted runner, or it is marked advisory with the reason.

Update 2026-12-22: still open. Needs an interactive Windows desktop for `DoDragDrop` and `SendInput`; whether a hosted runner offers one has to be tried on Windows.

Last-reviewed: 2026-12-22
