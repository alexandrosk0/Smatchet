// SmatchetFileDrop.cpp — the ImGui half of the file-drop seam (Ui/SmatchetFileDrop.h). The state
// machine and the claim rule are pure (Ui/FileDropRoutingPure.h); this TU adds the hit test against
// ImGui's window stack and draws the hover outline. UI thread only.

#include "SmatchetFileDrop.h"

#include "DroppedTextPure.h"
#include "FileDropRoutingPure.h"
#include "Logger.h"
#include "Ui/SmatchetLinkGesture.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <utility>

namespace smatchet {
namespace ui {

namespace {

filedrop::FileDropRouter& Router() {
    static filedrop::FileDropRouter router;
    return router;
}

/// The window ImGui would hover at (x, y) shares the zone window's root. Same walk ImGui's own
/// hovered-window pass makes (front to back over the windows that were active last frame).
bool ZoneWindowIsTopAt(const ImGuiWindow* zoneWindow, float x, float y) {
    ImGuiWindow* hovered = nullptr;
    ImGui::FindHoveredWindowEx(ImVec2(x, y), /*find_first_and_in_any_viewport=*/true, &hovered, nullptr);
    return hovered != nullptr && hovered->RootWindow == zoneWindow->RootWindow;
}

/// A modal is open and the zone's window is not the modal or inside it: ImGui blocks input to the
/// windows behind a modal, and a drop follows the same rule. FindBlockingModal also counts a modal
/// that was open last frame and has not been begun yet this frame (Active || WasActive), which a
/// mid-frame check needs: a zone drawn before the modal must still see it.
bool BlockedByModal(ImGuiWindow* zoneWindow) { return ImGui::FindBlockingModal(zoneWindow) != nullptr; }

void DrawHoverOutline(ImGuiWindow* window, const filedrop::DropRect& rect) {
    ImDrawList* drawList = window->DrawList;
    ImRect clip(window->OuterRectClipped);
    clip.ClipWithFull(ImRect(rect.MinX, rect.MinY, rect.MaxX, rect.MaxY));
    if (clip.IsInverted() || clip.GetWidth() <= 0.0f || clip.GetHeight() <= 0.0f) {
        return;
    }
    const float thickness = 2.0f;
    const float inset = thickness * 0.5f;
    drawList->PushClipRect(clip.Min, clip.Max, /*intersect_with_current_clip_rect=*/false);
    drawList->AddRect(ImVec2(rect.MinX + inset, rect.MinY + inset), ImVec2(rect.MaxX - inset, rect.MaxY - inset),
                      ImGui::GetColorU32(ImGuiCol_DragDropTarget), 0.0f, 0, thickness);
    drawList->PopClipRect();
}

} // namespace

void PostFileDrop(std::vector<std::string> pathsUtf8, float x, float y) {
    // A dropped URL is never a file: http/https entries go to the link gesture, other schemes are skipped.
    droptext::DroppedEntrySplit split = droptext::SplitDroppedEntries(std::move(pathsUtf8));
    if (!split.LinkText.empty()) {
        PostLinkTextDrop(std::move(split.LinkText), split.Truncated);
    }
    const std::size_t count = split.Paths.size();
    if (count == 0) {
        Router().PostDragLeave();
        return;
    }
    if (!Router().PostDrop(std::move(split.Paths), x, y)) {
        LOG_WARN("file drop: %zu path(s) not kept — %zu drops already wait for a frame", count,
                 Router().QueuedDropCount());
    }
}

void PostFileDragOver(float x, float y) { Router().PostDragOver(x, y); }

void PostFileDragLeave() { Router().PostDragLeave(); }

void FileDropBeginFrame() { Router().BeginFrame(); }

std::vector<std::string> FileDropEndFrameTakeUnclaimed() { return Router().EndFrameTakeUnclaimed(); }

bool FileDropZone(const char* zoneId, float minX, float minY, float maxX, float maxY,
                  std::vector<std::string>& outPaths) {
    filedrop::FileDropRouter& router = Router();
    if (router.Idle()) {
        return false;
    }
    if (ImGui::GetCurrentContext() == nullptr) {
        return false;
    }
    ImGuiWindow* window = ImGui::GetCurrentWindowRead();
    if (window == nullptr) {
        return false;
    }
    filedrop::DropRect rect;
    rect.MinX = minX;
    rect.MinY = minY;
    rect.MaxX = maxX;
    rect.MaxY = maxY;
    const bool blocked = BlockedByModal(window);

    bool claimed = false;
    if (router.HasFrameDrop()) {
        const float x = router.DropX();
        const float y = router.DropY();
        const bool mayClaim = filedrop::ZoneMayClaim(rect, x, y, !blocked && ZoneWindowIsTopAt(window, x, y), blocked);
        claimed = router.TryClaim(mayClaim, outPaths);
        if (claimed) {
            LOG_INFO("file drop: zone '%s' took %zu path(s)", zoneId != nullptr ? zoneId : "?", outPaths.size());
        }
    }
    if (router.HoverActive()) {
        const float x = router.HoverX();
        const float y = router.HoverY();
        const bool mayOutline =
            filedrop::ZoneMayClaim(rect, x, y, !blocked && ZoneWindowIsTopAt(window, x, y), blocked);
        if (router.TryTakeHoverOutline(mayOutline)) {
            DrawHoverOutline(window, rect);
        }
    }
    return claimed;
}

} // namespace ui
} // namespace smatchet
