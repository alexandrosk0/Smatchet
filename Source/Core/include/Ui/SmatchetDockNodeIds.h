#pragma once

#include "imgui.h"
#include <cstddef>
#include <cstdint>

// Dockspace node IDs assigned by the default layout ini.
// Every content window maps to exactly one of these slots; overlays/popups are excluded.
namespace SmatchetDockNodeIds {
constexpr ImGuiID kCentralNode = 0x00000002u;
constexpr ImGuiID kViewsColumn = 0x00000008u;
constexpr ImGuiID kPrimarySideBar = 0x00000004u;
constexpr ImGuiID kBottomPanel = 0x0000000Au;
constexpr ImGuiID kSecondarySideBar = 0x00000010u;

// Returns the default dock slot for a layout key, or 0 if the window is an overlay/popup.
ImGuiID DefaultDockSlotForLayoutKey(const char* layoutKey);

// Returns `slot` when that dock node currently exists, else 0.
//
// Guard every SetNextWindowDockID(<a constant above>, ImGuiCond_Always) with this. The
// constants name slots the DEFAULT layout cuts, and any of them can be gone at runtime:
// the user dragged the last tab out and the node collapsed, or the .ini is a layout saved
// before the default one cut that slot (kSecondarySideBar: Reset Layout adds it).
// Docking to a dead id does not fail loudly — ImGui mints an orphan root node at the
// window's current rect, so the window LOOKS docked while owning no slot in the dockspace,
// and the illusion only breaks when the user drags a splitter. Skipping the write instead
// leaves the window floating: visibly wrong, therefore fixable.
ImGuiID EnsureDockSlotAlive(ImGuiID slot);

// True when dock node `nodeId` is `slot` itself or sits anywhere below it (the user may have
// split a side bar, so a window's own node is often a child of the slot constant). Walks the
// parent chain with a hard bound; a 0 or unknown node is never inside any slot. Read-only —
// no node is created on a miss.
bool DockNodeIsWithinSlot(ImGuiID nodeId, ImGuiID slot);

// Dock the next window into `slot`: every time when `force`, else on FIRST USE only. Returns
// false, with nothing written, when the slot is dead (EnsureDockSlotAlive) — a caller holding a
// "dock it again" request consumes the request only on true, so it still fires once the node is
// back. The first-use write is skipped while a mouse button is held or released this frame: the
// window's dock id is 0 while it floats, so the write would override the drop target of the drag
// the user is performing. Use this instead of calling SetNextWindowDockID with a slot constant.
bool DockNextWindow(ImGuiID slot, bool force);

// DockNextWindow for a window that never forces its slot.
void DockNextWindowOnFirstUse(ImGuiID slot);

// Take window `name` (as passed to Begin) out of side bar slot `slot` before a forced dock write moves it to another
// slot. ImGui deletes a node when a dock write takes its last window, and then nothing could be docked there again
// until Reset Layout; undocked this way the empty node stays and takes no room. Does nothing when the window is not
// docked in `slot` itself. Call outside Begin/End, in the frame the move is written.
void LeaveSlotAlive(const char* name, ImGuiID slot);

// Iteration over every registered layout key (windows that have a default dock slot).
// Used by the live layout reset to arm a force-redock of all default windows.
size_t DefaultDockLayoutKeyCount();
const char* DefaultDockLayoutKeyAt(size_t i);
} // namespace SmatchetDockNodeIds
