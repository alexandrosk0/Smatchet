#pragma once

#include <algorithm>
#include <cstddef>
#include <string>

/// Line breaks inside a pipe-table cell. A cell is one line of Markdown, so a break is written as a tag:
/// `<br>` starts a new paragraph and `<br/>` breaks the line inside one. The converters and the preview read
/// both back. Text that only looks like a break is written with a backslash before it, which md4c reports as
/// a text chunk of its own, so a reader that looks at one chunk at a time never takes it for a break.
namespace MarkdownTableCell {

struct BreakTag {
    std::size_t Length = 0;   ///< 0: no break at this position
    bool InParagraph = false; ///< `<br/>`
};

/// The break tag at `text[pos]`, in any letter case, with optional blanks before the end.
inline BreakTag MatchBreak(const char* text, std::size_t size, std::size_t pos) {
    BreakTag tag;
    if (pos >= size || size - pos < 4 || text[pos] != '<' || (text[pos + 1] != 'b' && text[pos + 1] != 'B') ||
        (text[pos + 2] != 'r' && text[pos + 2] != 'R')) {
        return tag;
    }
    std::size_t i = pos + 3;
    while (i < size && (text[i] == ' ' || text[i] == '\t')) {
        ++i;
    }
    const bool slash = i < size && text[i] == '/';
    if (slash) {
        ++i;
    }
    if (i < size && text[i] == '>') {
        tag.Length = i + 1 - pos;
        tag.InParagraph = slash;
    }
    return tag;
}

/// Splits one text chunk of a cell at its breaks: `onText(data, size)` for each non-empty piece of text and
/// `onBreak(inParagraph)` for each break, in order.
template <typename OnText, typename OnBreak>
void SplitAtBreaks(const char* text, std::size_t size, OnText&& onText, OnBreak&& onBreak) {
    const char* const end = text + size;
    std::size_t start = 0;
    std::size_t pos = 0;
    while ((pos = static_cast<std::size_t>(std::find(text + pos, end, '<') - text)) < size) {
        const BreakTag tag = MatchBreak(text, size, pos);
        if (tag.Length == 0) {
            ++pos;
            continue;
        }
        if (pos > start) {
            onText(text + start, pos - start);
        }
        onBreak(tag.InParagraph);
        pos += tag.Length;
        start = pos;
    }
    if (size > start) {
        onText(text + start, size - start);
    }
}

/// The number of backslashes right before `end`.
inline std::size_t BackslashesBefore(const std::string& text, std::size_t end) {
    std::size_t count = 0;
    while (count < end && text[end - 1 - count] == '\\') {
        ++count;
    }
    return count;
}

/// Appends a break. Backslashes already at the end of `out` are doubled, so none of them escapes it.
inline void AppendBreak(std::string& out, bool inParagraph) {
    out.append(BackslashesBefore(out, out.size()), '\\');
    out += inParagraph ? "<br/>" : "<br>";
}

/// True when `out` ends with a paragraph break rather than with text that looks like one.
inline bool EndsWithParagraphBreak(const std::string& out) {
    return out.size() >= 4 && out.compare(out.size() - 4, 4, "<br>") == 0 &&
           BackslashesBefore(out, out.size() - 4) % 2 == 0;
}

/// Puts a backslash before everything in `text`, which is already Markdown, that would be read as a break.
inline void AppendEscapingBreaks(std::string& out, const std::string& text) {
    std::size_t start = 0;
    for (std::size_t pos = text.find('<'); pos != std::string::npos; pos = text.find('<', pos + 1)) {
        if (MatchBreak(text.data(), text.size(), pos).Length == 0) {
            continue;
        }
        out.append(text, start, pos - start);
        out.append(BackslashesBefore(out, out.size()) + 1, '\\');
        start = pos;
    }
    out.append(text, start, std::string::npos);
}

} // namespace MarkdownTableCell
