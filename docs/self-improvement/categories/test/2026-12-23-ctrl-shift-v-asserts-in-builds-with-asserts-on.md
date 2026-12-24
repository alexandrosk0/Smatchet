# Ctrl+Shift+V trips an ImGui assertion in a build with asserts on

- **Category**: test
- **Priority**: P2
- **Date**: 2026-12-23
- **Observed on**: PR #2857, a local Linux UI-test build under Xvfb with asserts on.
- **Status**: open

## What happened

`ui_test.run --name=PasteAsPlainText_CtrlShiftV --spawn` ends with exit code 134, and `ui_test.run --all` stops at the same case, so a full UI run cannot finish in that build:

```text
imgui.cpp:11619: ImGui::ErrorCheckEndFrameSanityChecks(): Assertion `(key_mods == 0 || g.IO.KeyMods == key_mods) && "Mismatching io.KeyCtrl/io.KeyShift/io.KeyAlt/io.KeySuper vs io.KeyMods"' failed.
```

For the paste-as-plain-text chord, `Source/Core/src/Ui/SmatchetUI.cpp` (`if (pasteAsPlain)`) takes Shift out of `io.KeyMods` and `io.KeyShift` in the middle of the frame. At the end of the frame ImGui builds the modifiers again from the keys that are down, which still include Shift, and asserts that they equal `io.KeyMods`.

A build with `NDEBUG` compiles the check out. In a build with asserts on, a person pressing Ctrl+Shift+V should hit it too; only the test was run.

## Concrete next action

1. Put `io.KeyMods` and `io.KeyShift` back before the frame ends, once the text fields and the script editor have read them.
2. Done when `PasteAsPlainText_CtrlShiftV` and `ui_test.run --all` finish in a UI-test build with asserts on.
