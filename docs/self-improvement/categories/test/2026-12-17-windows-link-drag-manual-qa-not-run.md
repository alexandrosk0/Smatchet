# Windows link drag: the real drag from Chrome, Edge and Firefox was never run

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-17
- **Observed on**: PR #2756 (closed work item [03-windows-link-drag](../../../work/closed/03-windows-link-drag.md)). Merged on CI evidence alone; the manual QA sheet was not run.
- **Blocked by**: [`2026-12-11-native-drag-drop-ui-lane.md`](../tooling/2026-12-11-native-drag-drop-ui-lane.md) (automating a real OLE drag)
- **Status**: open

## What happened

The Windows OLE drop target now takes a dragged link or dragged text and hands it to the Jira link gesture. Every decision is covered by Linux unit tables and the Windows doctests drive the registered `IDropTarget` with a synthetic data object (5,356 doctest cases passed on the final head). What no test shows is a real drag, so these steps of the item's QA were not run, and acceptance criterion A12 is unproven:

- a Jira issue link dragged from the address bar or a page of **Chrome**, then **Edge**, then **Firefox**, opens a `Links:` view and names the issue in the toast;
- selected text holding `BLOOP-109` dragged from a chat window or web page opens the view for the key;
- while the **Open Jira links** consent dialog is open, a second dragged link shows "no drop" and releasing it does nothing;
- a link to a non-Jira page opens nothing and shows no "File not opened" message;
- a `.md` file from Explorer still opens in the Plan Docs viewer and a `.png` still shows "File not opened".

The design assumes a browser offers `UniformResourceLocatorW` and `CF_UNICODETEXT` and no `CF_HDROP` for a dragged link; that assumption is checked only against the fake data object. If a browser offered `CF_HDROP` for a link (a `.url` file), the drag would be a file drop and would not open the view.

## What would close it

Run the steps once on Windows with the three browsers and record the result on the next PR that touches `Win32FileDropTarget`, or here; or automate the drag with the helper-process case the tooling entry proposes, including its text variant.

Last-reviewed: 2026-12-22. Still open: the drag has to be done by hand on Windows from Chrome, Edge and Firefox, or automated by the blocking tooling entry.
