# The Whisper Preferences page stats the model files on every frame

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-29
- **Observed on**: independent branch review of PR #2573 (`whisper-prefs-plugin-surface`); the code moved unchanged from `SmatchetPreferencesUi_Whisper.cpp`.
- **Status**: open

## What happened

`DrawWhisperModelPicker` in `Source/Plugins/Whisper/WhisperPreferencesPage.cpp` calls `IsModelPresent` once per catalog entry plus once more, every frame the AI & Voice page is open. Each call is a filesystem stat on the UI thread, a Pillar 2 site. The page has no cache for the answer.

## Concrete next action

Cache the presence check per model directory and refresh it when a download completes or the page opens, so the draw reads a bool. Cover it with a bucket-E test that a download completing flips the shown state.
