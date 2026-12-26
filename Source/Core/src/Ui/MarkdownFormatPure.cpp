#include "Ui/MarkdownFormatPure.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace smatchet {
namespace ui {

namespace {

bool IsBlank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

std::size_t MarkLength(InlineFormat format) { return format == InlineFormat::Bold ? 2u : 1u; }

// Whether a run of `stars` asterisks carries the format: `*` italic, `**` bold, `***` both.
bool RunHasFormat(std::size_t stars, InlineFormat format) {
    const std::size_t n = (std::min)(stars, static_cast<std::size_t>(3));
    return format == InlineFormat::Bold ? n >= 2 : (n == 1 || n == 3);
}

std::size_t StarsBefore(const std::string& text, std::size_t pos) {
    std::size_t n = 0;
    while (n < pos && text[pos - n - 1] == '*') {
        ++n;
    }
    return n;
}

std::size_t StarsAfter(const std::string& text, std::size_t pos) {
    std::size_t n = 0;
    while (pos + n < text.size() && text[pos + n] == '*') {
        ++n;
    }
    return n;
}

// The first byte after one list, heading or quote marker that starts at `pos`, or `pos` when there is none.
std::size_t SkipLineMarker(const std::string& text, std::size_t pos, std::size_t end) {
    std::size_t p = pos;
    while (p < end && (text[p] == ' ' || text[p] == '\t')) {
        ++p;
    }
    const std::size_t marker = p;
    if (p < end && (text[p] == '*' || text[p] == '-' || text[p] == '+' || text[p] == '>')) {
        ++p;
    } else if (p < end && text[p] == '#') {
        while (p < end && text[p] == '#') {
            ++p;
        }
    } else {
        while (p < end && text[p] >= '0' && text[p] <= '9') {
            ++p;
        }
        if (p == marker || p >= end || (text[p] != '.' && text[p] != ')')) {
            return pos;
        }
        ++p;
    }
    return p < end && (text[p] == ' ' || text[p] == '\t') ? p + 1 : pos;
}

// The first byte after every marker at the start of a line: "> - [ ] task" -> "task".
std::size_t SkipLinePrefix(const std::string& text, std::size_t pos, std::size_t end) {
    for (std::size_t next = SkipLineMarker(text, pos, end); next != pos; next = SkipLineMarker(text, pos, end)) {
        pos = next;
    }
    const std::string box = text.substr(pos, (std::min)(end - pos, static_cast<std::size_t>(4)));
    return box == "[ ] " || box == "[x] " || box == "[X] " ? pos + 4 : pos;
}

// Whether only blanks stand between the start of the line and `pos`.
bool AtLineStart(const std::string& text, std::size_t pos) {
    while (pos > 0 && (text[pos - 1] == ' ' || text[pos - 1] == '\t')) {
        --pos;
    }
    return pos == 0 || text[pos - 1] == '\n';
}

// The part of one line to mark: [Begin, End) as selected, and [CoreBegin, CoreEnd) without the stars at its ends.
struct Segment {
    std::size_t Begin = 0;
    std::size_t End = 0;
    std::size_t CoreBegin = 0;
    std::size_t CoreEnd = 0;
    bool Marked = false;
};

// Fills `out` from the selected bytes [begin, end) of one line; false when they hold no words.
bool MakeSegment(const std::string& text, std::size_t begin, std::size_t end, InlineFormat format, Segment& out) {
    const bool atLineStart = AtLineStart(text, begin);
    if (atLineStart) {
        begin = SkipLinePrefix(text, begin, end);
    }
    while (begin < end && IsBlank(text[begin])) {
        ++begin;
    }
    if (atLineStart && text.compare(begin, 3, "```") == 0) {
        return false; // the fence of a code block
    }
    while (end > begin && IsBlank(text[end - 1])) {
        --end;
    }
    out.Begin = out.CoreBegin = begin;
    out.End = out.CoreEnd = end;
    while (out.CoreBegin < end && text[out.CoreBegin] == '*') {
        ++out.CoreBegin;
    }
    while (out.CoreEnd > out.CoreBegin && text[out.CoreEnd - 1] == '*') {
        --out.CoreEnd;
    }
    if (out.CoreBegin >= out.CoreEnd) {
        return false;
    }
    const std::size_t stars = (std::min)(StarsBefore(text, out.CoreBegin), StarsAfter(text, out.CoreEnd));
    out.Marked = RunHasFormat(stars, format);
    return true;
}

// [begin, end) of `text` without the marks of `format`. A lone star between spaces is not a mark (`2 * 3`).
std::string WithoutMarks(const std::string& text, std::size_t begin, std::size_t end, InlineFormat format) {
    std::string out;
    for (std::size_t p = begin; p < end;) {
        if (text[p] != '*') {
            out.push_back(text[p++]);
            continue;
        }
        const std::size_t run = (std::min)(StarsAfter(text, p), end - p);
        const bool opensOrCloses =
            (p > 0 && !IsBlank(text[p - 1])) || (p + run < text.size() && !IsBlank(text[p + run]));
        const std::size_t dropped = opensOrCloses && RunHasFormat(run, format) ? MarkLength(format) : 0;
        out.append(run - dropped, '*');
        p += run;
    }
    return out;
}

FormatEdit ToggleAtCaret(const std::string& text, std::size_t caret, InlineFormat format) {
    const std::size_t mark = MarkLength(format);
    const std::size_t left = StarsBefore(text, caret);
    const std::size_t right = StarsAfter(text, caret);
    FormatEdit edit;
    edit.Changed = true;
    if (left > 0 && right > 0 && RunHasFormat((std::min)(left, right), format)) {
        edit.Begin = caret - mark;
        edit.End = caret + mark;
        edit.SelStart = edit.SelEnd = edit.Begin;
        return edit;
    }
    edit.Begin = edit.End = caret;
    if (left == 0 && RunHasFormat(right, format) && caret > 0 && !IsBlank(text[caret - 1])) {
        edit.SelStart = edit.SelEnd = caret + mark; // the caret stands before the closing marks: step over them
        return edit;
    }
    edit.Text.assign(mark * 2, '*');
    edit.SelStart = edit.SelEnd = caret + mark;
    return edit;
}

} // namespace

FormatEdit ToggleInlineFormat(const std::string& text, std::size_t selStart, std::size_t selEnd, InlineFormat format) {
    selStart = (std::min)(selStart, text.size());
    selEnd = (std::min)(selEnd, text.size());
    if (selStart > selEnd) {
        std::swap(selStart, selEnd);
    }
    if (selStart == selEnd) {
        return ToggleAtCaret(text, selStart, format);
    }
    std::vector<Segment> segments;
    bool allMarked = true;
    for (std::size_t lineBegin = selStart; lineBegin < selEnd;) {
        const std::size_t newline = text.find('\n', lineBegin);
        const std::size_t lineEnd = (std::min)(newline == std::string::npos ? text.size() : newline, selEnd);
        Segment segment;
        if (MakeSegment(text, lineBegin, lineEnd, format, segment)) {
            segments.push_back(segment);
            allMarked = allMarked && segment.Marked;
        }
        lineBegin = lineEnd + 1;
    }
    FormatEdit edit;
    if (segments.empty()) {
        return edit;
    }
    const std::size_t mark = MarkLength(format);
    const std::string marks(mark, '*');
    edit.Changed = true;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const Segment& s = segments[i];
        // Taking marks off widens the replaced range to the marks; putting them on keeps a marked line as it is.
        const std::size_t from = allMarked ? s.CoreBegin - mark : s.Marked ? s.CoreBegin : s.Begin;
        const std::size_t to = allMarked ? s.CoreEnd + mark : s.Marked ? s.CoreEnd : s.End;
        if (i == 0) {
            edit.Begin = from;
        } else {
            edit.Text.append(text, edit.End, from - edit.End);
        }
        const bool addMarks = !allMarked && !s.Marked;
        edit.Text += addMarks ? marks : std::string();
        if (i == 0) {
            edit.SelStart = edit.Begin + edit.Text.size();
        }
        edit.Text += s.Marked && !allMarked
                         ? text.substr(from, to - from)
                         : WithoutMarks(text, allMarked ? s.CoreBegin : from, allMarked ? s.CoreEnd : to, format);
        edit.SelEnd = edit.Begin + edit.Text.size();
        edit.Text += addMarks ? marks : std::string();
        edit.End = to;
    }
    return edit;
}

} // namespace ui
} // namespace smatchet
