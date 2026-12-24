// The bug-report censor font (Ui/RedactionFont.h). A screenshot marked "text redacted" may show no character of any
// script, whatever the UI font is: GitHub Issues #3171 (built-in font) and #3172 (Hebrew, Arabic, Latin Extended).

#include "Ui/RedactionFont.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <doctest/doctest.h>

#include <cstddef>

namespace {

const float kSize = 16.0f;

struct AtlasFixture {
    ImFontAtlas Atlas;
    ImFont* Ui = nullptr;
    ImFont* Redaction = nullptr;

    explicit AtlasFixture(const char* iconTtf) {
        // As in the app: the readable UI font comes first, the censor font shares its atlas.
        Ui = Atlas.AddFontDefaultVector();
        Redaction = smatchet::ui::AddRedactionFont(Atlas, kSize, iconTtf);
    }

    const ImFontGlyph& Glyph(ImFont* font, unsigned int codepoint) {
        return *font->GetFontBaked(kSize)->FindGlyph(static_cast<ImWchar>(codepoint));
    }

    // Every texel of the glyph's rectangle is fully opaque: a solid block, with no shape in it.
    bool IsSolidBlock(unsigned int codepoint) { return IsSolidBlock(Redaction, codepoint); }

    bool IsSolidBlock(ImFont* font, unsigned int codepoint) {
        const ImFontGlyph glyph = Glyph(font, codepoint);
        ImTextureRect rect = {};
        if (glyph.PackId >= 0) {
            rect = *ImFontAtlasPackGetRect(&Atlas, glyph.PackId);
        }
        if (rect.w == 0 || rect.h == 0) {
            return false;
        }
        ImTextureData* tex = Atlas.TexData;
        for (int y = 0; y < rect.h; ++y) {
            const unsigned char* row = static_cast<const unsigned char*>(tex->GetPixelsAt(rect.x, rect.y + y));
            for (int x = 0; x < rect.w; ++x) {
                const std::size_t texel = static_cast<std::size_t>(x) * static_cast<std::size_t>(tex->BytesPerPixel);
                const std::size_t alpha = tex->Format == ImTextureFormat_RGBA32 ? texel + 3u : texel;
                if (row[alpha] != 0xff) {
                    return false;
                }
            }
        }
        return true;
    }
};

// One sample per script the UI can show, plus the edges of the icon range and of Unicode.
const unsigned int kTextCodepoints[] = {
    ' ',    '!',    'A',    'g',    'z',    '0',    '9',    0x00e9, 0x0104, 0x0142,  0x011f,  0x0159,  0x01b0,
    0x03a9, 0x0416, 0x0531, 0x05d0, 0x05ea, 0x0627, 0x064a, 0x0905, 0x0e01, 0x10d0,  0x1ea1,  0x2022,  0x2588,
    0x3042, 0x4e2d, 0xac00, 0xe000, 0xe004, 0xf900, 0xfb1d, 0xfe8e, 0xfffd, 0x1f600, 0x20000, 0x10ffff};

} // namespace

TEST_CASE("RedactionFont: every codepoint of every script is the same solid block") {
    AtlasFixture f(nullptr);
    REQUIRE(f.Redaction != nullptr);
    const ImFontGlyph reference = f.Glyph(f.Redaction, 'A');
    for (const unsigned int cp : kTextCodepoints) {
        CAPTURE(cp);
        CHECK(f.IsSolidBlock(cp));
        const ImFontGlyph glyph = f.Glyph(f.Redaction, cp);
        CHECK(glyph.Visible == (cp != ' ')); // ImGui never draws a space, in any font
        CHECK(glyph.AdvanceX == doctest::Approx(reference.AdvanceX));
        CHECK(glyph.X1 - glyph.X0 == doctest::Approx(reference.X1 - reference.X0));
        CHECK(glyph.Y1 - glyph.Y0 == doctest::Approx(reference.Y1 - reference.Y0));
    }
}

TEST_CASE("RedactionFont: the size of a text does not depend on which characters it has") {
    AtlasFixture f(nullptr);
    REQUIRE(f.Redaction != nullptr);
    const ImVec2 narrow = f.Redaction->CalcTextSizeA(kSize, FLT_MAX, 0.0f, "iiii");
    const ImVec2 wide = f.Redaction->CalcTextSizeA(kSize, FLT_MAX, 0.0f, "WWWW");
    CHECK(narrow.x == doctest::Approx(wide.x));
    CHECK(narrow.x > 0.0f);
    CHECK(narrow.y == doctest::Approx(wide.y));
}

TEST_CASE("RedactionFont: without the icon TTF the icons are blocks too") {
    AtlasFixture f(nullptr);
    REQUIRE(f.Redaction != nullptr);
    CHECK(f.IsSolidBlock(0xe005));
    CHECK(f.IsSolidBlock(0xf0c5));
    CHECK(f.IsSolidBlock(0xf8ff));
}

TEST_CASE("RedactionFont: a missing icon TTF still gives a redacting font") {
    AtlasFixture f("/no/such/dir/fa-solid-900.ttf");
    REQUIRE(f.Redaction != nullptr);
    CHECK(f.IsSolidBlock('A'));
    CHECK(f.IsSolidBlock(0xf0c5));
}

TEST_CASE("RedactionFont: the icon TTF supplies icons only, not its Latin letters") {
    AtlasFixture f(SMATCHET_TESTS_REPO_ROOT "/assets/fonts/fa-solid-900.ttf");
    REQUIRE(f.Redaction != nullptr);
    CHECK_FALSE(f.IsSolidBlock(0xf0c5)); // ICON_FA_COPY keeps its shape
    CHECK(f.IsSolidBlock('A'));
    CHECK(f.IsSolidBlock('7'));
    CHECK(f.IsSolidBlock(0xe004));
    CHECK(f.IsSolidBlock(0xf900));
    for (const ImFontConfig* source : f.Redaction->Sources) {
        if (source->MergeMode) {
            REQUIRE(source->GlyphExcludeRanges != nullptr); // still true when the block source fails (full atlas)
        }
    }
}

TEST_CASE("RedactionFont: the UI font beside it stays readable") {
    AtlasFixture f(nullptr);
    REQUIRE(f.Ui != nullptr);
    CHECK_FALSE(f.IsSolidBlock(f.Ui, 'A'));
}

TEST_CASE("RedactionFont: IsRedactionFont knows it from every other font") {
    AtlasFixture f(nullptr);
    CHECK(smatchet::ui::IsRedactionFont(f.Redaction));
    CHECK_FALSE(smatchet::ui::IsRedactionFont(f.Ui));
    CHECK_FALSE(smatchet::ui::IsRedactionFont(nullptr));
}

TEST_CASE("RedactionFont: a tab stays blank") {
    AtlasFixture f(nullptr);
    REQUIRE(f.Redaction != nullptr);
    CHECK_FALSE(f.IsSolidBlock('\t'));
}

TEST_CASE("RedactionFont: no size, no font") {
    ImFontAtlas atlas;
    CHECK(smatchet::ui::AddRedactionFont(atlas, 0.0f, nullptr) == nullptr);
}
