#include "Tracker/CommentHtmlPure.h"

#include "MarkdownConvert.h"
#include "Tracker/CommentBlobFormatPure.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <iterator>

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
    }
    return true;
}

// The tag at `pos`, which holds '<', by the CommonMark grammar. False when the text there is not a tag, such as
// `<table_name>` or `<me@x.y>`.
bool ReadTag(const std::string& text, std::size_t pos, Tag& tag) {
    const std::size_t limit = (std::min)(text.size(), pos + kMaxTagBytes);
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
    static const std::array<const char*, 26> kInline = {
        {"a", "abbr", "b",    "big",   "cite",   "code", "del",    "em",     "font", "i",   "ins", "kbd", "mark",
         "q", "s",    "samp", "small", "source", "span", "strike", "strong", "sub",  "sup", "tt",  "u",   "var"}};
    static const std::array<const char*, 24> kBlock = {
        {"blockquote", "center",  "dd",     "details", "div",   "dl",    "dt",      "figcaption",
         "figure",     "footer",  "header", "hr",      "ol",    "p",     "picture", "pre",
         "section",    "summary", "table",  "tbody",   "tfoot", "thead", "tr",      "ul"}};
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

std::string WithLineFeeds(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\r') {
            out.push_back(text[i]);
        } else if (i + 1 == text.size() || text[i + 1] != '\n') {
            out.push_back('\n');
        }
    }
    return out;
}

// What a line starts with: quote and list markers, and whether a list item starts here.
struct LineLead {
    std::size_t indent = 0; // blanks before the first marker or the text
    std::size_t text = 0;   // where the text starts
    bool quoted = false;
    bool listItem = false;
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
            ++pos;
            continue;
        }
        const std::size_t marker = ListMarkerLength(line, pos);
        if (marker == 0) {
            break;
        }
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

// `body` holds no '\r'.
class Converter {
  public:
    explicit Converter(const std::string& body) : in_(body) { out_.reserve(body.size()); }

    std::string Run() {
        while (pos_ < in_.size()) {
            if ((pos_ == 0 || in_[pos_ - 1] == '\n') && TakeWholeLine()) {
                continue;
            }
            const char c = in_[pos_];
            if (c == '\\' && pos_ + 1 < in_.size() && in_[pos_ + 1] != '\n') {
                out_.append(in_, pos_, 2);
                pos_ += 2;
            } else if (c == '`') {
                TakeCodeSpan();
            } else if (c == '<' && (TakeComment() || TakePre() || TakeTag())) {
                joined_ = true;
                continue;
            } else {
                KeepApart(c);
                if (c == '(' && !out_.empty() && out_.back() == ']') {
                    linkTarget_ = out_.size();
                } else if (c == ')' || (c == '\n' && !out_.empty() && out_.back() == '\n')) {
                    linkTarget_ = std::string::npos;
                }
                out_.push_back(c);
                ++pos_;
            }
            joined_ = false;
        }
        return std::move(out_);
    }

  private:
    // Copies a line of code, or an alert title. False when the line is ordinary text.
    bool TakeWholeLine() {
        const std::size_t end = (std::min)(in_.find('\n', pos_), in_.size());
        const std::string line(in_, pos_, end - pos_);
        const LineLead lead = ReadLineLead(line);
        const bool blank = lead.text == line.size() && !lead.quoted && !lead.listItem;
        std::string alert;
        if (!TakeFenceLine(line, lead, blank)) {
            const bool isCode = !blank && !inList_ && afterBlank_ && lead.indent >= 4;
            NoteLine(line, lead, blank, end);
            if (isCode) {
                afterBlank_ = true; // the block goes on
            } else if (!AlertLine(line, alert)) {
                return false;
            }
        }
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

    // Keeps track of the list and the table the text is in.
    void NoteLine(const std::string& line, const LineLead& lead, bool blank, std::size_t end) {
        if (blank) {
            inTable_ = false;
        } else {
            if (lead.listItem) {
                inList_ = true;
            } else if (afterBlank_ && lead.indent == 0) {
                inList_ = false;
            }
            const std::size_t nextEnd = end < in_.size() ? (std::min)(in_.find('\n', end + 1), in_.size()) : end;
            inTable_ = inTable_ || (line.find('|') != std::string::npos && end < in_.size() &&
                                    IsTableDelimiterRow(in_, end + 1, nextEnd));
        }
        afterBlank_ = blank;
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
            const std::size_t paragraphEnd = ParagraphEnd(runEnd);
            std::size_t at = runEnd;
            bool closed = false;
            while (at < paragraphEnd && !closed) {
                if (in_[at] != '`') {
                    ++at;
                    continue;
                }
                const std::size_t start = at;
                while (at < paragraphEnd && in_[at] == '`') {
                    ++at;
                }
                closed = at - start == runLen;
            }
            if (closed) {
                copyEnd = at;
            } else {
                noCloserUntil_[runLen] = paragraphEnd;
            }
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
        if (!AtInputLineStart() && commentEnd_ >= ParagraphEnd(pos_)) {
            return false;
        }
        BreakLinkTarget();
        pos_ = commentEnd_ == std::string::npos ? in_.size() : commentEnd_ + 3;
        return true;
    }

    bool TakeTag() {
        Tag tag;
        if (!ReadTag(in_, pos_, tag)) {
            return false;
        }
        const TagKind kind = KindOf(tag.name);
        if (kind == TagKind::Unknown) {
            return false;
        }
        BreakLinkTarget();
        pos_ = tag.end;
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
            out_ += EscapeMarkdownText(tag.alt);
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
        if (!ReadTag(in_, pos_, tag) || tag.closing || tag.name != "pre" || InTableRow() || !QuotePrefix().empty()) {
            return false;
        }
        preEnd_ = (std::max)(preEnd_, pos_);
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
        SkipLineEnd();
        return true;
    }

    bool IsPreEnd(std::size_t at) const {
        static const std::string kEnd = "</pre";
        return in_.size() - at >= kEnd.size() &&
               std::equal(kEnd.begin(), kEnd.end(), in_.begin() + static_cast<std::ptrdiff_t>(at),
                          [](char a, char b) { return a == LowerAscii(b); });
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
            const bool nextIsText = pos_ < in_.size() && !IsBlank(in_[pos_]) && in_[pos_] != '\n';
            const bool lastIsText = !out_.empty() && !IsBlank(out_.back()) && out_.back() != '\n';
            if (!tag.closing && !strikeOpen_ && nextIsText && strikeEnd_ != 0 && strikeEnd_ == out_.size()) {
                out_.erase(out_.size() - 2); // "~~~~" would be neither an end nor a start
                lineLast_ = (std::min)(lineLast_, out_.size() - 1);
                strikeOpen_ = true;
            } else if (tag.closing ? strikeOpen_ && lastIsText : !strikeOpen_ && nextIsText) {
                out_ += "~~";
                strikeOpen_ = !tag.closing;
                strikeEnd_ = tag.closing ? out_.size() : 0;
            }
        } else if (tag.name == "sup" && !tag.closing && !out_.empty() &&
                   std::isalnum(static_cast<unsigned char>(out_.back())) != 0) {
            out_.push_back('^'); // 10<sup>6</sup> is not 106
        }
    }

    // Text on both sides of a removed tag must not become a link, an image or a mention that it was not.
    void KeepApart(char next) {
        if (joined_ && !out_.empty() &&
            ((out_.back() == ']' && (next == '(' || next == '[' || next == ':')) ||
             (out_.back() == '!' && next == '['))) {
            out_.push_back('\\');
        }
    }

    // The text inside a link target must not become one because a tag or comment that made it invalid is removed, nor
    // the text after a '<' an autolink. Called before the removal.
    void BreakLinkTarget() {
        std::size_t at = linkTarget_;
        linkTarget_ = std::string::npos;
        if (at == std::string::npos && !out_.empty() && out_.back() == '<' &&
            (out_.size() < 2 || out_[out_.size() - 2] != '\\')) {
            at = out_.size() - 1;
        }
        if (at >= out_.size()) {
            return;
        }
        ScanLine();
        out_.insert(at, 1, '\\');
        for (std::size_t* const index : {&scanned_, &lineStart_, &lineText_, &lineLast_, &strikeEnd_}) {
            if (*index != std::string::npos && *index > at) {
                ++*index;
            }
        }
    }

    // Updates lineStart_, lineText_ and lineLast_ for the current output line. Reads each output byte once.
    void ScanLine() {
        scanned_ = (std::min)(scanned_, out_.size()); // BreakLine removes blanks at the end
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
            if (pos_ - start > kMaxQuotePrefix) {
                return false;
            }
        }
        const std::string before(in_, start, pos_ - start);
        const LineLead lead = ReadLineLead(before);
        return lead.text == before.size() && lead.indent <= 3;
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
        return length <= 10 && out_.back() != out_[lineLast_] &&
               ListMarkerLength(out_.substr(lineText_, length), 0) == length;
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
        const std::size_t newline = in_.find('\n', pos_);
        if (fence && lineStart) {
            out_.push_back('\n');
        } else if (fence && newline < text) {
            pos_ = newline;
        } else {
            pos_ = text;
        }
    }

    static constexpr std::size_t kTrackedRuns = 64;
    static constexpr std::size_t kMaxQuotePrefix = 32;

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
    std::size_t strikeEnd_ = 0;                  // where the last strike ended in the output
    std::size_t linkTarget_ = std::string::npos; // the '(' of the link target being copied
    std::size_t preEnd_ = 0;                     // the "</pre" at or after the last <pre>
    std::size_t preRefused_ = std::string::npos; // the preEnd_ whose text is not plain code
    bool joined_ = false;                        // a tag or comment was removed right before `pos_`
    std::array<std::size_t, kTrackedRuns> noCloserUntil_{};
    std::size_t paragraphEnd_ = 0; // see ParagraphEnd
    std::size_t commentEnd_ = 0;   // the "-->" at or after the last comment start, npos when there is none
    std::size_t scanned_ = 0;      // see ScanLine
    std::size_t lineStart_ = 0;
    std::size_t lineText_ = std::string::npos; // first character that is not blank or a quote marker
    std::size_t lineLast_ = 0;                 // last one that is not blank; read only when lineText_ is set
};

constexpr std::size_t Converter::kMaxQuotePrefix;
constexpr std::size_t Converter::kTrackedRuns;

} // namespace

std::string CommentHtmlToMarkdown(const std::string& body) {
    // Most comments hold neither.
    if (body.find('<') == std::string::npos && body.find("[!") == std::string::npos) {
        return body;
    }
    if (body.find('\r') == std::string::npos) {
        return Converter(body).Run();
    }
    return Converter(WithLineFeeds(body)).Run(); // comments written on the GitHub site have CRLF line ends
}

} // namespace tracker
} // namespace smatchet
