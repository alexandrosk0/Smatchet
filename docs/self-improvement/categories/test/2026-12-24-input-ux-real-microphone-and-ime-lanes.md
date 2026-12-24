# Tap-to-talk with a real microphone and CJK input with a real IME have no automated lane

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-24
- **Status**: open

## What happened

The input UX work ([plan](../../../plans/active/input-ux-leftover-30.md)) adds a setting that keeps recording after a tap on the dictation key, and glyphs for CJK text. The tap is covered by `tests/Core/WhisperHotkeyTapLatch.test.cpp` and by the bucket-E cases `AiComposer/DictationTap_*`, which run the hotkey's own press and release paths with a canned transcription. They skip the audio capture and the Win32 hook, and no test types through an input method editor.

## Concrete next action

Drive the tap through `GlobalHotkey_Win32::SetFakeHookForTests` and `WindowsAudioCapture::SetFakeDeviceForTests` in one test, so only the device itself stays uncovered. For the IME, feed composed characters through `ImGuiIO::AddInputCharacter` in a bucket-E case and check the glyphs.
