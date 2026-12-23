#include "Ui/SmatchetToolWindowLayout.h"

#include "SmatchetDockNodeIds.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"

#include <algorithm>

namespace SmatchetToolWindowLayout {
namespace {

ImVec2 ClampToWorkArea(const ImGuiViewport& vp, const ImVec2& pos, const ImVec2& size) {
    const float maxX = (std::max)(vp.WorkPos.x, vp.WorkPos.x + vp.WorkSize.x - size.x);
    const float maxY = (std::max)(vp.WorkPos.y, vp.WorkPos.y + vp.WorkSize.y - size.y);
    return ImVec2((std::max)(vp.WorkPos.x, (std::min)(pos.x, maxX)), (std::max)(vp.WorkPos.y, (std::min)(pos.y, maxY)));
}

ImVec2 RightEdgePos(const ImGuiViewport& vp, const ImVec2& size) {
    return ClampToWorkArea(vp, ImVec2(vp.WorkPos.x + vp.WorkSize.x - size.x - 24.0f, vp.WorkPos.y + 48.0f), size);
}

// Less than a grabbable strip of the window is left inside the work area.
bool IsOffscreen(const ImGuiViewport& vp, const ImVec2& pos, const ImVec2& size) {
    return pos.x > vp.WorkPos.x + vp.WorkSize.x - 96.0f || pos.y > vp.WorkPos.y + vp.WorkSize.y - 72.0f ||
           pos.x + size.x < vp.WorkPos.x + 96.0f || pos.y + size.y < vp.WorkPos.y + 72.0f;
}

} // namespace

void Prepare(UiDrawSession& d, const Spec& spec) {
    const bool resetting = spec.FollowsLayoutReset && d.layoutForceDefaultsFrames > 0;
    const bool requested = resetting || d.pendingReDockWindows.count(spec.LayoutKey) > 0;
    const bool docked = SmatchetDockNodeIds::DockNextWindow(
        SmatchetDockNodeIds::DefaultDockSlotForLayoutKey(spec.LayoutKey), requested);
    if (docked) {
        // Consumed only against a live slot, so the redock still fires once a dead one comes back.
        d.pendingReDockWindows.erase(spec.LayoutKey);
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (vp == nullptr) {
        ImGui::SetNextWindowSize(spec.NoViewportSize, ImGuiCond_FirstUseEver);
        return;
    }
    // A forced dock owns the geometry: an Always position write alongside it sets PosUndock and cancels the dock
    // (taking the node with it if this was its last tab). Only the floating fallback may force a rect.
    const bool forceRect = spec.FollowsLayoutReset && requested && !docked;
    const ImGuiCond cond = forceRect ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
    const ImVec2 size((std::min)(spec.MaxSize.x, (std::max)(spec.MinSize.x, vp->WorkSize.x * spec.ViewportShare.x)),
                      (std::min)(spec.MaxSize.y, (std::max)(spec.MinSize.y, vp->WorkSize.y * spec.ViewportShare.y)));
    ImGui::SetNextWindowPos(RightEdgePos(*vp, size), cond);
    ImGui::SetNextWindowSize(size, cond);
}

void Repair(UiDrawSession& d, const Spec& spec) {
    // An expanded window is deliberately undocked and pinned to the work area every frame by
    // SmatchetWindowExpand::BeginWindow. Repairing it would fight that pin and leave a redock armed that fires
    // after the minimize.
    if (ImGui::IsWindowDocked() || SmatchetWindowExpand::IsCurrentWindowExpanded(d)) {
        return;
    }
    if (!ImGui::IsMouseDown(0) && !ImGui::IsMouseReleased(0)) {
        d.pendingReDockWindows.insert(spec.LayoutKey);
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    if (vp == nullptr) {
        return;
    }
    ImVec2 size = ImGui::GetWindowSize();
    const bool tooSmall = size.x < spec.RepairBelow.x || size.y < spec.RepairBelow.y;
    const bool resetting = spec.FollowsLayoutReset && d.layoutForceDefaultsFrames > 0;
    if (!tooSmall && !resetting && !IsOffscreen(*vp, ImGui::GetWindowPos(), size)) {
        return;
    }
    size.x = (std::min)((std::max)(size.x, spec.MinSize.x), vp->WorkSize.x * 0.92f);
    size.y = (std::min)((std::max)(size.y, spec.MinSize.y), vp->WorkSize.y * 0.88f);
    ImGui::SetWindowPos(RightEdgePos(*vp, size), ImGuiCond_Always);
    ImGui::SetWindowSize(size, ImGuiCond_Always);
}

} // namespace SmatchetToolWindowLayout
