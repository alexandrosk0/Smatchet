# The Whisper banner's "Download + enable" button has no bucket-E case

- **Category**: test
- **Priority**: P3
- **Date**: 2026-12-23
- **Status**: open

## What happened

`tests/ui/whisper_setup_banner.test.cpp` covers "No thanks", Zen mode and the answered state, but no test clicks "Download + enable". The consent check behind it is unit-tested (`tests/Plugins/Whisper/ModelDownloaderConsent.test.cpp`); what the click does to the config and the banner is not. Clicking it for real starts a model download.

## Concrete next action

Draw the banner through `WhisperPlugin::DrawMainWindowBanner` with an `IAppThreading` that keeps the background task instead of running it, click the button, and check the model, the enabled flag, the consent stamp and the progress state. The downloader is a process-wide static that then stays "running", so it also needs a way for a test to finish or reset it without the network.
