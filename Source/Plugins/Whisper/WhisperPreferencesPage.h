#pragma once

// The Whisper "AI & Voice" preferences page: the Voice dictation and Voice diagnostics sections.
// WhisperPlugin draws it from IPluginPreferencesPage::DrawPreferencesPage.

class IAppThreading;
struct UiDrawSession;
class WhisperPlugin;

namespace smatchet {
namespace whisper {
namespace prefs {

/// Draws both sections. UI thread only; background work goes through `app` (LaunchBackgroundTask
/// + PostToMainThread). `plugin` is the live plugin, used for the hotkey hot-rebind.
void DrawPage(WhisperPlugin& plugin, IAppThreading& app, UiDrawSession& d);

} // namespace prefs
} // namespace whisper
} // namespace smatchet
