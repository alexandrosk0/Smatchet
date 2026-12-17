#pragma once

// Pure helpers for reading an attachment off the OS clipboard (plan
// input-ux-w3-attachments-drop-paste, contract 12, slice S4). No Win32, no
// ImGui, no file I/O: every function here parses bytes another process put on
// the clipboard, so each bound and offset check is load-bearing and is pinned
// by tests/Core/ClipboardImagePure.test.cpp.
//
// The Win32 reader (Win32ClipboardAttachments.cpp) copies a clipboard block out
// and hands it here; the PNG encode of a converted bitmap stays in that TU (WIC).

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smatchet {

// Which attachment-relevant formats the clipboard offers. Filled on the UI
// thread by IClipboardAttachmentSource::Probe() with format-availability checks
// only (no data is read).
struct ClipboardAttachmentProbe {
    bool HasText = false;
    bool HasFiles = false;
    bool HasImage = false;
};

enum class PasteRoute : unsigned char { Text, Files, Image, None };

// Text wins whenever the clipboard holds text, so a text paste is never turned
// into an attachment; then copied files, then an image.
PasteRoute DecidePasteRoute(const ClipboardAttachmentProbe& probe);

namespace clipboard {

// Hard ceiling on either side of a clipboard bitmap, whatever the tunables say
// (the same bound the attachment preview applies to image files).
constexpr std::uint32_t kMaxDibSide = 16384;
// A 24/32-bit DIB needs no colour table; a longer one than this is refused.
constexpr std::uint32_t kMaxDibColorTableEntries = 256;
// Bounds on a CF_HDROP block's path entries (UTF-16 units, terminator excluded).
constexpr std::size_t kMaxDropPathChars = 32768;

struct ClipboardImageLimits {
    std::uint32_t MaxSide = kMaxDibSide; // clamped to kMaxDibSide
    std::uint64_t MaxPixels = 0;         // width * height
};

// A parsed and validated CF_DIB / CF_DIBV5 header. When Ok, PixelOffset +
// Stride * Height lies inside the block the header was parsed from.
struct DibInfo {
    bool Ok = false;
    std::string Error;
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
    bool TopDown = false;
    std::uint16_t BitCount = 0; // 24 or 32
    bool Bitfields = false;     // BI_BITFIELDS (32-bit only)
    std::uint32_t RedMask = 0;
    std::uint32_t GreenMask = 0;
    std::uint32_t BlueMask = 0;
    std::uint32_t AlphaMask = 0;
    std::size_t PixelOffset = 0;
    std::size_t Stride = 0;
};

// Accepts a BITMAPINFOHEADER (40), the 52/56-byte variants, BITMAPV4HEADER (108)
// or BITMAPV5HEADER (124); 24 or 32 bits; BI_RGB, or BI_BITFIELDS at 32 bits with
// contiguous non-overlapping masks; a height that is not INT32_MIN; both sides
// within limits; pixels within limits.MaxPixels; and pixel rows that fit `size`.
// Anything else is refused with a user-readable Error and is never decoded.
DibInfo ParseDibHeader(const unsigned char* data, std::size_t size, const ClipboardImageLimits& limits);

// Converts the pixels of a block ParseDibHeader accepted into top-down RGBA8.
// A bitmap whose alpha is zero everywhere (the common BI_RGB 32-bit case, where
// the fourth byte is padding) is made opaque. False when `info` is not Ok or
// does not fit `size`.
bool DibToRgba(const unsigned char* data, std::size_t size, const DibInfo& info, std::vector<unsigned char>& outRgba);

struct PngCheck {
    bool Ok = false;
    std::string Error;
    std::uint32_t Width = 0;
    std::uint32_t Height = 0;
};

// The clipboard's registered "PNG" format: accepted on the signature, an IHDR
// first chunk, the dimensions (through the shared image_dim parser) and the
// byte cap. Never decoded.
PngCheck CheckPngBlob(const std::vector<unsigned char>& bytes, const ClipboardImageLimits& limits,
                      std::uint64_t maxBytes);

struct DropFilesParse {
    bool Ok = false;
    std::string Error;
    std::vector<std::string> PathsUtf8;
    std::size_t Skipped = 0; // entries too long or not valid UTF-16
    std::size_t Listed = 0;  // entries the list holds, read or not
};

// Parses a CF_HDROP block (a DROPFILES header then a double-NUL-terminated
// UTF-16 list) without trusting it: the header must fit, pFiles must lie inside
// the block, the list must end in a double NUL inside the block, and only the
// wide form is accepted. More than maxFiles entries is an Error (counted before
// any path is converted) unless truncateExtra is set: then the list is still
// walked to its double NUL, but only the first maxFiles entries are read (the
// OLE drop target takes the first files of a large drop). An entry over
// maxPathChars or one that does not convert strictly to UTF-8 is skipped and
// counted. Used by the clipboard reader and the standalone drop target.
DropFilesParse ParseDropFilesBlock(const unsigned char* data, std::size_t size, std::size_t maxFiles,
                                   std::size_t maxPathChars = kMaxDropPathChars, bool truncateExtra = false);

// Strict UTF-16 to UTF-8: a lone surrogate fails (no U+FFFD substitution).
bool Utf16ToUtf8Strict(const std::uint16_t* units, std::size_t count, std::string& out);

} // namespace clipboard
} // namespace smatchet
