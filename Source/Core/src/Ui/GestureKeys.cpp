#include "Ui/GestureKeys.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiTable, the nav rectangle

namespace smatchet {
namespace ui {

namespace {

// UI-thread only, like every caller: the commands hop to the UI thread before posting.
GestureKeyLatch& Latch() {
    static GestureKeyLatch latch;
    return latch;
}

// The column of `table` where the visible part of the item with the keyboard starts, or -1 when the keyboard is
// elsewhere. A row selectable that spans every column starts in the first one in view; a header is as wide as its own
// column.
int FocusedColumn(const ImGuiTable& table) {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* const window = g.NavWindow;
    if (window == nullptr || window != table.InnerWindow || g.NavId == 0) {
        return -1;
    }
    const ImRect item = ImGui::WindowRectRelToAbs(window, window->NavRectRel[g.NavLayer]);
    // Any visible part counts from side to side: in a table that scrolls sideways a row's middle can be out of view.
    const ImRect& view = table.OuterRect;
    const float left = ImMax(item.Min.x, view.Min.x);
    const float right = ImMin(item.Max.x, view.Max.x);
    const float centerY = item.GetCenter().y;
    if (item.IsInverted() || left >= right || centerY < view.Min.y || centerY >= view.Max.y) {
        return -1;
    }
    // A selectable reaches a few pixels into the padding on its left: test a point just inside it.
    const float x = left + ImMin((right - left) * 0.5f, ImGui::GetFontSize() * 0.5f);
    for (int order = 0; order < table.ColumnsCount; ++order) {
        const int n = table.DisplayOrderToIndex[order];
        const ImGuiTableColumn& column = table.Columns[n];
        if (column.IsEnabled && x < column.MaxX) {
            return n;
        }
    }
    return -1;
}

int CurrentFrame() { return ImGui::GetCurrentContext() != nullptr ? ImGui::GetFrameCount() : 0; }

} // namespace

void PostGestureKey(GestureKey key) { Latch().Post(key, CurrentFrame()); }

bool TakeGestureKey(GestureKey key, bool targetHasFocus) {
    if (!targetHasFocus) {
        return false;
    }
    return Latch().Take(key, CurrentFrame());
}

bool TakeGestureKeyForCurrentWindow(GestureKey key) {
    if (ImGui::GetCurrentContext() == nullptr) {
        return false;
    }
    return TakeGestureKey(key, ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows));
}

void ResizeTableColumnFromKeys(const char* tableId) {
    ImGuiTable* const table = ImGui::TableFindByID(ImGui::GetID(tableId));
    // keyboard-equivalent: native(this is the keyboard path itself)
    if (table == nullptr || (table->Flags & ImGuiTableFlags_Resizable) == 0) {
        return;
    }
    int n = FocusedColumn(*table);
    if (n < 0) {
        return;
    }
    // The last column of a table that fills its width has no divider on its right: move the one on its left.
    float direction = 1.0f;
    if ((table->Columns[n].Flags & ImGuiTableColumnFlags_NoResize) == 0 &&
        (table->Columns[n].Flags & ImGuiTableColumnFlags_NoDirectResize_) != 0) {
        n = table->Columns[n].PrevEnabledColumn;
        direction = -1.0f;
    }
    if (n < 0 || (table->Columns[n].Flags & ImGuiTableColumnFlags_NoResize) != 0) {
        return;
    }
    float delta = 0.0f;
    if (TakeGestureKey(GestureKey::TableColumnGrow, true)) {
        delta += 1.0f;
    }
    if (TakeGestureKey(GestureKey::TableColumnShrink, true)) {
        delta -= 1.0f;
    }
    if (delta == 0.0f) {
        return;
    }
    // The request a divider drag leaves behind: BeginTable applies it, clamped, and marks the settings for saving.
    table->ResizedColumn = static_cast<ImGuiTableColumnIdx>(n);
    table->ResizedColumnNextWidth = table->Columns[n].WidthGiven + direction * delta * ImGui::GetFontSize() * 2.0f;
}

} // namespace ui
} // namespace smatchet
