#ifndef SMATCHET_UI_MOBILE_BACK_PURE_H
#define SMATCHET_UI_MOBILE_BACK_PURE_H

// What the phone's Back key does, decided from what the last drawn frame showed. Pure: no ImGui, no session.
// Doctest: tests/Core/MobileBackPure.test.cpp.

namespace smatchet {
namespace ui {

struct BackState {
    bool popupOpen = false;   // a popup, menu or dialog is up
    bool textActive = false;  // a text field or cell editor has the caret
    bool drawerOpen = false;  // the page drawer covers the page
    bool detailsOpen = false; // the ticket's Details pane is on screen
    bool homePage = true;     // the shown page is the one the app opens on
};

enum class BackLayer { Popup, TextField, Drawer, Details, Page, Leave };

/// The one layer a Back press closes: the topmost first, a page change after every overlay, and Leave (the system
/// takes the key and the app goes to the background) only when nothing is left to close.
inline BackLayer DecideBack(const BackState& s) {
    if (s.popupOpen) {
        // Also with the caret in one of its fields: the system took an earlier Back to hide the keyboard, so one more
        // press that only ended the typing would look like a dead key.
        return BackLayer::Popup;
    }
    if (s.textActive) {
        return BackLayer::TextField;
    }
    if (s.drawerOpen) {
        return BackLayer::Drawer;
    }
    if (s.detailsOpen) {
        return BackLayer::Details;
    }
    return s.homePage ? BackLayer::Leave : BackLayer::Page;
}

} // namespace ui
} // namespace smatchet

#endif // SMATCHET_UI_MOBILE_BACK_PURE_H
