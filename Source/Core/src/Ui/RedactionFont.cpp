#include "Ui/RedactionFont.h"

#include "imgui.h"
#include "imgui_internal.h" // ImFontLoader and the atlas packing calls a font loader needs

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace smatchet {
namespace ui {

namespace {

// Font Awesome 6 (ICON_MIN_FA .. ICON_MAX_FA), in the Unicode private use area: icons, never text.
const unsigned int kIconFirst = 0xe005;
const unsigned int kIconLast = 0xf8ff;

// The block in em units: about as wide as an average Latin letter, so the layout stays close to the real one.
const float kBlockAdvanceEm = 0.55f;
const float kAscentEm = 0.8f;

bool IsIconCodepoint(ImWchar codepoint) {
    const unsigned int cp = static_cast<unsigned int>(codepoint);
    return cp >= kIconFirst && cp <= kIconLast;
}

// The block source answers for everything except the icons. An icon codepoint the icon TTF lacks (or every one, when
// there is no icon TTF) becomes ImGui's fallback glyph, which this same source draws: a block.
bool BlockContainsGlyph(ImFontAtlas* /*atlas*/, ImFontConfig* /*src*/, ImWchar codepoint) {
    return !IsIconCodepoint(codepoint) && codepoint != '\t'; // ImGui makes a blank tab of its own, so indents keep
}

bool BlockBakedInit(ImFontAtlas* /*atlas*/, ImFontConfig* /*src*/, ImFontBaked* baked, void* /*loaderData*/) {
    baked->Ascent = std::ceil(baked->Size * kAscentEm);
    baked->Descent = baked->Ascent - std::ceil(baked->Size);
    return true;
}

bool BlockLoadGlyph(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void* /*loaderData*/, ImWchar codepoint,
                    ImFontGlyph* outGlyph, float* outAdvanceX) {
    if (!BlockContainsGlyph(atlas, src, codepoint)) {
        return false;
    }
    const float advance = (std::max)(1.0f, std::floor(baked->Size * kBlockAdvanceEm));
    if (outAdvanceX != nullptr) {
        *outAdvanceX = advance; // ImGui asks for the metrics only, and draws later
        return true;
    }

    const float height = baked->Ascent - baked->Descent;
    const float density = src->RasterizerDensity * baked->RasterizerDensity;
    const int texW = (std::max)(1, static_cast<int>(std::ceil(advance * density)));
    const int texH = (std::max)(1, static_cast<int>(std::ceil(height * density)));
    const ImFontAtlasRectId packId = ImFontAtlasPackAddRect(atlas, texW, texH);
    if (packId == ImFontAtlasRectId_Invalid) {
        return false; // the atlas is full: ImGui then draws the fallback glyph or nothing, never the character
    }
    ImTextureRect* rect = ImFontAtlasPackGetRect(atlas, packId);

    ImVector<unsigned char>& pixels = atlas->Builder->TempBuffer;
    pixels.resize(texW * texH);
    std::memset(pixels.Data, 0xff, static_cast<std::size_t>(pixels.Size));

    outGlyph->Codepoint = codepoint;
    outGlyph->AdvanceX = advance;
    outGlyph->X0 = 0.0f;
    outGlyph->Y0 = 0.0f;
    outGlyph->X1 = advance;
    outGlyph->Y1 = height;
    outGlyph->Visible = true;
    outGlyph->PackId = packId;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, outGlyph, rect, pixels.Data, ImTextureFormat_Alpha8, texW);
    return true;
}

const ImFontLoader* BlockFontLoader() {
    static const ImFontLoader loader = [] {
        ImFontLoader l;
        l.Name = "smatchet_redaction_block";
        l.FontSrcContainsGlyph = BlockContainsGlyph;
        l.FontBakedInit = BlockBakedInit;
        l.FontBakedLoadGlyph = BlockLoadGlyph;
        return l;
    }();
    return &loader;
}

} // namespace

ImFont* AddRedactionFont(ImFontAtlas& atlas, float sizePixels, const char* iconTtfPath) {
    if (sizePixels <= 0.0f) {
        return nullptr;
    }
    ImFontConfig blockCfg;
    blockCfg.FontLoader = BlockFontLoader();
    blockCfg.SizePixels = sizePixels;
    ImFont* const font = atlas.AddFont(&blockCfg);
    if (font == nullptr) {
        return nullptr;
    }
    if (iconTtfPath != nullptr && iconTtfPath[0] != '\0') {
        // Merged after the block source, which ImGui asks first, so only the codepoints that one declines (the icons)
        // are ever looked up here. The offset and advance match the icons merged into the UI font.
        ImFontConfig iconCfg;
        iconCfg.MergeMode = true;
        iconCfg.DstFont = font;
        iconCfg.PixelSnapH = true;
        iconCfg.GlyphOffset.y = 1.0f;
        iconCfg.GlyphMinAdvanceX = sizePixels;
        iconCfg.Flags |= ImFontFlags_NoLoadError; // without the icons they are blocks too, which is still redacted
        // The TTF also has Latin letters and digits. The block source answers for those first, but not when the atlas
        // is full, so this source may never supply them. ImGui copies the list.
        static const ImWchar kNotIcons[] = {0x0001, kIconFirst - 1u, kIconLast + 1u, IM_UNICODE_CODEPOINT_MAX, 0};
        iconCfg.GlyphExcludeRanges = kNotIcons;
        atlas.AddFontFromFileTTF(iconTtfPath, sizePixels, &iconCfg);
    }
    return font;
}

bool IsRedactionFont(const ImFont* font) {
    return font != nullptr && !font->Sources.empty() && font->Sources[0]->FontLoader == BlockFontLoader();
}

} // namespace ui
} // namespace smatchet
