// SmatchetLinkGesture.h — the text slot of the Jira link gesture (work item 02, design C3): the seam through which
// dropped or pasted text reaches the gesture at the top of the next SmatchetUI::Draw.
//
// Hosts (the Windows OLE drop target, via the standalone host) call PostLinkTextDrop; nothing here includes ImGui or a
// platform header. PostFileDrop sends the http/https entries of a drop here and only real paths to the drop zones. The
// paste path posts with PostLinkTextPaste. There is one slot: a post while a text is pending is refused, so the first
// one wins, and a drop is kept only while LinkTextDropAcceptable() holds (outside Draw, and the end of the last Draw
// found no modal, no gesture in progress and the desktop mode). Text is cut to jira_links::kMaxTextBytes before it is
// kept. A log line names byte counts only, never the text.
//
// UI thread only, every function.

#pragma once

#include <cstdint>
#include <string>

namespace smatchet {
namespace linkgesture {
enum class Source : std::uint8_t;
} // namespace linkgesture

namespace ui {

/// Keeps dropped text for the next Draw unless LinkTextDropAcceptable() is false or a text is already pending.
/// `truncatedAtSource` says the sender already cut it.
void PostLinkTextDrop(std::string utf8, bool truncatedAtSource);
/// False while Core is inside SmatchetUI::Draw (an OS callback can run from a message loop inside a frame).
bool OsDropAcceptable();
/// OsDropAcceptable() and the flag the end of the last Draw wrote.
bool LinkTextDropAcceptable();

/// Keeps pasted text for the next Draw unless a text is already pending.
void PostLinkTextPaste(std::string utf8, bool truncated);
bool LinkTextPending();
/// Moves the pending text out and empties the slot. False, with the outputs untouched, when nothing is pending.
bool TakeLinkText(std::string& out, linkgesture::Source& outSource, bool& outTruncated);
/// Written at the end of Draw: no modal is open, no gesture is in progress, and the UI is in desktop mode.
void SetLinkTextDropAcceptable(bool acceptable);

/// Marks "inside Draw" for OsDropAcceptable while it lives. Nests: the mark ends with the outermost scope.
class DrawScope {
  public:
    DrawScope();
    ~DrawScope();
    DrawScope(const DrawScope&) = delete;
    DrawScope& operator=(const DrawScope&) = delete;
};

} // namespace ui
} // namespace smatchet
