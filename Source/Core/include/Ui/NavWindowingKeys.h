#pragma once

struct ImGuiContext;

namespace smatchet {
namespace ui {

/// Frees Ctrl+Tab and Ctrl+Shift+Tab for the pane.next / pane.prev keys (INPUT_UX_AUDIT.md #145). With
/// NavEnableKeyboard on, Dear ImGui opens its window switcher on those chords through
/// ImGuiContext::ConfigNavWindowingKeyNext / Prev, over the same press. Clearing the two turns the switcher
/// off. Call it once per ImGui context, right after the context is created, from every host that enables
/// keyboard navigation.
void ReleaseNavWindowingKeysForPaneTabs(ImGuiContext* ctx);

} // namespace ui
} // namespace smatchet
