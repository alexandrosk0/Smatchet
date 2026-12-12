// SmatchetFileDrop.h — the OS file-drop seam between a host and the UI's drop zones.
//
// Plan input-ux-w3-attachments-drop-paste, contract 15 (audit findings #54 / #137).
//
// Hosts call the three Post… functions; nothing here includes GLFW or a platform header. The
// standalone host's GLFW drop callback posts a drop, and its OLE drop target (S6b) also posts the
// hover. Coordinates are main-viewport client coordinates: the space of `io.MousePos` (multi-viewport
// is not enabled anywhere in Source/).
//
// A drop waits one frame. SmatchetUI::Draw calls FileDropBeginFrame() before any window draws, each
// zone calls FileDropZone() while its window is the current window, and at the end of Draw
// FileDropEndFrameTakeUnclaimed() hands a drop no zone claimed to the Plan Docs viewer (today's
// behaviour). Plugin windows the host draws after SmatchetUI::Draw (the Scripting and Lua script
// windows) come too late to claim; a drop over one still falls back, because a zone behind it fails
// the topmost-window test. A zone may claim when the point is inside its rect, its window is the
// topmost window at that point (compared by root window, so a child region inside the zone's window
// does not hide it), and no modal above its window blocks it. The first zone to claim takes every path. Nothing is
// cached between frames, so a zone that is not drawn cannot claim.
//
// UI thread only, every function.

#pragma once

#include <string>
#include <vector>

namespace smatchet {
namespace ui {

void PostFileDrop(std::vector<std::string> pathsUtf8, float x, float y);
void PostFileDragOver(float x, float y);
void PostFileDragLeave();

void FileDropBeginFrame();
std::vector<std::string> FileDropEndFrameTakeUnclaimed();

/// Call while the zone's window is the current ImGui window. `zoneId` names the zone in the log.
/// Returns true, with `outPaths` filled, when this zone claims this frame's drop. While a file is
/// held over the zone (and the zone is the first that may take it) it also draws the hover outline
/// in `ImGuiCol_DragDropTarget`. With no drop and no hover it returns after one flag read.
bool FileDropZone(const char* zoneId, float minX, float minY, float maxX, float maxY,
                  std::vector<std::string>& outPaths);

} // namespace ui
} // namespace smatchet
