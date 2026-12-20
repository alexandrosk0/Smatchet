#pragma once

// The `preferences.search.focus` command's hand-off to the Preferences window: the command opens and
// raises the window, then asks for the caret in its settings search box. Defined in
// SmatchetPreferencesUi.cpp, which owns the request: the next Preferences draw no popup holds the
// keyboard takes it, and a request no draw took within a few frames expires (the window did not
// come up) instead of pulling the caret in later, unasked. UI thread only.

struct UiDrawSession;

namespace smatchet {
namespace ui {

void RequestPrefsSearchFocus();

/// Help, Keyboard Shortcuts and `app.shortcuts.open` (F1, ?): open Preferences on the shortcut page, with any
/// settings search cleared, and ask for the caret in the page's filter box. Same expiry as the search request.
/// The mobile shell opens the page the same way but gets no caret, which would raise the on-screen keyboard.
void OpenShortcutEditor(UiDrawSession& d);
/// True while that request waits for the filter box, so the page can expand its section first.
bool ShortcutFilterFocusPending();
/// The filter box takes the request on the first frame no popup holds the keyboard.
bool TakeShortcutFilterFocusRequest();

#if defined(SMATCHET_BUILD_UI_TESTS)
/// Bucket-E seam: how many times Enter in the settings search sent the keyboard to the first matching
/// setting. A test cannot rely on where ImGui's navigation lands, which depends on how the test drives
/// window focus; this says the decision itself was made.
int PrefsSearchFirstMatchFocusCountForTest();
#endif

} // namespace ui
} // namespace smatchet
