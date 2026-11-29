# Whisper plugin — agent rules

Scoped rules for `Source/Plugins/Whisper/` (the static push-to-talk dictation plugin: global hotkey, WASAPI capture, cloud and local transcription, the model catalog and downloader, the first-run setup banner and the Preferences page). Global rules stay in the root [`AGENTS.md`](../../../AGENTS.md). The plan that moved the banner and page here: [`docs/plans/whisper-prefs-plugin-surface.md`](../../../docs/plans/whisper-prefs-plugin-surface.md).

This is **not** a strict lint zone (the strict plugin zone is `Source/Plugins/Mcp/`), but the plugin-surface rules below are reviewed like one.

## Invariants

- **The subtree is CMake-gated.** The root `CMakeLists.txt` enters `Source/Plugins/Whisper/` only when `SMATCHET_WITH_WHISPER=ON` (Standalone; the DX12 and Unreal builds keep it OFF), so a TU here needs no `#if defined(SMATCHET_WITH_WHISPER)` of its own. A call into this directory from `Source/Core/` outside the capabilities below sits under that `#if`.
- **Core reaches the plugin through capabilities, not by name.** `WhisperPlugin::QueryCapability` answers `MainWindowBanner` (the first-run setup banner) and, once the page moves, `PreferencesPage`. Core UI includes no header from this directory. The only core-side includes are the composition root (`Source/Standalone/StandaloneAppBootstrap.cpp`) and the two `Commands/Scenarios/Whisper*Scenario.cpp` TUs, which use the `WhisperPlugin::SetMockTranscription` test seam.
- **A capability pointer is `static_cast<Cap*>(this)`.** `QueryCapability` converts to the exact capability base before the `void*`; `return this;` hands the host the wrong subobject under multiple inheritance. Capabilities are re-queried every frame and never cached.
- **Capability calls run on the UI thread and never block.** Background work goes through `IAppThreading::LaunchBackgroundTask` and comes back with `PostToMainThread`. A page or banner that throws is logged and disabled for the session by `PluginHost`.
- **The plugin owns its own visibility test.** The banner draws only while `!cfg.WhisperSetupCompleted`; core adds only the Zen-mode suppression. A banner that changed `cfg` returns `true`, and the host persists it through the debounced async save. Never call `ConfigManager::Save` from a draw path.
- **One downloader.** `banner::BannerOwnedDownloader()` is a function-local static owned by `WhisperSetupBanner.cpp`; the Preferences page polls the same instance, so a download started from the banner shows progress there.
- **Plugin TUs stay off `AppController.h` where they can.** New draw TUs take `IAppThreading&` and `UiDrawSession&`, so the `app-controller-fan-in` ratchet does not grow.
- **Config keys, schema ids and localization keys are fixed.** The `ai_voice.dictation.*` and `ai_voice.diagnostics.*` schema rows stay in core (`PreferencesSchema.cpp`); the `whisper.preferences.*` and banner localization keys keep their names.

## Before you edit

- **File map.** `WhisperPlugin.{h,cpp}` is the plugin (hotkey, capture, worker state machine, capabilities); `WhisperSetupBanner.{h,cpp}` the banner; `ModelCatalog` / `ModelDownloader` / `ModelDownloadPolicy` the local model fetch; `WhisperApiClient` / `WhisperApiKeyResolve` the cloud path; `WhisperLocal` the whisper.cpp wrapper; `HotkeyParse` / `GlobalHotkey_Win32` the push-to-talk hook; `SilenceTrim` / `WavWriter` / `WindowsAudioCapture` the audio path.
- **What runs where.** The ON path is Windows-only at runtime (WASAPI, the Win32 hook); the TUs also compile on Linux (`WindowsAudioCapture.cpp` stubs off-Windows). The hotkey, microphone and cloud round trips need hardware or network and have no bucket-E seam yet (`docs/self-improvement/categories/test/2026-11-28-whisper-hardware-probes-need-a-bucket-e-seam.md`).
- **Tests.** The banner has a bucket-E test (`tests/ui/whisper_setup_banner.test.cpp`); the pure helpers (`HotkeyParse`, `ModelCatalog`, `SilenceTrim`, ...) have doctests under `tests/Plugins/Whisper/`.
