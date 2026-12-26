#pragma once

// Undo for a window-layout reset (docs/audits/INPUT_UX_AUDIT.md #90). A reset replaces the dock tree, the window
// rectangles, which windows are open and the side-bar settings. This keeps what it replaces, so the notification's
// Undo can put it back. UI-thread only; both calls touch the live dock tree and so belong at the end of a frame
// (see SmatchetUI_ResetLayoutToDefault for why).

#include <memory>

struct UiDrawSession;

namespace smatchet {
namespace ui {

struct LayoutSnapshot;

/// The layout as it is now: ImGui's own settings text, the open windows and the panel sides. Reads no file.
std::shared_ptr<const LayoutSnapshot> CaptureLayout(const UiDrawSession& d);

/// Puts `snapshot` back over whatever is there, and saves the settings that go with it. A window first opened after it
/// was taken keeps its rectangle, but not a dock slot: the dock tree is replaced. False, and nothing changed, when the
/// app has switched between the desktop and the mobile layout since.
bool RestoreLayout(UiDrawSession& d, const LayoutSnapshot& snapshot);

} // namespace ui
} // namespace smatchet
