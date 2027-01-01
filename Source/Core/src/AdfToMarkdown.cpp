// ADF -> Markdown (recursive walker) + HTML-subset -> Markdown state machine, split out of the
// MarkdownConvert god file for the god-file-splits decomposition. Behavior-identical body move.
// Shared state plus the engine entry-point declarations live in the MarkdownConvert_Internal header.

#include "MarkdownConvert.h"
#include "MarkdownConvert_Internal.h"
#include "MarkdownTableCellPure.h"

#include "Logger.h"

extern "C" {
#include "md4c.h"
}

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <iterator>
#include <numeric>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

using nlohmann::json;

namespace MarkdownConvert {
namespace md_detail {

void AppendIndent(std::ostringstream& out, int spaces) {
    for (int i = 0; i < spaces; ++i)
        out << ' ';
}

// Bounds on what remote ticket content can make the converters write. Without them a small hostile
// document grows without limit on the way to Markdown: every list item is indented by its nesting
// depth, and every table row is padded to the widest row.

/// Deepest list indent written, in spaces. Deeper lists keep this indent.
const int kMaxListIndentSpaces = 64;
/// Most HTML elements held open at once; an element opened beyond it is treated as unsupported markup.
const size_t kMaxHtmlOpenElements = 256;
/// Most cells (rows x widest row) a table is padded out to. A larger table is written with each row
/// at its own width, so no cell is lost and the output stays proportional to the input.
const size_t kMaxPaddedTableCells = 16384;

/// Most bytes of list indent written for one code block. A block that needs more is written without indent: it leaves
/// its list item, but short lines in a deep list do not multiply the size of the document.
const std::size_t kMaxCodeIndentBytes = 1024 * 1024;

/// A code block as Markdown, each line at `indent` so it stays inside its list item. The fence is longer than
/// every run of backticks in the code, so no line of the code can close it. A language that cannot stand after a
/// backtick fence is left out.
std::string FencedCodeMarkdown(const std::string& language, const std::string& code, int indent) {
    std::size_t longestRun = 0;
    std::size_t run = 0;
    std::size_t lines = 1;
    for (const char ch : code) {
        run = ch == '`' ? run + 1 : 0;
        longestRun = (std::max)(longestRun, run);
        lines += ch == '\n' ? 1 : 0;
    }
    const std::string fence((std::max)(std::size_t{3}, longestRun + 1), '`');
    const std::size_t indentSize = static_cast<std::size_t>((std::max)(0, indent));
    const std::string margin(indentSize != 0 && lines > kMaxCodeIndentBytes / indentSize ? 0 : indentSize, ' ');
    std::string out;
    out.reserve(code.size() + 2 * fence.size() + language.size() + (lines + 2) * margin.size() + 8);
    out += margin + fence;
    if (language.find_first_of("`\r\n") == std::string::npos)
        out += language;
    out += '\n';
    for (std::size_t pos = 0; pos < code.size();) {
        const std::size_t newline = code.find('\n', pos);
        const std::size_t end = newline == std::string::npos ? code.size() : newline;
        if (end > pos) {
            out += margin;
            out.append(code, pos, end - pos);
        }
        out += '\n';
        pos = end + 1;
    }
    out += margin + fence + "\n\n";
    return out;
}

/// The most quotes in quotes that are written. Deeper ones join the last: each level is written on every line.
const int kMaxQuoteDepth = 8;

/// `body` as a Markdown quote, each line at `indent` so it stays inside its list item. Every line gets the `>`: without
/// it, Markdown ends the quote at the first blank line. The indents of all quotes of a document share `indentBudget`
/// bytes. A quote that needs more is written without indent, its first line too, and leaves its list item.
std::string QuotedMarkdown(const std::string& body, int indent, std::size_t& indentBudget) {
    const std::size_t begin = (std::min)(body.find_first_not_of(" \t\r\n"), body.size());
    const std::size_t end = begin == body.size() ? begin : body.find_last_not_of(" \t\r\n") + 1;
    const std::size_t lines = 1 + static_cast<std::size_t>(std::count_if(body.begin(), body.end(), [](char ch) {
                                  return ch == '\n' || ch == '\r'; // md4c ends a line at either
                              }));
    std::string margin(static_cast<std::size_t>((std::max)(0, indent)), ' ');
    if (!margin.empty() && lines > indentBudget / margin.size())
        margin.clear();
    indentBudget -= lines * margin.size();
    std::string out;
    out.reserve(end - begin + lines * (margin.size() + 3));
    for (std::size_t pos = begin;;) {
        const std::size_t lineEnd = (std::min)(body.find_first_of("\r\n", pos), end);
        out += margin;
        out += lineEnd == pos ? ">" : "> ";
        out.append(body, pos, lineEnd - pos);
        if (lineEnd == end)
            return out;
        out += '\n';
        pos = lineEnd + (body.compare(lineEnd, 2, "\r\n") == 0 ? 2 : 1);
    }
}

/// Writes `rows` as a pipe table: a header separator after the first row, then a blank line. Short
/// rows are padded to the widest one while the table stays within kMaxPaddedTableCells.
void AppendPipeTableRows(std::ostringstream& out, const std::vector<std::vector<std::string>>& rows) {
    const size_t widest =
        std::accumulate(rows.begin(), rows.end(), size_t{},
                        [](size_t acc, const std::vector<std::string>& r) { return (std::max)(acc, r.size()); });
    const bool pad = widest == 0 || rows.size() <= kMaxPaddedTableCells / widest;
    bool firstRow = true;
    std::string escaped;
    for (const auto& r : rows) {
        const size_t ncol = pad ? widest : r.size();
        out << '|';
        for (size_t i = 0; i < ncol; ++i) {
            out << ' ';
            if (i < r.size()) {
                escaped.clear();
                MarkdownTableCell::AppendEscapingPipes(escaped, r[i]);
                out << escaped;
            }
            out << " |";
        }
        out << '\n';
        if (firstRow) {
            out << '|';
            for (size_t i = 0; i < ncol; ++i)
                out << " --- |";
            out << '\n';
            firstRow = false;
        }
    }
    out << '\n';
}

// Per-node-type inline emitters for the ADF→Markdown walk. `EmitInlineText` is a
// thin dispatch that looks up a handler keyed by node `type` and invokes it
// against the shared output stream. Every handler emits exactly the bytes the
// original if-else branch produced — output is byte-for-byte identical (pinned
// by tests/Core/MarkdownConvert.test.cpp / MarkdownConvertAdf.test.cpp).

// A string field of a server-sent ADF object, or "" when the object or the field has another type.
// nlohmann value() throws type_error on a present non-string key, and such a throw escapes AdfToMarkdown
// (it has no catch) and aborts the offline-queue merge.
std::string StringField(const json& obj, const char* key) {
    if (!obj.is_object())
        return std::string();
    const auto it = obj.find(key);
    return (it != obj.end() && it->is_string()) ? it->get<std::string>() : std::string();
}

// The "attrs" object of an ADF node, or an empty object when it is missing or not an object.
const json& AttrsOf(const json& node) {
    static const json kEmpty = json::object();
    if (!node.is_object())
        return kEmpty;
    const auto it = node.find("attrs");
    return (it != node.end() && it->is_object()) ? *it : kEmpty;
}

// The "content" member of an ADF node, or an empty array when the node is not an object or has none.
// The walkers check the member's own type, so a non-array value passes through as it is.
const json& ContentOf(const json& node) {
    static const json kEmpty = json::array();
    if (!node.is_object())
        return kEmpty;
    const auto it = node.find("content");
    return it != node.end() ? *it : kEmpty;
}

// An integer attribute of an ADF node (heading level, list start), or `def` when it is missing or not an
// integer. Clamped to the 9 digits CommonMark allows a list start, which also keeps the counters from overflowing.
int IntAttr(const json& node, const char* key, int def) {
    const json& attrs = AttrsOf(node);
    const auto it = attrs.find(key);
    if (it == attrs.end() || !it->is_number_integer())
        return def;
    constexpr long long kMax = 999999999LL;
    if (it->is_number_unsigned()) // read unsigned first: one above INT64_MAX would wrap negative
        return static_cast<int>((std::min)(it->get<unsigned long long>(), static_cast<unsigned long long>(kMax)));
    const long long v = it->get<long long>();
    return static_cast<int>((std::max)(0LL, (std::min)(v, kMax)));
}

// Collect the emphasis wrappers and link/code state for a text node's `marks`
// array. `isCode` short-circuits other emphasis (inline code wins).
void CollectInlineMarks(const json& node, std::vector<const char*>& openWrap, std::vector<const char*>& closeWrap,
                        std::string& href, bool& isCode) {
    if (!node.contains("marks") || !node["marks"].is_array())
        return;
    for (const auto& m : node["marks"]) {
        const std::string mt = StringField(m, "type");
        if (mt == "strong") {
            openWrap.push_back("**");
            closeWrap.push_back("**");
        } else if (mt == "em") {
            openWrap.push_back("*");
            closeWrap.push_back("*");
        } else if (mt == "strike") {
            openWrap.push_back("~~");
            closeWrap.push_back("~~");
        } else if (mt == "code") {
            isCode = true;
        } else if (mt == "link") {
            href = StringField(AttrsOf(m), "href");
        }
    }
}

bool IsWholeWebAddress(const std::string& url) {
    // md4c links a bare address only while each separator stands alone between letters or digits: a host with a dot,
    // then a path, a query and a fragment. Anything else (a port, a percent escape, `__`) ends the link or prevents it.
    if (!IsWebAddress(url))
        return false;
    const auto isAlnum = [&url](std::size_t i) {
        return i < url.size() && ((url[i] >= '0' && url[i] <= '9') || (url[i] >= 'a' && url[i] <= 'z') ||
                                  (url[i] >= 'A' && url[i] <= 'Z'));
    };
    const auto skipPart = [&](std::size_t i, const char* separators) {
        while (isAlnum(i) || (i < url.size() && std::strchr(separators, url[i]) != nullptr && url[i] != '\0' &&
                              isAlnum(i - 1) && isAlnum(i + 1)))
            ++i;
        return i;
    };
    const std::size_t host = url.find("//") + 2;
    std::size_t end = skipPart(host, ".-_");
    if (!isAlnum(host) || url.find('.', host) >= end)
        return false;
    if (end < url.size() && url[end] == '/') {
        end = skipPart(end + 1, "/.-_");
        if (end < url.size() && url[end] == '/' && url[end - 1] != '/')
            ++end;
    }
    if (end < url.size() && url[end] == '?' && isAlnum(end + 1))
        end = skipPart(end + 1, "&.-+_=");
    if (end < url.size() && url[end] == '#' && isAlnum(end + 1))
        end = skipPart(end + 1, ".-+_");
    return end == url.size();
}

bool IsWebAddress(const std::string& url) {
    return url.compare(0, 8, "https://") == 0 || url.compare(0, 7, "http://") == 0;
}

std::string MdDestination(const std::string& url) {
    static const char* const kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(url.size() + 2);
    int open = 0;
    bool bare = true; // Markdown takes a bare address with balanced parentheses and no blanks
    for (const char ch : url) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (ch == '\t' || ch == '\r' || ch == '\n')
            continue;
        if (byte < 0x20 || byte == 0x7F || ch == '`') { // a backtick could end or start code outside the link
            out += '%';
            out += kHex[byte >> 4];
            out += kHex[byte & 0x0F];
            continue;
        }
        if (ch == '<' || ch == '>' || ch == '\\' || ch == '[' || ch == ']')
            out += '\\';
        out += ch;
        open += ch == '(' ? 1 : (ch == ')' ? -1 : 0);
        bare = bare && ch != ' ' && ch != '<' && ch != '>' && open >= 0 && open <= 8;
    }
    return bare && open == 0 ? out : '<' + out + '>';
}

std::string MdLinkDestination(const std::string& href) {
    std::string destination = MdDestination(href);
    if (smatchet::ui::mention::HasMentionScheme(destination) || destination.compare(0, 9, "<mention:") == 0)
        destination.clear();
    return destination;
}

// Plain text with a backslash before each of its characters that is in `special`.
std::string EscapedChars(const std::string& text, const char* special) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const char ch : text) {
        if (ch != '\0' && std::strchr(special, ch) != nullptr)
            out.append(MarkdownTableCell::BackslashesBefore(out, out.size()) + 1, '\\');
        out += ch;
    }
    return out;
}

// Whether a run of backslashes that ends before `next` would lose some of them as Markdown, and is not already kept by
// the code that escapes `next` itself. A single one before a letter, as in a path, is text.
bool LosesBackslashes(std::size_t count, char next, bool inLink) {
    if (next == '\0' || std::strchr(inLink ? "&<!|`\r\n[]" : "&<!|`\r\n", next) != nullptr)
        return false;
    return count > 1 || (static_cast<unsigned char>(next) < 0x80 && std::ispunct(static_cast<unsigned char>(next)));
}

// The position after the address in angle brackets that starts at `text[open]`, or after that `<` when none does.
std::size_t EndOfAngleAddress(const std::string& text, std::size_t open) {
    const std::size_t end = text.find_first_of(" \t\r\n<>", open + 1);
    if (end == std::string::npos || text[end] != '>')
        return open + 1;
    const auto last = text.begin() + static_cast<std::ptrdiff_t>(end);
    const auto mark = std::find_if(text.begin() + static_cast<std::ptrdiff_t>(open), last,
                                   [](char ch) { return ch == ':' || ch == '@'; });
    return mark != last ? end + 1 : open + 1;
}

bool EndsWithScheme(const std::string& md) { return md.size() >= 3 && md.compare(md.size() - 3, 3, "://") == 0; }

// Plain text with its backslashes doubled where Markdown would take some of them for escapes: `\\server\share` and
// `C:\_build` stay as they are. Typed Markdown in which a backslash is no escape is left alone: code between
// backticks, an address in angle brackets, and text with a link. So is a run next to `://`: md4c reads the first one
// after it as text, and LinkText escapes the `:`. It escapes brackets too, so with `inLink` they are left to it.
// `afterScheme`: whether `text` is written right after a `://`.
std::string KeepBackslashes(const std::string& text, bool inLink, bool afterScheme) {
    if (text.find('\\') == std::string::npos || text.find("](") != std::string::npos)
        return text;
    std::string out;
    out.reserve(text.size() + 16);
    std::array<bool, 33> unclosed{};
    std::size_t copied = 0;
    std::size_t at = text.find_first_of("\\`<");
    while (at != std::string::npos) {
        if (text[at] == '<') {
            at = text.find_first_of("\\`<", EndOfAngleAddress(text, at));
            continue;
        }
        std::size_t end = (std::min)(text.find_first_not_of(text[at], at), text.size());
        if (text[at] == '`') {
            const std::size_t spanEnd = MarkdownTableCell::CodeSpanEnd(text, at, end, unclosed);
            at = text.find_first_of("\\`<", spanEnd == std::string::npos ? end : spanEnd);
            continue;
        }
        if (end == text.size())
            break;
        const bool nextToScheme = (at == 0 ? afterScheme : at >= 3 && text.compare(at - 3, 3, "://") == 0) ||
                                  text.compare(end, 3, "://") == 0;
        if (!nextToScheme && LosesBackslashes(end - at, text[end], inLink)) {
            out.append(text, copied, end - copied);
            // The last one also kept these from being markup.
            out.append(end - at + (std::strchr("*_~[]", text[end]) != nullptr ? 1 : 0), '\\');
            copied = end;
        } else if (text[end] == '`' && (end - at) % 2 != 0) {
            ++end; // an escaped backtick opens no code
        }
        at = text.find_first_of("\\`<", end);
    }
    return out.append(text, copied, std::string::npos);
}

// Plain text for between the brackets of a link. Its own brackets are escaped when they could end that link early or
// make another one in it; one simple pair (`[ABC-1] title`) is left as it is, unless it is at the end and more of the
// link's text follows, which could start with a `(`.
std::string LinkText(const std::string& text, bool moreFollows = false) {
    int open = 0;
    bool simple = text.find("](") == std::string::npos && text.find("][") == std::string::npos &&
                  text.find_first_of("\\`") == std::string::npos &&
                  !(moreFollows && !text.empty() && text.back() == ']');
    for (std::size_t i = text.find_first_of("[]"); simple && i != std::string::npos;
         i = text.find_first_of("[]", i + 1)) {
        open += text[i] == '[' ? 1 : -1;
        simple = open == 0 || open == 1;
    }
    if (simple && open == 0)
        return text;
    const std::string escaped = EscapedChars(text, "[]");
    // md4c does not look at the character right after `://`, so a backslash there would escape nothing.
    std::string out;
    std::size_t copied = 0;
    for (std::size_t at = escaped.find("://\\"); at != std::string::npos; at = escaped.find("://\\", at + 4)) {
        out.append(escaped, copied, at - copied);
        out.append(MarkdownTableCell::BackslashesBefore(escaped, at) + 1, '\\');
        copied = at;
    }
    return out.append(escaped, copied, std::string::npos);
}

// The Markdown of inline code. The fence is the shortest run of backticks that the code does not have, and blanks keep
// a backtick at an end apart from it. A line break is a blank there anyway, and a blank line would end the paragraph.
// Code that has every length md4c takes for a fence is written as text.
std::string CodeSpanMarkdown(std::string code) {
    if (code.empty())
        return code;
    std::replace_if(code.begin(), code.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
    if (code.find('`') == std::string::npos)
        return '`' + code + '`';
    std::array<bool, 33> used{};
    std::size_t run = 0;
    for (std::size_t i = 0; i <= code.size(); ++i) {
        if (i < code.size() && code[i] == '`') {
            ++run;
            continue;
        }
        if (run < used.size())
            used[run] = true; // [0] is no fence length
        run = 0;
    }
    used[0] = true;
    const std::size_t length =
        static_cast<std::size_t>(std::distance(used.begin(), std::find(used.begin(), used.end(), false)));
    if (length == used.size())
        return EscapedChars(code, "`[]");
    const std::string fence(length, '`');
    const char* const pad = code.front() == '`' || code.back() == '`' ? " " : "";
    return fence + pad + code + pad + fence;
}

// `md`, text that is already escaped as Markdown, for a table cell: nothing in it is read as a break, and no backtick
// in it pairs with one of another cell.
std::string EscapedForCell(const std::string& md) {
    std::string backticks;
    backticks.reserve(md.size() + 8);
    MarkdownTableCell::AppendEscapingLoneBackticks(backticks, md);
    std::string escaped;
    escaped.reserve(backticks.size() + 8);
    MarkdownTableCell::AppendEscapingBreaks(escaped, backticks);
    return escaped;
}

// A web address as the text of its own link.
std::string AddressText(const std::string& url) {
    std::string text;
    text.reserve(url.size() + 4);
    for (std::size_t i = 0; i < url.size(); ++i) {
        const char ch = url[i];
        if ((ch != '\0' && std::strchr("<>\\[]`*_~", ch) != nullptr) ||
            (ch == '&' && MdEntityReferenceLength(url, i) != 0))
            text += '\\';
        text += ch == '\r' || ch == '\n' ? ' ' : ch;
    }
    return text;
}

// Doubles the backslashes at the end of `text`, so that none of them escapes the markup written next.
void KeepTrailingBackslashes(std::string& text) {
    text.append(MarkdownTableCell::BackslashesBefore(text, text.size()), '\\');
}

// Makes a `!` at the end of `text` stay text when a `[` follows, which would start an image.
void EscapeBangAtEnd(std::string& text) {
    if (!text.empty() && text.back() == '!')
        text.insert(text.size() - 1, MarkdownTableCell::BackslashesBefore(text, text.size() - 1) + 1, '\\');
}

// What can stand before the text of a line: blanks, quote and list markers.
const char* const kLineStartChars = " \t\r\n\v\f>-*+.)0123456789";

constexpr std::size_t kLongestLabel = 4 * 999; // CommonMark: 999 characters, each up to four bytes

// `md` with a backslash before each `[` that starts a line and would make it a link definition, `[label]: address`:
// md4c takes such a line out of the text. A label can span lines, and only a bare `[` ends it early. Once that one is
// escaped, an earlier `[` would reach the `]:`, so it is escaped too. `atLineStart`: whether `md` itself starts a line.
std::string EscapedDefinitions(const std::string& md, bool atLineStart) {
    std::string out;
    std::size_t copied = 0;
    std::vector<std::size_t> open; // each starts a line, and its label ends at the next one
    std::size_t stoppedAt = std::string::npos;
    for (std::size_t line = atLineStart ? 0 : md.find('\n'); line != std::string::npos; line = md.find('\n', line)) {
        line = md.find_first_not_of(kLineStartChars, line);
        if (line == std::string::npos)
            break;
        if (md[line] != '[')
            continue;
        if (stoppedAt != line)
            open.clear();
        open.push_back(line);
        const std::size_t limit = (std::min)(md.size(), line + kLongestLabel + 2);
        std::size_t end = line + 1;
        while (end < limit && md[end] != ']' && md[end] != '[') // a label has no bracket that is not escaped
            end += md[end] == '\\' ? 2 : 1;
        stoppedAt = end < md.size() && md[end] == '[' ? end : std::string::npos;
        if (end + 1 < md.size() && md[end] == ']' && md[end + 1] == ':') {
            for (const std::size_t at : open) {
                out.append(md, copied, at - copied);
                out += '\\';
                copied = at;
            }
        }
    }
    if (out.empty())
        return md;
    return out.append(md, copied, std::string::npos);
}

// Appends `escaped`, which has a `]:`, to `sink`. The label that it ends can have begun in `sink`, before markup or on
// an earlier line of the paragraph.
void AppendEscapingDefinitions(std::string& sink, const std::string& escaped) {
    constexpr std::size_t kLongestStart = kLongestLabel + 64;
    const std::size_t from = sink.size() > kLongestStart ? sink.size() - kLongestStart : 0;
    std::string lines = sink.substr(from);
    const std::size_t blank = lines.rfind("\n\n");
    // Without a blank line the text before the first break can be the rest of a longer line.
    const std::size_t start = blank != std::string::npos ? blank + 2 : from == 0 ? 0 : lines.find('\n');
    if (start == std::string::npos) {
        sink += EscapedDefinitions(escaped, false);
        return;
    }
    lines.erase(0, start);
    lines += escaped;
    sink.resize(from + start);
    sink += EscapedDefinitions(lines, true);
}

// Whether the last paragraph of `md` could be a table, which goes on until a blank line: a code block written right
// after it would be rows of it, and its text no code.
bool MayEndInTable(const std::string& md) {
    const std::size_t blank = md.rfind("\n\n");
    return md.find('|', blank == std::string::npos ? 0 : blank) != std::string::npos;
}

// The position after a code block that begins and ends in `md`: `fence`, a run of backticks or tildes, starts a line at
// `at`, and a line of at least as many ends the block. npos when there is none.
std::size_t EndOfFencedText(const std::string& md, std::size_t at, const std::string& fence) {
    for (std::size_t line = md.find_first_of("\r\n", at); line != std::string::npos;
         line = md.find_first_of("\r\n", line)) {
        line = md.find_first_not_of("\r\n", line);
        if (line == std::string::npos)
            break;
        // md4c takes any blanks before the closing fence, but only spaces after it.
        const std::size_t start = md.find_first_not_of(" \t", line);
        if (start == std::string::npos || md.compare(start, fence.size(), fence) != 0)
            continue;
        const std::size_t after = (std::min)(md.find_first_not_of(fence[0], start), md.size());
        const std::size_t end = (std::min)(md.find_first_not_of(' ', after), md.size());
        if (end == md.size() || md[end] == '\r' || md[end] == '\n')
            return end;
    }
    return std::string::npos;
}

// `md`, one paragraph, with each run of backticks or tildes escaped that would start a code block at a line start and
// take the blocks after the paragraph with it. With `keepWhole`, code that also ends in the paragraph stays: it is
// typed Markdown.
std::string EscapedFences(const std::string& md, bool keepWhole) {
    if (md.find("```") == std::string::npos && md.find("~~~") == std::string::npos)
        return md;
    std::string out;
    std::size_t copied = 0;
    bool searchEnd = keepWhole; // one search that finds no end is enough
    for (std::size_t line = 0; line != std::string::npos; line = md.find_first_of("\r\n", line)) {
        const std::size_t start = md.find_first_not_of(kLineStartChars, line);
        if (start == std::string::npos)
            break;
        line = start;
        const char ch = md[start];
        if (ch != '`' && ch != '~')
            continue;
        const std::size_t runEnd = (std::min)(md.find_first_not_of(ch, start), md.size());
        // A line with another backtick has inline code.
        const std::size_t next = md.find_first_of("`\r\n", runEnd);
        if (runEnd - start < 3 || (ch == '`' && next != std::string::npos && md[next] == '`'))
            continue;
        // After blanks or markers, code can belong to a list item or a quote, and ends with it.
        const bool plain = start == 0 || md[start - 1] == '\n' || md[start - 1] == '\r';
        if (searchEnd && plain) {
            const std::size_t end = EndOfFencedText(md, runEnd, md.substr(start, runEnd - start));
            if (end != std::string::npos) {
                line = end;
                continue;
            }
            searchEnd = false;
        }
        out.append(md, copied, start - copied);
        for (std::size_t i = start; i < runEnd; ++i)
            (out += '\\') += ch;
        copied = line = runEnd;
    }
    return copied == 0 ? md : out.append(md, copied, std::string::npos);
}

// Inline Markdown output for one run of ADF inline nodes. Plain text is held until the next markup (or
// Flush) and then escaped as one run: an entity reference split across adjacent text nodes, or across
// marks that render as nothing (underline, text color), would otherwise re-form in the joined Markdown.
// Markup ends a run safely when it begins with a character that cannot be part of a reference. Markup
// that may not (an emoji short name, a card URL) goes through MarkupString, which escapes the run as it
// reads with that markup after it.
class InlineMdOut {
  public:
    explicit InlineMdOut(bool inTableCell = false) : tableCell(inTableCell) {}
    void Text(const std::string& plain) { pending += plain; }
    /// Whether the held text ends in `://`.
    bool TextEndsWithScheme() const { return EndsWithScheme(pending); }
    /// `nodes[at]` is written next; a bare address may touch the nodes around it.
    void SetNeighbors(const json& nodes, std::size_t at) {
        previous = at > 0 ? &nodes[at - 1] : nullptr;
        next = at + 1 < nodes.size() ? &nodes[at + 1] : nullptr;
    }
    std::ostringstream& Markup() {
        KeepTrailingBackslashes(pending);
        Flush();
        return md;
    }
    /// Writes a short name or an address that is read as text: brackets in it make no link, and a `!` at its end no
    /// image.
    void MarkupString(const std::string& raw) {
        std::string markup = EscapedChars(raw, "[]");
        EscapeBangAtEnd(markup);
        KeepTrailingBackslashes(markup);
        KeepTrailingBackslashes(pending);
        if (!pending.empty() && pending.find('&') != std::string::npos) {
            std::string escaped;
            AppendMdTextEscapingEntities(escaped, pending + markup, pending.size());
            md << (tableCell ? EscapedForCell(escaped) : escaped);
            pending.clear();
        }
        Flush();
        md << (tableCell ? EscapedForCell(markup) : markup);
    }
    /// Before markup that starts with `[`: a held `!` right before it would turn the link into an image, so it is
    /// written escaped.
    void EscapeTrailingBang() { EscapeBangAtEnd(pending); }
    /// Whether a link that shows its own address must be written as `[url](url)`. In text the bare address links
    /// itself; in a table cell it can touch a break tag, and then md4c does not see where it starts or ends. Only for a
    /// web address that is whole between brackets: a bare `mention:` or `javascript:` address is plain text, and must
    /// not become a link here.
    /// The same goes for a web address that does not link itself whole, or that touches the text around it. With
    /// `marked`, emphasis stands between that text and the address, and opens there only before a bare address.
    bool NeedsFullLink(const std::string& url, bool marked = false) const {
        return IsWebAddress(url) && (tableCell || !IsWholeWebAddress(url) ||
                                     (!marked && (!EndsAddress(previous, true) || !EndsAddress(next, false))));
    }
    void Address(const std::string& url) {
        if (NeedsFullLink(url)) {
            EscapeTrailingBang();
            Markup() << '[' << (IsWholeWebAddress(url) ? url : AddressText(url)) << "](" << MdDestination(url) << ')';
        } else {
            MarkupString(url);
        }
    }
    void HardBreak() {
        if (!tableCell) {
            Markup() << "  \n";
            return;
        }
        std::string end;
        end.swap(pending);
        std::string escaped = EscapedCellText(end);
        MarkdownTableCell::AppendBreak(escaped, /*inParagraph=*/true);
        md << escaped;
    }
    /// Writes a mention token, which must read back as that mention.
    void MentionToken(const std::string& token) {
        EscapeTrailingBang();
        Record(token, false);
    }
    /// Ends a link whose `[` and text are written. `destination` is one of MdLinkDestination, so it is no mention.
    void LinkEnd(const std::string& destination) { Record("](" + destination + ")", false); }
    void Code(const std::string& code) {
        if (!code.empty())
            Record(CodeSpanMarkdown(code), true);
    }
    /// Ends the run and returns its Markdown. Nothing in it but a token of MentionToken reads back as a mention.
    std::string Finish() {
        Flush();
        const std::string text = md.str();
        std::string out;
        std::size_t copied = 0;
        std::size_t range = 0;
        for (std::size_t at = text.find("mention"); at != std::string::npos; at = text.find("mention", at + 7)) {
            while (range < written.size() && written[range].End <= at)
                ++range;
            const std::size_t bracket = BracketOfAddress(text, at);
            const bool inside = range < written.size() && written[range].Begin <= at;
            if ((inside && !written[range].Code) || bracket == std::string::npos)
                continue;
            // In a table a fence can also pair with one of another cell, which this run does not see.
            if (inside && !tableCell && CodeStaysCode(text))
                continue;
            std::size_t colon = at + 7;
            if (colon < text.size() && text[colon] == '\\')
                ++colon;
            if (colon >= text.size() || text[colon] != ':')
                continue; // another word
            // Escaped, the `]` ends no link text and names no reference. Should md4c not see that backslash, the
            // address is still no mention: a `:` that is written this way is one in text only.
            out.append(text, copied, bracket - copied);
            if (MarkdownTableCell::BackslashesBefore(text, bracket) % 2 == 0)
                out += '\\';
            out.append(text, bracket, at + 7 - bracket);
            out += "&#58;";
            copied = colon + 1;
        }
        if (out.empty())
            out = text;
        else
            out.append(text, copied, std::string::npos);
        return tableCell || out.find("]:") == std::string::npos ? out : EscapedDefinitions(out, true);
    }
    void Flush() {
        if (pending.empty())
            return;
        if (tableCell)
            md << EscapedCellText(pending);
        else
            WriteMdTextEscapingEntities(md, pending);
        pending.clear();
    }

  private:
    void Record(const std::string& markup, bool code) {
        const std::size_t begin = static_cast<std::size_t>(Markup().tellp());
        md << markup;
        written.push_back({begin, begin + markup.size(), code});
    }

    // Where the `]` stands when an address at `at` would be the one of a link, `](`, or of a reference, `]:`; else
    // npos. A `>` before it can be a quote.
    static std::size_t BracketOfAddress(const std::string& text, std::size_t at) {
        if (at == 0)
            return std::string::npos;
        const std::size_t before = text.find_last_not_of(" \t\r\n\v\f<>\\", at - 1);
        const bool opens = before != std::string::npos && before > 0 && (text[before] == '(' || text[before] == ':') &&
                           text[before - 1] == ']';
        return opens ? before - 1 : std::string::npos;
    }

    // Whether `text` before `at` ends in `://`, with or without backslashes after it: md4c reads past the next
    // character.
    static bool AfterSchemeSlashes(const std::string& text, std::size_t at) {
        const std::size_t before = at - MarkdownTableCell::BackslashesBefore(text, at);
        return before >= 3 && text.compare(before - 3, 3, "://") == 0;
    }

    // Whether all inline code of the run is read as that code. A backtick outside it, code right after code, or a
    // backslash before it can break a fence. Read once.
    bool CodeStaysCode(const std::string& text) {
        if (codeChecked)
            return codeStays;
        codeChecked = true;
        codeStays = true;
        bool openAngle = false; // after a `<` md4c can take a fence for a part of an address
        std::size_t from = 0;
        for (const Written& w : written) {
            if (!w.Code)
                continue;
            for (std::size_t i = from; i < w.Begin; ++i) {
                if (text[i] == '<' || text[i] == '>')
                    openAngle = text[i] == '<';
                codeStays = codeStays && text[i] != '`';
            }
            codeStays = codeStays && !openAngle && (from == 0 || from != w.Begin) &&
                        MarkdownTableCell::BackslashesBefore(text, w.Begin) % 2 == 0 &&
                        !AfterSchemeSlashes(text, w.Begin);
            if (!codeStays)
                return false;
            from = w.End;
        }
        codeStays = text.find('`', from) == std::string::npos;
        return codeStays;
    }

    // Whether an address next to `node` starts, or ends, there: only at the end of the line or at plain text that keeps
    // apart from it.
    static bool EndsAddress(const json* node, bool before) {
        if (node == nullptr)
            return true;
        const std::string type = StringField(*node, "type");
        if (type == "hardBreak")
            return true;
        const std::string text = StringField(*node, "text");
        if (type != "text" || text.empty() || node->contains("marks"))
            return false;
        const char* const blanks = " \t\r\n";
        const char touching = before ? text.back() : text.front();
        if (touching != '\0' && std::strchr(blanks, touching) != nullptr)
            return true;
        if (before)
            return touching != '\0' && std::strchr("({[", touching) != nullptr;
        return text.size() > 1 && std::strchr(")}].!?,;", touching) != nullptr && touching != '\0' && text[1] != '\0' &&
               std::strchr(blanks, text[1]) != nullptr;
    }

    static std::string EscapedCellText(const std::string& text) {
        std::string entities;
        AppendMdTextEscapingEntities(entities, text);
        return EscapedForCell(entities);
    }

    std::ostringstream md;
    /// Where in `md` a mention token or inline code stands: [begin, end), in order.
    struct Written {
        std::size_t Begin;
        std::size_t End;
        bool Code;
    };
    std::vector<Written> written;
    bool tableCell; ///< one line of a pipe table: breaks are tags, and text that looks like one is escaped
    std::string pending;
    const json* previous = nullptr;
    const json* next = nullptr;
    bool codeChecked = false;
    bool codeStays = false;
};

void EmitInlineTextNode(const json& node, InlineMdOut& o) {
    // nlohmann value() throws type_error when the key exists but is not a string
    // (e.g. a malformed server node with a numeric "text"), which would escape
    // AdfToMarkdown and abort the offline-queue merge. Read it type-safely.
    std::string text =
        (node.contains("text") && node["text"].is_string()) ? node["text"].get<std::string>() : std::string();
    // Apply marks innermost-first when emitting; ADF stores marks innermost-last in its array.
    // Scratch buffers are thread_local + const char* (no std::string heap churn on the hot
    // text-node path); capacity persists across calls within a thread.
    static thread_local std::vector<const char*> openWrap;
    static thread_local std::vector<const char*> closeWrap;
    openWrap.clear();
    closeWrap.clear();
    std::string href;
    bool isCode = false;
    CollectInlineMarks(node, openWrap, closeWrap, href, isCode);
    if (isCode) {
        // Inline code wins: drop other emphasis on this run (ADF allows only a link next to it). md4c decodes no
        // entity inside code.
        if (!IsWebAddress(href)) {
            o.Code(text);
        } else if (!text.empty()) {
            o.EscapeTrailingBang();
            o.Markup() << '[';
            o.Code(text);
            o.LinkEnd(MdDestination(href));
        }
        return;
    }
    // Autolink shortcut: when the visible text equals the link target, emit a bare URL
    // instead of [url](url). md4c's MD_FLAG_PERMISSIVEAUTOLINKS turns it back into a link
    // on save, so round-trip semantics are preserved with a cleaner editor surface.
    const bool ownAddress = !href.empty() && text == href;
    const bool autolink = ownAddress && !o.NeedsFullLink(href, !openWrap.empty()) && !HasMdEntityReference(text);
    const std::string destination = autolink ? std::string() : MdLinkDestination(href);
    const bool bracketed = !destination.empty();
    if (bracketed && openWrap.empty())
        o.EscapeTrailingBang();
    if (bracketed || !openWrap.empty()) {
        std::ostringstream& md = o.Markup();
        for (const auto& w : openWrap)
            md << w;
        if (bracketed)
            md << "[";
    }
    if (bracketed && ownAddress && IsWebAddress(href))
        o.Markup() << (IsWholeWebAddress(href) ? href : AddressText(href));
    else if (bracketed)
        o.Text(LinkText(KeepBackslashes(text, true, false)));
    else
        o.Text(autolink ? text : KeepBackslashes(text, false, o.TextEndsWithScheme()));
    if (bracketed || !closeWrap.empty()) {
        if (bracketed)
            o.LinkEnd(destination);
        std::ostringstream& md = o.Markup();
        for (auto it = closeWrap.rbegin(); it != closeWrap.rend(); ++it)
            md << *it;
    }
}

void EmitInlineHardBreak(const json&, InlineMdOut& o) { o.HardBreak(); }

void EmitInlineEmoji(const json& node, InlineMdOut& o) {
    std::string name = StringField(AttrsOf(node), "shortName");
    if (name.empty())
        name = StringField(node, "text");
    if (!name.empty())
        o.MarkupString(name);
}

void EmitInlineCard(const json& node, InlineMdOut& o) {
    // Jira smart link / Atlassian inline card. Render as a bare URL — Markdown's permissive
    // autolinks turn it back into a hyperlink on save, so the round-trip preserves the link
    // semantics with the cleanest possible editor surface (one URL, no [text](url) wrapping).
    // The smart-card rendering is lost on save (becomes a regular hyperlink in ADF).
    const std::string url = StringField(AttrsOf(node), "url");
    if (!url.empty()) {
        o.Address(url);
    }
}

bool& EmitMentionTokensFlag() {
    static thread_local bool flag = false;
    return flag;
}

void EmitInlineMention(const json& node, InlineMdOut& o) {
    // ADF @-mention. Use the display text from attrs.text; fall back to id if missing.
    const json& attrs = AttrsOf(node);
    if (attrs.empty())
        return;
    const std::string id = StringField(attrs, "id");
    std::string mtxt = StringField(attrs, "text");
    if (mtxt.empty())
        mtxt = std::string("@") + id;
    // Opt-in (AdfToMarkdown emitMentionTokens): write the mention token back so a save keeps the mention. An id that
    // cannot form a token falls back to today's plain `@Name`, so only that one node is flattened.
    if (EmitMentionTokensFlag() && smatchet::ui::mention::IsValidMentionId(id)) {
        o.MentionToken(smatchet::ui::mention::FormatMentionToken(mtxt, id));
        return;
    }
    o.Text(mtxt);
}

void EmitInlineMedia(const json& node, InlineMdOut& o) {
    const json& attrs = AttrsOf(node);
    std::string url = StringField(attrs, "url");
    if (url.empty()) {
        const std::string id = StringField(attrs, "id");
        if (!id.empty())
            url = "attachment:" + id;
    }
    o.Markup() << "![" << EscapeMdImageAlt(StringField(attrs, "alt")) << "](" << MdDestination(url) << ")";
}

using InlineEmitter = void (*)(const json&, InlineMdOut&);

const std::unordered_map<std::string, InlineEmitter>& InlineEmitters() {
    static const std::unordered_map<std::string, InlineEmitter> m = {
        {"text", EmitInlineTextNode},   {"hardBreak", EmitInlineHardBreak}, {"emoji", EmitInlineEmoji},
        {"inlineCard", EmitInlineCard}, {"mention", EmitInlineMention},     {"mediaInline", EmitInlineMedia},
        {"media", EmitInlineMedia},
    };
    return m;
}

void EmitInlineText(const json& node, InlineMdOut& o) {
    if (!node.is_object())
        return;
    const std::string type = StringField(node, "type");
    const auto& emitters = InlineEmitters();
    const auto it = emitters.find(type);
    if (it != emitters.end()) {
        it->second(node, o);
        return;
    }
    // Unmapped inline node (status lozenge, inline extension, ...): keep its display text, as the
    // plain-text flattener does, rather than silently dropping the words. A node whose `type` is
    // missing or mistyped but which carries its own string `text` keeps that text too.
    const std::string display = StringField(AttrsOf(node), "text");
    if (!display.empty()) {
        o.Text(display);
        return;
    }
    const std::string own = StringField(node, "text");
    if (!own.empty())
        o.Text(own);
}

static void EmitInlineNodes(const json& nodes, InlineMdOut& o) {
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        o.SetNeighbors(nodes, i);
        EmitInlineText(nodes[i], o);
    }
}

static bool MatchStoredTaskPrefix(const json& paraContent, bool* doneOut) {
    if (!paraContent.is_array() || paraContent.empty())
        return false;
    if (StringField(paraContent[0], "type") != "text")
        return false;
    // A malformed node can have the text type but no string text value. Reading it as a
    // string would raise a JSON type error that escapes the ADF-to-Markdown conversion,
    // which has no catch, and aborts the offline-queue merge — so guard first.
    if (!paraContent[0].contains("text") || !paraContent[0]["text"].is_string())
        return false;
    const std::string& t = paraContent[0]["text"].get_ref<const std::string&>();
    if (t.size() >= 4 && t.compare(0, 4, "[ ] ") == 0) {
        *doneOut = false;
        return true;
    }
    if (t.size() >= 4 && t.compare(0, 4, "[x] ") == 0) {
        *doneOut = true;
        return true;
    }
    if (t.size() >= 4 && t.compare(0, 4, "[X] ") == 0) {
        *doneOut = true;
        return true;
    }
    return false;
}

static void EmitParagraphInlineSkipTaskPrefix(const json& paraContent, std::ostringstream& out) {
    if (!paraContent.is_array())
        return;
    constexpr size_t kSkip = 4;
    InlineMdOut o;
    bool firstText = true;
    for (std::size_t i = 0; i < paraContent.size(); ++i) {
        const json& c = paraContent[i];
        o.SetNeighbors(paraContent, i);
        const bool isText = StringField(c, "type") == "text";
        const std::string t = firstText && isText ? StringField(c, "text") : std::string();
        if (firstText && isText && t.size() >= kSkip) {
            if (t.size() > kSkip) {
                json c2 = c;
                c2["text"] = t.substr(kSkip);
                EmitInlineText(c2, o);
            }
        } else {
            EmitInlineText(c, o);
        }
        firstText = firstText && !isText;
    }
    out << o.Finish();
}

void EmitInlineRun(const json& contentArr, std::ostringstream& out) {
    if (!contentArr.is_array())
        return;
    InlineMdOut o;
    EmitInlineNodes(contentArr, o);
    out << o.Finish();
}

// One inline run as one line of a table cell: a hard break becomes `<br/>`, any other newline a space.
static std::string MarkdownCellFlattenInline(const json& inlineArr) {
    if (!inlineArr.is_array())
        return std::string();
    std::ostringstream out;
    InlineMdOut o(/*inTableCell=*/true);
    EmitInlineNodes(inlineArr, o);
    out << o.Finish();
    std::string t = out.str();
    std::replace_if(t.begin(), t.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
    return t;
}

// The inline text of one list item in a table cell. Its paragraphs are kept apart with `<br/>`: a paragraph break
// would end the item. Every other block is reported in `dropped`.
static std::string MarkdownCellListItem(const json& item, std::vector<std::string>& dropped) {
    std::string text;
    const json& blocks = ContentOf(item);
    if (!blocks.is_array())
        return text;
    for (const auto& block : blocks) {
        const std::string type = StringField(block, "type");
        if (type != "paragraph") {
            dropped.push_back(type.empty() ? std::string("<unknown>") : type);
            continue;
        }
        const std::string paragraph = MarkdownCellFlattenInline(ContentOf(block));
        if (paragraph.empty())
            continue;
        if (!text.empty())
            MarkdownTableCell::AppendBreak(text, /*inParagraph=*/true);
        text += paragraph;
    }
    return text;
}

// A paragraph that starts like a list item ("- ", "1. ") gets a backslash in its marker, so it stays a paragraph.
static void EscapeCellListMarker(std::string& paragraph) {
    // md4c drops the blanks a cell starts with, so a marker after them counts too.
    const std::size_t start = (std::min)(paragraph.find_first_not_of(' '), paragraph.size());
    const CellListMarker marker = MatchCellListMarker(paragraph.data() + start, paragraph.size() - start);
    if (marker.Length != 0)
        paragraph.insert(start + marker.Length - 2, 1, '\\');
}

// The content of a table cell as one line: each paragraph and each list item ("- " or "1. ") is a segment, joined
// with `<br>` (MarkdownTableCell). MarkdownToAdf builds the same paragraphs and lists from it again. A block that
// one line cannot hold (code block, nested table, ...) is reported in `dropped`, so callers (the editor's save
// gate, the comment mapper's fallback) see the loss.
static std::string MarkdownCellPlainInner(const json& cell, std::vector<std::string>& dropped) {
    std::string joined;
    const auto addSegment = [&joined](const std::string& segment) {
        if (!joined.empty())
            MarkdownTableCell::AppendBreak(joined, /*inParagraph=*/false);
        joined += segment;
    };
    const json& blocks = ContentOf(cell);
    if (!blocks.is_array())
        return joined;
    for (const auto& block : blocks) {
        const std::string type = StringField(block, "type");
        if (type == "paragraph") {
            std::string text = MarkdownCellFlattenInline(ContentOf(block));
            EscapeCellListMarker(text);
            if (!text.empty())
                addSegment(text);
            continue;
        }
        const bool ordered = type == "orderedList";
        if (!ordered && type != "bulletList") {
            dropped.push_back(type.empty() ? std::string("<unknown>") : type);
            continue;
        }
        int order = ordered ? IntAttr(block, "order", 1) : 1;
        const json& items = ContentOf(block);
        if (!items.is_array())
            continue;
        for (const auto& item : items) {
            if (StringField(item, "type") != "listItem")
                continue;
            const std::string text = MarkdownCellListItem(item, dropped);
            if (!text.empty())
                addSegment((ordered ? std::to_string(order) + ". " : "- ") + text);
            ++order;
        }
    }
    return joined;
}

static void EmitMarkdownTable(const json& table, AdfWalkState& s) {
    if (!table.contains("content") || !table["content"].is_array())
        return;
    std::vector<std::vector<std::string>> rows;
    for (const auto& row : table["content"]) {
        if (StringField(row, "type") != "tableRow")
            continue;
        std::vector<std::string> cells;
        if (row.contains("content") && row["content"].is_array()) {
            for (const auto& cell : row["content"]) {
                const std::string ct = StringField(cell, "type");
                if (ct == "tableHeader" || ct == "tableCell") {
                    cells.push_back(MarkdownCellPlainInner(cell, s.dropped));
                }
            }
        }
        if (!cells.empty())
            rows.push_back(std::move(cells));
    }
    if (rows.empty())
        return;
    AppendIndent(s.out, s.listIndent);
    AppendPipeTableRows(s.out, rows);
}

void EmitAdfBlock(const json& node, AdfWalkState& s);

void EmitAdfChildren(const json& node, AdfWalkState& s) {
    if (!node.is_object())
        return;
    if (!node.contains("content") || !node["content"].is_array())
        return;
    for (const auto& child : node["content"]) {
        EmitAdfBlock(child, s);
    }
}

// Table-driven ADF-block → Markdown dispatch. `EmitAdfBlock` is a thin lookup
// that, per node `type`, finds a handler in `AdfBlockHandlers()` and invokes it
// against the shared `AdfWalkState`. Unknown types record a dropped-node entry.
// Every handler emits exactly the bytes the original if-else branch produced —
// output is byte-for-byte identical (pinned by the MarkdownConvert tests).

void EmitAdfParagraph(const json& node, AdfWalkState& s) {
    AppendIndent(s.out, s.listIndent);
    std::ostringstream text;
    EmitInlineRun(ContentOf(node), text);
    // In a list item the lines after the first are not indented, so code that starts in it does not end there.
    s.out << EscapedFences(text.str(), /*keepWhole=*/s.listIndent == 0) << "\n\n";
}

void EmitAdfHeading(const json& node, AdfWalkState& s) {
    const int level = IntAttr(node, "level", 1);
    const int clamped = (std::max)(1, (std::min)(6, level));
    for (int i = 0; i < clamped; ++i)
        s.out << '#';
    std::ostringstream text;
    EmitInlineRun(ContentOf(node), text);
    s.out << ' ' << EscapedFences(text.str(), /*keepWhole=*/false) << "\n\n";
}

void EmitAdfBulletList(const json& node, AdfWalkState& s) {
    s.listMarkerStack.push_back('-');
    s.orderedCounters.push_back(0);
    EmitAdfChildren(node, s);
    s.listMarkerStack.pop_back();
    s.orderedCounters.pop_back();
    if (s.listIndent == 0)
        s.out << "\n";
}

void EmitAdfOrderedList(const json& node, AdfWalkState& s) {
    const int start = IntAttr(node, "order", 1);
    s.listMarkerStack.push_back('1');
    s.orderedCounters.push_back(start - 1);
    EmitAdfChildren(node, s);
    s.listMarkerStack.pop_back();
    s.orderedCounters.pop_back();
    if (s.listIndent == 0)
        s.out << "\n";
}

// Emit the list-item marker ("1. ", "- ", or their task-list variants). Returns the marker's width: how much further
// the rest of the item is indented. With less, Markdown reads it as text after the list.
int EmitListItemMarker(AdfWalkState& s, bool taskItem, bool taskDone) {
    const char marker = s.listMarkerStack.empty() ? '-' : s.listMarkerStack.back();
    if (marker == '1') {
        ++s.orderedCounters.back();
        const std::string number = std::to_string(s.orderedCounters.back());
        s.out << number;
        if (taskItem) {
            s.out << (taskDone ? ". [x] " : ". [ ] ");
        } else {
            s.out << ". ";
        }
        return static_cast<int>(number.size()) + 2;
    }
    if (taskItem) {
        s.out << (taskDone ? "- [x] " : "- [ ] ");
    } else {
        s.out << "- ";
    }
    return 2;
}

// Whether nothing stands after the marker of the first item of `list`. Right under text, such a `-` would make the text
// a heading.
bool StartsWithBareMarker(const json& list) {
    const json& items = ContentOf(list);
    if (StringField(list, "type") != "bulletList" || !items.is_array() || items.empty())
        return false;
    const json& blocks = ContentOf(items[0]);
    return !blocks.is_array() || blocks.empty() || StringField(blocks[0], "type") != "paragraph" ||
           ContentOf(blocks[0]).empty();
}

// Render listItem children inline-style: the first paragraph stays on the marker
// line, subsequent blocks indent by `contentOffset`.
void EmitListItemChildren(const json& node, AdfWalkState& s, bool taskItem, int contentOffset) {
    if (!node.contains("content") || !node["content"].is_array()) {
        s.out << "\n";
        return;
    }
    const auto& children = node["content"];
    bool first = true;
    bool afterTable = false;
    bool textOpen = false; // the last line would go on into a paragraph written right after it
    const int prevIndent = s.listIndent;
    for (const auto& c : children) {
        const std::string ct = c.is_object() ? StringField(c, "type") : std::string();
        if (first && ct == "paragraph") {
            std::ostringstream text;
            if (taskItem) {
                EmitParagraphInlineSkipTaskPrefix(ContentOf(c), text);
            } else {
                EmitInlineRun(ContentOf(c), text);
            }
            const std::string line = EscapedFences(text.str(), /*keepWhole=*/false);
            textOpen = line.find_first_not_of(" \t\r\n") != std::string::npos; // blank: the next block starts the item
            afterTable = MayEndInTable(line);
            s.out << line << "\n";
            first = false;
        } else {
            // A block that comes first starts on its own line: after the marker its indent would count twice. A list
            // that does not start at 1 needs a blank line after text, or Markdown reads it as more of the text.
            const bool needsBlankLine = ct == "paragraph" || (ct == "orderedList" && IntAttr(c, "order", 1) != 1) ||
                                        (ct == "codeBlock" && afterTable) || StartsWithBareMarker(c);
            if (first || (textOpen && needsBlankLine))
                s.out << "\n";
            s.listIndent = (std::min)(prevIndent + contentOffset, kMaxListIndentSpaces);
            EmitAdfBlock(c, s);
            s.listIndent = prevIndent;
            first = false;
            textOpen = ct == "bulletList" || ct == "orderedList";
        }
    }
    if (first) {
        // Empty list item — still need newline.
        s.out << "\n";
    }
}

void EmitAdfListItem(const json& node, AdfWalkState& s) {
    AppendIndent(s.out, s.listIndent);
    bool taskItem = false;
    bool taskDone = false;
    if (node.contains("content") && node["content"].is_array() && !node["content"].empty()) {
        const auto& fc = node["content"][0];
        if (fc.is_object() && StringField(fc, "type") == "paragraph") {
            taskItem = MatchStoredTaskPrefix(ContentOf(fc), &taskDone);
        }
    }
    const int contentOffset = EmitListItemMarker(s, taskItem, taskDone);
    EmitListItemChildren(node, s, taskItem, contentOffset);
}

void EmitAdfMediaSingle(const json& node, AdfWalkState& s) {
    AppendIndent(s.out, s.listIndent);
    if (node.contains("content") && node["content"].is_array()) {
        for (const auto& ch : node["content"]) {
            if (StringField(ch, "type") == "media") {
                InlineMdOut o;
                EmitInlineText(ch, o);
                s.out << o.Finish();
            }
        }
    }
    s.out << "\n\n";
}

void EmitAdfTable(const json& node, AdfWalkState& s) { EmitMarkdownTable(node, s); }

void EmitAdfCodeBlock(const json& node, AdfWalkState& s) {
    std::string code;
    const json& content = ContentOf(node);
    if (content.is_array()) {
        for (const auto& c : content) {
            if (StringField(c, "type") == "text")
                code += StringField(c, "text");
        }
    }
    s.out << FencedCodeMarkdown(StringField(AttrsOf(node), "language"), code, s.listIndent);
}

void EmitAdfBlockquote(const json& node, AdfWalkState& s) {
    if (s.insideBlockquote) { // Jira has no quotes in quotes
        EmitAdfChildren(node, s);
        return;
    }
    const int indent = s.listIndent;
    std::ostringstream around;
    around.swap(s.out);
    s.insideBlockquote = true;
    s.listIndent = 0;
    EmitAdfChildren(node, s);
    s.listIndent = indent;
    s.insideBlockquote = false;
    around.swap(s.out);
    s.out << QuotedMarkdown(around.str(), indent, s.quoteIndentBudget) << "\n\n";
}

void EmitAdfRule(const json&, AdfWalkState& s) { s.out << "---\n\n"; }

void EmitAdfHardBreak(const json&, AdfWalkState& s) { s.out << "  \n"; }

void EmitAdfDoc(const json& node, AdfWalkState& s) { EmitAdfChildren(node, s); }

using AdfBlockEmitter = void (*)(const json&, AdfWalkState&);

const std::unordered_map<std::string, AdfBlockEmitter>& AdfBlockHandlers() {
    static const std::unordered_map<std::string, AdfBlockEmitter> m = {
        {"paragraph", EmitAdfParagraph},   {"heading", EmitAdfHeading},
        {"bulletList", EmitAdfBulletList}, {"orderedList", EmitAdfOrderedList},
        {"listItem", EmitAdfListItem},     {"mediaSingle", EmitAdfMediaSingle},
        {"table", EmitAdfTable},           {"codeBlock", EmitAdfCodeBlock},
        {"blockquote", EmitAdfBlockquote}, {"rule", EmitAdfRule},
        {"hardBreak", EmitAdfHardBreak},   {"doc", EmitAdfDoc},
    };
    return m;
}

void EmitAdfBlock(const json& node, AdfWalkState& s) {
    if (!node.is_object()) {
        return;
    }
    // Depth cap: every nested ADF node re-enters here (EmitAdfChildren / list /
    // table / blockquote handlers all funnel back through EmitAdfBlock), so one
    // guard at this chokepoint bounds the whole mutual recursion. A hostile
    // deeply-nested ADF tree (server-supplied) would otherwise overflow the C++
    // stack — Pillar 3. 256 matches json_safe::kDefaultMaxDepth.
    constexpr int kMaxAdfDepth = 256;
    if (s.depth > kMaxAdfDepth) {
        s.dropped.push_back("<depth-capped>");
        return;
    }
    ++s.depth;
    const std::string type = StringField(node, "type");
    const auto& handlers = AdfBlockHandlers();
    const auto it = handlers.find(type);
    if (it != handlers.end()) {
        it->second(node, s);
    } else {
        s.dropped.push_back(type.empty() ? std::string("<unknown>") : type);
    }
    --s.depth;
}

// HTML subset -> Markdown (state machine over a small tag allowlist)

const std::unordered_set<std::string>& HtmlAllowedTags() {
    static const std::unordered_set<std::string> tags = {
        "p",
        "br",
        "hr",
        "h1",
        "h2",
        "h3",
        "h4",
        "h5",
        "h6",
        "strong",
        "b",
        "em",
        "i",
        "s",
        "del",
        "u",
        "code",
        "pre",
        "ul",
        "ol",
        "li",
        "a",
        "blockquote",
        "div",
        "span", // soft-allowed:
                // stripped to
                // plain text
                // wrapping
        "table",
        "thead",
        "tbody",
        "tr",
        "th",
        "td",
        "img",
    };
    return tags;
}

// Decode the character references in HTML text or an attribute value into plain text: every numeric
// reference and every HTML5 named reference ending in ';' (md4c's grammar and table, shared with
// Markdown -> ADF). The caller escapes the result for Markdown, so nothing may stay encoded here.
// `&nbsp;` becomes a plain space so it does not reach the editor as an invisible character. A legacy
// reference without its ';' and an unknown name stay literal, as a browser shows them.
std::string DecodeHtmlEntities(const std::string& s) {
    if (s.find('&') == std::string::npos)
        return s;
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const std::size_t len = s[i] == '&' ? MdEntityReferenceLength(s, i) : 0;
        if (len == 0) {
            out += s[i];
            ++i;
            continue;
        }
        if (s.compare(i, len, "&nbsp;") == 0)
            out += ' ';
        else
            AppendDecodedMdEntity(out, s.data() + i, static_cast<MD_SIZE>(len));
        i += len;
    }
    return out;
}

struct HtmlTagToken {
    std::string name;          // lowercased tag name
    bool isClose = false;      // true for </tag>
    bool isSelfClosed = false; // true for <tag/>
    std::string href;          // populated for <a> opens
    std::string src;           // <img>
    std::string alt;           // <img>
    std::string language;      // <pre> / <code>: from class="language-..."
    int start = 1;             // <ol>
};

// The language of a `class` attribute value, as MarkdownToHtml and Plane write it ("language-cpp"), or "".
std::string LanguageOfHtmlClass(const std::string& classes) {
    static const std::string kPrefix = "language-";
    std::istringstream words(classes);
    std::string word;
    while (words >> word) {
        if (word.compare(0, kPrefix.size(), kPrefix) == 0)
            return word.substr(kPrefix.size());
    }
    return std::string();
}

// A positive number in an attribute (the `start` of an <ol>, a cell's span), or 1 when it is not one of at most 9
// digits, which is what Markdown can write.
int HtmlNumberOr1(const std::string& value) {
    if (value.empty() || value.size() > 9 || value.find_first_not_of("0123456789") != std::string::npos)
        return 1;
    return std::stoi(value);
}

// Consume one whitespace-delimited tag-name run (alnum + '-'), lowercased.
// Advances `pos` past the run and returns the collected name.
std::string ConsumeHtmlTagName(const std::string& html, size_t& pos) {
    std::string name;
    while (pos < html.size() && (std::isalnum(static_cast<unsigned char>(html[pos])) || html[pos] == '-')) {
        name += static_cast<char>(std::tolower(static_cast<unsigned char>(html[pos])));
        ++pos;
    }
    return name;
}

// Parse one `name[=value]` attribute starting at `pos`. `pos` must point at a
// non-space, non-'/' attribute-name char. Fills `attrName` (lowercased) and
// `attrValue` (raw, undecoded) and advances `pos` past the attribute.
void ParseOneHtmlAttribute(const std::string& html, size_t& pos, std::string& attrName, std::string& attrValue) {
    while (pos < html.size() && !std::isspace(static_cast<unsigned char>(html[pos])) && html[pos] != '=' &&
           html[pos] != '>' && html[pos] != '/') {
        attrName += static_cast<char>(std::tolower(static_cast<unsigned char>(html[pos])));
        ++pos;
    }
    if (pos < html.size() && html[pos] == '=') {
        ++pos;
        if (pos < html.size() && (html[pos] == '"' || html[pos] == '\'')) {
            const char quote = html[pos++];
            while (pos < html.size() && html[pos] != quote) {
                attrValue += html[pos++];
            }
            if (pos < html.size())
                ++pos;
        } else {
            while (pos < html.size() && !std::isspace(static_cast<unsigned char>(html[pos])) && html[pos] != '>' &&
                   html[pos] != '/') {
                attrValue += html[pos++];
            }
        }
    }
}

// Skip a comment / declaration / processing instruction (`<!...>` or `<?...>`).
// `pos` points just past '<'. Returns true if a (skipped) token was consumed.
bool ParseHtmlBangOrPi(const std::string& html, size_t& pos, HtmlTagToken& outTok) {
    const size_t end = html.find('>', pos);
    if (end == std::string::npos) {
        pos = html.size();
        return false;
    }
    pos = end + 1;
    outTok = HtmlTagToken{};
    outTok.name = "!ignored";
    return true;
}

// Apply one parsed attribute to the token, decoding entities for the subset we
// care about: anchor href, image src and alt, code language and list start.
void ApplyHtmlAttribute(const std::string& attrName, const std::string& attrValue, HtmlTagToken& outTok) {
    if (attrName == "href" && outTok.name == "a") {
        outTok.href = DecodeHtmlEntities(attrValue);
    }
    if (attrName == "src" && outTok.name == "img") {
        outTok.src = DecodeHtmlEntities(attrValue);
    }
    if (attrName == "alt" && outTok.name == "img") {
        outTok.alt = DecodeHtmlEntities(attrValue);
    }
    if (attrName == "class" && (outTok.name == "code" || outTok.name == "pre")) {
        outTok.language = LanguageOfHtmlClass(DecodeHtmlEntities(attrValue));
    }
    if (attrName == "start" && outTok.name == "ol") {
        outTok.start = HtmlNumberOr1(attrValue);
    }
}

bool ParseHtmlTag(const std::string& html, size_t& pos, HtmlTagToken& outTok, std::vector<std::string>& lost) {
    // pos points at '<'; returns true if a tag was consumed; advances pos past '>'.
    if (pos >= html.size() || html[pos] != '<')
        return false;
    const size_t start = pos;
    ++pos;
    if (pos >= html.size()) {
        pos = start;
        return false;
    }
    if (html[pos] == '!' || html[pos] == '?') {
        return ParseHtmlBangOrPi(html, pos, outTok);
    }

    if (html[pos] == '/') {
        outTok.isClose = true;
        ++pos;
    }

    std::string name = ConsumeHtmlTagName(html, pos);
    if (name.empty()) {
        pos = start;
        return false;
    }
    outTok.name = name;

    while (pos < html.size() && html[pos] != '>') {
        if (html[pos] == '/') {
            outTok.isSelfClosed = true;
            ++pos;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(html[pos]))) {
            ++pos;
            continue;
        }
        std::string attrName;
        std::string attrValue;
        ParseOneHtmlAttribute(html, pos, attrName, attrValue);
        ApplyHtmlAttribute(attrName, attrValue, outTok);
        // An attribute never trips the fallback, only an unknown tag does: Plane writes many that change nothing.
        // One that sets formatting is reported instead.
        CollectLostHtmlAttribute(outTok.name, attrName, attrValue, lost);
    }
    if (pos < html.size() && html[pos] == '>')
        ++pos;
    return true;
}

// Table-driven HTML→Markdown tag dispatch. `HtmlToMarkdown` is a thin parse
// loop that, per tag, looks up a handler in one of two dispatch tables
// (`HtmlOpenHandlers` / `HtmlCloseHandlers`) keyed by tag name and invokes it
// against a shared `HtmlMdCtx`. Every handler renders exactly the bytes the
// original if-else branch emitted — output is byte-for-byte identical (pinned
// by tests/Core/MarkdownConvert.test.cpp).

// One open element on the parse stack.
struct HtmlMdFrame {
    std::string tag;
    int olCounter = 0;        // <ol> running index; reused on <a> frames as a 1-based linkHrefs index.
    int listIndent = 0;       // ul / ol: where its markers start; li: where the text after its marker starts
    bool markedQuote = false; // a <blockquote> whose text stands between kQuoteOpen and kQuoteClose
};

// Where a quote starts and ends in the output, until HtmlFinishQuotes writes its lines. No UTF-8 text has these bytes.
// In HTML that has them, quotes are not marked.
const char kQuoteOpen = '\xFE';
const char kQuoteClose = '\xFF';

// All mutable state the tag handlers share. The former in-function lambdas
// (`tail`, `flushBuffer`, `appendPipeTable`) are now methods so their branches
// live outside the parse loop's body.
struct HtmlMdCtx {
    std::ostringstream out;
    std::string buffer;
    std::vector<std::string*> outPtrStack;
    std::vector<HtmlMdFrame> stack;
    // Href stack for <a> tags. A plain per-call member (never static): a mid-parse exception must
    // not leave stale state that corrupts the next call. Open/close handlers index into it via
    // HtmlMdFrame::olCounter.
    std::vector<std::string> linkHrefs;
    std::vector<std::vector<std::string>> tableRows;
    std::string cellAcc;
    std::size_t itemTextStart = 0; ///< size of the sink right after the last item's marker; 0 = no item yet
    std::size_t codeStart = 0;     ///< size of the sink right after the open <code>'s backtick; 0 = none
    std::size_t cellBreakEnd = 0;  ///< size of cellAcc when it was last seen to end in a paragraph break; 0 = never
    // The text and the language of the open <pre>.
    std::string preAcc;
    std::string preLanguage;
    int tableNest = 0;
    bool fellBack = false;
    std::vector<std::string> lostFormatting; ///< each kind once
    // Decoded text not yet written to the current sink. It is held until the next markup so a run split
    // by tags that emit nothing (span, u, unknown tags) is escaped as one: an entity reference split
    // across two chunks would otherwise re-form in the joined Markdown. Code and pre text stay verbatim,
    // since md4c reads no entity reference or escape there.
    std::string pendingText;
    bool pendingVerbatim = false;
    bool linkCloses = false;       ///< the pending text ends the text of its link
    bool markQuotes = true;        ///< the HTML has neither kQuoteOpen nor kQuoteClose
    std::vector<int> quoteIndents; ///< the list indent of each marked quote, in order

    HtmlMdCtx() { outPtrStack.push_back(&buffer); }

    void appendText(const std::string& decoded, bool verbatim) {
        if (pendingVerbatim != verbatim)
            flushText();
        pendingText += decoded;
        pendingVerbatim = verbatim;
    }

    void flushText() {
        if (pendingText.empty())
            return;
        std::string& sink = *outPtrStack.back();
        if (!pendingVerbatim)
            pendingText = KeepBackslashes(pendingText, !linkHrefs.empty(), EndsWithScheme(sink));
        if (!pendingVerbatim && !linkHrefs.empty())
            pendingText = LinkText(pendingText, !linkCloses);
        if (!pendingVerbatim && !inCell()) {
            // The start of the text counts as a line start: tags that are written before it can hide that it is one.
            pendingText = EscapedFences(pendingText, /*keepWhole=*/false);
            if (pendingText[0] == '~' && !sink.empty() && sink.back() == '~')
                pendingText.insert(0, 1, '\\'); // it would make a fence with the mark of struck text
        }
        if (pendingVerbatim) {
            sink += pendingText;
        } else if (inCell()) {
            std::string escaped;
            AppendMdTextEscapingEntities(escaped, pendingText);
            sink += EscapedForCell(escaped);
        } else if (pendingText.find("]:") != std::string::npos) {
            std::string escaped;
            AppendMdTextEscapingEntities(escaped, pendingText);
            if (codeStart == 0)
                AppendEscapingDefinitions(sink, escaped);
            else // wrongly nested tags: the text after codeStart must stay where it is
                sink += EscapedDefinitions(escaped, false);
        } else {
            AppendMdTextEscapingEntities(sink, pendingText);
        }
        pendingText.clear();
    }

    bool inCell() const { return outPtrStack.back() == &cellAcc; }
    bool inPre() const { return outPtrStack.back() == &preAcc; }

    // Where the text of the innermost open list item starts, 0 outside a list. The lines of a quote start at 0 again.
    int itemIndent() const {
        const auto it = std::find_if(stack.rbegin(), stack.rend(),
                                     [](const HtmlMdFrame& f) { return f.tag == "li" || f.markedQuote; });
        return it != stack.rend() && !it->markedQuote ? it->listIndent : 0;
    }

    // Where the markers of a list opened now start: inside the open item, or, for a list placed right inside another
    // list, inside that list's last item, as browsers show it.
    int nestedListIndent() const {
        const auto it = std::find_if(stack.rbegin(), stack.rend(), [](const HtmlMdFrame& f) {
            return f.tag == "li" || f.tag == "ul" || f.tag == "ol" || f.markedQuote;
        });
        if (it == stack.rend() || it->markedQuote)
            return 0;
        if (it->tag == "li")
            return it->listIndent;
        const std::size_t marker =
            it->tag == "ol" ? std::to_string((std::max)(it->olCounter, 1)).size() + 2 : std::size_t{2};
        return (std::min)(it->listIndent + static_cast<int>(marker), kMaxListIndentSpaces);
    }

    // Whether nothing but a few blanks follows the marker of the last item in `sink`. Longer blanks are not read: many
    // tags after a long run of them would each read it again.
    bool atItemStart(const std::string& sink) const {
        const std::size_t kMostBlanks = 8;
        return itemTextStart != 0 && sink.size() >= itemTextStart && sink.size() - itemTextStart <= kMostBlanks &&
               sink.find_first_not_of(" \t\r\n", itemTextStart) == std::string::npos;
    }

    // Before a block: on a new line inside a list item, indent it to stay in the item.
    void indentBlockInItem() {
        std::string& sink = tail();
        const int indent = itemIndent();
        if (indent > 0 && (sink.empty() || sink.back() == '\n'))
            sink.append(static_cast<std::size_t>(indent), ' ');
    }

    // Ends the paragraph in the open cell, unless it has no text yet.
    void endCellParagraph() {
        std::string& sink = tail();
        while (!sink.empty() && std::isspace(static_cast<unsigned char>(sink.back())))
            sink.pop_back();
        if (sink.size() < codeStart)
            codeStart = 0;
        // Looking for the break reads every backslash before it, so an unchanged cell is not looked at again.
        if (sink.empty() || sink.size() == cellBreakEnd)
            return;
        if (!MarkdownTableCell::EndsWithParagraphBreak(sink))
            MarkdownTableCell::AppendBreak(sink, /*inParagraph=*/false);
        cellBreakEnd = sink.size();
    }

    // The current sink, for markup: pending text is written first.
    std::string& tail() {
        flushText();
        return *outPtrStack.back();
    }

    // The same for markup inside a line, which a backslash at the end of the pending text would escape.
    std::string& inlineTail() {
        if (!pendingVerbatim)
            KeepTrailingBackslashes(pendingText);
        return tail();
    }

    bool insideCode() const {
        return std::any_of(stack.begin(), stack.end(),
                           [](const HtmlMdFrame& f) { return f.tag == "code" || f.tag == "pre"; });
    }

    void flushBuffer(bool addBlankLine) {
        std::string& tref = tail();
        if (outPtrStack.size() == 1) {
            if (!tref.empty()) {
                out << tref;
                tref.clear();
                itemTextStart = 0; // a position in the text just written out
                codeStart = 0;
            }
            if (addBlankLine)
                out << "\n\n";
        } else {
            if (addBlankLine)
                tref += "\n\n";
        }
    }

    void appendPipeTable(const std::vector<std::vector<std::string>>& rows) {
        if (rows.empty())
            return;
        AppendPipeTableRows(out, rows);
    }
};

std::string HtmlInlineOpenMd(const std::string& t) {
    if (t == "strong" || t == "b")
        return "**";
    if (t == "em" || t == "i")
        return "*";
    if (t == "s" || t == "del")
        return "~~";
    if (t == "code")
        return "`";
    // <u>: Markdown has no underline; pass through plain.
    return "";
}

using HtmlTagHandler = void (*)(HtmlMdCtx&, const HtmlTagToken&);

// Open-tag handlers.

void HtmlOpenTable(HtmlMdCtx& c, const HtmlTagToken&) {
    if (c.tableNest > 0) {
        c.fellBack = true;
        return;
    }
    ++c.tableNest;
    c.flushBuffer(true);
    c.tableRows.clear();
    c.stack.push_back({"table", 0, 0});
}

void HtmlOpenTableSection(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({tok.name, 0, 0}); // thead / tbody
}

void HtmlOpenTr(HtmlMdCtx& c, const HtmlTagToken&) {
    c.tableRows.emplace_back();
    c.stack.push_back({"tr", 0, 0});
}

void HtmlOpenCell(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.flushText();
    if (tok.name == "th" && c.tableRows.size() > 1)
        AddLostFormatting(c.lostFormatting, "headerCells");
    c.cellAcc.clear();
    c.cellBreakEnd = 0;
    c.outPtrStack.push_back(&c.cellAcc);
    c.codeStart = 0;                     // a position in the sink around the table
    c.stack.push_back({tok.name, 0, 0}); // td / th
}

void HtmlOpenBlock(HtmlMdCtx& c, const HtmlTagToken& tok) {
    if (c.inCell())
        c.endCellParagraph(); // what came before this block
    else
        c.indentBlockInItem();
    c.stack.push_back({tok.name, 0, 0}); // p / div
}

void HtmlOpenHeading(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({tok.name, 0, 0});
    const int level = tok.name[1] - '0';
    for (int i = 0; i < level; ++i)
        c.tail() += '#';
    c.tail() += ' ';
}

void HtmlOpenList(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({tok.name, tok.start - 1, c.nestedListIndent()}); // ul / ol
    // A list that does not start at 1 needs a blank line after text, or Markdown reads it as more of the text. Right
    // after an item's marker it must not have one: the blank line would end the item.
    std::string& sink = c.tail();
    const bool afterText = tok.name == "ol" && tok.start != 1 && !c.atItemStart(sink);
    sink += afterText ? "\n\n" : "\n";
}

void HtmlOpenLi(HtmlMdCtx& c, const HtmlTagToken&) {
    const auto list = std::find_if(c.stack.rbegin(), c.stack.rend(),
                                   [](const HtmlMdFrame& f) { return f.tag == "ol" || f.tag == "ul"; });
    int indent = 0;
    std::string marker = "- ";
    if (list != c.stack.rend()) {
        indent = list->listIndent;
        if (list->tag == "ol")
            marker = std::to_string(++list->olCounter) + ". ";
    }
    std::string& sink = c.tail();
    sink.append(static_cast<std::size_t>(indent), ' ');
    sink += marker;
    c.itemTextStart = sink.size();
    c.stack.push_back({"li", 0, (std::min)(indent + static_cast<int>(marker.size()), kMaxListIndentSpaces)});
}

// Whether a quote opened now can be marked: only blocks are around it, and it is not in a table.
bool HtmlCanMarkQuote(const HtmlMdCtx& c) {
    static const std::unordered_set<std::string> kBlocks = {"p", "div", "ul", "ol", "li", "blockquote", "span", "u"};
    return c.markQuotes && c.outPtrStack.size() == 1 &&
           std::all_of(c.stack.begin(), c.stack.end(),
                       [](const HtmlMdFrame& f) { return kBlocks.count(f.tag) != 0; }) &&
           std::count_if(c.stack.begin(), c.stack.end(), [](const HtmlMdFrame& f) { return f.markedQuote; }) <
               kMaxQuoteDepth;
}

void HtmlOpenBlockquote(HtmlMdCtx& c, const HtmlTagToken&) {
    const bool marked = HtmlCanMarkQuote(c);
    if (marked) {
        std::string& sink = c.tail();
        const std::size_t text = sink.find_last_not_of(" \t");
        const std::size_t lineStart = text == std::string::npos ? 0 : text + 1;
        int indent = c.itemIndent();
        if (text != std::string::npos && sink[text] != '\n' && !c.atItemStart(sink))
            sink += '\n';    // a quote starts on its own line
        else if (indent > 0) // blanks of the HTML can have moved the item as well
            indent = (std::max)(indent, static_cast<int>((std::min)(sink.size() - lineStart,
                                                                    static_cast<std::size_t>(kMaxListIndentSpaces))));
        c.quoteIndents.push_back(indent);
    } else {
        c.indentBlockInItem();
    }
    c.stack.push_back({"blockquote", 0, 0});
    c.stack.back().markedQuote = marked;
    if (marked)
        (c.tail() += kQuoteOpen) += '\n';
    else
        c.tail() += "> ";
}

// The code is collected first: how long its fence must be depends on it.
void HtmlOpenPre(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.flushText();
    c.stack.push_back({"pre", 0, 0});
    c.preAcc.clear();
    c.preLanguage = tok.language;
    c.outPtrStack.push_back(&c.preAcc);
}

// <u> emits nothing, so it leaves the pending text run open.
void AppendHtmlInlineMark(HtmlMdCtx& c, const std::string& tag) {
    const std::string md = HtmlInlineOpenMd(tag);
    if (md.empty())
        return;
    const bool afterTilde = md == "~~" && !c.pendingVerbatim && c.codeStart == 0 && !c.pendingText.empty() &&
                            c.pendingText.back() == '~' && !c.inCell();
    std::string& sink = c.inlineTail();
    if (afterTilde && MarkdownTableCell::BackslashesBefore(sink, sink.size() - 1) % 2 == 0)
        sink.insert(sink.size() - 1, 1, '\\'); // as in flushText, with the text first
    sink += md;
}

void HtmlOpenInlineMark(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({tok.name, 0, 0});
    if (tok.name == "u")
        AddLostFormatting(c.lostFormatting, "underline");
    AppendHtmlInlineMark(c, tok.name);
    if (tok.name == "code")
        c.codeStart = c.tail().size();
}

void HtmlOpenAnchor(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.stack.push_back({"a", 0, 0});
    const std::string destination = MdLinkDestination(tok.href);
    if (destination.empty() && !tok.href.empty()) { // only the text is kept
        AddLostFormatting(c.lostFormatting, "link");
        return;
    }
    std::string& sink = c.inlineTail();
    EscapeBangAtEnd(sink);
    sink += '[';
    c.linkHrefs.push_back('(' + destination + ')');
    c.stack.back().olCounter = static_cast<int>(c.linkHrefs.size());
}

void HtmlOpenSpan(HtmlMdCtx& c, const HtmlTagToken&) { c.stack.push_back({"span", 0, 0}); }

// Void-tag handlers (br / hr / img).

void HtmlVoidBr(HtmlMdCtx& c, const HtmlTagToken&) {
    if (c.inCell())
        MarkdownTableCell::AppendBreak(c.tail(), /*inParagraph=*/true);
    else
        c.tail() += "  \n";
}

void HtmlVoidHr(HtmlMdCtx& c, const HtmlTagToken&) {
    std::string& sink = c.tail();
    if (!sink.empty() && sink.back() != '\n')
        sink += '\n'; // right under text, the line would make it a heading
    sink += "\n---\n\n";
}

void HtmlVoidImg(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.inlineTail() += "![" + EscapeMdImageAlt(tok.alt) + "](" + MdDestination(tok.src) + ")";
}

// Close-tag handlers: pop the matching open frame off the stack (shared
// `HtmlCloseGenericPop`), then emit the per-tag suffix. The td/th and table
// close paths run extra table-accumulation logic before the generic pop.

// Pops back to and including the nearest frame whose tag == t. Returns the
// popped <a> frame's href (empty otherwise) so the anchor handler can close
// the `](href)` syntax.
std::string HtmlCloseGenericPop(HtmlMdCtx& c, const std::string& t) {
    std::string poppedLinkHref;
    const auto itClose =
        std::find_if(c.stack.rbegin(), c.stack.rend(), [&](const HtmlMdFrame& fr) { return fr.tag == t; });
    if (itClose != c.stack.rend()) {
        auto it = itClose;
        if (t == "a" && it->olCounter > 0) {
            const size_t idx = static_cast<size_t>(it->olCounter) - 1;
            if (idx < c.linkHrefs.size()) {
                poppedLinkHref = c.linkHrefs[idx];
            }
            if (idx + 1 == c.linkHrefs.size())
                c.linkHrefs.pop_back();
        }
        const size_t targetIdx = std::distance(it, c.stack.rend()) - 1;
        while (c.stack.size() > targetIdx) {
            // In a cell that is still open the mark would be a part of the cell; the quote then ends with the document.
            if (c.stack.back().markedQuote && c.outPtrStack.size() == 1)
                (c.tail() += kQuoteClose) += "\n\n";
            c.stack.pop_back();
        }
    }
    return poppedLinkHref;
}

void HtmlCloseCell(HtmlMdCtx& c, const HtmlTagToken& tok) {
    c.flushText();
    if (c.outPtrStack.size() > 1 && c.outPtrStack.back() == &c.cellAcc) {
        c.endCellParagraph();
        std::string finished = std::move(c.cellAcc);
        c.codeStart = 0;
        c.cellAcc.clear();
        if (MarkdownTableCell::EndsWithParagraphBreak(finished))
            finished.resize(finished.size() - 4); // it only ends the last paragraph
        std::replace_if(finished.begin(), finished.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
        finished.erase(0, finished.find_first_not_of(' '));
        c.outPtrStack.pop_back();
        if (!c.tableRows.empty()) {
            c.tableRows.back().push_back(std::move(finished));
        }
    }
    HtmlCloseGenericPop(c, tok.name); // td / th
}

void HtmlCloseTable(HtmlMdCtx& c, const HtmlTagToken&) {
    c.appendPipeTable(c.tableRows);
    c.tableRows.clear();
    if (c.tableNest > 0)
        --c.tableNest;
    HtmlCloseGenericPop(c, "table");
}

void HtmlCloseBlock(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlCloseGenericPop(c, tok.name); // p / div / h1-h6 / blockquote all emit "\n\n"
    if (c.inCell())
        c.endCellParagraph();
    else
        c.tail() += "\n\n";
}

void HtmlCloseLi(HtmlMdCtx& c, const HtmlTagToken&) {
    HtmlCloseGenericPop(c, "li");
    c.tail() += "\n";
}

void HtmlCloseList(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlCloseGenericPop(c, tok.name); // ul / ol
    c.flushBuffer(true);
}

void HtmlClosePre(HtmlMdCtx& c, const HtmlTagToken&) {
    c.flushText();
    HtmlCloseGenericPop(c, "pre");
    if (!c.inPre())
        return; // a </pre> without its <pre>
    c.outPtrStack.pop_back();
    const int indent = c.itemIndent();
    std::string& sink = c.tail();
    if (!sink.empty() && sink.back() != '\n' && !c.atItemStart(sink) && MayEndInTable(sink))
        sink += '\n';
    sink += '\n';
    sink += FencedCodeMarkdown(c.preLanguage, c.preAcc, indent);
    c.preAcc.clear();
}

// A tag inside <pre>. A code block holds plain text only, so nothing is written for the marks and wrappers that carry
// no text of their own; anything else is content Markdown cannot keep there.
void HtmlTagInsidePre(HtmlMdCtx& c, const HtmlTagToken& tok) {
    static const std::unordered_set<std::string> kPlain = {"code", "span", "strong", "b", "em", "i", "s", "del", "u"};
    if (tok.name == "br") {
        c.tail() += '\n';
    } else if (tok.name == "code" && !tok.isClose && !tok.language.empty()) {
        c.preLanguage = tok.language;
    } else if (kPlain.count(tok.name) == 0) {
        c.fellBack = true;
    }
}

// The blocks one line of a pipe table cannot hold: the caller keeps the HTML instead.
bool HtmlBlockTooBigForCell(const std::string& tag) {
    static const std::unordered_set<std::string> kBlocks = {"ul", "ol", "li", "pre", "blockquote", "hr",
                                                            "h1", "h2", "h3", "h4",  "h5",         "h6"};
    return kBlocks.count(tag) != 0;
}

void HtmlCloseInlineMark(HtmlMdCtx& c, const HtmlTagToken& tok) {
    HtmlCloseGenericPop(c, tok.name);
    if (tok.name == "code" && c.codeStart != 0) {
        std::string& sink = c.tail();
        const std::size_t start = c.codeStart;
        c.codeStart = 0;
        if (sink.size() > start && sink.find_first_of("`\n", start) != std::string::npos) {
            const std::string code = sink.substr(start);
            sink.replace(start - 1, std::string::npos, CodeSpanMarkdown(code));
            return;
        }
        if (sink.size() == start) { // empty code would be two backticks of text
            sink.pop_back();
            return;
        }
    }
    AppendHtmlInlineMark(c, tok.name);
}

void HtmlCloseAnchor(HtmlMdCtx& c, const HtmlTagToken&) {
    c.linkCloses = true;
    c.inlineTail(); // while the link still counts as open
    c.linkCloses = false;
    const std::string destination = HtmlCloseGenericPop(c, "a");
    if (destination.empty())
        return; // its `[` was not written
    c.tail() += "]";
    c.tail() += destination;
}

// Pop-only close (thead / tbody / tr / span) — no suffix emitted.
void HtmlClosePopOnly(HtmlMdCtx& c, const HtmlTagToken& tok) { HtmlCloseGenericPop(c, tok.name); }

// Dispatch tables: tag name → handler.

const std::unordered_map<std::string, HtmlTagHandler>& HtmlOpenHandlers() {
    static const std::unordered_map<std::string, HtmlTagHandler> m = {
        {"table", HtmlOpenTable},
        {"thead", HtmlOpenTableSection},
        {"tbody", HtmlOpenTableSection},
        {"tr", HtmlOpenTr},
        {"td", HtmlOpenCell},
        {"th", HtmlOpenCell},
        {"p", HtmlOpenBlock},
        {"div", HtmlOpenBlock},
        {"h1", HtmlOpenHeading},
        {"h2", HtmlOpenHeading},
        {"h3", HtmlOpenHeading},
        {"h4", HtmlOpenHeading},
        {"h5", HtmlOpenHeading},
        {"h6", HtmlOpenHeading},
        {"ul", HtmlOpenList},
        {"ol", HtmlOpenList},
        {"li", HtmlOpenLi},
        {"blockquote", HtmlOpenBlockquote},
        {"pre", HtmlOpenPre},
        {"strong", HtmlOpenInlineMark},
        {"b", HtmlOpenInlineMark},
        {"em", HtmlOpenInlineMark},
        {"i", HtmlOpenInlineMark},
        {"s", HtmlOpenInlineMark},
        {"del", HtmlOpenInlineMark},
        {"u", HtmlOpenInlineMark},
        {"code", HtmlOpenInlineMark},
        {"a", HtmlOpenAnchor},
        {"span", HtmlOpenSpan},
        {"br", HtmlVoidBr},
        {"hr", HtmlVoidHr},
        {"img", HtmlVoidImg},
    };
    return m;
}

const std::unordered_map<std::string, HtmlTagHandler>& HtmlCloseHandlers() {
    static const std::unordered_map<std::string, HtmlTagHandler> m = {
        {"td", HtmlCloseCell},        {"th", HtmlCloseCell},           {"table", HtmlCloseTable},
        {"p", HtmlCloseBlock},        {"div", HtmlCloseBlock},         {"h1", HtmlCloseBlock},
        {"h2", HtmlCloseBlock},       {"h3", HtmlCloseBlock},          {"h4", HtmlCloseBlock},
        {"h5", HtmlCloseBlock},       {"h6", HtmlCloseBlock},          {"blockquote", HtmlCloseBlock},
        {"li", HtmlCloseLi},          {"ul", HtmlCloseList},           {"ol", HtmlCloseList},
        {"pre", HtmlClosePre},        {"strong", HtmlCloseInlineMark}, {"b", HtmlCloseInlineMark},
        {"em", HtmlCloseInlineMark},  {"i", HtmlCloseInlineMark},      {"s", HtmlCloseInlineMark},
        {"del", HtmlCloseInlineMark}, {"u", HtmlCloseInlineMark},      {"code", HtmlCloseInlineMark},
        {"a", HtmlCloseAnchor},       {"thead", HtmlClosePopOnly},     {"tbody", HtmlClosePopOnly},
        {"tr", HtmlClosePopOnly},     {"span", HtmlClosePopOnly},
    };
    return m;
}

// The length of the backtick fence that starts the line at `pos` (after its indent), or 0.
size_t BacktickFenceLength(const std::string& text, size_t pos) {
    const size_t start = text.find_first_not_of(' ', pos);
    if (start == std::string::npos || text[start] != '`')
        return 0;
    const size_t end = (std::min)(text.find_first_not_of('`', start), text.size());
    return end - start >= 3 ? end - start : 0;
}

// Collapse runs of 3+ newlines down to 2 (paragraph break), except inside a fenced code block.
std::string HtmlCollapseNewlines(const std::string& result) {
    std::string collapsed;
    collapsed.reserve(result.size());
    int newlineRun = 0;
    size_t openFence = 0;
    for (size_t i = 0; i < result.size(); ++i) {
        const char ch = result[i];
        if (ch != '\n' && (i == 0 || result[i - 1] == '\n')) {
            const size_t fence = BacktickFenceLength(result, i);
            if (openFence == 0)
                openFence = fence;
            else if (fence >= openFence)
                openFence = 0; // the code has no run as long as its fence
        }
        if (ch == '\n') {
            ++newlineRun;
            if (newlineRun <= 2 || openFence != 0)
                collapsed += ch;
        } else {
            newlineRun = 0;
            collapsed += ch;
        }
    }
    return collapsed;
}

// Whether the first text of `quote`, after its signs and list markers, is the fence of a code block.
bool QuoteStartsWithCode(const std::string& quote) {
    const std::size_t first = quote.find_first_not_of("> -.0123456789");
    return first != std::string::npos && quote.compare(first, 3, "```") == 0;
}

// `md` with the text between the marks of each quote written as a quote, and long runs of newlines collapsed. A quote
// that is still open ends with the text.
std::string HtmlFinishQuotes(const std::string& md, const std::vector<int>& indents) {
    if (indents.empty())
        return HtmlCollapseNewlines(md);
    const char marks[] = {kQuoteOpen, kQuoteClose, '\0'};
    std::vector<std::string> open(1);
    std::vector<int> openIndents;
    std::size_t opened = 0;
    std::size_t indentBudget = kMaxCodeIndentBytes;
    const auto closeQuote = [&]() {
        const int indent = openIndents.back();
        const std::string quote = QuotedMarkdown(HtmlCollapseNewlines(open.back()), indent, indentBudget);
        open.pop_back();
        openIndents.pop_back();
        std::string& around = open.back();
        const std::size_t text = around.find_last_not_of(" \t");
        around.resize(text == std::string::npos ? 0 : text + 1); // the quote has its own indent
        if (!around.empty() && around.back() != '\n') {
            // After the marker of a list item. At the most indent, or without one, the lines of the quote stand left of
            // the text after the marker. Code that comes first needs its own line as well: md4c can read the marker's
            // line as text of the line above, or end the code after one line, and the text of the code is live then.
            if (quote[0] == ' ' && indent < kMaxListIndentSpaces && !QuoteStartsWithCode(quote)) {
                around += ' ';
                around.append(quote, static_cast<std::size_t>(indent), std::string::npos);
                return;
            }
            // Right under text, a `-` alone on its line would make that text a heading.
            const std::size_t lineStart = around.rfind('\n') + 1;
            if (lineStart > 1 && around[lineStart - 2] != '\n')
                around.insert(lineStart, 1, '\n');
            around += '\n';
        }
        around += quote;
    };
    std::size_t pos = 0;
    while (pos < md.size()) {
        const std::size_t mark = (std::min)(md.find_first_of(marks, pos), md.size());
        open.back().append(md, pos, mark - pos);
        pos = mark + 1;
        if (mark == md.size())
            break;
        if (md[mark] == kQuoteOpen && opened < indents.size()) {
            open.emplace_back();
            openIndents.push_back(indents[opened++]);
        } else if (md[mark] == kQuoteClose && !openIndents.empty()) {
            closeQuote();
        }
    }
    while (!openIndents.empty())
        closeQuote();
    return HtmlCollapseNewlines(open.back());
}

std::string HtmlToMarkdown(const std::string& html, bool* outFellBack, std::vector<std::string>* outLostFormatting) {
    HtmlMdCtx c;
    c.markQuotes = html.find(kQuoteOpen) == std::string::npos && html.find(kQuoteClose) == std::string::npos;
    const auto& allowed = HtmlAllowedTags();
    const auto& openHandlers = HtmlOpenHandlers();
    const auto& closeHandlers = HtmlCloseHandlers();

    size_t pos = 0;
    while (pos < html.size()) {
        if (html[pos] != '<') {
            const size_t lt = html.find('<', pos);
            const size_t end = (lt == std::string::npos) ? html.size() : lt;
            c.appendText(DecodeHtmlEntities(html.substr(pos, end - pos)), c.insideCode());
            pos = end;
            continue;
        }

        HtmlTagToken tok;
        const size_t before = pos;
        if (!ParseHtmlTag(html, pos, tok, c.lostFormatting)) {
            c.tail() += html[before];
            pos = before + 1;
            continue;
        }
        if (tok.name == "!ignored")
            continue;

        // Unknown tag → trip the fallback flag and suppress markup (text inside still emits).
        if (allowed.find(tok.name) == allowed.end()) {
            c.fellBack = true;
            continue;
        }

        if (c.inPre() && !(tok.isClose && tok.name == "pre")) {
            HtmlTagInsidePre(c, tok);
            continue;
        }
        if (c.inCell() && HtmlBlockTooBigForCell(tok.name))
            c.fellBack = true;

        if (tok.isClose) {
            const auto it = closeHandlers.find(tok.name);
            if (it != closeHandlers.end())
                it->second(c, tok);
            continue;
        }

        // Nesting no real ticket has: stop opening elements (their text still comes through) and let
        // the caller fall back, so the open-element stack and everything that scans it stay small.
        if (c.stack.size() >= kMaxHtmlOpenElements) {
            c.fellBack = true;
            continue;
        }
        const auto it = openHandlers.find(tok.name);
        if (it != openHandlers.end())
            it->second(c, tok);
    }

    // Malformed HTML (e.g. unclosed <td>) can leave a nested text sink active — merge back and
    // flag fallback so callers can prefer raw-mode. Pending text belongs to the innermost sink.
    c.flushText();
    while (c.outPtrStack.size() > 1) {
        c.fellBack = true;
        std::string orphan = std::move(*c.outPtrStack.back());
        c.outPtrStack.pop_back();
        c.tail() += orphan;
    }
    // If the document ended mid-table (missing </table>), appendPipeTable never fired on the
    // </table> close path and the accumulated rows would be lost. Flush them here so the
    // partial table at least renders as best-effort pipe-table output before the fallback flag
    // routes the caller to raw mode.
    if (!c.tableRows.empty()) {
        c.fellBack = true;
        c.appendPipeTable(c.tableRows);
        c.tableRows.clear();
    }

    c.flushBuffer(false);
    if (outFellBack)
        *outFellBack = c.fellBack;
    if (outLostFormatting)
        *outLostFormatting = std::move(c.lostFormatting);
    return HtmlFinishQuotes(c.out.str(), c.quoteIndents);
}

} // namespace md_detail
} // namespace MarkdownConvert
