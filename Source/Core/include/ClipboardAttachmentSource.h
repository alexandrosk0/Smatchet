#pragma once

// Reads an attachment (copied files or an image) off the OS clipboard (plan
// input-ux-w3-attachments-drop-paste, contract 11, slice S4).
//
// Thread contract: Probe() is the only call allowed on the UI thread, and it
// only asks which formats exist. Read() opens the clipboard, copies data out of
// another process and PNG-encodes a bitmap: worker only. GetClipboardData on a
// format the owner renders on demand waits up to ~30 s when the owner has hung
// (measured, plan § Open questions 6), so Read() can block that long.
//
// The clipboard can change between Probe() and Read(); Read() reports what it
// finds then, and Kind::None adds no attachment. Text on the clipboard always
// reads as Kind::None: a text paste is left to the text field.

#include "ClipboardImagePure.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace smatchet {

// Every field must be set (S5 fills them from TunableLimits): a zero refuses
// everything of that kind.
struct ClipboardReadLimits {
    std::size_t MaxFiles = 0;         // CF_HDROP entries; more is an Error
    std::uint64_t MaxImageBytes = 0;  // encoded PNG bytes
    std::uint32_t MaxImageSide = 0;   // a value over clipboard::kMaxDibSide is clamped to it
    std::uint64_t MaxImagePixels = 0; // width * height
};

struct ClipboardReadResult {
    enum class Kind : unsigned char { None, Files, Image, Error };
    Kind K = Kind::None;
    std::vector<std::string> FilePaths;  // Kind::Files: UTF-8, as the clipboard listed them (unvalidated)
    std::vector<unsigned char> PngBytes; // Kind::Image: a complete PNG file
    std::string Error;                   // Kind::Error: user-readable
    std::size_t SkippedFiles = 0;        // Kind::Files: entries dropped (path too long or not valid UTF-16)
};

class IClipboardAttachmentSource {
  public:
    virtual ~IClipboardAttachmentSource() = default;
    // UI thread: format-availability checks only.
    virtual ClipboardAttachmentProbe Probe() const = 0;
    // Worker only.
    virtual ClipboardReadResult Read(const ClipboardReadLimits& limits) = 0;
};

// The Win32 clipboard on Windows; elsewhere a stub whose Probe() is all false
// and whose Read() returns Kind::None.
std::unique_ptr<IClipboardAttachmentSource> MakePlatformClipboardAttachmentSource();

} // namespace smatchet
