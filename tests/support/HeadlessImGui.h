#ifndef SMATCHET_TESTS_HEADLESS_IMGUI_H
#define SMATCHET_TESTS_HEADLESS_IMGUI_H

// An ImGui context without a window or a renderer, for tests that draw real Ui code. Include it before any header
// that redefines `ImGui` to the localized wrapper.

#include "imgui.h"

#include <functional>

namespace smatchet_tests {

class HeadlessImGui {
  public:
    HeadlessImGui() : ctx(ImGui::CreateContext()) {
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.DisplaySize = ImVec2(1280.f, 900.f);
    }
    ~HeadlessImGui() { ImGui::DestroyContext(ctx); }
    HeadlessImGui(const HeadlessImGui&) = delete;
    HeadlessImGui& operator=(const HeadlessImGui&) = delete;

    void Frame(const std::function<void()>& draw) {
        ImGui::GetIO().DeltaTime = 1.f / 60.f;
        ImGui::NewFrame();
        draw();
        ImGui::EndFrame();
    }

    ImGuiContext* const ctx;
};

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_HEADLESS_IMGUI_H
