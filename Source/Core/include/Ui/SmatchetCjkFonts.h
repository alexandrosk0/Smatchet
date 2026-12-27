#pragma once

// Chinese, Japanese and Korean glyphs from the system's own fonts, merged behind every UI font
// (docs/audits/INPUT_UX_AUDIT.md #11). Off by default: the font files are held in memory, about 50 MB.
// They are read on a worker, so switching this on does not wait for the disk. The frame after the read ended rebuilds
// the font atlas, which takes as long as changing the font does. All functions are UI-thread only.

struct ImGuiIO;

/// Switches the glyphs on or off. On starts the read (once); off rebuilds the atlas without them and frees the files.
void SmatchetSetCjkGlyphs(bool enabled);

/// False when the setting could do nothing: not on Windows, or a read found none of the fonts.
bool SmatchetCjkFontsAvailable();

/// Waits for a read that is still running. For the teardown, before the statics go.
void SmatchetJoinCjkFontRead();

#if defined(SMATCHET_BUILD_UI_TESTS)
bool SmatchetCjkFontsReadingForTest();
#endif

/// For the font loader (SmatchetImGuiFonts.cpp), once a frame: true on the frame a finished read or a switch to off
/// asks for an atlas rebuild.
bool SmatchetTakeCjkFontRebuild();

/// For the font loader: call right after the atlas was cleared, when nothing points into the font files any more.
void SmatchetReleaseUnusedCjkFonts();

/// For the font loader: adds the glyphs to the font added last. Does nothing while the setting is off or the files are
/// still being read.
void SmatchetMergeCjkFonts(ImGuiIO& io, float fontSizePixels);
