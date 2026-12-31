// The frame that a bug report's screenshot is taken from (SmatchetImGuiFonts.h, SmatchetPushRedactionFonts): what a
// reader of the picture can still see of the text and the images on screen. Headless ImGui, the font set of this OS.

#include <doctest/doctest.h>

#include "Ui/SmatchetImGuiFonts.h"

#include "imgui.h"
#include "imgui_internal.h"

namespace {

struct HeadlessImGui {
    HeadlessImGui() : Context(ImGui::CreateContext()) {
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(800.0f, 600.0f);
        io.DeltaTime = 1.0f / 60.0f;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        SmatchetApplyImGuiDefaultFontWithExtendedGlyphs(io);
    }
    ~HeadlessImGui() {
        SmatchetPopRedactionFonts();
        ImGui::DestroyContext(Context);
    }
    HeadlessImGui(const HeadlessImGui&) = delete;
    HeadlessImGui& operator=(const HeadlessImGui&) = delete;
    ImGuiContext* Context;
};

// Whether text drawn now shows the shape of `c`, rather than a block or nothing.
bool ShowsLetter(ImWchar c) { return ImGui::GetFontBaked()->FindGlyph(c)->Codepoint == static_cast<unsigned int>(c); }

} // namespace

TEST_CASE("Report screenshot: text on the captured frame") {
    HeadlessImGui gui;
    SmatchetPushRedactionFonts();
    ImGui::NewFrame();
    CHECK(ShowsLetter('A'));
    CHECK(ShowsLetter('7'));
    ImGui::EndFrame();
}

TEST_CASE("Report screenshot: text is normal again on the next frame") {
    HeadlessImGui gui;
    SmatchetPushRedactionFonts();
    SmatchetPopRedactionFonts();
    ImGui::NewFrame();
    CHECK(ShowsLetter('A'));
    ImGui::EndFrame();
}
