#pragma once

#include "imgui.h"

struct UiDrawSession;

// Placement of tool windows. Prepare / Repair: one (MCP Server, Scripting) that docks in its default slot and, while
// floating, sits at the right edge of the work area; per-window numbers live in the spec, the rules are shared.
// FitOnAppear: one the user may leave floating anywhere (Annotate).
namespace SmatchetToolWindowLayout {

struct Spec {
    // Key in the default dock-slot table (SmatchetDockNodeIds) and in UiDrawSession::pendingReDockWindows.
    const char* LayoutKey;
    // First-use size: this share of the work area, kept between MinSize and MaxSize.
    ImVec2 ViewportShare;
    ImVec2 MinSize;
    ImVec2 MaxSize;
    // First-use size when there is no main viewport to measure.
    ImVec2 NoViewportSize;
    // A floating window smaller than this is broken and is put back at the right edge, at least MinSize large.
    ImVec2 RepairBelow;
    // A running layout reset (layoutForceDefaultsFrames) re-docks the window, or resets its floating rect. The
    // rect is also forced while a redock waits for a dead slot, on every frame until the slot is live again, and
    // Repair asks for that redock whenever the window floats: use it only for a slot the default layout always has.
    bool FollowsLayoutReset;
};

// Call before Begin: docks the next window into its slot, or gives it its first-use rect.
void Prepare(UiDrawSession& d, const Spec& spec);

// Call between Begin and End: a floating window asks for its slot back on the next frame, and one that is too
// small or mostly outside the work area is moved back in. Docked and expanded windows are left alone.
void Repair(UiDrawSession& d, const Spec& spec);

// Call between Begin and End: on the frame a floating window appears, moves it whole into the work area, and shrinks it
// first when it is larger than that. A saved place can be from a larger display. While the window stays open the user
// may drag it past an edge; docked and expanded windows are left alone.
void FitOnAppear(const UiDrawSession& d);

} // namespace SmatchetToolWindowLayout
