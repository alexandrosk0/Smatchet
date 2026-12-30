#pragma once

// CommentDraftKeys.h — where the comments window keeps the files attached to an unsent comment in the draft store
// (DraftStore.h). Shared by the window and by the clean-up of staged files, which must not delete a file a kept
// comment still names.

namespace smatchet {
namespace drafts {

/// The staged files of the post box, as the JSON of an IssueDraft with only its attachment list filled. Under the same
/// scope as the comment's text.
constexpr const char* kCommentsAttachmentsSurface = "comments_attachments";

} // namespace drafts
} // namespace smatchet
