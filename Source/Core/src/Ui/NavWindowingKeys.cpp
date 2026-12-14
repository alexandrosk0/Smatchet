#include "Ui/NavWindowingKeys.h"

#include "imgui.h"
#include "imgui_internal.h"

namespace smatchet {
namespace ui {

void ReleaseNavWindowingKeysForPaneTabs(ImGuiContext* ctx) {
    if (ctx == nullptr) {
        return;
    }
    ctx->ConfigNavWindowingKeyNext = 0;
    ctx->ConfigNavWindowingKeyPrev = 0;
}

} // namespace ui
} // namespace smatchet
