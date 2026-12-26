#pragma once

#include "imgui.h"

#include <string>

// The two read-only versions at the top of the conflict resolver's text pane, "mine" and "theirs", each with the
// lines it changed marked (INPUT_UX_AUDIT.md #114). UI thread only.

namespace smatchet {
namespace ui {

/// Draws both versions side by side, each pane `size`. Marks are taken against `original`, the text both edits
/// started from; without one (an older queued edit) each version is compared with the other. Returns the version
/// whose "Copy to resolved" was pressed this frame, or nullptr.
const std::string* DrawConflictPanes(const std::string& mine, const std::string& theirs, const std::string& original,
                                     const ImVec2& size);

#if defined(SMATCHET_BUILD_UI_TESTS)
/// The marks a pane drew in its last frame, as "<line><mark>" words with lines from 1: "2~ 4+". "too large" when the
/// texts were not compared, "clipped" when the pane was scrolled out of the dialog.
std::string ConflictPaneMarksForTest(bool mine);
#endif

} // namespace ui
} // namespace smatchet
