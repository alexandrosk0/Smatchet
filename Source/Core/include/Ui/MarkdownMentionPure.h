#pragma once

// The mention token: `[@Display Name](mention:<id>)` inside Markdown. Backend-neutral text; only the
// converters know what it means (MarkdownToAdf -> an ADF `mention` node, MarkdownToHtml -> plain
// `@Name`, AdfToMarkdown with emitMentionTokens -> the token again). See the **Mention token** term in
// Source/Core/src/Tracker/CONTEXT.md and docs/plans/input-ux-w3-description-templates.md.
//
// Header-only and pure: no ImGui, no md4c, no json. Every scan is hand-written (no std::regex).

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <utility>

namespace smatchet {
namespace ui {
namespace mention {

/// The href scheme a mention token carries.
constexpr const char* kMentionScheme = "mention:";
constexpr std::size_t kMentionSchemeLen = 8;
/// Longest account id accepted, in bytes.
constexpr std::size_t kMaxMentionIdBytes = 128;

/// The bytes a mention id may hold: the URI-unreserved characters plus the colon.
constexpr const char* kMentionIdChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:._~-";

/// 1 to 128 bytes from `[A-Za-z0-9:._~-]`. The id is opaque; the only thing refused is a byte that could end or
/// break a Markdown link destination.
inline bool IsValidMentionId(const std::string& id) {
    return !id.empty() && id.size() <= kMaxMentionIdBytes && id.find_first_not_of(kMentionIdChars) == std::string::npos;
}

/// True when `c` is backslash-escaped in a token's display name: the characters that could close the link text or
/// pick up emphasis, strikethrough or code, `&` (md4c would read an entity reference) and `<` (an autolink).
inline bool IsMentionNameEscapedChar(char c) {
    return c == '\\' || c == '[' || c == ']' || c == '*' || c == '_' || c == '`' || c == '&' || c == '~' || c == '<';
}

/// Escape a display name for the link text of a token. A newline becomes a space (a token never spans lines).
inline std::string EscapeMentionName(const std::string& displayName) {
    std::string out;
    out.reserve(displayName.size() + 4);
    for (char c : displayName) {
        if (c == '\r' || c == '\n') {
            out.push_back(' ');
            continue;
        }
        if (IsMentionNameEscapedChar(c)) {
            out.push_back('\\');
        }
        out.push_back(c);
    }
    return out;
}

/// `[@<escaped name>](mention:<id>)`. A leading `@` already on `displayName` is not doubled. Returns an empty
/// string when `id` is not a valid mention id: no token is ever built from anything else.
inline std::string FormatMentionToken(const std::string& displayName, const std::string& id) {
    if (!IsValidMentionId(id)) {
        return std::string();
    }
    const std::string name = (!displayName.empty() && displayName[0] == '@') ? displayName.substr(1) : displayName;
    std::string out;
    out.reserve(name.size() + id.size() + 16);
    out += "[@";
    out += EscapeMentionName(name);
    out += "](";
    out += kMentionScheme;
    out += id;
    out += ')';
    return out;
}

/// True when `href` starts with the mention scheme, whatever follows it.
inline bool HasMentionScheme(const std::string& href) {
    return href.compare(0, kMentionSchemeLen, kMentionScheme) == 0;
}

/// `mention:<id>` with a valid id -> true and `outId`. Anything else -> false, `outId` untouched.
inline bool ParseMentionHref(const std::string& href, std::string& outId) {
    if (!HasMentionScheme(href)) {
        return false;
    }
    std::string id = href.substr(kMentionSchemeLen);
    if (!IsValidMentionId(id)) {
        return false;
    }
    outId = std::move(id);
    return true;
}

namespace detail {

inline bool IsAsciiPunct(char c) {
    return (c >= '!' && c <= '/') || (c >= ':' && c <= '@') || (c >= '[' && c <= '`') || (c >= '{' && c <= '~');
}

/// Number of identical `ch` bytes starting at `i`.
inline std::size_t RunLength(const std::string& s, std::size_t i, char ch) {
    std::size_t n = 0;
    while (i + n < s.size() && s[i + n] == ch) {
        ++n;
    }
    return n;
}

/// If a token starts at `i` (`[@`), write its plain form to `outPlain` — `@` plus the link text exactly as written,
/// escapes kept, because the result is still Markdown and an unescaped `*Ops*` would turn into emphasis — set
/// `outEnd` to the byte after its closing `)`, and return true. The name ends at the first unescaped `]`; the href
/// must start with the mention scheme and end at `)`. Neither part may span a line.
inline bool MatchToken(const std::string& s, std::size_t i, std::string& outPlain, std::size_t& outEnd) {
    if (i + 1 >= s.size() || s[i] != '[' || s[i + 1] != '@') {
        return false;
    }
    std::size_t j = i + 2;
    for (;;) {
        if (j >= s.size() || s[j] == '\n' || s[j] == '\r' || s[j] == '[') {
            return false;
        }
        if (s[j] == '\\' && j + 1 < s.size() && IsAsciiPunct(s[j + 1])) {
            j += 2;
            continue;
        }
        if (s[j] == ']') {
            break;
        }
        ++j;
    }
    // s[j] == ']'
    if (j + 1 >= s.size() || s[j + 1] != '(') {
        return false;
    }
    const std::size_t hrefStart = j + 2;
    if (s.compare(hrefStart, kMentionSchemeLen, kMentionScheme) != 0) {
        return false;
    }
    std::size_t k = hrefStart + kMentionSchemeLen;
    while (k < s.size() && s[k] != ')') {
        if (s[k] == '\n' || s[k] == '\r' || s[k] == ' ' || s[k] == '\t' || s[k] == '(') {
            return false;
        }
        ++k;
    }
    if (k >= s.size()) {
        return false;
    }
    outPlain = s.substr(i + 1, j - (i + 1)); // "@" + the name as written
    outEnd = k + 1;
    return true;
}

/// Byte offset of the end of the line holding `i` (the `\n`, or the string's size).
inline std::size_t LineEnd(const std::string& s, std::size_t i) {
    const std::size_t eol = s.find('\n', i);
    return eol == std::string::npos ? s.size() : eol;
}

/// A fence line (CommonMark): up to three spaces, then three or more of one fence character. An opener's info
/// string may not hold a backtick when the fence is backticks (```` ```js``` ```` is inline code); a closer has
/// nothing but whitespace after the run. On a match, `outCh` / `outLen` name the run.
inline bool IsFenceLine(const std::string& s, std::size_t lineStart, bool asCloser, char& outCh, std::size_t& outLen) {
    std::size_t p = lineStart;
    std::size_t indent = 0;
    while (p < s.size() && s[p] == ' ' && indent < 3) {
        ++p;
        ++indent;
    }
    if (p >= s.size() || (s[p] != '`' && s[p] != '~')) {
        return false;
    }
    const char ch = s[p];
    const std::size_t n = RunLength(s, p, ch);
    if (n < 3) {
        return false;
    }
    const std::size_t end = LineEnd(s, p);
    for (std::size_t q = p + n; q < end; ++q) {
        if (asCloser && s[q] != ' ' && s[q] != '\t' && s[q] != '\r') {
            return false;
        }
        if (!asCloser && ch == '`' && s[q] == '`') {
            return false;
        }
    }
    outCh = ch;
    outLen = n;
    return true;
}

/// Where an inline code span opened by `n` backticks at `i` closes: the next run of exactly `n` backticks before a
/// blank line (a code span never crosses a paragraph). npos when it does not close.
inline std::size_t CodeSpanClose(const std::string& s, std::size_t i, std::size_t n) {
    std::size_t q = i + n;
    while (q < s.size()) {
        if (s[q] == '\n') {
            std::size_t r = q + 1;
            while (r < s.size() && (s[r] == ' ' || s[r] == '\t' || s[r] == '\r')) {
                ++r;
            }
            if (r >= s.size() || s[r] == '\n') {
                return std::string::npos;
            }
            ++q;
            continue;
        }
        if (s[q] != '`') {
            ++q;
            continue;
        }
        const std::size_t m = RunLength(s, q, '`');
        if (m == n) {
            return q;
        }
        q += m;
    }
    return std::string::npos;
}

/// CodeSpanClose for a left-to-right scan of one string. It remembers where each run length was last seen in the
/// paragraph, so a run that never closes costs a lookup, not a scan to the paragraph's end: text full of unmatched
/// runs (the text can be a stranger's) stays cheap.
class CodeSpanFinder {
  public:
    explicit CodeSpanFinder(const std::string& s) : s_(s) {}

    /// As CodeSpanClose(s, i, n). `i` must not go back between calls.
    std::size_t Close(std::size_t i, std::size_t n) {
        if (i >= paragraphEnd_) {
            IndexParagraph(i);
        }
        const auto last = lastRun_.find(n);
        return last == lastRun_.end() || last->second <= i ? std::string::npos : CodeSpanClose(s_, i, n);
    }

  private:
    // Every backtick run from `i` to the next blank line.
    void IndexParagraph(std::size_t i) {
        lastRun_.clear();
        while (i < s_.size()) {
            if (s_[i] == '`') {
                const std::size_t n = RunLength(s_, i, '`');
                lastRun_[n] = i;
                i += n;
                continue;
            }
            if (s_[i] == '\n') {
                const std::size_t next = s_.find_first_not_of(" \t\r", i + 1);
                if (next == std::string::npos || s_[next] == '\n') {
                    break;
                }
            }
            ++i;
        }
        paragraphEnd_ = i;
    }

    const std::string& s_;
    std::map<std::size_t, std::size_t> lastRun_; // run length -> where the paragraph's last run of it starts
    std::size_t paragraphEnd_ = 0;
};

} // namespace detail

/// Copies `markdown`, calling `write(plainName, id, next, out)` for every mention token: it appends to `out` what
/// stands in the token's place. `plainName` is `@Display Name` as written, `id` may be invalid, `next` is the byte
/// after the token (0 at the end). Text inside an inline code span or a fenced code block is left as is; an
/// unterminated token is left as is. Not recognised (left as typed): a token with a link title, an angle-bracket
/// destination, a reference-style token, and fences indented four or more spaces.
template <typename WriteFn> std::string RewriteMentionTokens(const std::string& markdown, WriteFn write) {
    if (markdown.find("](mention:") == std::string::npos) {
        return markdown;
    }
    std::string out;
    out.reserve(markdown.size());
    bool inFence = false;
    char fenceChar = 0;
    std::size_t fenceLen = 0;
    detail::CodeSpanFinder spans(markdown);
    std::size_t i = 0;
    while (i < markdown.size()) {
        if (i == 0 || markdown[i - 1] == '\n') {
            char ch = 0;
            std::size_t n = 0;
            bool verbatim = inFence;
            if (inFence) {
                if (detail::IsFenceLine(markdown, i, true, ch, n) && ch == fenceChar && n >= fenceLen) {
                    inFence = false;
                }
            } else if (detail::IsFenceLine(markdown, i, false, ch, n)) {
                inFence = true;
                fenceChar = ch;
                fenceLen = n;
                verbatim = true;
            }
            if (verbatim) {
                const std::size_t end = detail::LineEnd(markdown, i);
                const std::size_t next = end < markdown.size() ? end + 1 : end;
                out.append(markdown, i, next - i);
                i = next;
                continue;
            }
        }
        const char c = markdown[i];
        if (c == '\\' && i + 1 < markdown.size()) {
            out.append(markdown, i, 2);
            i += 2;
            continue;
        }
        if (c == '`') {
            // Inline code span: a run of N backticks closed by the next run of exactly N in the same paragraph.
            const std::size_t n = detail::RunLength(markdown, i, '`');
            const std::size_t close = spans.Close(i, n);
            if (close == std::string::npos) {
                out.append(markdown, i, n);
                i += n;
                continue;
            }
            out.append(markdown, i, close + n - i);
            i = close + n;
            continue;
        }
        if (c == '[') {
            std::string plain;
            std::size_t end = 0;
            if (detail::MatchToken(markdown, i, plain, end)) {
                const std::size_t idStart = markdown.rfind("(mention:", end - 1) + 1 + kMentionSchemeLen;
                write(plain, markdown.substr(idStart, end - 1 - idStart), end < markdown.size() ? markdown[end] : '\0',
                      out);
                i = end;
                continue;
            }
        }
        // Everything up to the next byte that can mean something, in one piece.
        std::size_t end = i + 1;
        while (c != '\n' && end < markdown.size() && markdown[end] != '\\' && markdown[end] != '`' &&
               markdown[end] != '[' && markdown[end] != '\n') {
            ++end;
        }
        out.append(markdown, i, end - i);
        i = end;
    }
    return out;
}

/// Every mention token -> `@Display Name` (the name kept as written, so it stays the same Markdown text). A token
/// with an invalid id is downgraded too: it can never become a mention, and its `mention:` link must not reach a
/// backend. What counts as a token: RewriteMentionTokens.
inline std::string DowngradeMentionTokens(const std::string& markdown) {
    return RewriteMentionTokens(markdown, [](const std::string& plainName, const std::string& /*id*/, char /*next*/,
                                             std::string& out) { out += plainName; });
}

} // namespace mention
} // namespace ui
} // namespace smatchet
