#include "Tracker/CommentHtmlPure.h"

#include "LineEndingsPure.h"
#include "MarkdownConvert.h"
#include "Tracker/CommentBlobFormatPure.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <iterator>
#include <vector>

namespace smatchet {
namespace tracker {

namespace {

constexpr std::size_t kMaxTagBytes = 4096; // a longer "tag" is text; also what keeps the scan linear

char LowerAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool IsBlank(char c) { return c == ' ' || c == '\t' || c == '\r'; }

struct Tag {
    std::string name;    // lower case
    std::string alt;     // the alt attribute
    std::size_t end = 0; // one past '>'
    bool closing = false;
    bool hasAlt = false;
};

bool IsTagSpace(char c) { return IsBlank(c) || c == '\n'; }

std::size_t SkipTagSpace(const std::string& text, std::size_t limit, std::size_t pos) {
    while (pos < limit && IsTagSpace(text[pos])) {
        ++pos;
    }
    return pos;
}

// Reads one attribute at `pos` and moves past it. False when it is not an attribute (CommonMark "Raw HTML").
bool ReadAttribute(const std::string& text, std::size_t limit, std::size_t& pos, Tag& tag) {
    const std::size_t nameStart = pos;
    const auto isNameChar = [&text, nameStart](std::size_t at) {
        const char c = text[at];
        return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_' || c == ':' ||
               (at > nameStart && (std::isdigit(static_cast<unsigned char>(c)) != 0 || c == '.' || c == '-'));
    };
    while (pos < limit && isNameChar(pos)) {
        ++pos;
    }
    if (pos == nameStart) {
        return false;
    }
    const std::size_t nameEnd = pos;
    std::size_t valuePos = SkipTagSpace(text, limit, pos);
    if (valuePos >= limit || text[valuePos] != '=') {
        return true; // without a value
    }
    valuePos = SkipTagSpace(text, limit, valuePos + 1);
    if (valuePos >= limit) {
        return false;
    }
    std::size_t valueEnd = 0;
    const char quote = text[valuePos];
    if (quote == '"' || quote == '\'') {
        ++valuePos;
        valueEnd = text.find(quote, valuePos);
        if (valueEnd >= limit) {
            return false;
        }
        pos = valueEnd + 1;
    } else {
        valueEnd = (std::min)(text.find_first_of(" \t\n><\"'`=", valuePos), limit);
        if (valueEnd == valuePos) {
            return false;
        }
        pos = valueEnd;
    }
    std::string name(text, nameStart, nameEnd - nameStart);
    std::transform(name.begin(), name.end(), name.begin(), LowerAscii);
    if (name == "alt") {
        tag.alt.assign(text, valuePos, valueEnd - valuePos);
        tag.hasAlt = true;
    }
    return true;
}

// The tag at `pos`, which holds '<', by the CommonMark grammar. False when the text there is not a tag, such as
// `<table_name>` or `<me@x.y>`. Reads no further than `end`.
bool ReadTag(const std::string& text, std::size_t pos, std::size_t end, Tag& tag) {
    const std::size_t limit = (std::min)(end, pos + kMaxTagBytes);
    ++pos;
    if (pos < limit && text[pos] == '/') {
        tag.closing = true;
        ++pos;
    }
    if (pos >= limit || std::isalpha(static_cast<unsigned char>(text[pos])) == 0) {
        return false;
    }
    while (pos < limit && (std::isalnum(static_cast<unsigned char>(text[pos])) != 0 || text[pos] == '-')) {
        tag.name.push_back(LowerAscii(text[pos]));
        ++pos;
    }
    for (;;) {
        std::size_t next = SkipTagSpace(text, limit, pos);
        if (!tag.closing && next + 1 < limit && text[next] == '/' && text[next + 1] == '>') {
            tag.end = next + 2;
            return true;
        }
        if (next < limit && text[next] == '>') {
            tag.end = next + 1;
            return true;
        }
        if (next == pos || next >= limit || tag.closing || !ReadAttribute(text, limit, next, tag)) {
            return false;
        }
        pos = next;
    }
}

enum class TagKind { Unknown, Inline, Block, Heading, LineBreak, ListItem, Image, Cell };

TagKind KindOf(const std::string& name) {
    static const std::array<const char*, 34> kInline = {
        {"a",    "abbr",   "b",      "bdo",     "big", "cite", "code", "del",  "dfn", "em",   "font",  "i",
         "ins",  "kbd",    "mark",   "picture", "q",   "rp",   "rt",   "ruby", "s",   "samp", "small", "source",
         "span", "strike", "strong", "sub",     "sup", "time", "tt",   "u",    "var", "wbr"}};
    static const std::array<const char*, 24> kBlock = {
        {"blockquote", "caption", "center", "dd",     "details", "div",   "dl", "dt",
         "figcaption", "figure",  "footer", "header", "hr",      "ol",    "p",  "pre",
         "section",    "summary", "table",  "tbody",  "tfoot",   "thead", "tr", "ul"}};
    const auto isName = [&name](const char* known) { return name == known; };
    if (std::any_of(kInline.begin(), kInline.end(), isName)) {
        return TagKind::Inline;
    }
    if (std::any_of(kBlock.begin(), kBlock.end(), isName)) {
        return TagKind::Block;
    }
    if (name == "br") {
        return TagKind::LineBreak;
    }
    if (name == "li") {
        return TagKind::ListItem;
    }
    if (name == "img") {
        return TagKind::Image;
    }
    if (name == "td" || name == "th") {
        return TagKind::Cell;
    }
    if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') {
        return TagKind::Heading;
    }
    return TagKind::Unknown;
}

// "> [!NOTE]" on a line of its own is the title of a GitHub alert.
bool AlertLine(const std::string& line, std::string& out) {
    std::size_t open = 0;
    while (open < line.size() && (IsBlank(line[open]) || line[open] == '>')) {
        ++open;
    }
    if (line.find('>') >= open || line.compare(open, 2, "[!") != 0) {
        return false;
    }
    const std::size_t close = line.find(']', open);
    if (close == std::string::npos ||
        !std::all_of(line.begin() + static_cast<std::ptrdiff_t>(close) + 1, line.end(), IsBlank)) {
        return false;
    }
    std::string name(line, open + 2, close - open - 2);
    std::transform(name.begin(), name.end(), name.begin(), LowerAscii);
    static const std::array<const char*, 5> kAlerts = {{"note", "tip", "important", "warning", "caution"}};
    if (std::none_of(kAlerts.begin(), kAlerts.end(), [&name](const char* known) { return name == known; })) {
        return false;
    }
    name[0] = static_cast<char>(name[0] - 'a' + 'A');
    out.assign(line, 0, open);
    out += "**" + name + "**";
    return true;
}

// What a line starts with: quote and list markers, and whether a list item starts here.
struct LineLead {
    std::size_t indent = 0; // blanks before the first marker or the text
    std::size_t text = 0;   // where the text starts
    std::size_t marker = 0; // where the first list marker is, when there is one
    bool quoted = false;
    bool listItem = false;
    std::size_t quoteDepth = 0; // how many quote markers
    std::size_t inQuote = 0;    // where the first list marker or the text is
};

LineLead ReadLineLead(const std::string& line) {
    LineLead lead;
    lead.indent = (std::min)(line.find_first_not_of(" \t"), line.size());
    std::size_t pos = lead.indent;
    while (pos < line.size()) {
        if (IsBlank(line[pos])) {
            ++pos;
            continue;
        }
        if (line[pos] == '>') {
            lead.quoted = true;
            ++lead.quoteDepth;
            ++pos;
            continue;
        }
        lead.inQuote = lead.listItem ? lead.inQuote : pos;
        const std::size_t marker = ListMarkerLength(line, pos);
        if (marker == 0) {
            break;
        }
        lead.marker = lead.listItem ? lead.marker : pos;
        lead.listItem = true;
        pos += marker;
    }
    lead.text = pos;
    return lead;
}

// "| --- | :-: |", the line that makes the one above it the header of a table.
bool IsTableDelimiterRow(const std::string& in, std::size_t start, std::size_t end) {
    bool dash = false;
    bool pipe = false;
    for (std::size_t i = start; i < end; ++i) {
        dash = dash || in[i] == '-';
        pipe = pipe || in[i] == '|';
        if (in[i] != '-' && in[i] != '|' && in[i] != ':' && in[i] != '>' && !IsBlank(in[i])) {
            return false;
        }
    }
    return dash && pipe;
}

// The column of `end` in the line that starts at `start`. A tab goes to the next multiple of four.
std::size_t ColumnOf(const std::string& in, std::size_t start, std::size_t end) {
    std::size_t column = 0;
    for (std::size_t i = start; i < end; ++i) {
        column = in[i] == '\t' ? (column / 4 + 1) * 4 : column + 1;
    }
    return column;
}

// "# title": one to six '#' and a blank or the end of the line. "#12" is text.
bool IsHeadingAt(const std::string& in, std::size_t pos) {
    const std::size_t end = (std::min)(in.find_first_not_of('#', pos), in.size());
    return end > pos && end - pos <= 6 && (end == in.size() || IsTagSpace(in[end]));
}

// Whether the '<' at `pos`, the first text of a line, leaves the paragraph before it open: only a tag that GitHub does
// not count as a block does. For a tag this file does not know the answer is no.
bool IsInlineTagAt(const std::string& in, std::size_t pos) {
    pos += in.compare(pos, 2, "</") == 0 ? 2 : 1;
    std::string name;
    while (pos < in.size() && name.size() < 16 && std::isalnum(static_cast<unsigned char>(in[pos])) != 0) {
        name.push_back(LowerAscii(in[pos]));
        ++pos;
    }
    const TagKind kind = KindOf(name);
    return (kind == TagKind::Inline && name != "source") || kind == TagKind::LineBreak || kind == TagKind::Image;
}

// Whether a line whose text starts at `pos` surely goes on with the paragraph before it: it is not blank and starts no
// quote, list item, heading, rule, table, fence or HTML block. False also when in doubt, so use it only where that
// shows more text, not less.
bool IsPlainLineAt(const std::string& in, std::size_t pos) {
    if (pos >= in.size() || in[pos] == '\n' || in[pos] == '>' || ListMarkerLength(in, pos) != 0 ||
        IsHeadingAt(in, pos) || in.compare(pos, 3, "```") == 0 || in.compare(pos, 3, "~~~") == 0) {
        return false;
    }
    if (in[pos] == '<') {
        return IsInlineTagAt(in, pos);
    }
    // Only these: a rule, the underline of a heading, or the second row of a table.
    const std::size_t other = in.find_first_not_of("*_-=+:| \t", pos);
    return other != std::string::npos && in[other] != '\n';
}

// `body` holds no '\r'.
class Converter {
  public:
    explicit Converter(const std::string& body) : in_(body) { out_.reserve(body.size()); }

    std::string Run() {
        while (pos_ < in_.size()) {
            if ((pos_ == 0 || in_[pos_ - 1] == '\n') && TakeWholeLine()) {
                continue;
            }
            const std::size_t from = pos_;
            char c = in_[pos_];
            if (inHtmlBlock_ && IsLiteralInHtmlBlock(c)) {
                out_.push_back('\\');
                out_.push_back(c);
                ++pos_;
            } else if (c == '\\' && pos_ + 1 < in_.size() && in_[pos_ + 1] != '\n') {
                out_.append(in_, pos_, 2);
                pos_ += 2;
            } else if (c == '`') {
                TakeCodeSpan();
            } else if (c == '<' && (TakeComment() || TakePre() || TakeTag())) {
                joined_ = true;
                inHtmlBlock_ = inHtmlBlock_ && !HasBlankLine(from, pos_); // behind a tag, or in a comment
                continue;
            } else {
                KeepApart(c);
                c = in_[pos_]; // KeepApart may have copied the number of a list marker
                if (c == '(' && !out_.empty() && out_.back() == ']') {
                    linkTarget_ = out_.size();
                } else if (c == ')' || (c == '\n' && !out_.empty() && out_.back() == '\n')) {
                    linkTarget_ = std::string::npos;
                }
                out_.push_back(c);
                ++pos_;
            }
            joined_ = joined_ && IsBlank(c);
        }
        return std::move(out_);
    }

  private:
    // Whether `c` at `pos_`, in the text of an HTML block, would be read as Markdown. GitHub shows that text as it is.
    // Not where the backslash would break a web or mail address.
    bool IsLiteralInHtmlBlock(char c) {
        if (pos_ >= addressEnd_ && (in_.compare(pos_, 7, "http://") == 0 || in_.compare(pos_, 8, "https://") == 0)) {
            addressEnd_ = (std::min)(in_.find_first_of(" \t\n<>", pos_), in_.size());
            addressInBrackets_ =
                pos_ > 0 && in_[pos_ - 1] == '<' && addressEnd_ < in_.size() && in_[addressEnd_] == '>';
        }
        const bool inAddress = pos_ < addressEnd_;
        if (inAddress && addressInBrackets_) {
            return false;
        }
        if (c == '_') { // within a word it marks nothing
            const auto isWord = [this](std::size_t at) {
                return at < in_.size() && std::isalnum(static_cast<unsigned char>(in_[at])) != 0;
            };
            return pos_ == 0 || !isWord(pos_ - 1) || !isWord(pos_ + 1);
        }
        // Every '[' is escaped, so a ']' behind an address closes nothing.
        return c == '*' || c == '`' || c == '~' || c == '[' || c == '\\' || (c == ']' && !inAddress);
    }

    // Whether a line without text, apart from quote markers, ends between `from` and `to`.
    bool HasBlankLine(std::size_t from, std::size_t to) const {
        bool blank = false; // the line `from` is in has text
        for (; from < to; ++from) {
            if (in_[from] == '\n') {
                if (blank) {
                    return true;
                }
                blank = true;
            } else if (!IsBlank(in_[from]) && (in_[from] != '>' || htmlBlockQuotes_ == 0)) {
                blank = false;
            }
        }
        return false;
    }

    // Copies a line of code, or an alert title. False when the line is ordinary text.
    bool TakeWholeLine() {
        const std::size_t end = (std::min)(in_.find('\n', pos_), in_.size());
        const std::string line(in_, pos_, end - pos_);
        const LineLead lead = ReadLineLead(line);
        const bool blank = lead.text == line.size() && !lead.quoted && !lead.listItem;
        std::string alert;
        if (!TakeFenceLine(line, lead, blank)) {
            const bool isCode = !blank && !inList_ && afterBlank_ && ColumnOf(line, 0, lead.indent) >= 4;
            NoteLine(line, lead, blank, end);
            if (isCode) {
                afterBlank_ = true; // the block goes on
            } else if (!AlertLine(line, alert)) {
                return false;
            }
        }
        openText_ = false; // code or a title: the next line goes on with neither
        out_ += alert.empty() ? line : alert;
        if (end < in_.size()) {
            out_.push_back('\n');
        }
        pos_ = (std::min)(end + 1, in_.size());
        return true;
    }

    // True for a line of fenced code, the fences included. A fence may stand in a list item or a quote, and ends
    // with it.
    bool TakeFenceLine(const std::string& line, const LineLead& lead, bool blank) {
        std::size_t indent = 0;
        char fenceChar = '\0';
        std::size_t fenceLen = 0;
        bool bare = false;
        const bool isFence = ParseFenceLine(line.substr(lead.text), indent, fenceChar, fenceLen, bare);
        if (fenceLen_ != 0) {
            const bool left = fenceQuoted_ ? !lead.quoted : !blank && lead.indent < fenceIndent_;
            if (!left) {
                if (isFence && bare && !lead.listItem && fenceChar == fenceChar_ && fenceLen >= fenceLen_) {
                    fenceLen_ = 0;
                }
                return true;
            }
            fenceLen_ = 0;
        }
        if (!isFence || (lead.indent >= 4 && !inList_ && !lead.listItem)) {
            return false;
        }
        fenceChar_ = fenceChar;
        fenceLen_ = fenceLen;
        fenceQuoted_ = lead.quoted;
        // Text of the item starts at the fence; a line further left has left the item.
        fenceIndent_ = lead.listItem ? lead.indent + 1 : (inList_ ? (std::min<std::size_t>)(lead.indent, 2) : 0);
        inList_ = inList_ || lead.listItem;
        afterBlank_ = false;
        return true;
    }

    // Whether the number of the list marker at `at` is 1, also written as "01".
    static bool StartsAtOne(const std::string& line, std::size_t at) {
        at = line.find_first_not_of('0', at);
        return line[at] == '1' && std::isdigit(static_cast<unsigned char>(line[at + 1])) == 0;
    }

    // Keeps track of the list and the table the text is in.
    void NoteLine(const std::string& line, const LineLead& lead, bool blank, std::size_t end) {
        lineEnd_ = end;
        inHeading_ = IsHeadingAt(line, lead.text);
        const bool noText = lead.text == line.size() && !lead.listItem; // also in a quote
        if (noText || lead.quoteDepth != htmlBlockQuotes_ || ColumnOf(line, 0, lead.inQuote) < htmlBlockColumn_) {
            inHtmlBlock_ = false; // or the quote or the list item it was in has ended
        }
        if (blank) {
            inTable_ = false;
            removedInParagraph_ = false;
            definitions_.clear();
        } else {
            // Right after text, only a list that starts at 1 is one.
            numberAfterLine_ = lead.listItem && !afterBlank_ &&
                               std::isdigit(static_cast<unsigned char>(line[lead.marker])) != 0 &&
                               !StartsAtOne(line, lead.marker);
            startsNoItem_ = numberAfterLine_ && openText_ && quotedText_ == lead.quoted;
            if (lead.listItem && !startsNoItem_) {
                inList_ = true;
            } else if (afterBlank_ && lead.indent == 0) {
                inList_ = false;
            }
            const std::size_t nextEnd = end < in_.size() ? (std::min)(in_.find('\n', end + 1), in_.size()) : end;
            inTable_ = inTable_ || (line.find('|') != std::string::npos && end < in_.size() &&
                                    IsTableDelimiterRow(in_, end + 1, nextEnd));
        }
        afterBlank_ = blank;
        openText_ =
            !blank && !inList_ && !inTable_ && !inHtmlBlock_ && (startsNoItem_ || IsPlainLineAt(line, lead.text));
        startsNoItem_ = !blank && startsNoItem_;
        numberAfterLine_ = !blank && numberAfterLine_;
        quotedText_ = lead.quoted;
    }

    // The end of the paragraph `from` is in: the next line without text. Searches each byte once.
    std::size_t ParagraphEnd(std::size_t from) {
        if (paragraphEnd_ <= from) {
            std::size_t newline = in_.find('\n', from);
            while (newline != std::string::npos) {
                const std::size_t text = in_.find_first_not_of(" \t", newline + 1);
                if (text == std::string::npos || in_[text] == '\n') {
                    break;
                }
                newline = in_.find('\n', text);
            }
            paragraphEnd_ = (std::min)(newline, in_.size());
        }
        return paragraphEnd_;
    }

    // Copies a code span, or the backticks alone when nothing closes them in this paragraph.
    void TakeCodeSpan() {
        const std::size_t runEnd = (std::min)(in_.find_first_not_of('`', pos_), in_.size());
        const std::size_t runLen = runEnd - pos_;
        std::size_t copyEnd = runEnd;
        // A run of this length that was not closed before this point has no closer after it either.
        const bool searched = runLen >= kTrackedRuns || pos_ < noCloserUntil_[runLen]; // no one writes longer runs
        if (!searched) {
            const std::size_t searchEnd = (std::min)(ParagraphEnd(runEnd), BlockEnd(runEnd, !QuotePrefix().empty()));
            std::size_t at = runEnd;
            bool closed = false;
            while (at < searchEnd && !closed) {
                if (in_[at] != '`') {
                    ++at;
                    continue;
                }
                const std::size_t start = at;
                while (at < searchEnd && in_[at] == '`') {
                    ++at;
                }
                closed = at - start == runLen;
            }
            if (closed) {
                copyEnd = at;
            } else {
                noCloserUntil_[runLen] = searchEnd;
            }
        }
        // A run that starts a code block does not get here. One that would start one in the output is text, or a span
        // whose end is on a later line.
        const auto spanEnd = in_.begin() + static_cast<std::ptrdiff_t>(copyEnd);
        const auto lineEnd = std::find(in_.begin() + static_cast<std::ptrdiff_t>(runEnd), spanEnd, '\n');
        const bool opensFence = runLen >= 3 && OnlyMarkers() &&
                                (copyEnd == runEnd || (lineEnd != spanEnd && // a '`' later in its first line: no fence
                                                       std::find(in_.begin() + static_cast<std::ptrdiff_t>(runEnd),
                                                                 lineEnd, '`') == lineEnd));
        if (opensFence || (joined_ && !out_.empty() && out_.back() == '`')) {
            out_.push_back('\\');
        }
        out_.append(in_, pos_, copyEnd - pos_);
        pos_ = copyEnd;
    }

    // At the start of a line a comment may hold blank lines, and one without an end hides the rest. Within a line it
    // is part of its paragraph.
    bool TakeComment() {
        if (in_.compare(pos_, 4, "<!--") != 0) {
            return false;
        }
        const std::size_t from = pos_ + 2; // "<!-->" is a comment too
        if (commentEnd_ < from) {
            commentEnd_ = in_.find("-->", from);
        }
        // Behind a number that may be text, it is taken for one within a line: that hides nothing GitHub shows.
        const bool mayBeText = numberAfterLine_ && pos_ <= lineEnd_;
        if ((mayBeText || !AtInputLineStart()) && (commentEnd_ >= ParagraphEnd(pos_) || !StaysInBlock(commentEnd_))) {
            return false;
        }
        BreakLinkTarget();
        pos_ = commentEnd_ == std::string::npos ? in_.size() : commentEnd_ + 3;
        removedEnd_ = pos_;
        return true;
    }

    // The tag at `pos_`. It ends with its paragraph, and outside an HTML block with its list item: a longer "tag" would
    // hide text that GitHub shows. An HTML block goes from a block tag at the start of a line to the next blank line.
    bool ReadTagHere(Tag& tag) {
        if (!ReadTag(in_, pos_, ParagraphEnd(pos_), tag)) {
            return false;
        }
        const TagKind kind = KindOf(tag.name);
        const bool blockTag = (kind == TagKind::Block && tag.name != "pre") || kind == TagKind::Heading ||
                              kind == TagKind::ListItem || kind == TagKind::Cell;
        if (!inHtmlBlock_ && blockTag && AtInputLineStart()) {
            inHtmlBlock_ = true;
            const std::size_t newline = pos_ == 0 ? std::string::npos : in_.rfind('\n', pos_ - 1);
            const std::size_t lineStart = newline == std::string::npos ? 0 : newline + 1;
            htmlBlockColumn_ = inList_ ? ColumnOf(in_, lineStart, pos_) : 0;
            htmlBlockQuotes_ = ReadLineLead(in_.substr(lineStart, pos_ - lineStart)).quoteDepth;
        }
        // In a quote the '>' at the start of a line is the marker of the quote, not the end of the tag.
        return StaysInBlock(tag.end) && (QuotePrefix().empty() || !StartsLine(tag.end - 1));
    }

    // Whether only blanks are before `pos` in its line.
    bool StartsLine(std::size_t pos) const {
        while (pos > 0 && IsBlank(in_[pos - 1])) {
            --pos;
        }
        return pos == 0 || in_[pos - 1] == '\n';
    }

    // Whether what is between `pos_` and `end` belongs to one block. In an HTML block outside a quote it does.
    bool StaysInBlock(std::size_t end) {
        const bool quoted = !QuotePrefix().empty();
        return (inHtmlBlock_ && htmlBlockQuotes_ == 0) || end < BlockEnd(pos_, quoted);
    }

    // Where the line after `from` starts that may be part of another block: any line that is not plain text. A heading
    // and a row of a table are one line. The answer is kept until `from` has passed it, so all searches together read
    // the input once for each value of `quoted`.
    std::size_t BlockEnd(std::size_t from, bool quoted) {
        if ((inHeading_ || inTable_) && from <= lineEnd_) {
            return lineEnd_ + 1;
        }
        std::size_t& blockEnd = blockEnds_[quoted ? 1 : 0];
        if (blockEnd <= from) {
            std::size_t newline = in_.find('\n', from);
            while (newline != std::string::npos) {
                std::size_t text = in_.find_first_not_of(" \t", newline + 1);
                const bool lineQuoted = text != std::string::npos && in_[text] == '>';
                if (lineQuoted) {
                    text = in_.find_first_not_of(" \t", text + 1);
                }
                if (lineQuoted != quoted || !IsPlainLineAt(in_, text)) {
                    break;
                }
                const std::size_t next = in_.find('\n', text);
                if (next != std::string::npos &&
                    IsTableDelimiterRow(in_, next + 1, (std::min)(in_.find('\n', next + 1), in_.size()))) {
                    break; // the line is the header of a table
                }
                newline = next;
            }
            blockEnd = (std::min)(newline, in_.size()) + 1;
        }
        return blockEnd;
    }

    bool TakeTag() {
        Tag tag;
        if (!ReadTagHere(tag)) {
            return false;
        }
        const TagKind kind = KindOf(tag.name);
        if (kind == TagKind::Unknown) {
            return false;
        }
        BreakLinkTarget();
        pos_ = tag.end;
        removedEnd_ = pos_;
        const bool inTableRow = InTableRow();
        switch (kind) {
        case TagKind::LineBreak:
            if (inTableRow) {
                out_ += "<br>"; // the preview reads it in a table cell
            } else {
                const std::string prefix = QuotePrefix();
                out_.push_back('\n');
                SkipLineEnd();
                WritePrefix(prefix);
            }
            break;
        case TagKind::Block:
            if (inTableRow) {
                out_.push_back(' ');
            } else {
                BreakParagraph();
            }
            break;
        case TagKind::Heading:
            if (inTableRow) {
                out_.push_back(' ');
            } else {
                BreakParagraph();
                if (!tag.closing) {
                    out_.append(static_cast<std::size_t>(tag.name[1] - '0'), '#');
                    out_.push_back(' ');
                    SkipToText();
                }
            }
            break;
        case TagKind::ListItem:
            TakeListItem(tag.closing, inTableRow);
            break;
        case TagKind::Image:
            // As the preview shows an image without a description. An empty one says that it is decoration.
            out_ += tag.hasAlt ? EscapeMarkdownText(tag.alt) : "\\[image\\]";
            break;
        case TagKind::Cell:
            out_.push_back(' ');
            break;
        case TagKind::Inline:
            TakeInlineTag(tag);
            break;
        case TagKind::Unknown:
            break;
        }
        return true;
    }

    // Writes a <pre> as a code block: its text is not Markdown.
    bool TakePre() {
        Tag tag;
        if (!ReadTagHere(tag) || tag.closing || tag.name != "pre" || InTableRow() || !QuotePrefix().empty()) {
            return false;
        }
        preEnd_ = (std::max)(preEnd_, tag.end); // an attribute may hold "</pre" too
        while (preEnd_ < in_.size() && !IsPreEnd(preEnd_)) {
            ++preEnd_;
        }
        if (preEnd_ >= in_.size() || preEnd_ == preRefused_) {
            return false;
        }
        // After a list marker the block is the text of the item: it starts there, and its lines are indented to it.
        const std::size_t indent = OnlyMarkers() && lineText_ != std::string::npos ? out_.size() - lineStart_ : 0;
        if (indent > kMaxQuotePrefix || (indent != 0 && out_.size() - lineLast_ > 5)) {
            return false; // repeated on every line, so limited; and wide blanks after a marker start indented code
        }
        std::size_t text = tag.end;
        if (in_[text] == '\n') {
            ++text; // HTML ignores a line end right after the tag
        }
        bool fellBack = false;
        const std::string code =
            MarkdownConvert::HtmlSubsetToMarkdown("<pre>" + in_.substr(text, preEnd_ - text) + "</pre>", &fellBack);
        const std::size_t first = code.find_first_not_of('\n');
        if (fellBack || first == std::string::npos) {
            preRefused_ = preEnd_; // a <pre> nested in this one would only be read again
            return false;
        }
        BreakLinkTarget();
        if (indent == 0) {
            BreakLine();
            if (!out_.empty()) {
                out_.push_back('\n');
            }
        }
        const std::size_t last = code.find_last_not_of('\n');
        for (std::size_t i = first; i <= last; ++i) {
            out_.push_back(code[i]);
            if (code[i] == '\n') {
                out_.append(indent, ' ');
            }
        }
        out_ += "\n\n";
        pos_ = in_.find('>', preEnd_);
        pos_ = pos_ == std::string::npos ? in_.size() : pos_ + 1;
        removedEnd_ = pos_;
        SkipLineEnd();
        return true;
    }

    bool IsPreEnd(std::size_t at) const {
        static const std::string kEnd = "</pre";
        const std::size_t after = at + kEnd.size();
        return after <= in_.size() &&
               std::equal(kEnd.begin(), kEnd.end(), in_.begin() + static_cast<std::ptrdiff_t>(at),
                          [](char a, char b) { return a == LowerAscii(b); }) &&
               (after == in_.size() || in_[after] == '>' || IsTagSpace(in_[after])); // not </president>
    }

    void TakeListItem(bool closing, bool inTableRow) {
        if (closing) {
            return;
        }
        if (inTableRow) {
            // A cell is one line: the items after the first start with a line break.
            if (out_[lineLast_] != '|') { // InTableRow found text
                out_ += "<br>";
            }
            return;
        }
        if (!OnlyMarkers()) {
            const std::string prefix = QuotePrefix();
            BreakLine();
            WritePrefix(prefix);
        }
        out_ += "- ";
        SkipToText();
    }

    // Marks whose loss would change what the text says are kept.
    void TakeInlineTag(const Tag& tag) {
        if (tag.name == "del" || tag.name == "s" || tag.name == "strike") {
            // Next to a '~' of the text the marks would be a longer run, which is something else.
            const bool nextIsText = pos_ < in_.size() && !IsBlank(in_[pos_]) && in_[pos_] != '\n' && in_[pos_] != '~';
            const bool lastIsText = !out_.empty() && !IsBlank(out_.back()) && out_.back() != '\n';
            if (!tag.closing && !strikeOpen_ && nextIsText && strikeEnd_ != 0 && strikeEnd_ == out_.size()) {
                out_.erase(out_.size() - 2); // "~~~~" would be neither an end nor a start
                scanned_ = (std::min)(scanned_, out_.size());
                lineLast_ = (std::min)(lineLast_, out_.size() - 1);
                strikeOpen_ = true;
                strikeStart_ = std::string::npos;
            } else if (tag.closing && strikeOpen_ && strikeStart_ == out_.size()) {
                out_.resize(out_.size() - 2); // nothing was struck
                scanned_ = out_.size();
                lineText_ = strikeLineText_;
                lineLast_ = strikeLineLast_;
                strikeOpen_ = false;
            } else if (tag.closing && strikeOpen_ && lastIsText) {
                out_ += "~~";
                strikeOpen_ = false;
                strikeEnd_ = out_.size();
            } else if (!tag.closing && !strikeOpen_ && nextIsText && (out_.empty() || out_.back() != '~')) {
                ScanLine();
                strikeLineText_ = lineText_;
                strikeLineLast_ = lineLast_;
                out_ += "~~";
                strikeOpen_ = true;
                strikeStart_ = out_.size();
                strikeEnd_ = 0;
            }
        } else if (tag.name == "sup" && !tag.closing && !out_.empty() &&
                   std::isalnum(static_cast<unsigned char>(out_.back())) != 0) {
            out_.push_back('^'); // 10<sup>6</sup> is not 106
        }
    }

    // Text on both sides of a removed tag must not become a link, an image or a mention that it was not. Nor may text
    // after one become a block, or a link definition, which the preview does not show at all. A bare web address may
    // become a link: it shows where it leads.
    void KeepApart(char next) {
        if (next == ':' && !out_.empty() && out_.back() == ']') {
            if (removedInParagraph_) {
                out_.push_back('\\');
                return;
            }
            definitions_.push_back(out_.size());
        }
        if (joined_ && StartsBlock(next) && OnlyMarkers() && SameInputLine()) {
            if (next >= '0' && next <= '9') {
                const std::size_t mark = in_.find_first_of(".)", pos_); // StartsBlock found it
                out_.append(in_, pos_, mark - pos_);
                pos_ = mark;
            }
            out_.push_back('\\');
            return;
        }
        if (joined_ && !out_.empty() &&
            ((out_.back() == ']' && (next == '(' || next == '[' || next == ':')) ||
             (out_.back() == '!' && next == '[') || (out_.back() == '~' && next == '~'))) {
            out_.push_back('\\');
        }
    }

    // Whether text that starts with `next` at `pos_` would be a block at the start of a line.
    bool StartsBlock(char next) const {
        return next == '#' || next == '>' || (next == '~' && in_.compare(pos_, 3, "~~~") == 0) || next == '|' ||
               next == '=' || next == '-' || ListMarkerLength(in_, pos_) != 0;
    }
    // Whether the tag or comment removed last ends on the input line of `pos_`. Only blanks are between them.
    bool SameInputLine() const {
        return std::find(in_.begin() + static_cast<std::ptrdiff_t>(removedEnd_),
                         in_.begin() + static_cast<std::ptrdiff_t>(pos_),
                         '\n') == in_.begin() + static_cast<std::ptrdiff_t>(pos_);
    }

    // The text inside a link target must not become one because a tag or comment that made it invalid is removed, nor
    // the text after a '<' an autolink. Called before the removal.
    void BreakLinkTarget() {
        removedInParagraph_ = true;
        EscapeDefinitions();
        std::size_t at = linkTarget_;
        linkTarget_ = std::string::npos;
        if (at == std::string::npos && !out_.empty() && out_.back() == '<' &&
            (out_.size() < 2 || out_[out_.size() - 2] != '\\')) {
            at = out_.size() - 1;
        }
        EscapeAt(at);
    }
    // Escapes every "]:" of the paragraph so far: any of them may be the one of a definition. Later ones are escaped as
    // they are copied, so this runs once in a paragraph.
    void EscapeDefinitions() {
        if (definitions_.empty()) {
            return;
        }
        ScanLine();
        std::string tail;
        std::size_t from = definitions_.front();
        for (const std::size_t at : definitions_) {
            tail.append(out_, from, at - from);
            tail.push_back('\\');
            from = at;
        }
        tail.append(out_, from, std::string::npos);
        out_.replace(definitions_.front(), std::string::npos, tail);
        for (std::size_t* const index : OutputIndexes()) {
            if (*index != std::string::npos) {
                const auto after = std::lower_bound(definitions_.begin(), definitions_.end(), *index);
                *index += static_cast<std::size_t>(after - definitions_.begin());
            }
        }
        definitions_.clear();
    }
    // The members that hold a position in the output, which moves when something is inserted before it.
    std::array<std::size_t*, 7> OutputIndexes() {
        return {{&scanned_, &lineStart_, &lineText_, &lineLast_, &strikeStart_, &strikeEnd_, &linkTarget_}};
    }
    void EscapeAt(std::size_t at) {
        if (at >= out_.size()) {
            return;
        }
        ScanLine();
        out_.insert(at, 1, '\\');
        for (std::size_t* const index : OutputIndexes()) {
            if (*index != std::string::npos && *index > at) {
                ++*index;
            }
        }
    }

    // Updates lineStart_, lineText_ and lineLast_ for the current output line. Reads each output byte once.
    void ScanLine() {
        for (; scanned_ < out_.size(); ++scanned_) {
            const char c = out_[scanned_];
            if (c == '\n') {
                lineStart_ = scanned_ + 1;
                lineText_ = std::string::npos;
            } else if (!IsBlank(c) && (lineText_ != std::string::npos || c != '>')) {
                lineText_ = (std::min)(lineText_, scanned_);
                lineLast_ = scanned_;
            }
        }
    }
    // True when only quote and list markers and at most 3 blanks stand before `pos_` in its input line: there a
    // comment is a block of its own.
    bool AtInputLineStart() const {
        std::size_t start = pos_;
        while (start > 0 && in_[start - 1] != '\n') {
            --start;
            if (pos_ - start > kMaxLineLead) {
                return false;
            }
        }
        const std::string before(in_, start, pos_ - start);
        const LineLead lead = ReadLineLead(before);
        if (lead.text != before.size() || ColumnOf(before, 0, lead.indent) > 3 || (startsNoItem_ && pos_ <= lineEnd_)) {
            return false;
        }
        // Five blanks after a marker: what follows is indented code.
        std::size_t markerEnd = ColumnOf(before, 0, lead.indent);
        for (std::size_t i = lead.indent; i < before.size(); ++i) {
            const std::size_t column = ColumnOf(before, 0, i + 1);
            if (!IsBlank(before[i])) {
                markerEnd = column;
            } else if (column - markerEnd > 4) {
                return false;
            }
        }
        return true;
    }
    bool InTableRow() {
        ScanLine();
        return lineText_ != std::string::npos && (inTable_ || out_[lineText_] == '|');
    }
    // True when the current line holds nothing, or quote and list markers only: a block can start here.
    bool OnlyMarkers() {
        ScanLine();
        if (lineText_ == std::string::npos) {
            return true;
        }
        const std::size_t length = lineLast_ + 1 - lineText_;
        return length <= kMaxLineLead && lineLast_ + 1 < out_.size() &&
               ReadLineLead(out_.substr(lineText_, length)).text == length;
    }
    // The quote markers of the current line, which its next line needs too. Longer ones than anyone writes are left
    // out, so that the output stays within a small multiple of the input.
    std::string QuotePrefix() {
        ScanLine();
        const std::size_t end = (std::min)(lineText_, out_.size());
        if (end - lineStart_ > kMaxQuotePrefix) {
            return std::string();
        }
        std::string prefix(out_, lineStart_, end - lineStart_);
        const std::size_t mark = prefix.rfind('>');
        if (mark == std::string::npos) {
            return std::string();
        }
        prefix.erase(mark + 1);
        return prefix + " ";
    }
    // Not where the input goes on with a marker of its own.
    void WritePrefix(const std::string& prefix) {
        if (prefix.empty() || pos_ >= in_.size()) {
            return;
        }
        const std::size_t text = in_.find_first_not_of(" \t", pos_);
        if (in_[pos_ - 1] != '\n' || (text != std::string::npos && in_[text] != '>')) {
            out_ += prefix;
        }
    }
    void BreakLine() {
        while (!out_.empty() && IsBlank(out_.back())) {
            out_.pop_back();
        }
        scanned_ = (std::min)(scanned_, out_.size()); // before new text can grow over it unread
        if (!out_.empty() && out_.back() != '\n') {
            out_.push_back('\n');
        }
    }
    void BreakParagraph() {
        const std::string prefix = QuotePrefix();
        if (OnlyMarkers() && (!prefix.empty() || lineText_ != std::string::npos)) {
            return; // the marker starts the block
        }
        BreakLine();
        if (!prefix.empty()) {
            out_.append(prefix, 0, prefix.size() - 1);
            out_.push_back('\n');
            SkipLineEnd();
            WritePrefix(prefix);
            return;
        }
        if (!out_.empty() && (out_.size() < 2 || out_[out_.size() - 2] != '\n')) {
            out_.push_back('\n');
        }
        SkipLineEnd();
    }
    // The line end after a tag that has made one itself.
    void SkipLineEnd() {
        std::size_t at = pos_;
        while (at < in_.size() && IsBlank(in_[at])) {
            ++at;
        }
        if (at < in_.size() && in_[at] == '\n' && !InTableRow()) {
            pos_ = at + 1;
        }
    }
    // Moves to the text of a heading or list item, which may be some lines below. A code fence stays on its own line.
    void SkipToText() {
        const std::size_t text = (std::min)(in_.find_first_not_of(" \t\n", pos_), in_.size());
        const bool lineStart = pos_ > 0 && in_[pos_ - 1] == '\n';
        const bool fence = in_.compare(text, 3, "```") == 0 || in_.compare(text, 3, "~~~") == 0;
        const auto textAt = in_.begin() + static_cast<std::ptrdiff_t>(text);
        const auto newlineAt = std::find(in_.begin() + static_cast<std::ptrdiff_t>(pos_), textAt, '\n');
        const std::size_t newline = static_cast<std::size_t>(newlineAt - in_.begin());
        if (fence && lineStart) {
            out_.push_back('\n');
        } else if (fence && newline < text) {
            pos_ = newline;
        } else {
            pos_ = text;
        }
    }

    static constexpr std::size_t kTrackedRuns = 64;
    static constexpr std::size_t kMaxQuotePrefix = 8; // also for the lines of a <pre> in a list item
    static constexpr std::size_t kMaxLineLead = 32;

    const std::string& in_;
    std::string out_;
    std::size_t pos_ = 0;
    char fenceChar_ = '\0';
    std::size_t fenceLen_ = 0; // of the open fence; 0 = none
    std::size_t fenceIndent_ = 0;
    bool fenceQuoted_ = false;
    bool inList_ = false;
    bool inTable_ = false;
    bool afterBlank_ = true; // the line before had no text, or was indented code
    bool strikeOpen_ = false;
    std::size_t strikeStart_ = std::string::npos; // where the text of the open strike starts in the output
    std::size_t strikeLineText_ = 0;              // lineText_ and lineLast_ before it
    std::size_t strikeLineLast_ = 0;
    std::size_t strikeEnd_ = 0;                  // where the last strike ended in the output
    std::size_t linkTarget_ = std::string::npos; // the '(' of the link target being copied
    std::size_t preEnd_ = 0;                     // the "</pre" at or after the last <pre>
    std::size_t preRefused_ = std::string::npos; // the preEnd_ whose text is not plain code
    std::vector<std::size_t> definitions_;       // the ':' of each "[x]:" in this paragraph: maybe link definitions
    bool removedInParagraph_ = false;            // a tag or comment
    std::size_t htmlBlockColumn_ = 0;            // a line further left has left the list item the HTML block is in
    std::size_t htmlBlockQuotes_ = 0;            // how many quotes it is in
    bool openText_ = false;        // the line before is text outside a list, which the next line may go on with
    bool quotedText_ = false;      // and it is in a quote
    bool startsNoItem_ = false;    // the input line starts like a list item, but goes on with the text before it
    bool numberAfterLine_ = false; // it starts with a number other than 1, right below another line
    bool inHeading_ = false;       // the input line is a heading
    std::size_t lineEnd_ = 0;      // where the input line NoteLine saw last ends
    std::array<std::size_t, 2> blockEnds_{{0, 0}}; // see BlockEnd
    bool inHtmlBlock_ = false;                     // see ReadTagHere
    std::size_t addressEnd_ = 0;                   // of the last web address in one
    bool addressInBrackets_ = false;               // it is written as <https://...>
    std::size_t removedEnd_ = 0;                   // where the last one ended in the input
    bool joined_ = false;                          // a tag or comment was removed right before `pos_`
    std::array<std::size_t, kTrackedRuns> noCloserUntil_{};
    std::size_t paragraphEnd_ = 0; // see ParagraphEnd
    std::size_t commentEnd_ = 0;   // the "-->" at or after the last comment start, npos when there is none
    std::size_t scanned_ = 0;      // see ScanLine
    std::size_t lineStart_ = 0;
    std::size_t lineText_ = std::string::npos; // first character that is not blank or a quote marker
    std::size_t lineLast_ = 0;                 // last one that is not blank; read only when lineText_ is set
};

constexpr std::size_t Converter::kMaxQuotePrefix;
constexpr std::size_t Converter::kMaxLineLead;
constexpr std::size_t Converter::kTrackedRuns;

} // namespace

std::string CommentHtmlToMarkdown(const std::string& body) {
    // Most comments hold neither.
    if (body.find('<') == std::string::npos && body.find("[!") == std::string::npos) {
        return body;
    }
    const std::string lines = NormalizeLineEndings(body); // comments written on the GitHub site have CRLF line ends
    return Converter(lines).Run();
}

} // namespace tracker
} // namespace smatchet
