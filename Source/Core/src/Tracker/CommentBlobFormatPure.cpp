#include "Tracker/CommentBlobFormatPure.h"

#include "Json/BoundedJsonParse.h"
#include "StringUtil.h"
#include "Tracker/CommentHtmlPure.h"
#include "Tracker/TrackerFieldValueParser.h" // JsonIdToString, JsonGetStringIfString

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <limits>
#include <utility>

// See header. This TU is deliberately Logger.h-free / I/O-free so the doctest
// rig links it bare (the GitHubIssueSearchMapping purity precedent); the thread
// parser reuses the shared JSON field readers of TrackerFieldValueParser.cpp,
// which every target linking this TU already links.

namespace smatchet {
namespace tracker {

namespace {

// Unix epoch seconds → "YYYY-MM-DD" (UTC calendar day). Empty on a non-positive
// epoch (unknown/unparsed timestamp) or a gmtime/strftime failure — the tooltip
// header degrades to "[Author] " rather than showing a bogus 1970 date.
std::string EpochSecToUtcDate(std::int64_t epochSec) {
    if (epochSec <= 0) {
        return std::string();
    }
    const std::time_t t = static_cast<std::time_t>(epochSec);
    // clang-format off
    // SMATCHET_DEVIATION(rule=duplication; reason=the portable gmtime_s/gmtime_r + strftime idiom also appears in SmatchetUserInfoUi.cpp (a Ui TU) — factoring a shared helper would couple this pure Tracker TU to Ui or grow a new cross-subsystem header for 12 lines of libc boilerplate, the exact coupling the DRY pillar marks CRITICAL; owner=orchestrator; revisit=when a shared pure time-format TU exists)
    // clang-format on
    std::tm tmv = {};
#if defined(_WIN32)
    if (gmtime_s(&tmv, &t) != 0) {
        return std::string();
    }
#else
    if (gmtime_r(&t, &tmv) == nullptr) {
        return std::string();
    }
#endif
    char buf[16] = {};
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tmv) == 0) {
        return std::string();
    }
    return std::string(buf);
}

bool IsAsciiPunct(char c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

bool IsIsoCalendarDate(const std::string& s) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') {
        return false;
    }
    for (size_t i = 0; i < s.size(); ++i) {
        if (i != 4 && i != 7 && !std::isdigit(static_cast<unsigned char>(s[i]))) {
            return false;
        }
    }
    return true;
}

// A History entry header as ParseChangelog writes it: "[Author] <date>", where the date is
// empty or YYYY-MM-DD. The strict date keeps a bracketed line inside a multi-line value
// ("[WIP] fix", "[1] 2 repro steps") that follows a blank line from being taken for an entry.
bool SplitActivityHeaderLine(const std::string& line, std::string& outAuthor, std::string& outDate) {
    if (line.size() < 3 || line[0] != '[') {
        return false;
    }
    const size_t close = line.rfind("] ");
    if (close == std::string::npos || close < 1) {
        return false;
    }
    const std::string date = line.substr(close + 2);
    if (!date.empty() && !IsIsoCalendarDate(date)) {
        return false;
    }
    outAuthor = line.substr(1, close - 1);
    outDate = date;
    return true;
}

// SerializeCommentThread output cap, and the larger parse cap: a stored thread is our own output,
// so anything far past the write cap is not one and is rejected before it is parsed.
constexpr size_t kMaxThreadBytes = 64u * 1024u;
constexpr size_t kMaxThreadParseBytes = 1024u * 1024u;

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's days_from_civil), so
// the parse needs no timegm/_mkgmtime and is exact for every year.
std::int64_t DaysFromCivil(std::int64_t year, int month, int day) {
    year -= month <= 2 ? 1 : 0;
    const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
    const std::int64_t yearOfEra = year - era * 400;
    const std::int64_t shiftedMonth = month > 2 ? month - 3 : month + 9;
    const std::int64_t dayOfYear = (153 * shiftedMonth + 2) / 5 + day - 1;
    const std::int64_t dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    return era * 146097 + dayOfEra - 719468;
}

// "YYYY-MM-DD" → epoch seconds at midnight UTC; 0 when empty or not a plausible calendar date.
std::int64_t UtcDateToEpochSec(const std::string& date) {
    if (!IsIsoCalendarDate(date)) {
        return 0;
    }
    const int year = std::atoi(date.substr(0, 4).c_str());
    const int month = std::atoi(date.substr(5, 2).c_str());
    const int day = std::atoi(date.substr(8, 2).c_str());
    if (month < 1 || month > 12 || day < 1 || day > 31) {
        return 0;
    }
    return DaysFromCivil(year, month, day) * 86400;
}

// An ActivityEntryHeader line: "**" + name with backslash escapes + "**", then nothing or
// " YYYY-MM-DD". Reports the unescaped name and the date.
bool SplitMarkdownEntryHeader(const std::string& line, std::string& outAuthor, std::string& outDate) {
    if (line.size() < 5 || line.compare(0, 2, "**") != 0) {
        return false;
    }
    std::string name;
    size_t i = 2;
    while (i < line.size()) {
        if (line[i] == '\\' && i + 1 < line.size()) {
            name.push_back(line[i + 1]);
            i += 2;
        } else if (line.compare(i, 2, "**") == 0) {
            break;
        } else {
            name.push_back(line[i]);
            ++i;
        }
    }
    if (i >= line.size() || name.empty()) {
        return false;
    }
    const std::string rest = line.substr(i + 2);
    if (rest.empty()) {
        outDate.clear();
    } else if (rest.size() == 11 && rest[0] == ' ' && IsIsoCalendarDate(rest.substr(1))) {
        outDate = rest.substr(1);
    } else {
        return false;
    }
    outAuthor = name;
    return true;
}

std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        lines.push_back(text.substr(start, end - start));
        start = end + 1;
    }
    return lines;
}

bool IsBlankLine(const std::string& line) { return line.find_first_not_of(" \t\r") == std::string::npos; }

// `line` with every tab replaced by spaces up to the next column that is a multiple of four, so indents compare.
std::string ExpandTabs(const std::string& line) {
    if (line.find('\t') == std::string::npos) {
        return line;
    }
    std::string out;
    out.reserve(line.size() + 16);
    for (const char c : line) {
        if (c == '\t') {
            out.append(4 - out.size() % 4, ' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

// Follows the code fences of a text, line by line. A fence can start right after list markers ("- ```"); its block then
// ends with the item: at a line that is not indented to the item's text.
struct FenceTracker {
    size_t itemIndent = 0; // where the item's text starts; 0 outside a list item
    size_t indent = 0;     // of the opening fence
    char fence = '\0';
    size_t length = 0; // 0: no block is open
    bool inList = false;
    size_t listIndent = 0; // where the text of the last list item starts, while inList
    bool afterBlank = true;
    bool afterText = false; // the line above is text outside a list

    bool ClosedBy(const std::string& line) const {
        size_t lineIndent = 0;
        char c = '\0';
        size_t len = 0;
        bool bareRun = false;
        return ParseFenceLine(line, lineIndent, c, len, bareRun) && c == fence && len >= length && bareRun;
    }

    // Outside a block: reads the list markers the line starts with, and whether the line is in a list.
    void TakeListMarkers(const std::string& line, size_t blanks, bool blankLine, bool wasAfterText) {
        itemIndent = 0;
        for (size_t at = blanks; at < line.size();) {
            const size_t marker = ListMarkerLength(line, at);
            if (marker == 0) {
                break;
            }
            const auto isDigit = [&line](size_t i) { return line[i] >= '0' && line[i] <= '9'; };
            if (wasAfterText && at == blanks && isDigit(at) && (line[at] != '1' || isDigit(at + 1))) {
                break; // right after text, only a list that starts at 1 is one
            }
            at += marker;
            itemIndent = at;
        }
        if (blankLine) {
            return;
        }
        inList = itemIndent != 0 || (inList && (blanks != 0 || !afterBlank));
        afterText = !inList && line[blanks] != '#';
        if (itemIndent != 0) {
            // After a marker alone on its line the text starts one blank on, however many blanks follow the marker.
            listIndent = itemIndent < line.size() ? itemIndent : line.find_last_not_of(" \t\r") + 2;
        } else if (!inList) {
            listIndent = 0;
        }
    }

    // Takes the next line. True when it is a fence line, which includes one that does not close the open block.
    bool Take(const std::string& rawLine) {
        const std::string line = ExpandTabs(rawLine);
        const size_t blanks = (std::min)(line.find_first_not_of(' '), line.size());
        const bool blankLine = line.find_first_not_of(" \t\r") == std::string::npos;
        if (length != 0 && blanks < itemIndent && !blankLine) {
            // The item ends, and its block with it. A closing fence there still belongs to the block.
            const bool closes = ClosedBy(line);
            length = 0;
            if (closes) {
                afterText = false;
                afterBlank = true;
                return true;
            }
        }
        const bool wasAfterText = afterText;
        afterText = false;
        if (length == 0) {
            TakeListMarkers(line, blanks, blankLine, wasAfterText);
        }
        afterBlank = blankLine;
        size_t lineIndent = 0;
        char c = '\0';
        size_t len = 0;
        bool bareRun = false;
        const size_t from = (std::min)(itemIndent, length == 0 ? line.size() : blanks);
        if (!ParseFenceLine(line.substr(from), lineIndent, c, len, bareRun)) {
            return false;
        }
        afterText = false;
        if (length == 0) {
            indent = itemIndent + lineIndent;
            if (itemIndent == 0 && inList && blanks >= listIndent) {
                itemIndent = listIndent; // below the item's first line, but still in the item
            }
            fence = c;
            length = len;
        } else if (c == fence && len >= length && bareRun) {
            length = 0;
        }
        return true;
    }
};

// Inverse of PreserveLineBreaks: drop the two hard-break spaces it appended. It runs the same
// fence tracking and test on the transformed text, which is unchanged by those trailing spaces
// (they never land on a fence or a blank line), so exactly the added pairs come off.
std::string UndoPreservedLineBreaks(const std::vector<std::string>& lines, size_t from, size_t to) {
    std::string out;
    FenceTracker fences;
    for (size_t i = from; i < to; ++i) {
        std::string line = lines[i];
        const bool isFence = fences.Take(line);
        const bool hasNext = i + 1 < to;
        if (hasNext && fences.length == 0 && !isFence && !IsBlankLine(line) && !IsBlankLine(lines[i + 1]) &&
            line.size() >= 2 && line.compare(line.size() - 2, 2, "  ") == 0) {
            line.resize(line.size() - 2);
        }
        out += line;
        if (hasNext) {
            out.push_back('\n');
        }
    }
    return out;
}

TrackerIssueComment MakeParsedComment(const std::string& author, const std::string& date, const std::string& body) {
    TrackerIssueComment c;
    c.Author = author;
    c.CreatedAtSec = UtcDateToEpochSec(date);
    c.UpdatedAtSec = c.CreatedAtSec;
    c.Body = body;
    return c;
}

// Body line range [from, to) with trailing blank lines trimmed.
size_t TrimTrailingBlankLines(const std::vector<std::string>& lines, size_t from, size_t to) {
    while (to > from && IsBlankLine(lines[to - 1])) {
        --to;
    }
    return to;
}

// Current blob shape: header, blank line, body, then "\n---\n\n" before the next header, so a
// later header sits right after a blank / "---" / blank run. Newest first.
std::vector<TrackerIssueComment> ParseMarkdownCommentBlob(const std::vector<std::string>& lines) {
    std::vector<TrackerIssueComment> newestFirst;
    std::string author;
    std::string date;
    if (lines.empty() || !SplitMarkdownEntryHeader(lines[0], author, date)) {
        return newestFirst;
    }
    size_t bodyFrom = lines.size() > 1 && IsBlankLine(lines[1]) ? 2 : 1;
    for (size_t i = 1; i <= lines.size(); ++i) {
        std::string nextAuthor;
        std::string nextDate;
        const bool atEnd = i == lines.size();
        const bool nextEntry = !atEnd && i >= 3 && lines[i - 1].empty() && lines[i - 2] == "---" &&
                               lines[i - 3].empty() && SplitMarkdownEntryHeader(lines[i], nextAuthor, nextDate);
        if (!atEnd && !nextEntry) {
            continue;
        }
        const size_t bodyTo = TrimTrailingBlankLines(lines, bodyFrom, atEnd ? i : i - 3);
        newestFirst.push_back(MakeParsedComment(author, date, UndoPreservedLineBreaks(lines, bodyFrom, bodyTo)));
        if (nextEntry) {
            author = nextAuthor;
            date = nextDate;
            bodyFrom = i + 1 < lines.size() && IsBlankLine(lines[i + 1]) ? i + 2 : i + 1;
        }
    }
    return newestFirst;
}

// Older plain shape: "[Author] YYYY-MM-DD", the body on the following lines, entries separated
// by one blank line. Newest first.
std::vector<TrackerIssueComment> ParsePlainCommentBlob(const std::vector<std::string>& lines) {
    std::vector<TrackerIssueComment> newestFirst;
    std::string author;
    std::string date;
    if (lines.empty() || !SplitActivityHeaderLine(lines[0], author, date)) {
        return newestFirst;
    }
    size_t bodyFrom = 1;
    for (size_t i = 1; i <= lines.size(); ++i) {
        std::string nextAuthor;
        std::string nextDate;
        const bool atEnd = i == lines.size();
        const bool nextEntry =
            !atEnd && IsBlankLine(lines[i - 1]) && SplitActivityHeaderLine(lines[i], nextAuthor, nextDate);
        if (!atEnd && !nextEntry) {
            continue;
        }
        const size_t bodyTo = TrimTrailingBlankLines(lines, bodyFrom, i);
        std::string body;
        for (size_t j = bodyFrom; j < bodyTo; ++j) {
            body += lines[j];
            if (j + 1 < bodyTo) {
                body.push_back('\n');
            }
        }
        newestFirst.push_back(MakeParsedComment(author, date, body));
        if (nextEntry) {
            author = nextAuthor;
            date = nextDate;
            bodyFrom = i + 1;
        }
    }
    return newestFirst;
}

std::int64_t JsonEpochSec(const nlohmann::json& entry, const char* key) {
    const auto it = entry.find(key);
    if (it == entry.end()) {
        return 0;
    }
    if (it->is_number_integer()) {
        return it->get<std::int64_t>();
    }
    if (it->is_number_unsigned()) {
        const unsigned long long v = it->get<unsigned long long>();
        return v > static_cast<unsigned long long>((std::numeric_limits<std::int64_t>::max)())
                   ? 0
                   : static_cast<std::int64_t>(v);
    }
    return 0;
}

// One SerializeCommentThread entry; a missing or wrong-typed field keeps its default.
TrackerIssueComment CommentFromThreadEntry(const nlohmann::json& entry) {
    TrackerIssueComment c;
    const auto id = entry.find("id");
    if (id != entry.end()) {
        c.Id = JsonIdToString(*id);
    }
    c.Author = JsonGetStringIfString(entry, "author");
    c.Body = JsonGetStringIfString(entry, "body");
    c.CreatedAtSec = JsonEpochSec(entry, "created");
    c.UpdatedAtSec = JsonEpochSec(entry, "updated");
    const auto html = entry.find("html");
    c.BodyHasHtml = html != entry.end() && html->is_boolean() && html->get<bool>();
    return c;
}

} // namespace

// A fence line as the preview reads it (md4c without indented code blocks): any indent, then a run of >=3 '`' or '~'. A
// backtick run whose remainder contains a backtick is inline code, not a fence. On a match, reports the indent, fence
// char, run length, and whether only whitespace follows the run (the precondition for a CLOSING fence).
bool ParseFenceLine(const std::string& line, size_t& outIndent, char& outChar, size_t& outLen, bool& outBareRun) {
    size_t i = 0;
    while (i < line.size() && line[i] == ' ') {
        ++i;
    }
    if (i >= line.size() || (line[i] != '`' && line[i] != '~')) {
        return false;
    }
    const char c = line[i];
    size_t runEnd = i;
    while (runEnd < line.size() && line[runEnd] == c) {
        ++runEnd;
    }
    if (runEnd - i < 3 || (c == '`' && line.find('`', runEnd) != std::string::npos)) {
        return false;
    }
    outIndent = i;
    outChar = c;
    outLen = runEnd - i;
    outBareRun = line.find_first_not_of(" \t\r", runEnd) == std::string::npos;
    return true;
}

std::size_t ListMarkerLength(const std::string& line, std::size_t pos) {
    std::size_t at = pos;
    while (at < line.size() && at - pos < 9 && line[at] >= '0' && line[at] <= '9') {
        ++at;
    }
    const char* const ends = at == pos ? "-*+" : ".)";
    if (at >= line.size() || (line[at] != ends[0] && line[at] != ends[1] && (ends[2] == '\0' || line[at] != ends[2]))) {
        return 0;
    }
    ++at;
    if (at < line.size() && line[at] != ' ' && line[at] != '\t') {
        return 0;
    }
    while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) {
        ++at;
    }
    return at - pos;
}

std::string EscapeMarkdownText(const std::string& text) {
    std::string out;
    out.reserve(text.size() + text.size() / 4);
    for (const char c : text) {
        if (c == '\r' || c == '\n') {
            out.push_back(' ');
            continue;
        }
        if (IsAsciiPunct(c)) {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

std::string CloseOpenCodeFence(const std::string& md) {
    FenceTracker fences;
    size_t start = 0;
    while (start <= md.size()) {
        const size_t end = (std::min)(md.find('\n', start), md.size());
        fences.Take(md.substr(start, end - start));
        start = end + 1;
    }
    if (fences.length == 0) {
        return md;
    }
    // Same indent as the opener, so a fence opened inside a list item closes inside it.
    std::string out = md;
    if (!out.empty() && out.back() != '\n') {
        out.push_back('\n');
    }
    out.append(fences.indent, ' ');
    out.append(fences.length, fences.fence);
    return out;
}

std::string ActivityEntryHeader(const std::string& author, const std::string& date) {
    // Trimmed, because "**Name **" is not a closed bold span. Only characters that can restyle
    // a name are escaped: emphasis, code, links, autolinks or HTML, strikethrough and entities.
    // Dots, dashes and digits stay as-is so the stored blob remains searchable by most names.
    const size_t first = author.find_first_not_of(" \t\r\n");
    const std::string name = first == std::string::npos
                                 ? std::string("Unknown")
                                 : author.substr(first, author.find_last_not_of(" \t\r\n") - first + 1);
    std::string header = "**";
    for (const char c : name) {
        if (c != '\0' && std::strchr("\\*_`<[]~&", c) != nullptr) {
            header.push_back('\\');
        }
        header.push_back(c == '\n' || c == '\r' ? ' ' : c);
    }
    header += "**";
    if (!date.empty()) {
        header += " " + date;
    }
    return header;
}

std::string PreserveLineBreaks(const std::string& md) {
    std::string out;
    out.reserve(md.size() + md.size() / 16);
    FenceTracker fences;
    size_t start = 0;
    while (start < md.size()) {
        size_t end = md.find('\n', start);
        const bool lastLine = end == std::string::npos;
        if (lastLine) {
            end = md.size();
        }
        std::string line = md.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back(); // CRLF → LF, so the hard-break spaces land at the true line end
        }
        const bool isFence = fences.Take(line);
        out += line;
        if (!lastLine) {
            const size_t next = end + 1;
            const size_t nextEnd = md.find('\n', next);
            const std::string nextLine =
                md.substr(next, nextEnd == std::string::npos ? std::string::npos : nextEnd - next);
            const bool lineBlank = line.find_first_not_of(" \t\r") == std::string::npos;
            const bool nextBlank = nextLine.find_first_not_of(" \t\r") == std::string::npos;
            // Two trailing spaces = CommonMark hard break. Not inside (or on) a fence, where
            // they would become literal code text.
            if (fences.length == 0 && !isFence && !lineBlank && !nextBlank) {
                out += "  ";
            }
            out.push_back('\n');
        }
        start = end + 1;
    }
    return out;
}

std::string CommentBodyDisplayMarkdown(const std::string& body, bool bodyHasHtml) {
    return PreserveLineBreaks(
        CloseOpenCodeFence(CleanCommentOutputAscii(bodyHasHtml ? CommentHtmlToMarkdown(body) : body)));
}

std::string CommentBodyDisplayMarkdown(const TrackerIssueComment& comment) {
    return CommentBodyDisplayMarkdown(comment.Body, comment.BodyHasHtml);
}

bool ShouldFetchCommentsForTooltip(bool focused, bool offline, const std::string& backendKey, const std::string& blob,
                                   const std::string& threadJson) {
    if (!focused || offline) {
        return false;
    }
    // A quote inside a stored text is escaped, so only a real key matches.
    return blob.empty() || (!threadJson.empty() && backendKey.compare(0, 6, "GitHub") == 0 &&
                            threadJson.find("\"html\":true") == std::string::npos);
}

std::string PlainActivityBlobToMarkdown(const std::string& blob) {
    std::string out;
    bool afterBlank = true;
    bool inParagraph = false;
    size_t start = 0;
    while (start < blob.size()) {
        size_t end = blob.find('\n', start);
        if (end == std::string::npos) {
            end = blob.size();
        }
        std::string line = blob.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const size_t firstVisible = line.find_first_not_of(" \t");
        if (firstVisible == std::string::npos) {
            afterBlank = true;
            continue;
        }
        std::string author;
        std::string date;
        if (afterBlank && SplitActivityHeaderLine(line, author, date)) {
            if (!out.empty()) {
                out += "\n";
                out += kActivityEntrySeparator;
            }
            out += ActivityEntryHeader(author, date) + "\n\n";
            inParagraph = false;
        } else {
            if (inParagraph) {
                // A blank line keeps its paragraph break; a single newline becomes a hard break
                // (backslash-newline) instead of Markdown's soft break, which would join lines.
                out += afterBlank ? "\n\n" : "\\\n";
            }
            out += EscapeMarkdownText(line.substr(firstVisible));
            inParagraph = true;
        }
        afterBlank = false;
    }
    if (!out.empty() && out.back() != '\n') {
        out.push_back('\n');
    }
    return out;
}

std::string CleanCommentOutputAscii(const std::string& input) {
    std::string cleaned;
    cleaned.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        // 0xE2 0x80 0xA2 == U+2022 BULLET — rewrite to "* " so list markers
        // survive fonts without the glyph.
        if (i + 2 < input.size() && c == 0xE2 && static_cast<unsigned char>(input[i + 1]) == 0x80 &&
            static_cast<unsigned char>(input[i + 2]) == 0xA2) {
            cleaned += "* ";
            i += 2;
        } else {
            cleaned.push_back(static_cast<char>(c));
        }
    }
    return cleaned;
}

namespace {

// The last line of a text that is cut for its length. The first one ends a comment that is not all there.
constexpr const char* kCommentGoesOnNote = "*This comment goes on in the comments window.*";
constexpr const char* kMoreCommentsNote = "*More comments are in the comments window.*";

// The start of `md`, at most `maxBytes` long: whole lines, with a code block that is open at the end closed. A line
// that would leave more than half of the room empty is cut too, at a space if there is one and never inside a
// character. Empty when not even the start fits (a fence can be as long as the text).
std::string CutMarkdown(const std::string& md, size_t maxBytes) {
    FenceTracker fences;
    size_t wholeLines = 0;   // where the last line ends after which the text can stop
    size_t closingFence = 0; // what closing the block that is open takes
    size_t start = 0;
    while (start <= md.size()) {
        const size_t end = (std::min)(md.find('\n', start), md.size());
        if (end > maxBytes) {
            break;
        }
        fences.Take(md.substr(start, end - start));
        closingFence = fences.length == 0 ? 0 : 1 + fences.indent + fences.length;
        if (end + closingFence <= maxBytes) {
            wholeLines = end;
        }
        start = end + 1;
    }
    if (wholeLines < maxBytes / 2 && closingFence < maxBytes / 2) {
        size_t end = Utf8PrefixLength(md, maxBytes - closingFence);
        const size_t space = md.rfind(' ', end);
        if (space != std::string::npos && space > maxBytes / 2) {
            end = space;
        }
        const std::string cut = CloseOpenCodeFence(md.substr(0, end));
        if (cut.size() <= maxBytes) {
            return cut;
        }
    }
    return CloseOpenCodeFence(md.substr(0, wholeLines));
}

} // namespace

std::string FormatCommentBlob(const std::vector<TrackerIssueComment>& comments) {
    const size_t kMaxComments = 20;
    const size_t kMaxTotalLength = 12000;
    const size_t kMinCutBodyLength = 200; // less of a comment is not worth showing
    const size_t kMoreCommentsLength = std::strlen(kActivityEntrySeparator) + std::strlen(kMoreCommentsNote) + 1;

    if (comments.empty()) {
        return std::string();
    }

    // Newest first. Seed the working order with the input REVERSED (backends
    // deliver oldest-first, so reversed = newest-first already), then
    // stable_sort by CreatedAtSec descending — entries sharing a timestamp
    // keep the reversed order, matching the original ParseComments rbegin()
    // iteration exactly.
    std::vector<const TrackerIssueComment*> ordered;
    ordered.reserve(comments.size());
    for (std::vector<TrackerIssueComment>::const_reverse_iterator it = comments.rbegin(); it != comments.rend(); ++it) {
        ordered.push_back(&(*it));
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](const TrackerIssueComment* a, const TrackerIssueComment* b) {
        return a->CreatedAtSec > b->CreatedAtSec;
    });

    std::string result;
    size_t commentCount = 0;
    for (const TrackerIssueComment* comment : ordered) {
        if (commentCount >= kMaxComments) {
            break;
        }
        const std::string body = CommentBodyDisplayMarkdown(*comment);
        if (body.empty()) {
            continue;
        }
        if (commentCount > 0) {
            result += kActivityEntrySeparator;
        }
        const std::string header =
            ActivityEntryHeader(comment->Author, EpochSecToUtcDate(comment->CreatedAtSec)) + "\n\n";
        // Unless it is the last one, a comment leaves room to say that there are more.
        const size_t reserved = comment == ordered.back() ? 0 : kMoreCommentsLength;
        const size_t used = result.size() + header.size() + 1;
        if (used + body.size() + reserved > kMaxTotalLength) {
            const std::string end = std::string("\n\n") + kCommentGoesOnNote;
            const size_t endLength = (std::max)(end.size(), reserved); // so that the body is longer than its room
            std::string cut;
            if (used + endLength + kMinCutBodyLength <= kMaxTotalLength) {
                cut = CutMarkdown(body, kMaxTotalLength - used - endLength);
            }
            result += cut.empty() ? std::string(kMoreCommentsNote) : header + cut + end;
            result.push_back('\n');
            break;
        }
        result += header;
        result += body;
        result.push_back('\n');
        commentCount++;
    }
    return result;
}

std::string SerializeCommentThread(const std::vector<TrackerIssueComment>& comments) {
    const size_t kMaxThreadComments = 50;
    if (comments.empty()) {
        return std::string();
    }
    try {
        std::vector<const TrackerIssueComment*> ordered;
        ordered.reserve(comments.size());
        for (const TrackerIssueComment& c : comments) {
            ordered.push_back(&c);
        }
        std::stable_sort(ordered.begin(), ordered.end(),
                         [](const TrackerIssueComment* a, const TrackerIssueComment* b) {
                             return a->CreatedAtSec < b->CreatedAtSec;
                         });
        const size_t first = ordered.size() > kMaxThreadComments ? ordered.size() - kMaxThreadComments : 0;
        // Each element dumps on its own, so the array ("[" + elements joined by "," + "]") is sized
        // before it is built and the byte cap needs no re-dump per dropped comment.
        std::vector<std::string> entries;
        entries.reserve(ordered.size() - first);
        for (size_t i = first; i < ordered.size(); ++i) {
            const TrackerIssueComment& c = *ordered[i];
            nlohmann::json entry = nlohmann::json::object();
            entry["id"] = c.Id;
            entry["author"] = c.Author;
            entry["body"] = c.Body;
            entry["created"] = c.CreatedAtSec;
            entry["updated"] = c.UpdatedAtSec;
            if (c.BodyHasHtml) {
                entry["html"] = true;
            }
            // Comment text is tracker-supplied; replace invalid UTF-8 instead of throwing.
            entries.push_back(entry.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
        }
        size_t total = 2;
        size_t keepFrom = entries.size();
        while (keepFrom > 0) {
            const size_t add = entries[keepFrom - 1].size() + (keepFrom == entries.size() ? 0 : 1);
            if (total + add > kMaxThreadBytes) {
                break;
            }
            total += add;
            --keepFrom;
        }
        if (keepFrom == entries.size()) {
            return std::string();
        }
        std::string out;
        out.reserve(total);
        out.push_back('[');
        for (size_t i = keepFrom; i < entries.size(); ++i) {
            if (i > keepFrom) {
                out.push_back(',');
            }
            out += entries[i];
        }
        out.push_back(']');
        return out;
    } catch (const std::exception&) {
        // Pure TU (no Logger.h): an empty thread makes readers fall back to the display blob.
        return std::string();
    }
}

bool ParseCommentThread(const std::string& json, std::vector<TrackerIssueComment>& out) {
    out.clear();
    std::string err;
    const nlohmann::json parsed = smatchet::json_safe::ParseBounded(json, err, kMaxThreadParseBytes);
    if (!err.empty() || !parsed.is_array()) {
        return false;
    }
    out.reserve(parsed.size());
    for (const nlohmann::json& entry : parsed) {
        if (entry.is_object()) {
            out.push_back(CommentFromThreadEntry(entry));
        }
    }
    return true;
}

namespace {

// Drops the note FormatCommentBlob ends a cut text with: it is not part of a comment.
void DropLengthNote(std::vector<std::string>& lines) {
    size_t count = TrimTrailingBlankLines(lines, 0, lines.size());
    if (count == 0) {
        return;
    }
    const std::string& last = lines[count - 1];
    if (last == kCommentGoesOnNote) {
        lines.resize(count - 1);
    } else if (last == kMoreCommentsNote) {
        count = TrimTrailingBlankLines(lines, 0, count - 1);
        lines.resize(count > 0 && lines[count - 1] == "---" ? count - 1 : count);
    }
}

} // namespace

std::vector<TrackerIssueComment> ParseCommentBlob(const std::string& blob) {
    if (blob.empty()) {
        return std::vector<TrackerIssueComment>();
    }
    std::vector<std::string> lines = SplitLines(blob);
    DropLengthNote(lines);
    // Same shape test as the tooltip renderer: a blob saved before the Markdown format starts "[".
    std::vector<TrackerIssueComment> comments =
        blob[0] == '[' ? ParsePlainCommentBlob(lines) : ParseMarkdownCommentBlob(lines);
    std::reverse(comments.begin(), comments.end()); // the blob is newest first; threads are oldest first
    return comments;
}

} // namespace tracker
} // namespace smatchet
