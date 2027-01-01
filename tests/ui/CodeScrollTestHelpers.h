// Wide code blocks that scroll sideways, in the windows that show several texts (#3557).
#ifndef SMATCHET_CODE_SCROLL_TEST_HELPERS_H
#define SMATCHET_CODE_SCROLL_TEST_HELPERS_H

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"

#include <cstddef>
#include <string>
#include <vector>

namespace code_scroll_test {

// A code block of one line. Two of them start alike and differ in their width only.
inline std::string CodeBlock(std::size_t width) { return "```\n" + std::string(width, 'x') + "\n```"; }

// Which of the values that a pane keeps from frame to frame are not zero. A block that is scrolled has one more.
inline std::vector<ImGuiID> KeptValues(const ImGuiWindow& pane) {
    std::vector<ImGuiID> keys;
    for (const ImGuiStoragePair& pair : pane.StateStorage.Data) {
        if (pair.val_i != 0) {
            keys.push_back(pair.key);
        }
    }
    return keys;
}

// Moves the mouse down the pane and turns the wheel sideways until a block has scrolled, and returns what is kept then.
inline std::vector<ImGuiID> WheelOverTheCode(ImGuiTestContext* ctx, const ImGuiWindow& pane, float wheel) {
    const std::vector<ImGuiID> before = KeptValues(pane);
    std::vector<ImGuiID> after = before;
    for (float y = pane.InnerRect.Min.y + 5.0f; y < pane.InnerRect.Max.y && after == before; y += 12.0f) {
        ctx->MouseMoveToPos(ImVec2(pane.InnerRect.Min.x + 40.0f, y));
        ctx->MouseWheelX(wheel);
        ctx->Yield(3);
        after = KeptValues(pane);
    }
    return after;
}

} // namespace code_scroll_test

#endif // SMATCHET_CODE_SCROLL_TEST_HELPERS_H
