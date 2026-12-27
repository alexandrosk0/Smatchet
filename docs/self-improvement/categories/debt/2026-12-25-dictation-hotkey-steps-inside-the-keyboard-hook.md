# Dictation hotkey steps run inside the Windows keyboard hook (suspected, not reproduced)

- **Category**: debt
- **Priority**: P2
- **Date**: 2026-12-25
- **Status**: open

## What happened

`LowLevelKeyboardProc` (`Source/Plugins/Whisper/GlobalHotkey_Win32.cpp`) calls the press and release steps directly, and a release waits there for the microphone to stop. Since the steps are serialised (audit #104), a press that arrives while a cancelled or too long clip is still ending waits there as well.

Suspected by a reviewer, not reproduced: Windows may drop a low-level hook whose callback is slow several times, and the hotkey would then do nothing until it is registered again.

## Concrete next action

Try to reproduce it with the fake capture device's slow stop. If it is real, let the hook only queue presses and releases, in order, to one worker that runs the steps, and test that a slow stop does not delay the callback.
