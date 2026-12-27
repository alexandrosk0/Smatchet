#include "P4AnnotateParse.h"

#include "StringUtil.h"

#include <regex>
#include <string>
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

bool ParseAnnotateTextLine(const std::string& line, std::string& outCl, std::string& outUser, std::string& outAnnotDate,
                           std::string& outCode) {
    // std::regex matches by recursion, one level per character on some standard libraries, so a very
    // long source line (minified code, a data blob) could exhaust the stack. The revision, user and
    // date sit at the start of the line: match that part and hand the rest back as code unchanged.
    const std::size_t kMaxRegexLineBytes = 4096;
    if (line.size() > kMaxRegexLineBytes) {
        const bool matched =
            ParseAnnotateTextLine(line.substr(0, kMaxRegexLineBytes), outCl, outUser, outAnnotDate, outCode);
        if (matched) {
            outCode.append(line, kMaxRegexLineBytes, std::string::npos);
        } else {
            outCode = line;
        }
        return matched;
    }
    outCl.clear();
    outUser.clear();
    outAnnotDate.clear();
    outCode = line;
    // One separator character belongs to p4; everything after it is the source line, indentation included.
    static const std::regex reUserColonCode(R"(^\s*(\d+)\s+(\S+)\s*:\s?(.*)$)");
    // Code may be empty (blank source line): "rev: user YYYY/MM/DD" with nothing after the date.
    static const std::regex reRevUserDateCode(R"(^\s*(\d+)\s*:\s*(\S+)\s+(\S+)(?:\s(.*))?$)");
    static const std::regex reRevUserDateCodeNoColon(R"(^\s*(\d+)\s+(\S+)\s+(\S+)(?:\s(.*))?$)");
    static const std::regex revOnlyColonCode(R"(^\s*(\d+)\s*:\s?(.*)$)");
    std::smatch m;
    if (std::regex_match(line, m, reUserColonCode)) {
        outCl = m[1].str();
        outUser = m[2].str();
        outCode = m[3].str();
        StripP4UserDomain(outUser);
        return true;
    }
    if (std::regex_match(line, m, reRevUserDateCode)) {
        outCl = m[1].str();
        outUser = m[2].str();
        outAnnotDate = m[3].str();
        outCode = m[4].str();
        StripP4UserDomain(outUser);
        return true;
    }
    if (std::regex_match(line, m, reRevUserDateCodeNoColon)) {
        outCl = m[1].str();
        outUser = m[2].str();
        outAnnotDate = m[3].str();
        outCode = m[4].str();
        StripP4UserDomain(outUser);
        return true;
    }
    if (std::regex_match(line, m, revOnlyColonCode)) {
        outCl = m[1].str();
        outCode = m[2].str();
        return true;
    }
    return false;
}

P4LineAnnotate ParseLatestChangeFromChangesOutput(const std::string& stdoutText, const std::string& stderrText) {
    P4LineAnnotate b;
    b.Approximate = true;
    static const std::regex re(R"(Change\s+(\d+)\s+on\s+[^\s]+\s+by\s+(\S+))");
    std::smatch m;
    if (std::regex_search(stdoutText, m, re)) {
        b.Changelist = m[1].str();
        std::string who = m[2].str();
        const size_t at = who.find('@');
        if (at != std::string::npos) {
            who.resize(at);
        }
        b.User = who;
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
    // Trailing quote optional: long descriptions can be truncated mid-quote by p4.
    static const std::regex re(R"(^Change\s+(\d+)\s+on\s+(\S+)\s+by\s+(\S+)\s+'(.*?)'?\s*$)");
    const std::vector<std::string> lines = SplitLines(stdoutText);
    for (size_t i = 0; i < lines.size(); ++i) {
        std::smatch m;
        if (!std::regex_match(lines[i], m, re)) {
            continue;
        }
        P4ChangeSummary c;
        c.Changelist = m[1].str();
        c.Date = m[2].str();
        c.User = m[3].str();
        StripP4UserDomain(c.User);
        c.Description = m[4].str();
        changes.push_back(std::move(c));
    }
    return changes;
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
