# Nothing proves Ctrl+V attaches a copied file or image inside the Unreal plugin

- **Category**: tooling
- **Priority**: P3
- **Date**: 2026-12-23
- **Observed on**: slice S8 of `docs/plans/input-ux-w3-attachments-drop-paste.md` (its § Verification, Manual residue).
- **Status**: open

## What happened

Ctrl+V / Shift+Insert in the new-issue row and the comment box attach copied files or an image. The routing and the Windows clipboard reader are shared code and are tested in the standalone app and in the unit rig. In the Unreal plugin the key first passes through `FSmatchetImGuiInputProcessor::HandleKeyDownEvent` (`Source/UnrealPlugins/SmatchetImGuiPlugin/Source/SmatchetImGuiPlugin/Private/SmatchetImGuiInputProcessor.cpp`), which sends the chord with `SmatchetHost_ApplyKeyChordDown` and holds back the character while a modifier is down. Read from the code, the chord should reach ImGui. No one has run it: there is no Unreal CI lane, and an agent session has no Unreal editor.

Not known:
- whether the editor or PIE takes Ctrl+V before the input processor when a level or a text widget had the focus last;
- whether the clipboard still offers the file or image at that point (Unreal's own clipboard code may have it open).

## Proposed fix

Until there is an Unreal lane, one manual probe by whoever next builds the plugin, recorded here:
1. Open Smatchet in the editor, open the new-issue row on a Jira pane and put the caret in Summary.
2. Copy an image, press Ctrl+V: a chip appears. Copy a file in Explorer, press Ctrl+V: a chip appears. Copy text, press Ctrl+V: it is typed into the field and no chip appears.
3. Repeat in the comment box, and once with Shift+Insert.

The automated form is an Unreal automation test that feeds an `FKeyEvent` for Ctrl+V to the input processor with a fake `IClipboardAttachmentSource` installed, and asserts the staged file.

**Done when**: the probe's result is recorded here and any failure is filed as a GitHub Issue, or the automation test runs in a lane.
