# Whisper model download checks consent against the disk copy of the config

- **Category**: debt
- **Priority**: P3
- **Date**: 2026-11-29
- **Status**: open

## What happened

`ModelDownloader::Start` (`Source/Plugins/Whisper/ModelDownloader.cpp`) decides whether the user consented by reading `ConfigManager::Load()`, which is the file on disk, not the live config. The banner's `DispatchDownload` and the Preferences page's Download button therefore each call `ConfigManager::Save(cfg)` synchronously from a button click, so the fresh consent timestamp is on disk before `Start` runs. That is synchronous file I/O on the UI thread (a Pillar 2 site), and the `ModelDownloader::Start` read is a second synchronous disk read.

The `whisper-prefs-plugin-surface` plan moved both buttons into the plugin unchanged, and a review found that deleting the banner's Save breaks the download (consent is refused). The Save stays until `Start` takes the live config.

## Concrete next action

Give `ModelDownloader::Start` a `const TrackerConfig&` parameter and run `CanDownloadModel` against it instead of `ConfigManager::Load()`. Then delete both `ConfigManager::Save(cfg)` calls (the callers already report the config change, and the host persists it through `MarkPrefsDirty`), and update the comment in `ModelDownloader.h` that says the buttons save first. Cover it with a bucket-E test that clicks "Download + enable" against a fake downloader that only asserts `Start` was accepted.
