#pragma once

struct ImFont;
struct ImFontAtlas;

namespace smatchet {
namespace ui {

/// Adds the bug-report censor font to `atlas`: a font of its own that draws a solid block for every codepoint.
///
/// It has no TTF behind it. A font loader of our own makes the block, so no character of any script can reach a real
/// glyph, whatever the UI font is (a system TTF, bytes injected by the host, or ImGui's built-in default) and
/// although ImGui loads glyphs on demand. The block's size depends only on the font size, never on the character.
///
/// `iconTtfPath` names the Font Awesome TTF whose icons stay readable, or is null / empty for none. Only its icon
/// range (U+E005..U+F8FF) is taken from it: the Latin letters that TTF also carries are blocks like any others.
///
/// Returns null when the font could not be built. The caller must then not call a frame redacted. UI thread, outside
/// a frame (like every other font added to the atlas).
ImFont* AddRedactionFont(ImFontAtlas& atlas, float sizePixels, const char* iconTtfPath);

/// True when AddRedactionFont made `font`, so that its text is unreadable. False for null and for every other font.
bool IsRedactionFont(const ImFont* font);

} // namespace ui
} // namespace smatchet
