#include "P4AnnotateParse.h"

#include "StringUtil.h"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace P4AnnotateParse {

std::vector<std::string> SplitLines(const std::string& s) {
    std::vector<std::string> lines;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find('\n', i);
        if (j == std::string::npos) {
            lines.push_back(TrimCopy(s.substr(i)));
            break;
        }
        lines.push_back(TrimCopy(s.substr(i, j - i)));
        i = j + 1;
    }
    return lines;
}

std::vector<std::string> SplitAnnotateLines(const std::string& s) {
    std::vector<std::string> lines;
    size_t begin = 0;
    while (begin < s.size()) {
        const size_t newline = s.find('\n', begin);
        size_t end = newline == std::string::npos ? s.size() : newline;
        const size_t next = newline == std::string::npos ? s.size() : newline + 1;
        while (end > begin && s[end - 1] == '\r') {
            --end;
        }
        lines.push_back(s.substr(begin, end - begin));
        begin = next;
    }
    return lines;
}

void StripP4UserDomain(std::string& user) {
    const size_t at = user.find('@');
    if (at != std::string::npos) {
        user.resize(at);
    }
}

namespace {

// The whitespace set of the header formats: space, tab, LF, VT, FF, CR.
bool IsSpace(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
bool IsDigit(char c) { return c >= '0' && c <= '9'; }

std::size_t SkipSpaces(const std::string& s, std::size_t i) {
    while (i < s.size() && IsSpace(s[i])) {
        ++i;
    }
    return i;
}

std::size_t SkipDigits(const std::string& s, std::size_t i) {
    while (i < s.size() && IsDigit(s[i])) {
        ++i;
    }
    return i;
}

std::size_t SkipWord(const std::string& s, std::size_t i) {
    while (i < s.size() && !IsSpace(s[i])) {
        ++i;
    }
    return i;
}

// What a header field may hold. A changelist number, a user or a date is short; a header with a longer one is
// not a header. The free-text fields are cut, since they are shown and cached as they are.
constexpr std::size_t kMaxFieldBytes = 256;
constexpr std::size_t kMaxFreeTextBytes = 2000;

// A [begin, end) piece of the scanned text.
struct Span {
    std::size_t Begin = 0;
    std::size_t End = 0;
    bool Empty() const { return End == Begin; }
    bool IsField() const { return End > Begin && End - Begin <= kMaxFieldBytes; }
    std::string In(const std::string& s) const { return s.substr(Begin, End - Begin); }
};

// The source text of an annotate line runs to the end of the line it is on.
bool IsOneLineFrom(const std::string& s, std::size_t from) {
    return from >= s.size() || s.find_first_of("\r\n", from) == std::string::npos;
}

// The source text that follows a ':' at `colon`: one separator character belongs to p4.
bool CodeAfterColon(const std::string& line, std::size_t colon, std::string& outCode) {
    std::size_t code = colon + 1;
    if (code < line.size() && IsSpace(line[code])) {
        ++code;
    }
    if (!IsOneLineFrom(line, code)) {
        return false;
    }
    outCode = line.substr(code);
    return true;
}

// "user: code" from `at`: the user is one word, and its colon may follow blanks or be the word's last colon.
bool ScanUserColonCode(const std::string& line, std::size_t at, std::string& outUser, std::string& outCode) {
    const std::size_t wordEnd = SkipWord(line, at);
    if (wordEnd == at) {
        return false;
    }
    const std::size_t afterBlanks = SkipSpaces(line, wordEnd);
    if (afterBlanks < line.size() && line[afterBlanks] == ':') {
        if (!CodeAfterColon(line, afterBlanks, outCode)) {
            return false;
        }
        outUser = line.substr(at, wordEnd - at);
        return true;
    }
    // A colon that starts the word leaves no user in front of it.
    const std::size_t colon = line.rfind(':', wordEnd - 1);
    if (colon == std::string::npos || colon <= at) {
        return false;
    }
    if (!CodeAfterColon(line, colon, outCode)) {
        return false;
    }
    outUser = line.substr(at, colon - at);
    return true;
}

// "user date[ code]" from `at`: two words, then nothing or one separator and the source text.
bool ScanUserDateCode(const std::string& line, std::size_t at, std::string& outUser, std::string& outDate,
                      std::string& outCode) {
    Span user;
    user.Begin = at;
    user.End = SkipWord(line, at);
    Span date;
    date.Begin = SkipSpaces(line, user.End);
    date.End = SkipWord(line, date.Begin);
    if (user.Empty() || date.Begin == user.End || date.Empty()) {
        return false;
    }
    if (date.End < line.size() && !IsOneLineFrom(line, date.End + 1)) {
        return false;
    }
    outUser = user.In(line);
    outDate = date.In(line);
    outCode = date.End < line.size() ? line.substr(date.End + 1) : std::string();
    return true;
}

// The keyword `word` at `at`, with blanks after it. Returns the position after those blanks, or npos.
std::size_t SkipKeyword(const std::string& s, std::size_t at, const char* word, std::size_t wordLen) {
    if (s.compare(at, wordLen, word) != 0) {
        return std::string::npos;
    }
    const std::size_t after = SkipSpaces(s, at + wordLen);
    return after == at + wordLen ? std::string::npos : after;
}

// "Change <digits> <blanks>" at `at`. Returns the position after the blanks, or npos.
std::size_t ScanChangeNumber(const std::string& s, std::size_t at, Span& outNumber) {
    const std::size_t number = SkipKeyword(s, at, "Change", 6);
    if (number == std::string::npos) {
        return std::string::npos;
    }
    outNumber.Begin = number;
    outNumber.End = SkipDigits(s, number);
    const std::size_t after = SkipSpaces(s, outNumber.End);
    return (!outNumber.IsField() || after == outNumber.End) ? std::string::npos : after;
}

// A word and the blanks after it, from `at`. Returns the position after the blanks, or npos when either is missing.
std::size_t ScanWordAndBlanks(const std::string& s, std::size_t at, Span& outWord) {
    outWord.Begin = at;
    outWord.End = SkipWord(s, at);
    const std::size_t after = SkipSpaces(s, outWord.End);
    return (!outWord.IsField() || after == outWord.End) ? std::string::npos : after;
}

struct ChangeHeader {
    Span Number;
    Span Date;
    Span User;
};

// "Change N on DATE by USER" starting exactly at `at`.
bool ScanChangeOnByAt(const std::string& s, std::size_t at, ChangeHeader& out) {
    std::size_t i = ScanChangeNumber(s, at, out.Number);
    if (i == std::string::npos) {
        return false;
    }
    i = SkipKeyword(s, i, "on", 2);
    if (i == std::string::npos) {
        return false;
    }
    i = ScanWordAndBlanks(s, i, out.Date);
    if (i == std::string::npos) {
        return false;
    }
    i = SkipKeyword(s, i, "by", 2);
    if (i == std::string::npos) {
        return false;
    }
    out.User.Begin = i;
    out.User.End = SkipWord(s, i);
    return out.User.IsField();
}

// "Change N by USER on REST-OF-LINE" starting exactly at `at`.
bool ScanChangeByOnAt(const std::string& s, std::size_t at, Span& outUser, Span& outRest) {
    Span number;
    std::size_t i = ScanChangeNumber(s, at, number);
    if (i == std::string::npos) {
        return false;
    }
    i = SkipKeyword(s, i, "by", 2);
    if (i == std::string::npos) {
        return false;
    }
    i = ScanWordAndBlanks(s, i, outUser);
    if (i == std::string::npos || s.compare(i, 2, "on") != 0) {
        return false;
    }
    const std::size_t blanks = i + 2;
    std::size_t rest = SkipSpaces(s, blanks);
    if (rest == blanks) {
        return false;
    }
    if (rest == s.size()) {
        // Only blanks follow: the rest of the line is the last of them that is not a line ending,
        // as long as one blank is left in front of it.
        while (rest > blanks + 1 && (s[rest - 1] == '\r' || s[rest - 1] == '\n')) {
            --rest;
        }
        if (rest <= blanks + 1) {
            return false;
        }
        --rest;
    }
    const std::size_t lineEnd = s.find_first_of("\r\n", rest);
    outRest.Begin = rest;
    outRest.End = lineEnd == std::string::npos ? s.size() : lineEnd;
    return true;
}

// The first place in `text` where `scanAt` matches a header that starts with "Change".
template <typename ScanAt> bool FindChangeHeader(const std::string& text, ScanAt scanAt) {
    for (std::size_t at = text.find("Change"); at != std::string::npos; at = text.find("Change", at + 1)) {
        if (scanAt(at)) {
            return true;
        }
    }
    return false;
}

} // namespace

bool ParseAnnotateTextLine(const std::string& line, std::string& outCl, std::string& outUser, std::string& outAnnotDate,
                           std::string& outCode) {
    // The revision, user and date sit at the start of the line. On a very long line (minified code, a
    // data blob) only that start is examined, and the rest is handed back as code unchanged.
    const std::size_t kMaxHeaderBytes = 4096;
    if (line.size() > kMaxHeaderBytes) {
        const bool matched =
            ParseAnnotateTextLine(line.substr(0, kMaxHeaderBytes), outCl, outUser, outAnnotDate, outCode);
        if (matched) {
            outCode.append(line, kMaxHeaderBytes, std::string::npos);
        } else {
            outCode = line;
        }
        return matched;
    }
    outCl.clear();
    outUser.clear();
    outAnnotDate.clear();
    outCode = line;

    Span rev;
    rev.Begin = SkipSpaces(line, 0);
    rev.End = SkipDigits(line, rev.Begin);
    if (rev.Empty()) {
        return false;
    }
    const std::size_t afterRev = SkipSpaces(line, rev.End);
    const bool blankAfterRev = afterRev > rev.End;
    const bool colonAfterRev = afterRev < line.size() && line[afterRev] == ':';

    std::string user;
    std::string date;
    std::string code;
    // The four formats, in the order they are tried: "rev user: code", "rev: user date code",
    // "rev user date code", "rev: code".
    const bool matched = (blankAfterRev && ScanUserColonCode(line, afterRev, user, code)) ||
                         (colonAfterRev && ScanUserDateCode(line, SkipSpaces(line, afterRev + 1), user, date, code)) ||
                         (blankAfterRev && ScanUserDateCode(line, afterRev, user, date, code)) ||
                         (colonAfterRev && CodeAfterColon(line, afterRev, code));
    if (!matched) {
        return false;
    }
    StripP4UserDomain(user);
    outCl = rev.In(line);
    outUser = std::move(user);
    outAnnotDate = std::move(date);
    outCode = std::move(code);
    return true;
}

P4LineAnnotate ParseLatestChangeFromChangesOutput(const std::string& stdoutText, const std::string& stderrText) {
    P4LineAnnotate b;
    b.Approximate = true;
    ChangeHeader header;
    if (FindChangeHeader(stdoutText, [&](std::size_t at) { return ScanChangeOnByAt(stdoutText, at, header); })) {
        b.Changelist = header.Number.In(stdoutText);
        b.User = header.User.In(stdoutText);
        StripP4UserDomain(b.User);
        return b;
    }
    if (!stderrText.empty()) {
        b.Error = stderrText;
    } else {
        b.Error = "p4 changes produced no match";
    }
    return b;
}

std::vector<P4ChangeSummary> ParseChangesForUserOutput(const std::string& stdoutText) {
    std::vector<P4ChangeSummary> changes;
    const std::vector<std::string> lines = SplitLines(stdoutText);
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        ChangeHeader header;
        if (!ScanChangeOnByAt(line, 0, header)) {
            continue;
        }
        const std::size_t quote = SkipSpaces(line, header.User.End);
        if (quote == header.User.End || quote >= line.size() || line[quote] != '\'') {
            continue;
        }
        // The description runs to the blanks that end the line, less one closing quote. The quote is
        // optional: p4 cuts a long description off before it.
        std::size_t end = line.size();
        while (end > quote + 1 && IsSpace(line[end - 1])) {
            --end;
        }
        if (end > quote + 1 && line[end - 1] == '\'') {
            --end;
        }
        if (line.find('\r', quote + 1) < end) {
            continue;
        }
        P4ChangeSummary c;
        c.Changelist = header.Number.In(line);
        c.Date = header.Date.In(line);
        c.User = header.User.In(line);
        StripP4UserDomain(c.User);
        c.Description = TruncateUtf8WithEllipsis(line.substr(quote + 1, end - quote - 1), kMaxFreeTextBytes);
        changes.push_back(std::move(c));
    }
    return changes;
}

bool ParseDescribeHeader(const std::string& describeStdout, std::string& outAuthor, std::string& outDate) {
    Span user;
    Span rest;
    if (FindChangeHeader(describeStdout,
                         [&](std::size_t at) { return ScanChangeByOnAt(describeStdout, at, user, rest); })) {
        outAuthor = user.In(describeStdout);
        StripP4UserDomain(outAuthor);
        outDate = TruncateUtf8WithEllipsis(TrimCopy(rest.In(describeStdout)), kMaxFieldBytes);
        return true;
    }
    ChangeHeader header;
    if (FindChangeHeader(describeStdout,
                         [&](std::size_t at) { return ScanChangeOnByAt(describeStdout, at, header); })) {
        outAuthor = header.User.In(describeStdout);
        StripP4UserDomain(outAuthor);
        outDate = header.Date.In(describeStdout);
        return true;
    }
    return false;
}

std::string ParseP4UserLoginForEmail(const std::string& usersStdout, const std::string& email) {
    const std::string wanted = TrimCopy(email);
    if (wanted.empty()) {
        return std::string();
    }
    const std::string wantedLower = ToLowerAsciiCopy(wanted);
    const std::vector<std::string> lines = SplitLines(usersStdout);
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        const size_t lt = line.find('<');
        const size_t gt = lt == std::string::npos ? std::string::npos : line.find('>', lt);
        if (lt == std::string::npos || gt == std::string::npos || gt <= lt + 1) {
            continue;
        }
        const std::string lineEmail = TrimCopy(line.substr(lt + 1, gt - lt - 1));
        if (ToLowerAsciiCopy(lineEmail) == wantedLower) {
            return TrimCopy(line.substr(0, lt));
        }
    }
    return std::string();
}

P4ClScanMatch FindFirstChangelistInText(const std::string& text) {
    P4ClScanMatch match;
    const std::size_t kMinClDigits = 6;
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c < '0' || c > '9') {
            ++i;
            continue;
        }
        std::size_t end = i + 1;
        while (end < text.size() && text[end] >= '0' && text[end] <= '9') {
            ++end;
        }
        // Boundary rule from the header: a digit run glued to an identifier-ish prefix
        // ([A-Za-z0-9_-]) is part of that token (issue-key tail, hash fragment), not a CL.
        bool boundaryOk = true;
        if (i > 0) {
            const char prev = text[i - 1];
            const bool prevTokenish = (prev >= 'A' && prev <= 'Z') || (prev >= 'a' && prev <= 'z') ||
                                      (prev >= '0' && prev <= '9') || prev == '_' || prev == '-';
            boundaryOk = !prevTokenish;
        }
        if (boundaryOk && end - i >= kMinClDigits) {
            match.Cl = text.substr(i, end - i);
            match.Start = i;
            match.End = end;
            return match;
        }
        i = end;
    }
    return match;
}

namespace {

// "change <digits> unknown" anywhere in already-lowercased text.
bool HasChangeUnknown(const std::string& lower) {
    static const std::string kChange = "change ";
    static const std::string kUnknown = " unknown";
    for (std::size_t pos = lower.find(kChange); pos != std::string::npos; pos = lower.find(kChange, pos + 1)) {
        std::size_t end = pos + kChange.size();
        const std::size_t digitsStart = end;
        while (end < lower.size() && lower[end] >= '0' && lower[end] <= '9') {
            ++end;
        }
        if (end > digitsStart && lower.compare(end, kUnknown.size(), kUnknown) == 0) {
            return true;
        }
    }
    return false;
}

bool SaysChangelistUnknown(const std::string& text) {
    const std::string lower = ToLowerAsciiCopy(text);
    return HasChangeUnknown(lower) || lower.find("no such changelist") != std::string::npos ||
           lower.find("invalid changelist number") != std::string::npos;
}

} // namespace

bool IsChangelistUnknownAnswer(const std::string& p4Stderr, const std::string& p4Stdout) {
    return SaysChangelistUnknown(p4Stderr) || SaysChangelistUnknown(p4Stdout);
}

} // namespace P4AnnotateParse
