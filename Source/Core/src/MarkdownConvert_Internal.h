#ifndef SMATCHET_MARKDOWN_CONVERT_INTERNAL_H
#define SMATCHET_MARKDOWN_CONVERT_INTERNAL_H

// Implementation-detail header shared by the four MarkdownConvert TUs:
//   * MarkdownConvert.cpp     — public-API spine (parser setup + entry points)
//   * MarkdownToAdf.cpp       — md4c -> ADF engine
//   * MarkdownToHtml.cpp      — md4c -> HTML engine
//   * AdfToMarkdown.cpp       — ADF -> Markdown walker + HTML-subset -> Markdown state machine
// Not part of the public surface — never include from Source/Core/include/ headers. The one .cpp outside these four is
// Ui/MarkdownPreviewRender.cpp, which draws the same table-cell form (see "Table cells"). All shared symbols live under
// `MarkdownConvert::md_detail` so the linker names stay segregated from anything the project may grow elsewhere.

extern "C" {
#include "entity.h"
#include "md4c.h"
}

#include "Logger.h"
#include "Ui/MarkdownMentionPure.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <sstream>
#include <string>
#include <vector>

namespace MarkdownConvert {
namespace md_detail {

using nlohmann::json;

// Shared by the ADF and HTML md4c engines (moved as inline so both TUs see one definition).
inline std::string MdAttrToString(const MD_ATTRIBUTE& attr) {
    if (attr.text == nullptr || attr.size == 0)
        return std::string();
    return std::string(attr.text, attr.size);
}

/// Append the UTF-8 encoding of `codepoint`. Zero, a UTF-16 surrogate and anything past U+10FFFF become
/// U+FFFD, as CommonMark specifies for a numeric reference that names no valid character.
inline void AppendUtf8CodePoint(std::string& out, unsigned long codepoint) {
    if (codepoint == 0 || (codepoint >= 0xD800 && codepoint <= 0xDFFF) || codepoint > 0x10FFFF) {
        codepoint = 0xFFFD;
    }
    const auto byte = [&out](unsigned long b) { out += static_cast<char>(static_cast<unsigned char>(b)); };
    if (codepoint <= 0x7F) {
        byte(codepoint);
    } else if (codepoint <= 0x7FF) {
        byte(0xC0 | (codepoint >> 6));
        byte(0x80 | (codepoint & 0x3F));
    } else if (codepoint <= 0xFFFF) {
        byte(0xE0 | (codepoint >> 12));
        byte(0x80 | ((codepoint >> 6) & 0x3F));
        byte(0x80 | (codepoint & 0x3F));
    } else {
        byte(0xF0 | (codepoint >> 18));
        byte(0x80 | ((codepoint >> 12) & 0x3F));
        byte(0x80 | ((codepoint >> 6) & 0x3F));
        byte(0x80 | (codepoint & 0x3F));
    }
}

/// Value of one digit of a numeric character reference, or -1 when `c` is not one in that base.
inline int MdEntityDigit(char c, bool hex) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (hex && c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (hex && c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/// Append what an md4c MD_TEXT_ENTITY reference stands for. A numeric reference (`&#N;`, `&#xH;`)
/// becomes its code point; a name in md4c's HTML5 table becomes its one or two code points. md4c reports
/// any `&name;` of the right shape, so an unknown name is not a reference and stays literal text.
inline void AppendDecodedMdEntity(std::string& out, const MD_CHAR* text, MD_SIZE size) {
    if (size >= 4 && text[0] == '&' && text[1] == '#' && text[size - 1] == ';') {
        const bool hex = text[2] == 'x' || text[2] == 'X';
        unsigned long codepoint = 0;
        for (MD_SIZE i = hex ? 3 : 2; i + 1 < size; ++i) {
            const int digit = MdEntityDigit(text[i], hex);
            if (digit < 0) {
                out.append(text, size);
                return;
            }
            // md4c caps the digits (7 decimal, 6 hex); saturate anyway so the value can never wrap.
            codepoint = codepoint > 0x10FFFF ? codepoint : codepoint * (hex ? 16 : 10) + static_cast<unsigned>(digit);
        }
        AppendUtf8CodePoint(out, codepoint);
        return;
    }
    const ENTITY* entity = entity_lookup(text, size);
    if (entity == nullptr) {
        out.append(text, size);
        return;
    }
    AppendUtf8CodePoint(out, entity->codepoints[0]);
    if (entity->codepoints[1] != 0) {
        AppendUtf8CodePoint(out, entity->codepoints[1]);
    }
}

inline bool IsAsciiAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/// Where the run of an entity reference starting at `text[pos]` (an '&') begins, and its kind: `base` 0
/// for a name, 10 or 16 for a numeric reference. False when md4c starts no reference there.
inline bool MdEntityRunStart(const std::string& text, std::size_t pos, int& base, std::size_t& runStart) {
    const std::size_t n = text.size();
    if (pos >= n || text[pos] != '&') {
        return false;
    }
    const std::size_t i = pos + 1;
    if (i + 1 < n && text[i] == '#' && (text[i + 1] == 'x' || text[i + 1] == 'X')) {
        base = 16;
        runStart = i + 2;
        return true;
    }
    if (i < n && text[i] == '#') {
        base = 10;
        runStart = i + 1;
        return true;
    }
    base = 0;
    runStart = i;
    return i < n && IsAsciiAlpha(text[i]);
}

/// True when `c` may continue the run of a reference of kind `base` (see MdEntityRunStart).
inline bool IsMdEntityRunChar(char c, int base) {
    return base == 0 ? (IsAsciiAlpha(c) || MdEntityDigit(c, false) >= 0) : MdEntityDigit(c, base == 16) >= 0;
}

/// Length of the entity reference md4c reads at `text[pos]`, or 0 when it reads a literal '&' there.
/// Mirrors md4c's md_is_entity_str: `&#` + 1-7 digits, `&#x` + 1-6 hex digits, or `&` + a letter and
/// 1-47 more letters or digits, each closed by `;`.
inline std::size_t MdEntityReferenceLength(const std::string& text, std::size_t pos) {
    int base = 0;
    std::size_t runStart = 0;
    if (!MdEntityRunStart(text, pos, base, runStart)) {
        return 0;
    }
    const std::size_t minRun = base == 0 ? 2 : 1;
    const std::size_t maxRun = base == 0 ? 48 : (base == 16 ? 6 : 7);
    std::size_t i = runStart;
    while (i < text.size() && i - runStart < maxRun && IsMdEntityRunChar(text[i], base)) {
        ++i;
    }
    return (i - runStart >= minRun && i < text.size() && text[i] == ';') ? i + 1 - pos : 0;
}

/// True when some '&' in `text` would start an entity reference.
inline bool HasMdEntityReference(const std::string& text) {
    for (std::size_t pos = text.find('&'); pos != std::string::npos; pos = text.find('&', pos + 1)) {
        if (MdEntityReferenceLength(text, pos) != 0) {
            return true;
        }
    }
    return false;
}

/// Append plain text as Markdown that converts back to the same text. Both Markdown -> ADF and
/// Markdown -> HTML read an entity reference as the character it names, so an '&' that md4c would read
/// as one is escaped (`\&`), along with every backslash directly before it, which would otherwise pair
/// with that escape. `text` must be a whole run of plain text: a reference split across two calls with
/// no markup between them is not seen.
/// With `limit`, only text[0, limit) is written, but references are still judged against the whole of
/// `text`: the rest is markup that will follow it verbatim, and could complete a reference begun in it.
inline void AppendMdTextEscapingEntities(std::string& out, const std::string& text,
                                         std::size_t limit = std::string::npos) {
    limit = std::min(limit, text.size());
    if (text.find('&') == std::string::npos) {
        out.append(text, 0, limit);
        return;
    }
    out.reserve(out.size() + limit + 4);
    std::size_t i = 0;
    while (i < limit) {
        if (text[i] == '\\') {
            std::size_t runEnd = i;
            while (runEnd < limit && text[runEnd] == '\\') {
                ++runEnd;
            }
            const std::size_t run = runEnd - i;
            out.append(MdEntityReferenceLength(text, runEnd) != 0 ? 2 * run : run, '\\');
            i = runEnd;
            continue;
        }
        if (text[i] == '&' && MdEntityReferenceLength(text, i) != 0) {
            out += '\\';
        }
        out += text[i];
        ++i;
    }
}

/// AppendMdTextEscapingEntities for a stream.
inline void WriteMdTextEscapingEntities(std::ostringstream& out, const std::string& text) {
    if (text.find('&') == std::string::npos) {
        out << text;
        return;
    }
    std::string escaped;
    AppendMdTextEscapingEntities(escaped, text);
    out << escaped;
}

// ---- Table cells ----
// A pipe-table cell is one line of inline text, while an ADF or HTML cell holds blocks. The converters write
// the blocks of a cell in this form, and both engines read it back (see MdCellReader):
//   `<br>`    starts the next block of the cell: a paragraph, or an item when it begins with "- " or "1. "
//   `<br/>`   a line break inside the same block
// Text that would read as either is escaped (`\<br>`, `\- `, `1\. `), so plain text never turns into structure.
constexpr const char* kMdCellBlockBreak = "<br>";
constexpr const char* kMdCellLineBreak = "<br/>";

enum class MdCellBreak : unsigned char { None, Block, Line };

/// Length of the `<br>`, `<br/>` or `<br />` tag at `text[pos]` (any case), or 0; `kind` says which one it is.
inline std::size_t MdCellBreakLength(const char* text, std::size_t size, std::size_t pos, MdCellBreak& kind) {
    kind = MdCellBreak::None;
    if (size - pos < 4 || text[pos] != '<' || (text[pos + 1] != 'b' && text[pos + 1] != 'B') ||
        (text[pos + 2] != 'r' && text[pos + 2] != 'R')) {
        return 0;
    }
    std::size_t i = pos + 3;
    if (text[i] == ' ' && i + 1 < size) {
        ++i;
    }
    const bool closed = text[i] == '/' && i + 1 < size;
    if (closed) {
        ++i;
    }
    if (text[i] != '>') {
        return 0;
    }
    kind = closed ? MdCellBreak::Line : MdCellBreak::Block;
    return i + 1 - pos;
}

/// A list marker at the start of a cell block.
struct MdCellMarker {
    std::size_t length = 0; ///< bytes up to and including the space after the marker; 0 = no marker
    bool ordered = false;
    int number = 0;
    std::size_t escapeAt = 0; ///< where a backslash makes the marker plain text
};

/// The "- " or "12. " marker at the start of `text`, which the caller has stripped of leading spaces.
inline MdCellMarker ReadMdCellMarker(const char* text, std::size_t size) {
    MdCellMarker marker;
    if (size >= 2 && text[0] == '-' && text[1] == ' ') {
        marker.length = 2;
        return marker;
    }
    std::size_t digits = 0;
    int number = 0;
    while (digits < size && digits < 9 && text[digits] >= '0' && text[digits] <= '9') {
        number = number * 10 + (text[digits] - '0');
        ++digits;
    }
    if (digits == 0 || digits + 1 >= size || text[digits] != '.' || text[digits + 1] != ' ') {
        return marker;
    }
    marker.length = digits + 2;
    marker.ordered = true;
    marker.number = number;
    marker.escapeAt = digits;
    return marker;
}

/// The text of a code span in a table cell: md4c leaves in it the backslash that keeps a pipe from ending the cell.
inline std::string UnescapeMdCellCode(const char* text, std::size_t size) {
    std::string out;
    out.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
        if (text[i] != '\\' || i + 1 == size || text[i + 1] != '|') {
            out += text[i];
        }
    }
    return out;
}

/// Doubles the backslashes at the end of `text`, plain text: a single one would escape the markup written after it.
inline void DoubleTrailingBackslashes(std::string& text) {
    const std::size_t last = text.find_last_not_of('\\');
    text.append(text.size() - (last == std::string::npos ? 0 : last + 1), '\\');
}

/// `md`, plain text already escaped for Markdown, made safe inside a table cell: a line break becomes a space, and
/// what MdCellReader would read as a break or, at the start of a block, as a list marker is escaped. The writer of
/// the row escapes the pipes, so the backslashes before one are doubled here.
inline std::string EscapeMdCellText(std::string md, bool atBlockStart) {
    std::replace_if(md.begin(), md.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
    std::string out;
    out.reserve(md.size() + 4);
    std::size_t i = 0;
    if (atBlockStart) {
        while (i < md.size() && md[i] == ' ') {
            out += ' ';
            ++i;
        }
        const MdCellMarker marker = ReadMdCellMarker(md.data() + i, md.size() - i);
        if (marker.length != 0) {
            out.append(md, i, marker.escapeAt);
            out += '\\';
            i += marker.escapeAt;
        }
    }
    std::size_t backslashes = 0;
    for (; i < md.size(); ++i) {
        const char ch = md[i];
        MdCellBreak kind = MdCellBreak::None;
        if (ch == '<' && MdCellBreakLength(md.data(), md.size(), i, kind) != 0) {
            out.append(backslashes + 1, '\\'); // the ones before it are literal: they must not pair with the escape
        }
        if (ch == '|') {
            out.append(backslashes, '\\');
        }
        backslashes = ch == '\\' ? backslashes + 1 : 0;
        out += ch;
    }
    out.append(backslashes, '\\'); // a break or markup may follow, which a single one would escape
    return out;
}

/// Splits the plain-text events of one table cell into text, breaks and list markers. md4c reports an escaped
/// character as an event of its own, so an escaped tag or marker is never seen here.
struct MdCellReader {
    bool inCell = false;
    bool atBlockStart = false;
    int openSpans = 0;

    void Enter() {
        inCell = true;
        atBlockStart = true;
        openSpans = 0;
    }
    void Leave() { inCell = false; }
    void EnterSpan() {
        ++openSpans;
        atBlockStart = false;
    }
    void LeaveSpan() {
        if (openSpans > 0) {
            --openSpans;
        }
    }

    /// Calls sink.CellText(ptr, size), sink.CellBreak(kind) and sink.CellMarker(marker) in document order.
    template <typename Sink> void Read(const char* text, std::size_t size, Sink& sink) {
        std::size_t start = 0;
        for (std::size_t i = 0; i < size;) {
            MdCellBreak kind = MdCellBreak::None;
            const std::size_t len = text[i] == '<' ? MdCellBreakLength(text, size, i, kind) : 0;
            if (len == 0) {
                ++i;
                continue;
            }
            EmitText(text + start, i - start, sink);
            sink.CellBreak(kind);
            atBlockStart = kind == MdCellBreak::Block && openSpans == 0;
            i += len;
            start = i;
        }
        EmitText(text + start, size - start, sink);
    }

  private:
    template <typename Sink> void EmitText(const char* text, std::size_t size, Sink& sink) {
        if (atBlockStart) {
            while (size > 0 && *text == ' ') {
                ++text;
                --size;
            }
        }
        if (size == 0) {
            return;
        }
        if (atBlockStart) {
            atBlockStart = false;
            const MdCellMarker marker = ReadMdCellMarker(text, size);
            if (marker.length != 0) {
                sink.CellMarker(marker);
                text += marker.length;
                size -= marker.length;
            }
        }
        if (size != 0) {
            sink.CellText(text, size);
        }
    }
};

/// Adds `name` to `names` once. Bounded, so a hostile document cannot make the list or its scan grow.
inline void AddUniqueName(std::vector<std::string>& names, const std::string& name) {
    constexpr std::size_t kMaxNames = 32;
    if (names.size() < kMaxNames && std::find(names.begin(), names.end(), name) == names.end()) {
        names.push_back(name);
    }
}

/// Image alt text as the description of a Markdown image (`![...](...)`): ']' and every backslash are
/// escaped, and so is an '&' that md4c would read as an entity reference. Every backslash is doubled, so
/// a `\&` escape cannot pair with one.
inline std::string EscapeMdImageAlt(const std::string& alt) {
    std::string escaped;
    escaped.reserve(alt.size() + 4);
    for (std::size_t i = 0; i < alt.size(); ++i) {
        const char ch = alt[i];
        if (ch == ']' || ch == '\\' || (ch == '&' && MdEntityReferenceLength(alt, i) != 0)) {
            escaped += '\\';
        }
        escaped += ch;
    }
    return escaped;
}

/// The href of an MD_SPAN_A, from the `detail` md4c passes to an enter-span callback.
inline std::string MdLinkHref(const void* detail) {
    const auto* d = static_cast<const MD_SPAN_A_DETAIL*>(detail);
    return d ? MdAttrToString(d->href) : std::string();
}

/// True when an `MD_SPAN_A` is an autolink (`<scheme:...>` or a bare URL).
inline bool IsMdAutolink(const void* detail) {
    const auto* d = static_cast<const MD_SPAN_A_DETAIL*>(detail);
    return d && d->is_autolink != 0;
}

/// The escape for one character of an HTML attribute value, or nullptr when it needs none.
inline const char* HtmlAttrEscape(char c) {
    switch (c) {
    case '&':
        return "&amp;";
    case '"':
        return "&quot;";
    case '<':
        return "&lt;";
    case '>':
        return "&gt;";
    default:
        return nullptr;
    }
}

/// How an engine stores image alt text. Plain is the text itself, with entity references decoded (ADF,
/// as in all its text). HtmlAttribute stores it ready for an attribute value: literal text is escaped,
/// and an entity reference is kept verbatim, as the HTML text path does.
enum class MdAltEncoding : unsigned char { Plain, HtmlAttribute };

/// md4c reports an image's description as ordinary span and text events between the image span's enter
/// and leave callbacks. The engines collect its plain text here as the alt text instead of emitting it.
/// Following CommonMark, a nested image adds its own description to the outer alt text and only the
/// outermost image is emitted.
struct MdImageSpan {
    int depth = 0;
    MdAltEncoding encoding = MdAltEncoding::Plain;
    std::string alt;
    std::vector<std::string> srcStack;
};

/// True while an image description is open: span markup inside it (emphasis, code, links) becomes part
/// of the alt text, so the engines emit no tag or mark for it (SpanOutsideImageDescription).
inline bool InsideImageDescription(const MdImageSpan& img) { return img.depth > 0; }

/// MD_SPAN_IMG enter, given the `detail` md4c passes: remember the src, and start a fresh alt text when
/// this is the outermost image.
inline void EnterImageSpan(MdImageSpan& img, const void* detail) {
    const auto* d = static_cast<const MD_SPAN_IMG_DETAIL*>(detail);
    img.srcStack.push_back(d ? MdAttrToString(d->src) : std::string());
    if (img.depth == 0) {
        img.alt.clear();
    }
    ++img.depth;
}

/// MD_SPAN_IMG leave. True only when the outermost image closes: its src and the whole alt text are
/// moved into `outSrc` / `outAlt` for the engine to emit. A nested image's leave drops its src (its
/// description is already part of the alt text), and a leave with no matching enter does nothing.
inline bool LeaveImageSpan(MdImageSpan& img, std::string& outSrc, std::string& outAlt) {
    if (img.srcStack.empty() || img.depth <= 0) {
        return false;
    }
    std::string src = std::move(img.srcStack.back());
    img.srcStack.pop_back();
    if (--img.depth > 0) {
        return false;
    }
    outSrc = std::move(src);
    outAlt = std::move(img.alt);
    img.alt.clear();
    return true;
}

/// Append literal description text to the alt text in the span's encoding.
inline void AppendImageAltText(MdImageSpan& img, const MD_CHAR* text, MD_SIZE size) {
    if (img.encoding == MdAltEncoding::Plain) {
        img.alt.append(text, size);
        return;
    }
    for (MD_SIZE i = 0; i < size; ++i) {
        const char* escaped = HtmlAttrEscape(text[i]);
        if (escaped) {
            img.alt += escaped;
        } else {
            img.alt += text[i];
        }
    }
}

/// Text inside an image span (and outside a code block) is alt text: collect it and return true so
/// the engine emits nothing for it. Line breaks become one space.
inline bool AbsorbImageAltText(MdImageSpan& img, int codeBlockDepth, MD_TEXTTYPE type, const MD_CHAR* text,
                               MD_SIZE size) {
    if (img.depth <= 0 || codeBlockDepth != 0) {
        return false;
    }
    if (type == MD_TEXT_NORMAL || type == MD_TEXT_CODE) {
        AppendImageAltText(img, text, size);
    } else if (type == MD_TEXT_ENTITY && img.encoding == MdAltEncoding::Plain) {
        AppendDecodedMdEntity(img.alt, text, size);
    } else if (type == MD_TEXT_ENTITY) {
        // md4c reports only well-formed references (&name;, &#N;, &#xH;): letters, digits, '#', '&' and ';',
        // so one is safe verbatim inside an HTML attribute.
        img.alt.append(text, size);
    } else if (type == MD_TEXT_BR || type == MD_TEXT_SOFTBR) {
        img.alt += ' ';
    }
    return true;
}

/// Text events both engines drop: NUL characters, and raw HTML, which md4c should not emit under
/// MD_FLAG_NOHTML (ignored defensively, for ABI or dialect drift). Debug builds log the first raw-HTML
/// chunk of a parse once; `engine` names the path in that line.
inline bool SkipIgnoredMdText(MD_TEXTTYPE type, MD_SIZE size, bool& loggedRawHtml, const char* engine) {
    if (type == MD_TEXT_NULLCHAR) {
        return true;
    }
    if (type != MD_TEXT_HTML) {
        return false;
    }
#ifndef NDEBUG
    if (!loggedRawHtml) {
        loggedRawHtml = true;
        LOG_DEBUG("md4c: unexpected MD_TEXT_HTML under NOHTML (%s path, first chunk size=%u)", engine,
                  static_cast<unsigned>(size));
    }
#else
    (void)size;
    (void)loggedRawHtml;
    (void)engine;
#endif
    return true;
}

/// What an open `MD_SPAN_A` turned into, so its leave event undoes the right thing.
enum class MdLinkKind : char {
    Link,       ///< an ordinary link (ADF: a pushed `link` mark; HTML: an open `<a>`)
    Mention,    ///< a mention token (`mention:` href): its text is captured, nested spans are dropped
    Suppressed, ///< emits nothing: a link nested in a mention, or a `mention:` href that cannot be a token
};

/// A mention token being read. While `active`, text events append to `text` and every nested span is dropped.
struct MdMentionCapture {
    bool active = false;
    bool validId = false;
    std::string id;
    std::string text;
};

/// State both md4c engines keep for the part of the text pipeline they share.
struct MdEngineState {
    int codeBlockDepth = 0;
    MdImageSpan img;
    /// One entry per open `MD_SPAN_A` (md4c nests one for an autolink inside link text).
    std::vector<MdLinkKind> linkKinds;
    MdMentionCapture mention;
    MdCellReader cell;
    /// At most one LOG_DEBUG per md_parse if md4c emits MD_TEXT_HTML despite NOHTML.
    bool debugLoggedMdTextHtml = false;
};

/// True when a text event produces no output of its own: an ignored event (SkipIgnoredMdText) or
/// image alt text (AbsorbImageAltText). `engine` names the path in the debug log.
inline bool ConsumeNonEmittedMdText(MdEngineState& st, const char* engine, MD_TEXTTYPE type, const MD_CHAR* text,
                                    MD_SIZE size) {
    return SkipIgnoredMdText(type, size, st.debugLoggedMdTextHtml, engine) ||
           AbsorbImageAltText(st.img, st.codeBlockDepth, type, text, size);
}

/// Open an `MD_SPAN_A`. Returns true when the caller must emit nothing for the span:
///  - a `mention:` href on an explicit link outside any other link starts a mention capture (Mention);
///  - any link nested in a mention token, and a `mention:` href that is an autolink (`<mention:x>`) or sits inside
///    an ordinary link, is Suppressed: its text flows on as plain text and no `mention:` link is ever written.
/// md4c does nest `MD_SPAN_A` — an autolink inside link text arrives as a second, inner span.
/// Any other href is an ordinary link (returns false; the caller opens its mark or tag).
inline bool BeginLinkSpan(MdEngineState& st, const std::string& href, bool isAutolink) {
    const bool mentionHref = smatchet::ui::mention::HasMentionScheme(href);
    if (st.mention.active || (mentionHref && (isAutolink || !st.linkKinds.empty()))) {
        st.linkKinds.push_back(MdLinkKind::Suppressed);
        return true;
    }
    if (mentionHref) {
        st.linkKinds.push_back(MdLinkKind::Mention);
        st.mention = MdMentionCapture{};
        st.mention.active = true;
        st.mention.validId = smatchet::ui::mention::ParseMentionHref(href, st.mention.id);
        return true;
    }
    st.linkKinds.push_back(MdLinkKind::Link);
    return false;
}

/// Close an `MD_SPAN_A`; returns what it opened as. For a mention the capture is closed (its `text` and `id` stay
/// readable until the next BeginLinkSpan).
inline MdLinkKind EndLinkSpan(MdEngineState& st) {
    if (st.linkKinds.empty()) {
        return MdLinkKind::Link;
    }
    const MdLinkKind kind = st.linkKinds.back();
    st.linkKinds.pop_back();
    if (kind == MdLinkKind::Mention) {
        st.mention.active = false;
    }
    return kind;
}

/// While a mention token is open, its text events build the display text (a line break reads as a space, an
/// entity as the character it names) and produce no output of their own. True when the event was taken.
inline bool CaptureMentionText(MdEngineState& st, MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size) {
    if (!st.mention.active) {
        return false;
    }
    if (type == MD_TEXT_BR || type == MD_TEXT_SOFTBR) {
        st.mention.text.push_back(' ');
    } else if (type == MD_TEXT_ENTITY) {
        AppendDecodedMdEntity(st.mention.text, text, size);
    } else {
        st.mention.text.append(text, size);
    }
    return true;
}

// ---- Markdown -> ADF (Atlassian Document Format JSON) ----
struct AdfBuilder : MdEngineState {
    json doc;
    /// Stack of pointers into `doc` — each entry is the `content` array of the currently-open
    /// container block. Top of stack is where new child nodes get pushed.
    std::vector<json*> contentStack;
    /// Inline marks currently active for emitted text nodes (innermost first).
    std::vector<json> markStack;
    /// Blockquote nesting depth. Jira ADF blockquote content allows only paragraph / bulletList /
    /// orderedList — nested blockquote is a schema violation. Flatten nested quotes into the outer
    /// blockquote by suppressing inner wrappers; depth tracks pairing so leave-block pops correctly.
    int blockquoteDepth = 0;
    /// Open lists, items and quotes past kMaxAdfContainers, which have no node: their content joins the innermost one
    /// that has.
    int flattenedContainers = 0;

    AdfBuilder() : doc({{"type", "doc"}, {"version", 1}, {"content", json::array()}}) {
        contentStack.push_back(&doc["content"]);
    }

    json* topContent() { return contentStack.back(); }
};

// ---- Markdown -> HTML (Plane subset) ----
struct HtmlBuilder : MdEngineState {
    /// One block of the open table cell: a paragraph, or a list item when `marker` is set.
    struct CellBlock {
        MdCellMarker marker;
        std::string html;
    };

    /// The current sink: the document, or the current block while a table cell is open.
    std::ostringstream out;
    /// The document so far, while a table cell is open.
    std::ostringstream outsideCell;
    std::vector<CellBlock> cellBlocks;
    MdCellMarker cellMarker;

    HtmlBuilder() { img.encoding = MdAltEncoding::HtmlAttribute; }
};

// ---- ADF -> Markdown (recursive walker) ----
struct AdfWalkState {
    std::ostringstream out;
    std::vector<std::string> dropped;
    /// Formatting (marks, merged cells) that Markdown cannot hold; its text is kept, so it is not in `dropped`.
    std::vector<std::string> lostFormatting;
    /// List nesting indent, in spaces.
    int listIndent = 0;
    /// Stack of list kinds (`'-'` for bullet, `'1'` for ordered) so listItem knows its bullet.
    std::vector<char> listMarkerStack;
    /// Per-ordered-list counter so we emit "1.", "2.", ...
    std::vector<int> orderedCounters;
    bool insideBlockquote = false;
    /// ADF block-nesting depth — bounded in EmitAdfBlock so server-supplied,
    /// deeply-nested ADF can't stack-overflow the mutually-recursive walk.
    int depth = 0;
};

// Engine entry points referenced by the public-API spine in MarkdownConvert.cpp.
// Markdown -> ADF engine (defined in MarkdownToAdf.cpp):
int AdfEnterBlock(MD_BLOCKTYPE type, void* detail, void* userdata);
int AdfLeaveBlock(MD_BLOCKTYPE type, void* detail, void* userdata);
int AdfEnterSpan(MD_SPANTYPE type, void* detail, void* userdata);
int AdfLeaveSpan(MD_SPANTYPE type, void* detail, void* userdata);
int AdfTextCallback(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* userdata);

// Markdown -> HTML engine (defined in MarkdownToHtml.cpp):
int HtmlEnterBlock(MD_BLOCKTYPE type, void* detail, void* userdata);
int HtmlLeaveBlock(MD_BLOCKTYPE type, void* detail, void* userdata);
int HtmlEnterSpan(MD_SPANTYPE type, void* detail, void* userdata);
int HtmlLeaveSpan(MD_SPANTYPE type, void* detail, void* userdata);
int HtmlTextCallback(MD_TEXTTYPE type, const MD_CHAR* text, MD_SIZE size, void* userdata);

/// Span callback adapter both engines register: an image's own span always reaches `Callback`, and any
/// other span is dropped while an image description is open, because its markup is alt text
/// (InsideImageDescription).
template <typename Builder, int (*Callback)(MD_SPANTYPE, void*, void*)>
int SpanOutsideImageDescription(MD_SPANTYPE type, void* detail, void* userdata) {
    const auto& b = *static_cast<const Builder*>(userdata);
    if (type != MD_SPAN_IMG && InsideImageDescription(b.img)) {
        return 0;
    }
    // Inside a mention token every nested span is dropped: the token is one plain display name. A nested
    // MD_SPAN_A (an autolink in the link text) still reaches the callback, where BeginLinkSpan suppresses it, so the
    // enter / leave pairs stay balanced.
    if (type != MD_SPAN_A && b.mention.active) {
        return 0;
    }
    return Callback(type, detail, userdata);
}

// ADF -> Markdown / HTML-subset -> Markdown engine (defined in AdfToMarkdown.cpp):
void EmitAdfBlock(const json& node, AdfWalkState& s);
/// Per-thread switch read by the mention emitter: true while an AdfToMarkdown call with emitMentionTokens runs.
bool& EmitMentionTokensFlag();
std::string HtmlToMarkdown(const std::string& html, bool* outFellBack, std::vector<std::string>* outLostFormatting);

} // namespace md_detail
} // namespace MarkdownConvert

#endif // SMATCHET_MARKDOWN_CONVERT_INTERNAL_H
