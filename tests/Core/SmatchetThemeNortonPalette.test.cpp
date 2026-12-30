#include <doctest/doctest.h>

#include "SmatchetTheme.h"
#include "SmatchetThemeIds.h"
#include "SmatchetUiDensity.h"
#include "imgui.h"

#include <algorithm>
#include <cmath>

// Covers the inverted Norton Commander palette: blue dominates panels/chrome, teal becomes the
// accent / selection, body text + borders + scrollbar grab are cyan #00FFFF, MenuBarBg is the
// NC 2.01 gray strip, and PopupBg uses teal to match the NC dropdown look. Regression-guards
// the colour assignments in ApplyNortonCommander against silent drift.

namespace {

struct ImGuiCtxFixture {
    ImGuiCtxFixture() : ctx_(ImGui::CreateContext()) {}
    ~ImGuiCtxFixture() {
        if (ctx_ != nullptr) {
            ImGui::DestroyContext(ctx_);
        }
    }
    ImGuiContext* ctx_;
};

bool ApproxEq(const ImVec4& c, float r, float g, float b, float a) {
    const float diff[4] = {std::fabs(c.x - r), std::fabs(c.y - g), std::fabs(c.z - b), std::fabs(c.w - a)};
    for (int i = 0; i < 4; ++i) {
        if (diff[i] > 1e-3f) {
            return false;
        }
    }
    return true;
}

float LinearChannel(float c) { return c <= 0.03928f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

float Luminance(const ImVec4& c) {
    return 0.2126f * LinearChannel(c.x) + 0.7152f * LinearChannel(c.y) + 0.0722f * LinearChannel(c.z);
}

// WCAG contrast ratio of two opaque colours.
float Contrast(const ImVec4& a, const ImVec4& b) {
    const float la = Luminance(a);
    const float lb = Luminance(b);
    return (std::max(la, lb) + 0.05f) / (std::min(la, lb) + 0.05f);
}

} // namespace

TEST_CASE_FIXTURE(ImGuiCtxFixture, "SmatchetTheme::ApplyStyle Norton — inverted palette dominance") {
    SmatchetTheme::ApplyStyle(ThemeId::NortonCommander);
    const ImVec4* colors = ImGui::GetStyle().Colors;

    // Body text + borders + scrollbar grab = cyan (#00FFFF).
    CHECK(ApproxEq(colors[ImGuiCol_Text], 0.00f, 1.00f, 1.00f, 1.00f));
    CHECK(ApproxEq(colors[ImGuiCol_Border], 0.00f, 1.00f, 1.00f, 1.00f));
    CHECK(ApproxEq(colors[ImGuiCol_Separator], 0.00f, 1.00f, 1.00f, 1.00f));
    CHECK(ApproxEq(colors[ImGuiCol_ScrollbarGrab], 0.00f, 1.00f, 1.00f, 1.00f));
    CHECK(ApproxEq(colors[ImGuiCol_TableBorderStrong], 0.00f, 1.00f, 1.00f, 1.00f));

    // Panel background = blue (#0000AA) — the inverted dominant.
    CHECK(ApproxEq(colors[ImGuiCol_WindowBg], 0.00f, 0.00f, 0.667f, 1.00f));
    CHECK(ApproxEq(colors[ImGuiCol_Tab], 0.00f, 0.00f, 0.667f, 1.00f));

    // Selection / header = teal (#008080) — the inverted accent.
    CHECK(ApproxEq(colors[ImGuiCol_Header], 0.00f, 0.50f, 0.50f, 1.00f));
    CHECK(ApproxEq(colors[ImGuiCol_TabActive], 0.00f, 0.50f, 0.50f, 1.00f));
    CHECK(ApproxEq(colors[ImGuiCol_ButtonActive], 0.00f, 0.50f, 0.50f, 1.00f));

    // NC 2.01 menu bar strip = gray (#AAAAAA).
    CHECK(ApproxEq(colors[ImGuiCol_MenuBarBg], 0.667f, 0.667f, 0.667f, 1.00f));

    // NC dropdown = teal accent (matches the screenshot's dropdown bg).
    CHECK(ApproxEq(colors[ImGuiCol_PopupBg], 0.00f, 0.50f, 0.50f, 1.00f));

    // Yellow retained as highlight accent on nav + drag-drop + scrollbar-active.
    CHECK(ApproxEq(colors[ImGuiCol_NavHighlight], 1.00f, 1.00f, 0.333f, 1.00f));
    CHECK(ApproxEq(colors[ImGuiCol_DragDropTarget], 1.00f, 1.00f, 0.333f, 1.00f));
    CHECK(ApproxEq(colors[ImGuiCol_ScrollbarGrabActive], 1.00f, 1.00f, 0.333f, 1.00f));
}

TEST_CASE_FIXTURE(ImGuiCtxFixture, "Norton: labels stay readable on buttons, tabs and lit rows") {
    SmatchetTheme::ApplyStyle(ThemeId::NortonCommander);
    const ImVec4* colors = ImGui::GetStyle().Colors;
    for (const ImGuiCol fill : {ImGuiCol_Button, ImGuiCol_ButtonHovered, ImGuiCol_TabHovered, ImGuiCol_HeaderHovered,
                                ImGuiCol_HeaderActive, ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive}) {
        CAPTURE(ImGui::GetStyleColorName(fill));
        CHECK(colors[fill].w == doctest::Approx(1.0f));               // opaque, so the ratio is the one on screen
        CHECK(Contrast(colors[ImGuiCol_Text], colors[fill]) >= 4.5f); // WCAG AA, normal text
    }
    // The mouse over a button still shows.
    CHECK_FALSE(ApproxEq(colors[ImGuiCol_ButtonHovered], colors[ImGuiCol_Button].x, colors[ImGuiCol_Button].y,
                         colors[ImGuiCol_Button].z, colors[ImGuiCol_Button].w));
}
