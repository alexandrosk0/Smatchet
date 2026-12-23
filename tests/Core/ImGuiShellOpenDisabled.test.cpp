// ImGui's built-in shell opener is compiled out (IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS in
// SmatchetImConfig.h), so ImGui::TextLinkOpenURL cannot open a link around ExternalUrlOpen::Open (#2703).

#include <doctest/doctest.h>

#include <imgui.h>

// Checked at compile time too: with the define gone, the call below would really start a program.
#ifndef IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS
#error "SmatchetImConfig.h must define IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS"
#endif

TEST_CASE("ImGui's default shell opener opens nothing") {
    ImGuiContext* const previous = ImGui::GetCurrentContext();
    ImGuiContext* const ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    const ImGuiPlatformIO& platform = ImGui::GetPlatformIO();
    // ImGui keeps the pointer set and swaps in a stub that reports failure.
    if (platform.Platform_OpenInShellFn != nullptr) {
        CHECK_FALSE(platform.Platform_OpenInShellFn(ctx, "https://example.invalid/"));
    }
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
}
