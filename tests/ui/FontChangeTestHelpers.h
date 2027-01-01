// Another font of the same size, for the UI tests of windows that keep the heights of texts out of view (#3211).
#ifndef SMATCHET_FONT_CHANGE_TEST_HELPERS_H
#define SMATCHET_FONT_CHANGE_TEST_HELPERS_H

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"

#include <cstring>

namespace font_change_test {

// While it lives, the text font is another one of the same size to all that measures with it: it has another id, under
// which ImGui keeps glyphs of its own, and those are half as wide again. Not every machine has a second font loaded.
class ScopedOtherFont {
  public:
    explicit ScopedOtherFont(ImFont* font = ImGui::GetFont()) : font_(font), fontId_(font_->FontId) {
        ImFontBaked* const glyphs = UseId(fontId_ + 1000);
        for (ImWchar c = ' '; c <= '~'; ++c) {
            const float advance = glyphs->FindGlyph(c)->AdvanceX; // loads the glyph; not widened by an earlier use
            glyphs->IndexAdvanceX[c] = advance * 1.5f;
        }
    }
    ~ScopedOtherFont() { UseId(fontId_); }
    ScopedOtherFont(const ScopedOtherFont&) = delete;
    ScopedOtherFont& operator=(const ScopedOtherFont&) = delete;

  private:
    ImFontBaked* UseId(ImGuiID id) {
        font_->FontId = id;
        const float size = ImGui::GetFontSize();
        font_->GetFontBaked(size * 2.0f); // another size, so that the glyphs last used are looked up again
        return font_->GetFontBaked(size);
    }

    ImFont* font_;
    ImGuiID fontId_;
};

// Scrolls the pane from its start to its end and back, so that every text in it is drawn and measured, and returns its
// scroll range.
inline float ScrollRangeWithAllDrawn(ImGuiTestContext* ctx, ImGuiWindow* pane) {
    ImGui::SetScrollY(pane, 0.0f);
    ctx->Yield(2);
    const float step = ImMax(pane->InnerRect.GetHeight() * 0.9f, 1.0f);
    // The limit is for a pane that does not scroll. A new profile can show a very low one, which takes many steps.
    for (int left = static_cast<int>(pane->ScrollMax.y / step) * 2 + 10; left > 0 && pane->Scroll.y < pane->ScrollMax.y;
         --left) {
        ImGui::SetScrollY(pane, pane->Scroll.y + step);
        ctx->Yield(2);
    }
    IM_CHECK_NO_RET(pane->Scroll.y >= pane->ScrollMax.y);
    ImGui::SetScrollY(pane, 0.0f);
    ctx->Yield(3);
    return pane->ScrollMax.y;
}

inline ImGuiWindow* FindPane(const char* name) {
    for (ImGuiWindow* window : ImGui::GetCurrentContext()->Windows) {
        if (window->WasActive && std::strstr(window->Name, name) != nullptr) {
            return window;
        }
    }
    return nullptr;
}

// The texts out of view have the height of the font in use, or the text jumps when they are scrolled into view. The
// pane needs text that wraps, most of it out of view.
inline void CheckHeightsFollowFont(ImGuiTestContext* ctx, const char* paneName) {
    ImGuiWindow* pane = nullptr;
    for (int frame = 0; frame < 120 && pane == nullptr; ++frame) {
        ctx->Yield();
        pane = FindPane(paneName);
        if (pane != nullptr && pane->ScrollMax.y <= pane->InnerRect.GetHeight() * 2.0f) {
            pane = nullptr; // still loading
        }
    }
    IM_CHECK_NO_RET(pane != nullptr);
    if (pane == nullptr) {
        return;
    }
    const float before = ScrollRangeWithAllDrawn(ctx, pane);
    {
        const float fontSize = ImGui::GetFontSize();
        const ScopedOtherFont otherFont;
        ctx->Yield(4);
        IM_CHECK_EQ_NO_RET(ImGui::GetFontSize(), fontSize);
        const float after = pane->ScrollMax.y;
        IM_CHECK_NO_RET(after > before * 1.1f); // the wider font wraps into more lines
        IM_CHECK_EQ_NO_RET(after, ScrollRangeWithAllDrawn(ctx, pane));
    }
    ctx->Yield(4);
    IM_CHECK_EQ_NO_RET(pane->ScrollMax.y, before);
}

} // namespace font_change_test

#endif // SMATCHET_FONT_CHANGE_TEST_HELPERS_H
