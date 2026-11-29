# Whisper preferences hardware probes have no bucket-E seam

- **Category**: test
- **Priority**: P3
- **Date**: 2026-11-28
- **Status**: open

## What happened

`docs/plans/whisper-prefs-plugin-surface.md` moves the Whisper preferences page and the first-run banner into `Source/Plugins/Whisper`. Its § Verification covers the page and banner structure with bucket-E tests (`tests/ui/funcsize_preferences_tabs.test.cpp`, `tests/ui/whisper_setup_banner.test.cpp`). Four probes still depend on real hardware or network and stay manual: hotkey hot-rebind (Win32 hook), the microphone test (WASAPI), and the cloud and local transcription round trips.

## Concrete next action

Add a bucket-E test that drives the Whisper page with `WhisperPlugin::SetMockTranscription` and a fake capture seam in `WindowsAudioCapture`, so the mic test and the transcription round trip run without a device or the network. Then cover hotkey hot-rebind with a seam over `GlobalHotkey_Win32` (register / unregister calls recorded by a fake). The existing `WhisperDictationScenario` already uses the mock transcription seam and is the starting point.
