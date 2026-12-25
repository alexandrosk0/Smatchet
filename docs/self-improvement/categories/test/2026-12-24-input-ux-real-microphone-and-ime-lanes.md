# Tap-to-talk with a real microphone and CJK input with a real IME have no automated lane

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-24
- **Status**: open

## What happened

The input UX work ([plan](../../../plans/active/input-ux-leftover-30.md)) adds a setting that keeps recording after a tap on the dictation key, and glyphs for CJK text. The tap is covered by `tests/Core/WhisperHotkeyTapLatch.test.cpp`, by the bucket-E cases `AiComposer/DictationTap_*` with a canned transcription, and by `WhisperCapture/*`, which run it with a stand-in for the Win32 hook and for the capture device. No test records from a real device, and none types through an input method editor.

## Concrete next action

Decide whether one lane with a virtual audio device is worth its upkeep; without it the device itself is checked by hand with "Test microphone" in Preferences. For the IME, feed composed characters through `ImGuiIO::AddInputCharacter` in a bucket-E case and check the glyphs.
