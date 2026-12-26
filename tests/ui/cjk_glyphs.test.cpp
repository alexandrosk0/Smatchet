// Chinese, Japanese and Korean glyphs (INPUT_UX_AUDIT.md #11): on, every UI font can draw them; off, none can.
#if defined(SMATCHET_BUILD_UI_TESTS)

#include "SmatchetImGuiFonts.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetCjkFonts.h"

#include "prefs_test_fixture.h" // YieldUntil

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

namespace {

using prefs_test::YieldUntil;

// One character each that only a font for that script holds.
const ImWchar kSamples[] = {0x4E2D, 0x3042, 0xD55C};

int SamplesIn(ImFont* font) {
    int found = 0;
    for (const ImWchar c : kSamples) {
        found += font != nullptr && font->IsGlyphInFont(c) ? 1 : 0;
    }
    return found;
}

// Puts the setting back whichever step failed.
class CjkCase {
  public:
    CjkCase() = default;
    CjkCase(const CjkCase&) = delete;
    CjkCase& operator=(const CjkCase&) = delete;
    ~CjkCase() { SmatchetSetCjkGlyphs(g_ui.cfg.CjkGlyphs); }
};

void RegisterOnAndOff(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CjkGlyphs", "OnAddsThemToEveryFontAndOffTakesThemAway");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!SmatchetCjkFontsAvailable()) {
            ctx->LogInfo("SKIP: this system has none of the fonts");
            return;
        }
        CjkCase scope;
        SmatchetSetCjkGlyphs(false);
        IM_CHECK(YieldUntil(ctx, [] { return SamplesIn(ImGui::GetIO().FontDefault) == 0; }));
        const int fontsBefore = ImGui::GetIO().Fonts->Fonts.Size;

        SmatchetSetCjkGlyphs(true);
        IM_CHECK(YieldUntil(ctx, [] { return !SmatchetCjkFontsReadingForTest(); }, 3000));
        if (!SmatchetCjkFontsAvailable()) {
            ctx->LogInfo("SKIP: this system has none of the fonts");
            return;
        }
        ctx->Yield(2);                                         // the rebuild
        const int all = SamplesIn(ImGui::GetIO().FontDefault); // a system can lack the font of one script
        IM_CHECK(all > 0);
        IM_CHECK_EQ(ImGui::GetIO().Fonts->Fonts.Size, fontsBefore); // merged into the fonts, none added beside them
        const SmatchetPreviewFonts& preview = SmatchetGetPreviewFonts();
        for (ImFont* font : {preview.Regular, preview.Bold, preview.Italic, preview.BoldItalic, preview.Mono}) {
            IM_CHECK_EQ_NO_RET(SamplesIn(font), all);
        }
        IM_CHECK_NO_RET(ImGui::GetIO().FontDefault->IsGlyphInFont('A'));

        SmatchetSetCjkGlyphs(false);
        IM_CHECK(YieldUntil(ctx, [] { return SamplesIn(ImGui::GetIO().FontDefault) == 0; }));

        // Off while the files are still being read: nothing may appear afterwards.
        SmatchetSetCjkGlyphs(true);
        SmatchetSetCjkGlyphs(false);
        IM_CHECK(YieldUntil(ctx, [] { return !SmatchetCjkFontsReadingForTest(); }, 3000));
        ctx->Yield(5);
        IM_CHECK_EQ(SamplesIn(ImGui::GetIO().FontDefault), 0);
    };
}

// After each test the test engine puts back the settings it saved before it. The default font among them may be one a
// rebuild has freed since, so the frame loop sets the live one again. Null stands in for the freed font here.
void RegisterDefaultFontFollowsTheAtlas(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CjkGlyphs", "DefaultFontIsLiveAfterAnotherTestRebuiltTheFonts");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ImFont* const live = SmatchetGetPreviewFonts().Regular;
        IM_CHECK(live != nullptr);
        ImGui::GetIO().FontDefault = nullptr;
        ctx->Yield(2);
        IM_CHECK(ImGui::GetIO().FontDefault == live);
        IM_CHECK(ImGui::GetIO().Fonts->Fonts.contains(live));
    };
}

} // namespace

extern "C" void SmatchetRegisterCjkGlyphsTests(ImGuiTestEngine* engine) {
    RegisterOnAndOff(engine);
    RegisterDefaultFontFollowsTheAtlas(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
