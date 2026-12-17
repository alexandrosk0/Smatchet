#pragma once

// Pure helpers for what another process drops on the window: which data kind a drop carries, which
// drop effect to answer, the bounded decode of a dropped UTF-16 text block, and the split of a dropped
// entry list into file paths and link text. No Win32, no ImGui, no file I/O, no logging: every input
// here is bytes another process chose, so each cap and check is load-bearing and is pinned by
// tests/Core/DroppedTextPure.test.cpp and tests/fuzz/fuzz_dropped_text.cpp.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace smatchet {
namespace droptext {

constexpr std::size_t kMaxDroppedTextBytes = 64 * 1024;
constexpr std::size_t kMaxDropTextBlockBytes = 2 * kMaxDroppedTextBytes; // 65536 UTF-16 units
constexpr std::size_t kMaxDropPaths = 256;
constexpr std::size_t kMaxDropFilesBlockBytes = 8u * 1024u * 1024u;
constexpr std::size_t kMaxDroppedEntryBytes = 8192;

enum class DropKind : unsigned char { None, Files, Text };

// A file list wins over any text form; a URL or Unicode text form makes it a text drop.
DropKind ChooseDropKind(bool hasHdrop, bool hasUrlW, bool hasUnicodeText);

constexpr std::uint32_t kEffectCopy = 1;
constexpr std::uint32_t kEffectMove = 2;
constexpr std::uint32_t kEffectLink = 4;

// Files: copy when the source allows it. Text: copy, else link. Never move: a move answer lets the source
// delete what was dragged. Returns 0 when nothing acceptable is allowed.
std::uint32_t ChooseDropEffect(std::uint32_t allowed, DropKind kind);

// Which text form to read from a text drop: UniformResourceLocatorW (one URL, no markup) when the source offers it,
// else CF_UNICODETEXT, else none.
enum class TextFormat : unsigned char { None, UrlW, UnicodeText };
TextFormat ChooseTextFormat(bool hasUrlW, bool hasUnicodeText);

// The one call a hover or drop step makes into the file-drop seam (Ui/SmatchetFileDrop.h): nothing, a hover point, or
// a leave. A text drop never touches that seam, so no file outline appears for text and no stray leave is sent.
enum class FileSeamCall : unsigned char { None, Over, Leave };

struct HoverDecision {
    std::uint32_t Effect = 0; // the effect to answer: 0 (none), kEffectCopy or kEffectLink
    FileSeamCall Seam = FileSeamCall::None;
};

// What a hover (enter or over) answers, and its seam call. `kind` is from ChooseDropKind and `allowed` is the source's
// effect mask. Files: copy when allowed (Over), else none (Leave). No kind: none (Leave). Text: copy, else link, while
// `textAcceptable` (the text slot can take a drop right now), else none; never a seam call.
HoverDecision DecideHover(DropKind kind, std::uint32_t allowed, bool textAcceptable);

enum class DropRead : unsigned char { None, Files, Text };

struct DropDecision {
    DropRead Read = DropRead::None; // which GetData the drop makes, if any
    std::uint32_t Effect = 0;       // the effect to answer when the read yields something; 0 when Read is None
    FileSeamCall SeamAfter =
        FileSeamCall::None; // the call that ends the gesture: Leave for files and no kind, none for text
};

// What a drop does, decided before any byte is read. Files: read only when copy is offered, answer copy, end with a
// Leave. Text: read only while `textAcceptable` and the source offers copy or link, answer that effect, no seam call.
// No kind: read nothing, answer none, end with a Leave (a hover it may have started still ends). A text decision makes
// no seam call; a shell that posted a hover point earlier in the same drag (the kind can change between enter and drop)
// still sends the Leave that ends it.
DropDecision DecideDrop(DropKind kind, std::uint32_t offered, bool textAcceptable);

// Reads min(size, kMaxDropTextBlockBytes) bytes as UTF-16 (copied into aligned storage first, because the
// block may be unaligned), stops at the first NUL unit, needs no terminator, ignores an odd trailing byte
// and drops a high surrogate the cap cut in half; a lone surrogate elsewhere fails with outUtf8 cleared.
// The UTF-8 is cut at kMaxDroppedTextBytes on a code-point boundary. outTruncated is true when anything
// was cut.
bool DecodeUtf16TextBlock(const unsigned char* data, std::size_t size, std::string& outUtf8, bool& outTruncated);

struct DroppedEntrySplit {
    std::vector<std::string> Paths;
    std::string LinkText;
    bool Truncated = false;
    std::size_t Skipped = 0;
};

// Splits what a drop delivered as "paths" into real paths and link text. On X11 the entries come from a
// text/uri-list the drag source wrote, percent-decoded by the windowing library, so every entry is chosen by
// that source: a web page can name any local path. A consumer that uploads or sends a path, and not merely
// opens it for the user to look at, must show it and ask first.
// - An entry holding a byte below 0x20 or 0x7F is skipped and counted, whatever else it is: a decoded control
//   byte can hide a scheme or forge a second entry.
// - An entry that starts with an RFC 3986 scheme followed by "://" is not a file. http and https entries
//   (scheme case-insensitive) are joined with '\n' into LinkText, unless one is over kMaxDroppedEntryBytes or
//   is not valid UTF-8 (skipped and counted). LinkText stays within kMaxDroppedTextBytes, cut at an entry
//   boundary (Truncated); a cut text ends with '\n', so its last entry reads as a whole URL. Entries with any
//   other scheme are skipped and counted.
// - Everything else stays in Paths, in order. A drive-letter path ("C:\a.md") has no "//" and stays a path.
DroppedEntrySplit SplitDroppedEntries(std::vector<std::string> entries);

} // namespace droptext
} // namespace smatchet
