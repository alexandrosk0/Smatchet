#pragma once

#include <algorithm>
#include <array>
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

/// The end of the code span whose opening backticks are `text[pos, open)`: right after the next run of as many
/// backticks. npos when there is none, or when the run is longer than md4c takes for code. `unclosed` remembers, for
/// one text read front to back, the lengths known to have no closing run, so that each is searched for once.
inline std::size_t CodeSpanEnd(const std::string& text, std::size_t pos, std::size_t open,
                               std::array<bool, 33>& unclosed) {
    const std::size_t length = open - pos;
    if (length >= unclosed.size() || unclosed[length]) {
        return std::string::npos;
    }
    for (std::size_t run = text.find('`', open); run != std::string::npos;) {
        const std::size_t end = std::min(text.find_first_not_of('`', run), text.size());
        if (end - run == length) {
            return end;
        }
        run = text.find('`', end);
    }
    unclosed[length] = true;
    return std::string::npos;
}

/// Appends plain text for a cell with a backslash before every backtick that opens no code within `text` itself. md4c
/// looks for the end of a code span in the whole row, so such a backtick would join two cells into one.
inline void AppendEscapingLoneBackticks(std::string& out, const std::string& text) {
    if (text.find('`') == std::string::npos) {
        out += text;
        return;
    }
    std::array<bool, 33> unclosed{};
    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\\' && i + 1 < text.size() && (text[i + 1] == '\\' || text[i + 1] == '`')) {
            out.append(text, i, 2); // an escaped character
            i += 2;
        } else if (text[i] == '`') {
            const std::size_t open = std::min(text.find_first_not_of('`', i), text.size());
            const std::size_t spanEnd = CodeSpanEnd(text, i, open, unclosed);
            if (spanEnd != std::string::npos) {
                out.append(text, i, spanEnd - i);
                i = spanEnd;
                continue;
            }
            for (; i < open; ++i) {
                out += "\\`";
            }
        } else {
            out += text[i];
            ++i;
        }
    }
}

/// Appends `cell`, which is already Markdown, with every `|` escaped so that none of them ends the cell. A lone
/// backslash before a `|` is text, and is escaped too. Inside a code span only the `|` is: AppendUnescapingPipes
/// takes exactly that one backslash away again.
inline void AppendEscapingPipes(std::string& out, const std::string& cell) {
    if (cell.find('|') == std::string::npos) {
        out += cell;
        return;
    }
    std::array<bool, 33> unclosed{};
    std::size_t i = 0;
    while (i < cell.size()) {
        const char ch = cell[i];
        if (ch == '|') {
            out += "\\|";
            ++i;
        } else if (ch == '\\' && i + 1 < cell.size() && cell[i + 1] == '|') {
            out += "\\\\\\|";
            i += 2;
        } else if (ch == '\\' && i + 1 < cell.size() && (cell[i + 1] == '\\' || cell[i + 1] == '`')) {
            out.append(cell, i, 2); // an escaped character: this backtick opens no code
            i += 2;
        } else if (ch == '`') {
            const std::size_t open = std::min(cell.find_first_not_of('`', i), cell.size());
            const std::size_t spanEnd = CodeSpanEnd(cell, i, open, unclosed);
            const std::size_t end = spanEnd == std::string::npos ? open : spanEnd;
            for (; i < end; ++i) {
                if (cell[i] == '|') {
                    out += '\\';
                }
                out += cell[i];
            }
        } else {
            out += ch;
            ++i;
        }
    }
}

/// Appends the code of a code span in a cell as it was meant: `\|` is a `|`. md4c splits the cells correctly but,
/// unlike GitHub, reports that backslash as part of the code.
inline void AppendUnescapingPipes(std::string& out, const char* text, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        if (text[i] != '\\' || i + 1 == size || text[i + 1] != '|') {
            out += text[i];
        }
    }
}

} // namespace MarkdownTableCell
