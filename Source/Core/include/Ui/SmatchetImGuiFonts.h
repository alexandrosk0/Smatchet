#pragma once

#include "imgui.h"

#include <string>

// Rebuilds the UI font with wide Unicode ranges (bullets ● •, dingbats, arrows, math, Greek, emoji BMP+SMP, …).
// On Windows, prefers Segoe UI + Symbol + Emoji merge (needs IMGUI_USE_WCHAR32 from CMake for SMP glyphs).
// Call once after ImGui::CreateContext(), before the first font atlas build / backend init.
void SmatchetApplyImGuiDefaultFontWithExtendedGlyphs(ImGuiIO& io);

// Host-injected font bytes (#12, mobile host-injection seam). A host that cannot expose a
// system-font *path* to Core (Android — Core TUs include no <android/...> headers) reads a
// bundled TTF itself and injects the raw bytes here. Call ONCE before the first
// SmatchetApplyImGuiFont* call: the bytes are copied into a Core-owned buffer and loaded via
// AddFontFromMemoryTTF on every platform, taking precedence over the per-OS font-file path.
// `data`==null / `dataSize`<=0 / `sizePixels`<=0 clears the injection (resume default path).
// Desktop never calls this (it has the system-font path); the seam stays desktop-compilable.
void SmatchetSetInjectedFontBytes(const void* data, int dataSize, float sizePixels);

// The icon font (Font Awesome 6 Solid) for the same kind of host. Merged into the injected body font: icons draw as
// icons, and symbols the body font lacks (arrows, a filled circle) come from it too. Call before the first
// SmatchetApplyImGuiFont* call; the bytes are copied once and later calls are ignored, because the atlas points at
// them.
void SmatchetSetInjectedIconFontBytes(const void* data, int dataSize);

// Request a dynamic font change on the next frame boundary.
void SmatchetRequestFontReload(const std::string& fontName, float fontSizePixels);

// True when `fontName` resolves to a font file present on this machine. Lets the Font
// picker mark entries that would silently fall back to the built-in default (a missing
// system TTF is common on trimmed installs / non-Windows hosts). Names the resolver does
// not know return false.
bool SmatchetIsFontAvailable(const std::string& fontName);

// Full path of a file in the system font folder, on whichever drive Windows is. Empty for a null or empty name, when
// the folder is not known, and on other systems. Does not check that the file exists.
std::string SmatchetSystemFontPath(const char* fileName);

// Check if a font reload is pending and reload the font if so. Returns true if a reload happened.
bool SmatchetCheckAndApplyFontReload();

// Auxiliary fonts used by the Markdown preview pane to render inline marks
// (bold / italic / bold-italic / inline-code / code-block) without per-glyph
// font switching tricks. Each pointer is non-null after a successful font load —
// when a style variant TTF is missing on the host (rare) the pointer falls back
// to the regular font so callers can blindly PushFont without nullptr checks.
struct SmatchetPreviewFonts {
    ImFont* Regular = nullptr;
    ImFont* Bold = nullptr;
    ImFont* Italic = nullptr;
    ImFont* BoldItalic = nullptr;
    ImFont* Mono = nullptr;
    // Bug-report censor: every character but the Font Awesome icons is a U+2588 block, or
    // an empty space when the body font has no such glyph. Never shows text.
    ImFont* Redaction = nullptr;
};

// Reads the most recently built preview font set. Stable across frames; pointers
// are invalidated after every SmatchetApplyImGuiFont call (i.e. font hot-reload).
const SmatchetPreviewFonts& SmatchetGetPreviewFonts();

// Adds the font behind SmatchetPreviewFonts::Redaction to `atlas`; the paths may be empty. Never null. For tests: the
// app's font functions below call it.
ImFont* SmatchetAddRedactionFont(ImFontAtlas& atlas, const std::string& bodyFontPath, const std::string& iconFontPath,
                                 float fontSizePixels);

// Bug-report censor (font-redaction): for
// a redacted frame (a report draws two and captures the second), repoint every preview font + io.FontDefault
// at the Redaction font so the frame renders all text as blocks (sharp,
// layout-preserving). Push BEFORE ImGui::NewFrame; Pop after the capture. Returns
// false, and the frame is a normal one that must not be attached, when no font was
// applied yet. Not re-entrant (one capture at a time).
bool SmatchetPushRedactionFonts();
void SmatchetPopRedactionFonts();

// Same frame, after ImGui::Render(): leaves out everything that is not drawn from the
// font atlas (thumbnails, attachment previews, avatars), since a picture can show
// what the text no longer does. Shapes and icon-font glyphs stay.
void SmatchetHideImagesForRedaction(ImDrawData* drawData);

// True iff the Font Awesome 6 Solid TTF was successfully merged into the active
// atlas on the most-recent `SmatchetApplyImGuiFont` call. False when the TTF
// could not be located (missing from exe-dir + SMATCHET_ASSETS_SOURCE_DIR
// fallback) — UI consumers (AI chat hover row, pin strip, header buttons)
// check this flag and fall back to short text labels (`Copy`, `Pin`, `×`)
// instead of icon glyphs. Phase 4 of ai-chat-claude-desktop-parity.
bool SmatchetAreFaIconsLoaded();

#if defined(SMATCHET_BUILD_UI_TESTS)
// Makes SmatchetAreFaIconsLoaded() answer `loaded`, so a test can reach the text-label fallback. UI thread.
// The caller puts the previous answer back; the glyphs in the atlas do not change.
void SmatchetSetFaIconsLoadedForTests(bool loaded);
/// Only while no atlas built from the injected fonts is alive.
void SmatchetForgetInjectedIconFontForTests();
std::string SmatchetAssetTtfPathForTests(const char* fileName);
#endif
