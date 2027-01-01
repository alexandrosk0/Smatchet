#pragma once

// QuickCreateDraftKeys.h — where the Create issue window keeps its unsent text in the draft store (DraftStore.h),
// and how much its two fields hold. Shared by the window and by draft.save, which fills the same entries.

#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace drafts {

constexpr const char* kQuickCreateSummarySurface = "quickcreate.summary";
constexpr const char* kQuickCreateDescriptionSurface = "quickcreate.description";
/// Set when a create of the kept text failed in a way that may still have created the issue.
constexpr const char* kQuickCreateMaybeCreatedSurface = "quickcreate.maybe_created";
/// The pane the kept description was written for: its mention tokens hold that site's account ids.
constexpr const char* kQuickCreateMentionSiteSurface = "quickcreate.mention_site";
/// Set when draft.save wrote the kept text, not the user: the window says so.
constexpr const char* kQuickCreateSavedByCommandSurface = "quickcreate.saved_by_command";
/// One popup per running window, so one scope: in this process it always means this window's own draft. In the drafts
/// file each window has its own (DraftStore.cpp, WindowScopeInFile).
constexpr const char* kQuickCreateScope = "popup";

/// All of the above. The window reads and erases them in one step (GetAll, EraseAll): draft.save can write at any
/// moment, and its text must never be there without its note.
inline const std::vector<std::string>& QuickCreateSurfaces() {
    static const std::vector<std::string> surfaces = {kQuickCreateSummarySurface, kQuickCreateDescriptionSurface,
                                                      kQuickCreateMaybeCreatedSurface, kQuickCreateMentionSiteSurface,
                                                      kQuickCreateSavedByCommandSurface};
    return surfaces;
}

/// The entries that hold the user's text, and those that say something about it.
inline const std::vector<std::string>& QuickCreateTextSurfaces() {
    static const std::vector<std::string> surfaces = {kQuickCreateSummarySurface, kQuickCreateDescriptionSurface};
    return surfaces;
}
inline const std::vector<std::string>& QuickCreateNoteSurfaces() {
    static const std::vector<std::string> surfaces = {kQuickCreateMaybeCreatedSurface, kQuickCreateMentionSiteSurface,
                                                      kQuickCreateSavedByCommandSurface};
    return surfaces;
}

/// The fields' buffer sizes, the ending NUL included.
constexpr std::size_t kQuickCreateSummaryBufBytes = 1024u;
constexpr std::size_t kQuickCreateDescriptionBufBytes = 64u * 1024u;

} // namespace drafts
} // namespace smatchet
