#include "SmatchetImGuiFonts.h"
#include "Logger.h"
#include "Ui/SmatchetCjkFonts.h"
#include "imgui_internal.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <cstdio>
#include <string>
#include <vector>

// WCHAR32 ABI parity guard (build-quality-velocity-hardening #23). IMGUI_USE_WCHAR32 is
// hand-synced across three points — SmatchetImConfig.h, the Unreal SmatchetImGuiPlugin.Build.cs,
// and the packaged imconfig.h — with no compile-time check. A desync silently narrows ImWchar to
// 16-bit, which would corrupt the glyph-range arrays built below (and the font-atlas ABI at
// large). This TU compiles into both the GLFW and DX12 targets, so the assert guards both worlds:
// a future desync fails the build instead of corrupting text memory at runtime.
static_assert(sizeof(ImWchar) == 4, "IMGUI_USE_WCHAR32 desynced: ImWchar must be 32-bit. Check SmatchetImConfig.h, "
                                    "SmatchetImGuiPlugin.Build.cs, and the packaged imconfig.h.");

namespace {

// Extra blocks beyond ImGui helpers: bullets (U+2022), ● (U+25CF), dingbats, arrows, box drawing, etc.
void AddExtendedSymbolRanges(ImFontGlyphRangesBuilder& builder, ImFontAtlas* atlas) {
    builder.AddRanges(atlas->GetGlyphRangesGreek());
    builder.AddRanges(atlas->GetGlyphRangesCyrillic());
    builder.AddRanges(atlas->GetGlyphRangesVietnamese());

    static const ImWchar kLatin1Supplement[] = {0x00A0, 0x00FF, 0};
    builder.AddRanges(kLatin1Supplement);
    static const ImWchar kGeneralPunctuation[] = {0x2000, 0x206F, 0};
    builder.AddRanges(kGeneralPunctuation);
    static const ImWchar kSupplementalPunctuation[] = {0x2E00, 0x2E7F, 0};
    builder.AddRanges(kSupplementalPunctuation);
    static const ImWchar kCurrencyLetterlikeNumberForms[] = {0x20A0, 0x218F, 0};
    builder.AddRanges(kCurrencyLetterlikeNumberForms);
    static const ImWchar kArrows[] = {0x2190, 0x21FF, 0};
    builder.AddRanges(kArrows);
    static const ImWchar kMathematicalOperators[] = {0x2200, 0x22FF, 0};
    builder.AddRanges(kMathematicalOperators);
    static const ImWchar kMiscTechnical[] = {0x2300, 0x243F, 0};
    builder.AddRanges(kMiscTechnical);
    static const ImWchar kEnclosedAlphanumerics[] = {0x2460, 0x24FF, 0};
    builder.AddRanges(kEnclosedAlphanumerics);
    static const ImWchar kBoxDrawingBlockElements[] = {0x2500, 0x259F, 0};
    builder.AddRanges(kBoxDrawingBlockElements);
    static const ImWchar kGeometricShapes[] = {0x25A0, 0x25FF, 0};
    builder.AddRanges(kGeometricShapes);
    static const ImWchar kMiscSymbols[] = {0x2600, 0x26FF, 0};
    builder.AddRanges(kMiscSymbols);
    static const ImWchar kDingbats[] = {0x2700, 0x27BF, 0};
    builder.AddRanges(kDingbats);
    static const ImWchar kMiscMathSymbolsA[] = {0x27C0, 0x27EF, 0};
    builder.AddRanges(kMiscMathSymbolsA);
    static const ImWchar kSupplementalArrowsA[] = {0x27F0, 0x27FF, 0};
    builder.AddRanges(kSupplementalArrowsA);
    static const ImWchar kBraille[] = {0x2800, 0x28FF, 0};
    builder.AddRanges(kBraille);
    static const ImWchar kMiscSymbolsAndArrows[] = {0x2B00, 0x2BFF, 0};
    builder.AddRanges(kMiscSymbolsAndArrows);
    static const ImWchar kCjkSymbolsAndPunctuation[] = {0x3000, 0x303F, 0};
    builder.AddRanges(kCjkSymbolsAndPunctuation);

#if defined(IMGUI_USE_WCHAR32)
    // Supplementary Multilingual Plane: emoji / pictographs (Plane onboarding titles, GitHub, etc.).
    // Requires IMGUI_USE_WCHAR32 so glyph builder and text layout support codepoints > U+FFFF.
    static const ImWchar kRegionalIndicators[] = {0x1F1E6, 0x1F1FF, 0}; // flag pairs
    builder.AddRanges(kRegionalIndicators);
    static const ImWchar kEmojiAndPictographs[] = {0x1F300, 0x1FAFF, 0};
    builder.AddRanges(kEmojiAndPictographs);
    static const ImWchar kVariationSelectors[] = {0xFE00, 0xFE0F, 0};
    builder.AddRanges(kVariationSelectors);
#endif
}

#if defined(_WIN32)
bool FileExistsUtf8(const char* path) { return path && GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }
#endif

} // namespace

#include <string>
#include <mutex>
#include <atomic>

namespace {

#if defined(_WIN32)
// The font's file in the system font folder; null for the built-in font or an unknown name.
const char* GetFontFileName(const std::string& fontName) {
    if (fontName == "Segoe UI")
        return "segoeui.ttf";
    if (fontName == "Consolas")
        return "consola.ttf";
    if (fontName == "Arial")
        return "arial.ttf";
    if (fontName == "Courier New")
        return "cour.ttf";
    if (fontName == "Georgia")
        return "georgia.ttf";
    if (fontName == "Lucida Console")
        return "lucon.ttf";
    if (fontName == "Microsoft Sans Serif")
        return "micross.ttf";
    if (fontName == "Trebuchet MS")
        return "trebuc.ttf";
    if (fontName == "Verdana")
        return "verdana.ttf";
    return nullptr; // Proggy (Clean/Default) or unknown
}

// Style-variant TTF files for each supported font family. Used by the Markdown
// preview pane to render bold / italic / bold-italic runs without per-glyph
// font tricks. Any null/missing variant falls back to regular at load time.
// cppcheck-suppress unusedStructMember ; members read on Windows preview-font load path only
struct FontVariantFiles {
    const char* bold;
    const char* italic;
    const char* boldItalic;
};

FontVariantFiles GetFontVariantFiles(const std::string& fontName) {
    if (fontName == "Segoe UI") {
        return {"segoeuib.ttf", "segoeuii.ttf", "segoeuiz.ttf"};
    }
    if (fontName == "Arial") {
        return {"arialbd.ttf", "ariali.ttf", "arialbi.ttf"};
    }
    if (fontName == "Consolas") {
        return {"consolab.ttf", "consolai.ttf", "consolaz.ttf"};
    }
    if (fontName == "Courier New") {
        return {"courbd.ttf", "couri.ttf", "courbi.ttf"};
    }
    if (fontName == "Georgia") {
        return {"georgiab.ttf", "georgiai.ttf", "georgiaz.ttf"};
    }
    if (fontName == "Trebuchet MS") {
        return {"trebucbd.ttf", "trebucit.ttf", "trebucbi.ttf"};
    }
    if (fontName == "Verdana") {
        return {"verdanab.ttf", "verdanai.ttf", "verdanaz.ttf"};
    }
    // Lucida Console, Microsoft Sans Serif, default — no separate variants on disk.
    return {nullptr, nullptr, nullptr};
}

// Font Awesome 6 TTF asset resolver (Phase 4 of ai-chat-claude-desktop-parity).
// The TTF is committed at assets/fonts/fa-solid-900.ttf (SIL OFL 1.1) — see
// assets/fonts/README.md for the sourcing and license notes.
// Resolution order: exe-dir first (POST_BUILD-copied by CMake at install) then
// SMATCHET_ASSETS_SOURCE_DIR/fonts (dev-tree fallback for runs out of the build
// directory / tests / scenarios). Missing in both → caller LOG_WARN + g_FaIconsLoaded=false.
std::string ResolveAssetTtfPath(const char* fileName) {
    if (!fileName || !*fileName) {
        return std::string();
    }
    // 1. exe-dir lookup. GetModuleFileNameW(nullptr, ...) returns the running
    //    process's full path; the FA TTF is POST_BUILD-copied to that same
    //    directory by the CMakeLists `add_custom_command` chain. Use the wide
    //    API + a wide→narrow ANSI conversion so non-ASCII install paths work.
    wchar_t exePathW[MAX_PATH] = {0};
    const DWORD exeLen = GetModuleFileNameW(nullptr, exePathW, MAX_PATH);
    if (exeLen > 0 && exeLen < MAX_PATH) {
        wchar_t* lastSlash = exePathW;
        for (wchar_t* p = exePathW; *p; ++p) {
            if (*p == L'\\' || *p == L'/') {
                lastSlash = p;
            }
        }
        *lastSlash = L'\0';
        char exeDirA[MAX_PATH] = {0};
        const int conv =
            WideCharToMultiByte(CP_UTF8, 0, exePathW, -1, exeDirA, static_cast<int>(sizeof(exeDirA)), nullptr, nullptr);
        if (conv > 0) {
            std::string candidate = std::string(exeDirA) + "\\" + fileName;
            if (FileExistsUtf8(candidate.c_str())) {
                return candidate;
            }
        }
    }
    // 2. Source-tree fallback (SMATCHET_ASSETS_SOURCE_DIR is defined at compile
    //    time by CMakeLists). Lets `Smatchet.exe` run from a dev shell / out of
    //    a sibling build directory still find the font on the source tree.
#if defined(SMATCHET_ASSETS_SOURCE_DIR)
    {
        std::string candidate = std::string(SMATCHET_ASSETS_SOURCE_DIR) + "/fonts/" + fileName;
        if (FileExistsUtf8(candidate.c_str())) {
            return candidate;
        }
    }
#endif
    return std::string();
}

// FA6 glyph range — covers ICON_MIN_FA (0xe005, includes THUMBTACK_SLASH) through
// ICON_MAX_FA (0xf8ff, includes COPY/THUMBTACK/TRASH/XMARK). Matches the upstream
// IconFontCppHeaders FA6 metadata. ImWchar element type required by ImGui's
// AddRanges() / atlas builder; final 0 sentinel mandated by the API.
static const ImWchar kFontAwesomeRange[] = {0xe005, 0xf8ff, 0};
#endif // _WIN32

// Set by SmatchetApplyImGuiFont after the atlas rebuild. UI consumers read via
// SmatchetAreFaIconsLoaded() — false → fall back to text labels. Atomic because
// the font-reload path may run on a worker (theme change picker) while the UI
// thread reads it during render.
std::atomic<bool> g_FaIconsLoaded{false};

// Thread-safe state for font hot-reloading
std::mutex g_FontReloadMutex;
std::string g_CurrentFontName = "Segoe UI";
float g_CurrentFontSize = 16.0f;
std::string g_PendingFontName;
float g_PendingFontSize = 0.0f;
std::atomic<bool> g_FontReloadRequested{false};

// Host-injected font bytes (#12, mobile host-injection seam). A host with no system-font
// path Core can read (Android — Core TUs carry no <android/asset_manager.h>) calls
// SmatchetSetInjectedFontBytes with a raw TTF blob *before* the first font build; the bytes
// are copied into this Core-owned buffer and loaded via AddFontFromMemoryTTF on any platform.
// Empty buffer means "no injection — use the per-platform default font path below".
//
// CPP_CODE_AUDIT.md #28: the live atlas holds a raw pointer into this buffer
// (FontDataOwnedByAtlas=false — see ApplyInjectedFontIfPresent below), valid for the
// atlas's lifetime, i.e. until the next SmatchetApplyImGuiFont call Clear()s it. A
// SmatchetSetInjectedFontBytes call that mutates g_InjectedFontBytes in place while a
// built atlas still references the OLD bytes would dangle that pointer (reallocation).
// Host re-injections therefore land in g_PendingInjectedFontBytes instead; the swap into
// the live buffer happens in SmatchetApplyImGuiFont right after io.Fonts->Clear(), by
// which point nothing references the old buffer anymore.
std::vector<unsigned char> g_InjectedFontBytes;
float g_InjectedFontSizePixels = 0.0f;
std::vector<unsigned char> g_PendingInjectedFontBytes;
float g_PendingInjectedFontSizePixels = 0.0f;
bool g_HasPendingInjectedFontBytes = false;
// Set once, before the first atlas build (SmatchetSetInjectedIconFontBytes), so the atlas may point into it for good.
std::vector<unsigned char> g_InjectedIconFontBytes;

// Set by SmatchetApplyImGuiFont after the atlas rebuild. Pointers remain valid
// until the next SmatchetApplyImGuiFont call clears the atlas. Consumers go
// through SmatchetGetPreviewFonts() rather than reading this directly.
SmatchetPreviewFonts g_PreviewFonts;

#if defined(_WIN32)
// Markdown-variant + monospace fonts resolved alongside the body font. Each is a separate ImFont
// (no MergeMode) so the renderer can PushFont/PopFont per inline run.
struct MarkdownVariantFonts {
    ImFont* bold = nullptr;
    ImFont* italic = nullptr;
    ImFont* boldItalic = nullptr;
    ImFont* mono = nullptr;
};

// Font Awesome 6 Solid merge — Phase 4 of ai-chat-claude-desktop-parity.
// Drops the FA6 PUA range onto the atlas so the AI-chat hover row, pin
// strip, and header buttons can render `ICON_FA_COPY`, `ICON_FA_THUMBTACK`,
// `ICON_FA_THUMBTACK_SLASH`, `ICON_FA_XMARK`, `ICON_FA_TRASH`. Merge uses
// a separate kFontAwesomeRange[] static (NOT the BuildRanges output) —
// ImGui merges only intersect glyph ranges that overlap, so passing the
// narrower FA-specific range avoids the atlas building empty bins for
// every kFA glyph the body font doesn't have. Missing TTF → LOG_WARN +
// g_FaIconsLoaded stays false; UI falls back to text labels.
void MergeFontAwesomeSolid(ImGuiIO& io, float fontSizePixels) {
    g_FaIconsLoaded.store(false, std::memory_order_release);
    const std::string faTtfPath = ResolveAssetTtfPath("fa-solid-900.ttf");
    if (!faTtfPath.empty()) {
        ImFontConfig fa_cfg;
        fa_cfg.MergeMode = true;
        fa_cfg.PixelSnapH = true;
        // FA glyphs visually align tighter when nudged ~1px down at typical UI
        // sizes — matches the upstream Dear ImGui FA-merge convention.
        fa_cfg.GlyphOffset.y = 1.0f;
        fa_cfg.GlyphMinAdvanceX = fontSizePixels;
        const ImFont* faFont =
            io.Fonts->AddFontFromFileTTF(faTtfPath.c_str(), fontSizePixels, &fa_cfg, kFontAwesomeRange);
        if (faFont != nullptr) {
            g_FaIconsLoaded.store(true, std::memory_order_release);
        } else {
            LOG_WARN("FA Solid TTF load failed (path=%s); falling back to text labels", faTtfPath.c_str());
        }
    } else {
        LOG_WARN("FA Solid TTF not found in exe-dir or SMATCHET_ASSETS_SOURCE_DIR; "
                 "AI chat hover row will render text labels. See assets/fonts/README.md.");
    }
}

// Null when the family has no such variant or its file is missing.
ImFont* AddVariantFont(ImGuiIO& io, const char* fileName, float fontSizePixels, const ImFontConfig& cfg) {
    const std::string path = SmatchetSystemFontPath(fileName);
    if (!FileExistsUtf8(path.c_str())) {
        return nullptr;
    }
    ImFont* const font = io.Fonts->AddFontFromFileTTF(path.c_str(), fontSizePixels, &cfg, cfg.GlyphRanges);
    if (font != nullptr) {
        SmatchetMergeCjkFonts(io, fontSizePixels);
    }
    return font;
}

// Markdown preview style variants + the Consolas monospace pin. Each variant is a separate ImFont
// (no MergeMode). Symbol and emoji merging is intentionally skipped on variants — the atlas would
// ~5x in size; bold / italic text containing emoji is rare enough to live with the missing-glyph
// fallback for now. Consolas is pinned regardless of body font choice for inline `code` blocks.
// The Chinese, Japanese and Korean glyphs are merged when that setting is on: they share one copy of the font files.
MarkdownVariantFonts BuildMarkdownVariantFonts(ImGuiIO& io, const std::string& fontName, float fontSizePixels,
                                               const ImWchar* glyphRanges) {
    MarkdownVariantFonts out;
    const FontVariantFiles variants = GetFontVariantFiles(fontName);
    ImFontConfig variant_cfg;
    variant_cfg.GlyphRanges = glyphRanges;
    out.bold = AddVariantFont(io, variants.bold, fontSizePixels, variant_cfg);
    out.italic = AddVariantFont(io, variants.italic, fontSizePixels, variant_cfg);
    out.boldItalic = AddVariantFont(io, variants.boldItalic, fontSizePixels, variant_cfg);
    out.mono = AddVariantFont(io, "consola.ttf", fontSizePixels, variant_cfg);
    return out;
}

#endif

// Pre-validates a blob before AddFontFromMemoryTTF. In asserts-on builds (debug + the
// ninja-msvc-asan CI preset) ImGui's stb_truetype path IM_ASSERTs on a malformed blob and
// aborts; a NULL return only degrades gracefully under NDEBUG. Checking the sfnt magic + a
// sane minimum size here makes the documented fallback deterministic on every build config
// (Pillar 3 — never crash). 100 bytes is below any real font yet above truncated garbage.
bool IsFontBlob(const std::vector<unsigned char>& bytes) {
    if (bytes.size() < 100) {
        return false;
    }
    const unsigned int magic = (static_cast<unsigned int>(bytes[0]) << 24) |
                               (static_cast<unsigned int>(bytes[1]) << 16) |
                               (static_cast<unsigned int>(bytes[2]) << 8) | static_cast<unsigned int>(bytes[3]);
    return magic == 0x00010000u || // TrueType outlines
           magic == 0x4F54544Fu || // 'OTTO' — OpenType / CFF
           magic == 0x74727565u || // 'true' — legacy Apple TrueType
           magic == 0x74797031u || // 'typ1' — PostScript Type 1
           magic == 0x74746366u;   // 'ttcf' — TrueType Collection
}

// Merges the injected icon font into `body`. The whole font, not only the icon range: it also holds the arrows and the
// filled circle the UI draws and a phone's text font lacks. The triangles and the empty box are in neither, so they
// are drawn with the nearest icon.
void MergeInjectedIconFont(ImGuiIO& io, ImFont* body) {
    g_FaIconsLoaded.store(false, std::memory_order_release);
    if (g_InjectedIconFontBytes.empty()) {
        return;
    }
    if (!IsFontBlob(g_InjectedIconFontBytes)) {
        LOG_WARN("Injected icon font blob is not a font; falling back to text labels");
        return;
    }
    ImFontConfig cfg;
    cfg.MergeMode = true;
    cfg.PixelSnapH = true;
    cfg.FontDataOwnedByAtlas = false;
    cfg.GlyphOffset.y = g_InjectedFontSizePixels / 16.0f;
    cfg.GlyphMinAdvanceX = g_InjectedFontSizePixels;
    if (io.Fonts->AddFontFromMemoryTTF(g_InjectedIconFontBytes.data(), static_cast<int>(g_InjectedIconFontBytes.size()),
                                       g_InjectedFontSizePixels, &cfg) == nullptr) {
        LOG_WARN("Injected icon font failed to load; falling back to text labels");
        return;
    }
    body->AddRemapChar(0x25BC, 0xF0D7); // down triangle: caret-down
    body->AddRemapChar(0x25BE, 0xF0D7);
    body->AddRemapChar(0x25B2, 0xF0D8); // up triangle: caret-up
    body->AddRemapChar(0x2610, 0xF0C8); // empty ballot box: square
    g_FaIconsLoaded.store(true, std::memory_order_release);
}

// Build the UI font from host-injected TTF bytes (#12, mobile seam). Returns true and fully
// populates io.FontDefault + g_PreviewFonts + current-font state when injection is active and
// the blob parses; returns false (atlas left as the caller's prior Clear left it) when no bytes
// are injected or the TTF fails to parse, so the caller falls through to its per-platform default.
// Body font + extended glyph_ranges, plus the injected icon font when the host gave one. The symbol / markdown-variant
// merges live behind #if _WIN32 (system-font helpers), so they're absent here and every preview font aliases the
// body font, exactly like the AddFontDefault fallback.
bool TryBuildInjectedFont(ImGuiIO& io, const ImFontConfig& main_cfg, const ImWchar* glyph_ranges) {
    if (g_InjectedFontBytes.empty() || g_InjectedFontSizePixels <= 0.0f) {
        return false;
    }
    if (!IsFontBlob(g_InjectedFontBytes)) {
        LOG_WARN("Injected font blob is not a font (%d bytes); falling back to default font",
                 static_cast<int>(g_InjectedFontBytes.size()));
        return false;
    }
    ImFontConfig mem_cfg = main_cfg;
    mem_cfg.FontDataOwnedByAtlas = false; // bytes live in g_InjectedFontBytes for the atlas lifetime
    ImFont* newFont =
        io.Fonts->AddFontFromMemoryTTF(g_InjectedFontBytes.data(), static_cast<int>(g_InjectedFontBytes.size()),
                                       g_InjectedFontSizePixels, &mem_cfg, glyph_ranges);
    if (!newFont) {
        LOG_WARN("Injected font bytes failed to load (%d bytes); falling back to default font",
                 static_cast<int>(g_InjectedFontBytes.size()));
        return false;
    }
    MergeInjectedIconFont(io, newFont);
    g_PreviewFonts.Regular = newFont;
    g_PreviewFonts.Bold = newFont;
    g_PreviewFonts.Italic = newFont;
    g_PreviewFonts.BoldItalic = newFont;
    g_PreviewFonts.Mono = newFont;
    g_PreviewFonts.Redaction =
        SmatchetAddRedactionFont(*io.Fonts, std::string(), std::string(), g_InjectedFontSizePixels);
    std::lock_guard<std::mutex> lock(g_FontReloadMutex);
    g_CurrentFontName = "Injected (host)";
    g_CurrentFontSize = g_InjectedFontSizePixels;
    io.FontDefault = newFont;
    return true;
}

} // namespace

// The font of a bug report's screenshot: text shows as U+2588 blocks, and the Font Awesome icons stay readable. ImGui
// loads glyphs on demand, so glyph ranges limit nothing; the sources exclude every other character instead, and
// what no source has is drawn as the fallback, the block. Without a body font, or when it has no U+2588, the fallback
// is an empty glyph, and text is missing from the picture. Pass empty paths for fonts that are not there.
ImFont* SmatchetAddRedactionFont(ImFontAtlas& atlas, const std::string& bodyFontPath, const std::string& iconFontPath,
                                 float fontSizePixels) {
    static const ImWchar kAllButBlock[] = {0x0001, 0x2587, 0x2589, IM_UNICODE_CODEPOINT_MAX, 0};
    static const ImWchar kAllButIcons[] = {0x0001, 0xE004, 0xF900, IM_UNICODE_CODEPOINT_MAX, 0};
    static const ImWchar kAll[] = {0x0001, IM_UNICODE_CODEPOINT_MAX, 0};
    ImFont* font = nullptr;
    if (!bodyFontPath.empty()) {
        ImFontConfig body;
        body.GlyphExcludeRanges = kAllButBlock;
        font = atlas.AddFontFromFileTTF(bodyFontPath.c_str(), fontSizePixels, &body);
    }
    if (font == nullptr) {
        ImFontConfig blank;
        blank.SizePixels = fontSizePixels;
        blank.GlyphExcludeRanges = kAll;
        font = atlas.AddFontDefault(&blank);
    }
    font->FallbackChar = static_cast<ImWchar>(0x2588);
    if (!iconFontPath.empty()) {
        ImFontConfig icons;
        icons.MergeMode = true;
        icons.PixelSnapH = true;
        icons.GlyphOffset.y = 1.0f;
        icons.GlyphMinAdvanceX = fontSizePixels;
        icons.GlyphExcludeRanges = kAllButIcons;
        atlas.AddFontFromFileTTF(iconFontPath.c_str(), fontSizePixels, &icons);
    }
    return font;
}

void SmatchetSetInjectedFontBytes(const void* data, int dataSize, float sizePixels) {
    // CPP_CODE_AUDIT.md #28: stage into g_PendingInjectedFontBytes rather than mutating
    // g_InjectedFontBytes directly — see the comment on that declaration for why. The
    // pending buffer swaps into the live one inside SmatchetApplyImGuiFont, right after
    // io.Fonts->Clear() has already invalidated any atlas pointer into the old bytes.
    if (!data || dataSize <= 0 || sizePixels <= 0.0f) {
        g_PendingInjectedFontBytes.clear();
        g_PendingInjectedFontSizePixels = 0.0f;
        g_HasPendingInjectedFontBytes = true;
        return;
    }
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    g_PendingInjectedFontBytes.assign(bytes, bytes + dataSize);
    g_PendingInjectedFontSizePixels = sizePixels;
    g_HasPendingInjectedFontBytes = true;
}

void SmatchetSetInjectedIconFontBytes(const void* data, int dataSize) {
    if (!data || dataSize <= 0 || !g_InjectedIconFontBytes.empty()) {
        return;
    }
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    g_InjectedIconFontBytes.assign(bytes, bytes + dataSize);
}

void SmatchetApplyImGuiFont(ImGuiIO& io, const std::string& fontName, float fontSizePixels) {
    static ImVector<ImWchar> glyph_ranges;
    ImFontGlyphRangesBuilder builder;
    AddExtendedSymbolRanges(builder, io.Fonts);
    glyph_ranges.clear();
    builder.BuildRanges(&glyph_ranges);

    ImFontConfig main_cfg;
    main_cfg.GlyphRanges = glyph_ranges.Data;

    // Reset dangling pointers on active context and ImGuiIO to prevent access violation crashes during Clear()
    io.FontDefault = nullptr;
    if (ImGui::GetCurrentContext()) {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        g.Font = nullptr;
        g.DrawListSharedData.Font = nullptr;
    }

    io.Fonts->Clear();
    g_PreviewFonts = SmatchetPreviewFonts{};
    SmatchetReleaseUnusedCjkFonts();

    // Safe to swap in a pending re-injection now — Clear() just dropped every atlas
    // pointer into the old g_InjectedFontBytes buffer (CPP_CODE_AUDIT.md #28).
    if (g_HasPendingInjectedFontBytes) {
        g_InjectedFontBytes = std::move(g_PendingInjectedFontBytes);
        g_InjectedFontSizePixels = g_PendingInjectedFontSizePixels;
        g_PendingInjectedFontBytes.clear();
        g_HasPendingInjectedFontBytes = false;
    }

    ImFont* newFont = nullptr;

    // Host-injected font path (#12, mobile seam): an Android host has no readable system-font
    // path and injects raw TTF bytes through SmatchetSetInjectedFontBytes before this runs.
    // TryBuildInjectedFont consumes them on any platform and short-circuits the per-OS path
    // below. Returns false (no injection, or the blob failed to parse) → fall through to the
    // per-platform default rather than leave a null FontDefault.
    if (TryBuildInjectedFont(io, main_cfg, glyph_ranges.Data)) {
        return;
    }

#if defined(_WIN32)
    const std::string path = SmatchetSystemFontPath(GetFontFileName(fontName));
    if (FileExistsUtf8(path.c_str())) {
        newFont = io.Fonts->AddFontFromFileTTF(path.c_str(), fontSizePixels, &main_cfg, glyph_ranges.Data);

        // Merge Segoe UI symbols and emojis for premium character rendering
        ImFontConfig merge_cfg;
        merge_cfg.MergeMode = true;
        merge_cfg.GlyphRanges = glyph_ranges.Data;
        merge_cfg.PixelSnapH = true;
        const std::string symbolPath = SmatchetSystemFontPath("seguisym.ttf");
        if (FileExistsUtf8(symbolPath.c_str())) {
            io.Fonts->AddFontFromFileTTF(symbolPath.c_str(), fontSizePixels, &merge_cfg, glyph_ranges.Data);
        }
        const std::string emojiPath = SmatchetSystemFontPath("seguiemj.ttf");
        if (FileExistsUtf8(emojiPath.c_str())) {
            ImFontConfig emoji_cfg;
            emoji_cfg.MergeMode = true;
            emoji_cfg.GlyphRanges = glyph_ranges.Data;
            emoji_cfg.PixelSnapH = true;
            io.Fonts->AddFontFromFileTTF(emojiPath.c_str(), fontSizePixels, &emoji_cfg, glyph_ranges.Data);
        }

        MergeFontAwesomeSolid(io, fontSizePixels);
        if (newFont != nullptr) {
            SmatchetMergeCjkFonts(io, fontSizePixels);
        }

        const MarkdownVariantFonts variantFonts =
            BuildMarkdownVariantFonts(io, fontName, fontSizePixels, glyph_ranges.Data);
        ImFont* boldFont = variantFonts.bold;
        ImFont* italicFont = variantFonts.italic;
        ImFont* boldItalicFont = variantFonts.boldItalic;
        ImFont* monoFont = variantFonts.mono;

        g_PreviewFonts.Regular = newFont;
        g_PreviewFonts.Bold = boldFont ? boldFont : newFont;
        g_PreviewFonts.Italic = italicFont ? italicFont : newFont;
        g_PreviewFonts.BoldItalic = boldItalicFont ? boldItalicFont : (boldFont ? boldFont : newFont);
        g_PreviewFonts.Mono = monoFont ? monoFont : newFont;
        g_PreviewFonts.Redaction =
            SmatchetAddRedactionFont(*io.Fonts, path, ResolveAssetTtfPath("fa-solid-900.ttf"), fontSizePixels);

        std::lock_guard<std::mutex> lock(g_FontReloadMutex);
        g_CurrentFontName = fontName;
        g_CurrentFontSize = fontSizePixels;
        io.FontDefault = newFont;
        return;
    }
#else
    (void)fontName; // no system fonts here
#endif

    newFont = io.Fonts->AddFontDefault(&main_cfg);
    SmatchetMergeCjkFonts(io, fontSizePixels);
    g_PreviewFonts.Regular = newFont;
    g_PreviewFonts.Bold = newFont;
    g_PreviewFonts.Italic = newFont;
    g_PreviewFonts.BoldItalic = newFont;
    g_PreviewFonts.Mono = newFont;
    // The built-in font has a size of its own; the blocks take that one, or documents would grow in the picture.
    g_PreviewFonts.Redaction = SmatchetAddRedactionFont(*io.Fonts, std::string(), std::string(), newFont->LegacySize);
    std::lock_guard<std::mutex> lock(g_FontReloadMutex);
    g_CurrentFontName = "Proggy (Clean/Default)";
    g_CurrentFontSize = fontSizePixels;
    io.FontDefault = newFont;
}

const SmatchetPreviewFonts& SmatchetGetPreviewFonts() { return g_PreviewFonts; }

namespace {
SmatchetPreviewFonts g_RedactFontBackup;
ImFont* g_FontDefaultBackup = nullptr;
bool g_RedactActive = false;
} // namespace

bool SmatchetPushRedactionFonts() {
    if (g_RedactActive) {
        return true;
    }
    ImFont* r = g_PreviewFonts.Redaction;
    if (r == nullptr) {
        return false; // no font was ever applied
    }
    g_RedactFontBackup = g_PreviewFonts;
    ImGuiIO& io = ImGui::GetIO();
    g_FontDefaultBackup = io.FontDefault;
    io.FontDefault = r;
    // Repoint every preview font so default text AND the explicit PushFont sites
    // (markdown preview, selectable text) all render blocks for this frame.
    g_PreviewFonts.Regular = r;
    g_PreviewFonts.Bold = r;
    g_PreviewFonts.Italic = r;
    g_PreviewFonts.BoldItalic = r;
    g_PreviewFonts.Mono = r;
    g_RedactActive = true;
    return true;
}

void SmatchetHideImagesForRedaction(ImDrawData* drawData) {
    if (drawData == nullptr) {
        return;
    }
    const ImVector<ImTextureData*>& fontTextures = ImGui::GetIO().Fonts->TexList;
    for (ImDrawList* list : drawData->CmdLists) {
        for (ImDrawCmd& cmd : list->CmdBuffer) {
            const bool isFont = cmd.TexRef._TexData != nullptr && fontTextures.contains(cmd.TexRef._TexData);
            if (cmd.UserCallback == nullptr && !isFont) {
                cmd.ElemCount = 0;
            }
        }
    }
}

void SmatchetPopRedactionFonts() {
    if (!g_RedactActive) {
        return;
    }
    g_PreviewFonts = g_RedactFontBackup;
    ImGui::GetIO().FontDefault = g_FontDefaultBackup;
    g_RedactActive = false;
}

bool SmatchetAreFaIconsLoaded() { return g_FaIconsLoaded.load(std::memory_order_acquire); }

#if defined(SMATCHET_BUILD_UI_TESTS)
void SmatchetSetFaIconsLoadedForTests(bool loaded) { g_FaIconsLoaded.store(loaded, std::memory_order_release); }
void SmatchetForgetInjectedIconFontForTests() { g_InjectedIconFontBytes.clear(); }
std::string SmatchetAssetTtfPathForTests(const char* fileName) {
#if defined(_WIN32)
    return ResolveAssetTtfPath(fileName);
#else
    (void)fileName; // no font files are looked up here
    return std::string();
#endif
}
#endif

void SmatchetApplyImGuiDefaultFontWithExtendedGlyphs(ImGuiIO& io) { SmatchetApplyImGuiFont(io, "Segoe UI", 16.0f); }

void SmatchetRequestFontReload(const std::string& fontName, float fontSizePixels) {
    std::lock_guard<std::mutex> lock(g_FontReloadMutex);
    g_PendingFontName = fontName;
    g_PendingFontSize = fontSizePixels;
    g_FontReloadRequested.store(true);
}

bool SmatchetIsFontAvailable(const std::string& fontName) {
#if defined(_WIN32)
    return FileExistsUtf8(SmatchetSystemFontPath(GetFontFileName(fontName)).c_str());
#else
    (void)fontName;
    return false;
#endif
}

std::string SmatchetSystemFontPath(const char* fileName) {
#if defined(_WIN32)
    if (fileName != nullptr && fileName[0] != '\0') {
        // The shared Windows folder, whichever drive it is on; GetWindowsDirectory can name a private one per user.
        char dir[MAX_PATH] = {0};
        const UINT length = GetSystemWindowsDirectoryA(dir, MAX_PATH);
        if (length > 0 && length < MAX_PATH) {
            return std::string(dir, length) + "\\Fonts\\" + fileName;
        }
    }
#else
    (void)fileName;
#endif
    return std::string();
}

bool SmatchetCheckAndApplyFontReload() {
#if defined(SMATCHET_BUILD_UI_TESTS)
    // The test engine copies the whole ImGuiIO before a test and puts it back after it. When the test rebuilt the
    // fonts, that copy still names the default font of the freed atlas.
    ImGui::GetIO().FontDefault = g_PreviewFonts.Regular;
#endif
    // A font change that is already waiting picks the new glyphs up by itself.
    if (SmatchetTakeCjkFontRebuild() && !g_FontReloadRequested.load()) {
        std::string font;
        float size = 0.0f;
        {
            std::lock_guard<std::mutex> lock(g_FontReloadMutex);
            font = g_CurrentFontName;
            size = g_CurrentFontSize;
        }
        SmatchetRequestFontReload(font, size);
    }
    if (!g_FontReloadRequested.load()) {
        return false;
    }
    g_FontReloadRequested.store(false);

    std::string targetFontName;
    float targetFontSize = 16.0f;
    {
        std::lock_guard<std::mutex> lock(g_FontReloadMutex);
        targetFontName = g_PendingFontName;
        targetFontSize = g_PendingFontSize;
    }

    ImGuiIO& io = ImGui::GetIO();
    SmatchetApplyImGuiFont(io, targetFontName, targetFontSize);
    return true;
}
