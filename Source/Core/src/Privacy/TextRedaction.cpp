#include "TextRedaction.h"

#include "AsciiCharClass.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <exception>

// Each pass below is one forward scan for one shape. Most reproduce a pattern exactly, which is
// quoted above the pass in ECMAScript regex notation (the form these passes replaced, kept so a
// reviewer can check the scan against it; tests/Core/TextRedactionScan.test.cpp runs the two side
// by side). The two passes for named secrets hide more than their old patterns did, and the pass for URL passwords
// leaves a quoted secret's name to them and hides a named value inside its match to the end. std::regex is not used:
// its backtracking matchers rescan an unbroken token from every start position, so the email and URL-userinfo shapes
// cost time quadratic in the token length; the MSVC STL from toolset 14.51 on throws std::regex_error once a search
// exceeds its complexity budget (#2304); and libstdc++'s recursive matcher can exhaust the stack on a long run.
// Redaction runs on every LOG_* call, so it must not throw and must stay linear in the line length.

namespace smatchet {
namespace privacy {

namespace {

const std::size_t kNpos = std::string::npos;

// Ten characters: inside every supported standard library's short-string buffer, so returning it
// from the failure path below does not allocate.
const char kRedacted[] = "<redacted>";
const char kRedactedEmail[] = "<redacted-email>";

using ascii::IsAlnum;
using ascii::IsAlpha;
using ascii::IsDigit;
using ascii::IsHexDigit;
using ascii::IsLowerHexDigit;
// `\s` in the patterns. After the control strip only ' ' is left, but no pass depends on that.
using ascii::IsSpace;

// End of `word` (lowercase ASCII) when s[pos..] starts with it ignoring ASCII case, else kNpos.
std::size_t MatchWordNoCase(const std::string& s, std::size_t pos, const char* word) {
    for (; *word != '\0'; ++word, ++pos) {
        if (pos >= s.size() || ascii::ToLower(s[pos]) != *word) {
            return kNpos;
        }
    }
    return pos;
}

std::size_t SkipSpaces(const std::string& s, std::size_t pos) {
    while (pos < s.size() && IsSpace(s[pos])) {
        ++pos;
    }
    return pos;
}

// Builds the output of a pass that rewrites only the spans it matches. Nothing is copied until the
// first replacement, so a line with nothing of that shape costs no allocation.
class SpanRewriter {
  public:
    explicit SpanRewriter(const std::string& in) : in_(in) {}

    // Keep in_[copied, keepEnd), append `replacement`, and continue copying from `resumeAt`.
    void Replace(std::size_t keepEnd, const char* replacement, std::size_t resumeAt) {
        if (!active_) {
            out_.reserve(in_.size());
            active_ = true;
        }
        out_.append(in_, copied_, keepEnd - copied_);
        out_.append(replacement);
        copied_ = resumeAt;
    }

    // Store the rewritten text in `target` (the string the rewriter reads) if anything was replaced.
    void Finish(std::string& target) {
        if (!active_) {
            return;
        }
        out_.append(in_, copied_, kNpos);
        target.swap(out_);
    }

  private:
    const std::string& in_;
    std::string out_;
    std::size_t copied_ = 0;
    bool active_ = false;
};

// CSI `\x1b\[[0-9;?]*[ -/]*[@-~]` at `esc` (ESC '[' already seen): one past it, or esc + 1 when the
// final byte is missing (the ESC alone is then a control byte). Parameter, intermediate and final
// bytes are disjoint ranges, so the greedy runs never need to give characters back.
std::size_t CsiSequenceEnd(const std::string& s, std::size_t esc) {
    const std::size_t n = s.size();
    std::size_t i = esc + 2;
    while (i < n && (IsDigit(s[i]) || s[i] == ';' || s[i] == '?')) {
        ++i;
    }
    while (i < n && s[i] >= 0x20 && s[i] <= 0x2F) {
        ++i;
    }
    return (i < n && s[i] >= 0x40 && s[i] <= 0x7E) ? i + 1 : esc + 1;
}

// OSC `\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)?` at `esc` (ESC ']' already seen): always matches; an ESC
// that does not start the ST terminator ends the sequence and is stripped on its own.
std::size_t OscSequenceEnd(const std::string& s, std::size_t esc) {
    const std::size_t n = s.size();
    std::size_t i = esc + 2;
    while (i < n && s[i] != '\x07' && s[i] != '\x1b') {
        ++i;
    }
    if (i < n && s[i] == '\x07') {
        return i + 1;
    }
    return (i + 1 < n && s[i] == '\x1b' && s[i + 1] == '\\') ? i + 2 : i;
}

// One past the escape sequence that starts with the ESC at `esc`, or esc + 1 for a lone ESC.
std::size_t EscapeSequenceEnd(const std::string& s, std::size_t esc) {
    const char next = (esc + 1 < s.size()) ? s[esc + 1] : '\0';
    if (next == '[') {
        return CsiSequenceEnd(s, esc);
    }
    if (next == ']') {
        return OscSequenceEnd(s, esc);
    }
    return esc + 1;
}

// CSI/OSC ANSI sequences, then any remaining C0 control byte (CR, LF and ESC included) or DEL, each
// become one space. Server-controlled strings reaching a log line can carry these to forge a fake
// log entry (CR/LF) or drive the terminal (ANSI); a space rather than nothing keeps adjacent tokens
// from fusing, which could defeat the shape passes that follow. Compacts in place.
void StripControlAndAnsi(std::string& s) {
    const std::size_t n = s.size();
    std::size_t write = 0;
    std::size_t read = 0;
    while (read < n) {
        const unsigned char c = static_cast<unsigned char>(s[read]);
        if (c > 0x1F && c != 0x7F) {
            s[write++] = s[read++];
            continue;
        }
        read = (c == 0x1B) ? EscapeSequenceEnd(s, read) : read + 1;
        s[write++] = ' ';
    }
    s.resize(write);
}

bool IsQuote(char c) { return c == '"' || c == '\''; }

// Past an optional quote at `pos`, which may be escaped once (`"`, `'`, `\"`, `\'`): the quotes of JSON, and of
// JSON inside a JSON string. `pos` itself when there is none.
std::size_t SkipQuote(const std::string& s, std::size_t pos) {
    const std::size_t quote = (pos < s.size() && s[pos] == '\\') ? pos + 1 : pos;
    return (quote < s.size() && IsQuote(s[quote])) ? quote + 1 : pos;
}

// The position after a separator that follows a name ending at `nameEnd` (the name may be quoted), else kNpos:
// `=`, `:`, `:=` or `=>`. "::" is a C++ scope, not a separator.
std::size_t SeparatorEnd(const std::string& s, std::size_t nameEnd) {
    std::size_t i = SkipSpaces(s, SkipQuote(s, nameEnd));
    if (i >= s.size() || (s[i] != '=' && s[i] != ':') || (s[i] == ':' && i + 1 < s.size() && s[i + 1] == ':')) {
        return kNpos;
    }
    ++i;
    while (i < s.size() && (s[i] == '=' || s[i] == '>')) {
        ++i;
    }
    return i;
}

// End of a quoted value whose first character is at `begin`, right after its opening quote: its closing quote, or
// the end of the line. JSON escaping decides which quote closes: `"` after an even number of backslashes; inside a
// JSON string, where the value was opened by `\"`, any but one that is itself escaped (`\\\"`). The backslash of an
// escaped closing quote is not part of the value.
std::size_t QuotedValueEnd(const std::string& s, std::size_t begin) {
    const char quote = s[begin - 1];
    const bool isEscaped = begin >= 2 && s[begin - 2] == '\\';
    std::size_t escapes = 0; // backslashes right before s[k]
    for (std::size_t k = begin; k < s.size(); ++k) {
        if (s[k] == '\\') {
            ++escapes;
            continue;
        }
        if (s[k] == quote && (isEscaped ? escapes % 4 != 3 : escapes % 2 == 0)) {
            return (isEscaped && escapes % 2 == 1) ? k - 1 : k;
        }
        escapes = 0;
    }
    return s.size();
}

struct Span {
    std::size_t Begin;
    std::size_t End;
};

// The value of an Authorization header whose separator ends at `separatorEnd`: a quoted value, or the rest of the line.
// A header's credentials can be one word, a scheme and a word, or a list of parameters, so an unquoted value has no
// end that is safe to guess.
Span AuthValueAt(const std::string& s, std::size_t separatorEnd) {
    const std::size_t rawBegin = SkipSpaces(s, separatorEnd);
    const std::size_t begin = SkipQuote(s, rawBegin);
    return Span{begin, begin > rawBegin ? QuotedValueEnd(s, begin) : s.size()};
}

// Authorization, an optional quote, a separator, then a quoted value or the rest of the line -> <redacted>
//   (ASCII case-insensitive)
void RedactAuthHeaders(std::string& s) {
    SpanRewriter rewriter(s);
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t nameEnd = MatchWordNoCase(s, i, "authorization");
        const std::size_t separatorEnd = (nameEnd == kNpos) ? kNpos : SeparatorEnd(s, nameEnd);
        if (separatorEnd == kNpos) {
            ++i;
            continue;
        }
        const Span value = AuthValueAt(s, separatorEnd);
        if (value.End > value.Begin) {
            rewriter.Replace(value.Begin, kRedacted, value.End);
        }
        i = value.End;
    }
    rewriter.Finish(s);
}

// End of a secret parameter name starting at `pos`, or kNpos. At most one name can match at a given
// position (no name is a prefix of another at the same start), so the first hit is the only one.
std::size_t MatchSecretParamName(const std::string& s, std::size_t pos) {
    struct CompoundName {
        const char* head;
        const char* tail;
    };
    // api[_-]?key, access[_-]?token, client[_-]?secret, relay[_-]?key
    static const CompoundName kCompound[] = {
        {"api", "key"}, {"access", "token"}, {"client", "secret"}, {"relay", "key"}};
    for (const CompoundName& name : kCompound) {
        const std::size_t headEnd = MatchWordNoCase(s, pos, name.head);
        if (headEnd == kNpos) {
            continue;
        }
        const bool separator = headEnd < s.size() && (s[headEnd] == '_' || s[headEnd] == '-');
        return MatchWordNoCase(s, separator ? headEnd + 1 : headEnd, name.tail);
    }
    static const char* const kPlain[] = {"token", "password", "passwd", "pwd", "secret"};
    for (const char* name : kPlain) {
        const std::size_t end = MatchWordNoCase(s, pos, name);
        if (end != kNpos) {
            return end;
        }
    }
    return kNpos;
}

// True when the text up to `end` ends in a secret's name or in `authorization`.
bool EndsWithSecretName(const std::string& s, std::size_t end) {
    const std::size_t kLongestName = 13; // "client_secret", "authorization"
    if (end >= kLongestName && MatchWordNoCase(s, end - kLongestName, "authorization") == end) {
        return true;
    }
    for (std::size_t begin = end > kLongestName ? end - kLongestName : 0; begin < end; ++begin) {
        if (MatchSecretParamName(s, begin) == end) {
            return true;
        }
    }
    return false;
}

bool IsParamValueChar(char c) { return c != '&' && !IsQuote(c) && !IsSpace(c); }

// The bracket that closes the array or object opened at `open`, or the end of the line. Brackets inside quoted
// strings do not count.
std::size_t BracketEnd(const std::string& s, std::size_t open) {
    std::size_t depth = 0;
    std::size_t i = open;
    while (i < s.size()) {
        if (IsQuote(s[i])) {
            const std::size_t end = QuotedValueEnd(s, i + 1);
            i = (end < s.size() && s[end] == '\\') ? end + 2 : end + 1; // past the closing quote
            continue;
        }
        if (s[i] == '[' || s[i] == '{') {
            ++depth;
        } else if ((s[i] == ']' || s[i] == '}') && --depth == 0) {
            return i;
        }
        ++i;
    }
    return s.size();
}

// End of an unquoted value at `begin`. It also ends where another secret's name and separator start: that name
// labels a value of its own, which can reach further than this one ("password:token= x").
std::size_t UnquotedValueEnd(const std::string& s, std::size_t begin) {
    std::size_t end = begin;
    while (end < s.size() && IsParamValueChar(s[end])) {
        const std::size_t nameEnd = MatchSecretParamName(s, end);
        if (nameEnd != kNpos && SeparatorEnd(s, nameEnd) != kNpos) {
            break;
        }
        ++end;
    }
    if (end >= s.size() || !IsQuote(s[end])) {
        return end;
    }
    // One backslash before a quote escapes it, three do so in JSON inside a JSON string. All others are the value's.
    std::size_t valueEnd = end;
    while (valueEnd > begin && s[valueEnd - 1] == '\\') {
        --valueEnd;
    }
    const std::size_t count = end - valueEnd;
    return count % 2 == 0 ? end : end - count % 4;
}

// Where the credentials start when s[begin, end) is an authentication scheme with more text after it ("Bearer x").
// kNpos when it is not.
std::size_t AfterAuthScheme(const std::string& s, std::size_t begin, std::size_t end) {
    const std::size_t next = SkipSpaces(s, end);
    if (next == end || next >= s.size()) {
        return kNpos;
    }
    for (const char* scheme : {"bearer", "basic", "digest", "token"}) {
        if (MatchWordNoCase(s, begin, scheme) == end) {
            return next;
        }
    }
    return kNpos;
}

// `end`, or the end of the user's name when the unquoted value s[begin, end) is a path that stops inside one.
std::size_t WholeProfileNameEnd(const std::string& s, std::size_t begin, std::size_t end);

// What to hide of the value whose first character, or opening quote or bracket, is at `pos`. After a quoted name (JSON)
// a bracket opens an array or object; after a plain one it can also be the first character of the secret, so text
// that follows the closing bracket directly is hidden with it.
Span SecretValueAt(const std::string& s, std::size_t pos, bool isNameQuoted) {
    const std::size_t afterQuote = SkipQuote(s, pos);
    if (afterQuote > pos) {
        return Span{afterQuote, QuotedValueEnd(s, afterQuote)};
    }
    if (pos < s.size() && (s[pos] == '[' || s[pos] == '{')) {
        const std::size_t close = BracketEnd(s, pos);
        const std::size_t after = close + 1;
        const std::size_t plainEnd = (isNameQuoted || after >= s.size()) ? after : UnquotedValueEnd(s, after);
        return plainEnd > after ? Span{pos, plainEnd} : Span{pos + 1, close};
    }
    // A path goes on after a name with a space in it ("C:\\Users\\Ann Lee\\x").
    std::size_t end = UnquotedValueEnd(s, pos);
    for (std::size_t nameEnd = WholeProfileNameEnd(s, pos, end); nameEnd > end;
         nameEnd = WholeProfileNameEnd(s, pos, end)) {
        end = UnquotedValueEnd(s, nameEnd);
    }
    return Span{pos, end};
}

// The value of the secret whose name ends at `nameEnd` and whose separator ends at `separatorEnd`.
Span NamedValueAt(const std::string& s, std::size_t nameEnd, std::size_t separatorEnd) {
    const bool isNameQuoted = SkipQuote(s, nameEnd) > nameEnd;
    Span value = SecretValueAt(s, SkipSpaces(s, separatorEnd), isNameQuoted);
    const std::size_t credentials = AfterAuthScheme(s, value.Begin, value.End);
    if (credentials != kNpos) {
        value.End = SecretValueAt(s, credentials, isNameQuoted).End;
    }
    return value;
}

// name separator value -> name separator <redacted>   (ASCII case-insensitive)
// The names are those of MatchSecretParamName, quoted or not. The value is quoted, an array or object, or runs to
// '&', a quote or a space: `name=value`, `name: value`, `"name":"value"`.
void RedactSecretParams(std::string& s) {
    SpanRewriter rewriter(s);
    std::size_t hiddenEnd = kNpos; // where the last hidden value ends
    std::size_t i = 0;
    while (i < s.size()) {
        const std::size_t nameEnd = MatchSecretParamName(s, i);
        const std::size_t separatorEnd = (nameEnd == kNpos) ? kNpos : SeparatorEnd(s, nameEnd);
        if (separatorEnd == kNpos) {
            ++i;
            continue;
        }
        const Span value = NamedValueAt(s, nameEnd, separatorEnd);
        // "https://x-access-token:<redacted>@host/path": the URL pass has hidden the password, the rest is no secret,
        // unless the address is a secret's value itself ("token=https://x-access-token:<redacted>@host/path").
        const std::size_t markerEnd = value.Begin + sizeof(kRedacted) - 1;
        const bool isUrlPassword = i != hiddenEnd && value.Begin == separatorEnd && s[separatorEnd - 1] == ':' &&
                                   s.compare(value.Begin, sizeof(kRedacted) - 1, kRedacted) == 0 &&
                                   markerEnd < value.End && s[markerEnd] == '@';
        if (value.End > value.Begin && !isUrlPassword) {
            rewriter.Replace(value.Begin, kRedacted, value.End);
            hiddenEnd = value.End;
        }
        i = value.End;
    }
    rewriter.Finish(s);
}

bool IsSchemeChar(char c) { return IsAlnum(c) || c == '+' || c == '.' || c == '-'; }
bool IsUserInfoUserChar(char c) { return c != ':' && c != '/' && c != '?' && c != '#' && !IsSpace(c); }
bool IsUserInfoPasswordChar(char c) { return c != '@' && c != '/' && c != '?' && c != '#' && !IsSpace(c); }

bool IsPlainUserChar(char c) { return IsSchemeChar(c) || c == '_' || c == '%'; }

// End of the value of a secret, or of an Authorization header, whose name starts at `pos`. kNpos when none does.
std::size_t NamedValueEndAt(const std::string& s, std::size_t pos) {
    const std::size_t authEnd = MatchWordNoCase(s, pos, "authorization");
    const std::size_t nameEnd = (authEnd != kNpos) ? authEnd : MatchSecretParamName(s, pos);
    const std::size_t separatorEnd = (nameEnd == kNpos) ? kNpos : SeparatorEnd(s, nameEnd);
    if (separatorEnd == kNpos) {
        return kNpos;
    }
    return (authEnd != kNpos) ? AuthValueAt(s, separatorEnd).End : NamedValueAt(s, nameEnd, separatorEnd).End;
}

// What looks like a URL's user and password can be a host, a port and then a named secret that holds an '@'
// ("http://host:80;password=p@ss"). Nothing tells the two apart, so what is hidden reaches to the end of every named
// value that starts in s[userBegin, passwordEnd). Not for a plain user that ends in a secret's name
// ("https://x-access-token:<password>@host"): the separator after it is the URL's own. Every search is bounded by this
// one address or by the value it hides, which keeps a line of many addresses linear.
std::size_t NamedValuesEnd(const std::string& s, std::size_t userBegin, std::size_t userEnd, std::size_t passwordEnd) {
    std::size_t plainEnd = userBegin;
    while (plainEnd < userEnd && IsPlainUserChar(s[plainEnd])) {
        ++plainEnd;
    }
    std::size_t end = passwordEnd;
    for (std::size_t i = (plainEnd == userEnd) ? userEnd : userBegin; i < passwordEnd;) {
        const std::size_t valueEnd = NamedValueEndAt(s, i);
        if (valueEnd == kNpos) {
            ++i;
            continue;
        }
        end = std::max(end, valueEnd);
        i = std::max(valueEnd, i + 1);
    }
    return end;
}

// ([a-zA-Z][a-zA-Z0-9+.\-]*://[^:/?#\s]+:)([^@/?#\s]+)(@)  ->  $1<redacted>$3
// except where a quoted secret's name stands before the ':', and to the end of a named value (NamedValuesEnd).
// Every match holds exactly one "://", directly after its scheme, so the scan visits each "://" and
// checks the scheme run before it and the user:password@ after it. None of the runs can contain the
// character that ends it, so each is decided without backtracking.
void RedactUrlPasswords(std::string& s) {
    const std::size_t n = s.size();
    SpanRewriter rewriter(s);
    std::size_t minStart = 0; // a match cannot start before the end of the previous one
    std::size_t from = 0;
    for (;;) {
        const std::size_t sep = s.find("://", from);
        if (sep == kNpos) {
            break;
        }
        from = sep + 1;
        std::size_t schemeBegin = sep;
        while (schemeBegin > minStart && IsSchemeChar(s[schemeBegin - 1])) {
            --schemeBegin;
        }
        bool schemeHasLetter = false;
        for (std::size_t k = schemeBegin; k < sep && !schemeHasLetter; ++k) {
            schemeHasLetter = IsAlpha(s[k]);
        }
        if (!schemeHasLetter) {
            continue;
        }
        std::size_t userEnd = sep + 3;
        while (userEnd < n && IsUserInfoUserChar(s[userEnd])) {
            ++userEnd;
        }
        if (userEnd == sep + 3 || userEnd >= n || s[userEnd] != ':') {
            continue;
        }
        // {"url":"https://host","password":"p@ss word"}: the ':' is the next member's, whose value its own pass
        // hides whole. Taken for a URL password, it would lose its opening quote and be hidden up to the '@' only.
        if (IsQuote(s[userEnd - 1])) {
            const std::size_t nameEnd = s[userEnd - 2] == '\\' ? userEnd - 2 : userEnd - 1;
            if (EndsWithSecretName(s, nameEnd) && SeparatorEnd(s, nameEnd) != kNpos) {
                continue;
            }
        }
        const std::size_t passwordBegin = userEnd + 1;
        std::size_t passwordEnd = passwordBegin;
        while (passwordEnd < n && IsUserInfoPasswordChar(s[passwordEnd])) {
            ++passwordEnd;
        }
        if (passwordEnd == passwordBegin || passwordEnd >= n || s[passwordEnd] != '@') {
            continue;
        }
        const std::size_t end = NamedValuesEnd(s, sep + 3, userEnd, passwordEnd);
        rewriter.Replace(passwordBegin, kRedacted, end); // a password's '@' is copied on
        minStart = end;
        from = end;
    }
    rewriter.Finish(s);
}

bool IsEmailLocalChar(char c) { return IsAlnum(c) || c == '.' || c == '_' || c == '%' || c == '+' || c == '-'; }
bool IsEmailDomainChar(char c) { return IsAlnum(c) || c == '.' || c == '-'; }

// End of `[A-Za-z0-9.\-]+\.[A-Za-z]{2,}` matched at `begin`, or kNpos. The greedy first run gives
// characters back until a '.' with at least two letters after it is found, so the match ends after
// the letter run that follows the LAST such '.' in the domain run.
std::size_t MatchEmailDomain(const std::string& s, std::size_t begin) {
    const std::size_t n = s.size();
    std::size_t runEnd = begin;
    while (runEnd < n && IsEmailDomainChar(s[runEnd])) {
        ++runEnd;
    }
    for (std::size_t dot = runEnd; dot > begin + 1;) {
        --dot;
        if (s[dot] != '.') {
            continue;
        }
        std::size_t lettersEnd = dot + 1;
        while (lettersEnd < n && IsAlpha(s[lettersEnd])) {
            ++lettersEnd;
        }
        if (lettersEnd - (dot + 1) >= 2) {
            return lettersEnd;
        }
    }
    return kNpos;
}

// [A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,}  ->  <redacted-email>
// The local part cannot contain '@', so a match is anchored on its '@': the local part is the run of
// local characters right before it, from its start (or the previous match's end).
void RedactEmails(std::string& s) {
    SpanRewriter rewriter(s);
    std::size_t minStart = 0;
    std::size_t from = 0;
    for (;;) {
        const std::size_t at = s.find('@', from);
        if (at == kNpos) {
            break;
        }
        from = at + 1;
        std::size_t localBegin = at;
        while (localBegin > minStart && IsEmailLocalChar(s[localBegin - 1])) {
            --localBegin;
        }
        if (localBegin == at) {
            continue;
        }
        const std::size_t end = MatchEmailDomain(s, at + 1);
        if (end == kNpos) {
            continue;
        }
        rewriter.Replace(localBegin, kRedactedEmail, end);
        minStart = end;
        from = end;
    }
    rewriter.Finish(s);
}

bool IsUuidAt(const std::string& s, std::size_t pos) {
    static const std::size_t kGroupLengths[] = {8, 4, 4, 4, 12};
    if (s.size() - pos < 36) {
        return false;
    }
    std::size_t i = pos;
    for (std::size_t g = 0; g < 5; ++g) {
        if (g > 0) {
            if (s[i] != '-') {
                return false;
            }
            ++i;
        }
        for (std::size_t k = 0; k < kGroupLengths[g]; ++k, ++i) {
            if (!IsHexDigit(s[i])) {
                return false;
            }
        }
    }
    return true;
}

// [0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}  ->  <redacted>
// Plane API tokens and resource ids have this shape and are shorter than the 40-character long-token
// minimum (RedactLongTokens); the dash layout keeps it from over-redacting arbitrary 36-character text.
void RedactUuids(std::string& s) {
    SpanRewriter rewriter(s);
    std::size_t i = 0;
    while (i + 36 <= s.size()) {
        if (s[i + 8] == '-' && IsUuidAt(s, i)) {
            rewriter.Replace(i, kRedacted, i + 36);
            i += 36;
        } else {
            ++i;
        }
    }
    rewriter.Finish(s);
}

// One past the token prefix at `pos`, or kNpos.
std::size_t MatchTokenPrefix(const std::string& s, std::size_t pos) {
    static const char* const kPrefixes[] = {"lin_api_", "lin_oauth_", "plane_api_", "github_pat_", "ghp_", "gho_",
                                            "ghu_",     "ghs_",       "ghr_",       "sk-",         "ATATT"};
    const char first = s[pos];
    if (first != 'l' && first != 'p' && first != 'g' && first != 's' && first != 'A') {
        return kNpos;
    }
    for (const char* prefix : kPrefixes) {
        const std::size_t length = std::strlen(prefix);
        if (s.compare(pos, length, prefix) == 0) {
            return pos + length;
        }
    }
    return kNpos;
}

bool IsPrefixedTokenChar(char c) { return IsAlnum(c) || c == '_' || c == '=' || c == '-'; }

// A known token prefix not preceded by a letter or digit, then at least 16 token characters.
// The keys of the services this app signs in to. Most are longer than the long-token minimum, but not all, and one cut
// short by a truncated message is not. A prefix inside a word ("task-...") is not one.
void RedactPrefixedTokens(std::string& s) {
    const std::size_t n = s.size();
    SpanRewriter rewriter(s);
    std::size_t i = 0;
    while (i < n) {
        const std::size_t bodyBegin = (i == 0 || !IsAlnum(s[i - 1])) ? MatchTokenPrefix(s, i) : kNpos;
        if (bodyBegin == kNpos) {
            ++i;
            continue;
        }
        std::size_t end = bodyBegin;
        while (end < n && IsPrefixedTokenChar(s[end])) {
            ++end;
        }
        if (end - bodyBegin < 16) {
            ++i;
            continue;
        }
        rewriter.Replace(i, kRedacted, end);
        i = end;
    }
    rewriter.Finish(s);
}

bool IsLongTokenChar(char c) { return IsAlnum(c) || c == '+' || c == '/' || c == '=' || c == '_' || c == '-'; }

constexpr std::size_t kLongTokenMin = 40;

// True when the word before `pos`, with at least one space between, ends in a secret's name ("token 0123...").
bool FollowsSecretName(const std::string& s, std::size_t pos) {
    std::size_t end = pos;
    while (end > 0 && IsSpace(s[end - 1])) {
        --end;
    }
    if (end == pos) {
        return false;
    }
    return EndsWithSecretName(s, end);
}

// [A-Za-z0-9+/=_\-]{40,}  ->  <redacted>, except a run of exactly 40 lowercase hex digits (a git
// SHA-1), which is kept so commit hashes survive in a report, unless a secret's name stands right before it (older
// GitHub tokens have the same shape). A leftmost greedy match of this pattern is always a whole maximal run of token
// characters.
void RedactLongTokens(std::string& s) {
    const std::size_t n = s.size();
    SpanRewriter rewriter(s);
    std::size_t i = 0;
    while (i < n) {
        if (!IsLongTokenChar(s[i])) {
            ++i;
            continue;
        }
        std::size_t end = i;
        bool lowerHex = true;
        while (end < n && IsLongTokenChar(s[end])) {
            lowerHex = lowerHex && IsLowerHexDigit(s[end]);
            ++end;
        }
        const std::size_t length = end - i;
        if (length >= kLongTokenMin && !(length == kLongTokenMin && lowerHex && !FollowsSecretName(s, i))) {
            rewriter.Replace(i, kRedacted, end);
        }
        i = end;
    }
    rewriter.Finish(s);
}

bool IsPathSeparator(char c) { return c == '/' || c == '\\'; }

bool IsNameChar(char c) { return IsAlnum(c) || static_cast<unsigned char>(c) >= 0x80; }

// Whether s[i] ends a path component: a separator, a control character, one that no Windows file name can hold, or a
// single quote or backtick around a path. Such a quote inside a word belongs to it ("O'Brien").
bool EndsPathComponent(const std::string& s, std::size_t i) {
    const char c = s[i];
    if (c == '\'' || c == '`') {
        return i == 0 || i + 1 >= s.size() || !IsNameChar(s[i - 1]) || !IsNameChar(s[i + 1]);
    }
    return IsPathSeparator(c) || static_cast<unsigned char>(c) < 0x20 || std::strchr("<>:\"|?*", c) != nullptr;
}

// End of the user's name in a profile path, for a component that starts at `begin`. A name can hold spaces only
// when a separator or a quote follows it directly, it is no longer than a name can be, and it has none of the
// characters that Windows forbids in one; anywhere else the first space ends it ("in C:\Users\ann then /tmp",
// "/home/ann token=ab/cd").
std::size_t ProfileNameEnd(const std::string& s, std::size_t begin) {
    constexpr std::size_t kLongestName = 96; // bytes; Windows allows 20 characters and may add the domain
    std::size_t end = begin;
    std::size_t firstSpace = kNpos;
    bool hasForbidden = false;
    while (end < s.size() && !EndsPathComponent(s, end)) {
        hasForbidden = hasForbidden || std::strchr("=+,;", s[end]) != nullptr;
        if (s[end] == ' ' && firstSpace == kNpos) {
            firstSpace = end;
        }
        ++end;
    }
    const bool isClosed = end < s.size() && (IsPathSeparator(s[end]) || std::strchr("\"'`", s[end]) != nullptr);
    const bool isWhole = isClosed && !hasForbidden && end > begin && end - begin <= kLongestName && s[end - 1] != ' ';
    return (isWhole || firstSpace == kNpos) ? end : firstSpace;
}

// End of the path component at `pos` when it is `folder` (lowercase), else kNpos.
std::size_t MatchFolder(const std::string& s, std::size_t pos, const char* folder) {
    const std::size_t end = MatchWordNoCase(s, pos, folder);
    return end != kNpos && (end == s.size() || s[end] == ' ' || EndsPathComponent(s, end)) ? end : kNpos;
}

std::size_t SkipSeparators(const std::string& s, std::size_t pos) {
    const std::size_t next = s.find_first_not_of("/\\", pos);
    return next == kNpos ? s.size() : next;
}

// True when the "://" whose ':' is at `colon` starts an http or https address.
bool StartsWebAddress(const std::string& s, std::size_t colon) {
    return s.compare(colon, 3, "://") == 0 && ((colon >= 4 && MatchWordNoCase(s, colon - 4, "http") == colon) ||
                                               (colon >= 5 && MatchWordNoCase(s, colon - 5, "https") == colon));
}

// Whether s[i] ends a web address, so that a path right after it is looked at again.
bool EndsWebAddress(const std::string& s, std::size_t i) {
    const char c = s[i];
    return c == ' ' || c == '\\' || c == ',' || c == ')' || c == ']' ||
           (c != '/' && c != ':' && c != '?' && EndsPathComponent(s, i));
}

struct Run {
    std::size_t Begin;
    std::size_t End;
};

// The maximal run of token characters around `pos` when RedactLongTokens would hide it, else an empty run at `pos`. A
// run around a '/' is never the commit hash that pass keeps.
Run LongRunAround(const std::string& s, std::size_t pos) {
    Run run = {pos, pos};
    while (run.Begin > 0 && IsLongTokenChar(s[run.Begin - 1])) {
        --run.Begin;
    }
    while (run.End < s.size() && IsLongTokenChar(s[run.End])) {
        ++run.End;
    }
    return run.End - run.Begin >= kLongTokenMin ? run : Run{pos, pos};
}

// True when the component that ends before the separators at `end` is `Users` or `home`.
bool FollowsProfileRoot(const std::string& s, std::size_t end) {
    while (end > 0 && IsPathSeparator(s[end - 1])) {
        --end;
    }
    for (const char* root : {"users", "home"}) {
        const std::size_t length = std::strlen(root);
        if (end > length && IsPathSeparator(s[end - length - 1]) && MatchWordNoCase(s, end - length, root) == end) {
            return true;
        }
    }
    return false;
}

// Once the start of a path is hidden, ReplaceUserFolders cannot tell that the rest of a name is one.
std::size_t WholeProfileNameEnd(const std::string& s, std::size_t begin, std::size_t end) {
    if (end >= s.size() || IsPathSeparator(s[end]) || IsParamValueChar(s[end])) {
        return end; // not inside a name
    }
    std::size_t nameBegin = end;
    while (nameBegin > begin && !IsPathSeparator(s[nameBegin - 1])) {
        --nameBegin;
    }
    if (nameBegin == begin) {
        return end;
    }
    const std::size_t nameEnd = ProfileNameEnd(s, nameBegin);
    if (nameEnd <= end || std::find(s.begin() + end, s.begin() + nameEnd, '=') != s.begin() + nameEnd) {
        return end; // an '=' can end the name of another secret, which has a value of its own
    }
    const std::size_t next = SkipSeparators(s, nameEnd);
    const bool isProfile =
        FollowsProfileRoot(s, nameBegin) ||
        (next > nameEnd && (MatchFolder(s, next, "appdata") != kNpos || MatchFolder(s, next, ".config") != kNpos));
    return isProfile ? nameEnd : end;
}

enum class LongRuns { Keep, Hide };

// Hides a long run of token characters on both sides of a name that ReplaceUserFolders takes out of it: `[user]` would
// split the run, and RedactLongTokens would measure only the pieces.
class LongRunHider {
  public:
    LongRunHider(const std::string& s, SpanRewriter& rewriter, LongRuns longRuns)
        : s_(s), rewriter_(rewriter), isActive_(longRuns == LongRuns::Hide) {}

    // Hides what stands before the separator at `separator`, unless it is hidden already.
    void HideStart(std::size_t separator) {
        if (!isActive_ || separator < hiddenEnd_ || s_[separator] != '/') {
            return;
        }
        // A name that HideRest hid can end inside this run.
        const std::size_t begin = std::max(LongRunAround(s_, separator).Begin, hiddenEnd_);
        if (begin < separator) {
            rewriter_.Replace(begin, kRedacted, separator);
        }
    }

    // Hides what follows the name that ends at `nameEnd`; returns where to go on.
    std::size_t HideRest(std::size_t nameEnd) {
        std::size_t end = nameEnd;
        while (isActive_ && end < s_.size() && s_[end] == '/') {
            const Run run = LongRunAround(s_, end);
            if (run.End == end) {
                break;
            }
            // The run can end inside the name of a second profile folder ("/home/ann.lee"): that name goes with it, and
            // can itself end inside another long run.
            const std::size_t lastBegin = s_.rfind('/', run.End - 1) + 1;
            end = FollowsProfileRoot(s_, lastBegin) ? std::max(run.End, ProfileNameEnd(s_, lastBegin)) : run.End;
        }
        if (end > nameEnd) {
            rewriter_.Replace(nameEnd, kRedacted, end);
            hiddenEnd_ = end;
        }
        return end;
    }

  private:
    const std::string& s_;
    SpanRewriter& rewriter_;
    bool isActive_;
    std::size_t hiddenEnd_ = 0;
};

// RedactUserFolders, in place. The cost stays linear with LongRuns::Hide too: a short run is scanned at most 40 times,
// and a long one is skipped once hidden.
void ReplaceUserFolders(std::string& s, LongRuns longRuns) {
    if (s.find_first_of("/\\") == kNpos) {
        return; // most log lines
    }
    static const char kUser[] = "[user]"; // not "<user>", which a rendered issue drops as an HTML tag
    SpanRewriter rewriter(s);
    std::size_t componentBegin = kNpos; // of the component that ends at `i`, when a separator precedes it
    bool inWebAddress = false;          // "/users/<name>" is an API route there
    LongRunHider hider(s, rewriter, longRuns);
    for (std::size_t i = 0; i < s.size();) {
        if (inWebAddress && s.compare(i, sizeof(kRedacted) - 1, kRedacted) == 0) {
            componentBegin = kNpos; // an earlier pass hid a part of this address, which goes on after it
            i += sizeof(kRedacted) - 1;
            continue;
        }
        if (!IsPathSeparator(s[i])) {
            if (EndsPathComponent(s, i)) {
                componentBegin = kNpos;
            }
            if (s[i] == ':' && StartsWebAddress(s, i)) {
                inWebAddress = true;
            } else if (EndsWebAddress(s, i)) {
                inWebAddress = false;
            }
            ++i;
            continue;
        }
        inWebAddress = inWebAddress && !EndsWebAddress(s, i);
        const std::size_t next = SkipSeparators(s, i);
        std::size_t folderEnd = MatchFolder(s, next, "users");
        if (folderEnd == kNpos) {
            folderEnd = MatchFolder(s, next, "home");
        }
        // C:\Users\<name>, /Users/<name>, /home/<name>, also below a share or a mounted drive.
        if (!inWebAddress && folderEnd != kNpos && folderEnd < s.size() && IsPathSeparator(s[folderEnd])) {
            const std::size_t nameBegin = SkipSeparators(s, folderEnd);
            const std::size_t nameEnd = ProfileNameEnd(s, nameBegin);
            componentBegin = kNpos; // the name is done; `AppData` after it must not replace it again
            i = nameEnd;
            if (nameEnd > nameBegin) {
                hider.HideStart(next - 1);
                rewriter.Replace(nameBegin, kUser, nameEnd);
                i = hider.HideRest(nameEnd);
                componentBegin = i > nameEnd ? i : kNpos;
            }
            continue;
        }
        // <name>\AppData and <name>/.config, wherever the profile folder is.
        if (componentBegin != kNpos && componentBegin < i &&
            (MatchFolder(s, next, "appdata") != kNpos || MatchFolder(s, next, ".config") != kNpos)) {
            hider.HideStart(componentBegin - 1);
            rewriter.Replace(componentBegin, kUser, i);
            const std::size_t restEnd = hider.HideRest(i);
            if (restEnd > i) {
                componentBegin = restEnd; // what is left of a name before a second `AppData`
                i = restEnd;
                continue;
            }
        }
        componentBegin = next;
        i = next;
    }
    rewriter.Finish(s);
}

} // namespace

std::string RedactUserFolders(const std::string& text) {
    std::string s(text);
    ReplaceUserFolders(s, LongRuns::Keep);
    return s;
}

std::string RedactLogLine(const std::string& line) {
    try {
        std::string s(line);
        // Strip CR/LF/ANSI first: a forged-newline or terminal-escape payload is neutralized before
        // secret-shape matching, and no later pass re-introduces a control byte, so the strip cannot
        // be evaded by hiding a control char mid-token (it is gone before the token is examined).
        StripControlAndAnsi(s);
        // URLs first: the '@' that ends a URL's password can lie inside the value that another pass replaces.
        RedactUrlPasswords(s);
        RedactAuthHeaders(s);
        RedactSecretParams(s);
        RedactEmails(s);
        RedactPrefixedTokens(s);
        RedactUuids(s);
        // Just before the long-token pass, which takes a run with '/' in it for a token: what that leaves of a path no
        // longer shows where the user's name ends. After the named secrets, whose text could pass for a name.
        ReplaceUserFolders(s, LongRuns::Hide);
        RedactLongTokens(s);
        return s;
    } catch (const std::exception&) {
        // Out of memory part-way (the passes only allocate; no other operation here throws). This is
        // the logger's own ingestion path, so it cannot log. Default: withhold the whole line, since
        // returning it would pass on text a later pass never examined. kRedacted fits the short-string
        // buffer, so building the result does not allocate.
        return std::string(kRedacted);
    }
}

std::string RedactLogText(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t nl = text.find('\n', start);
        const std::size_t end = (nl == std::string::npos) ? text.size() : nl;
        out += RedactLogLine(text.substr(start, end - start));
        if (nl == std::string::npos) {
            break;
        }
        out += '\n';
        start = nl + 1;
    }
    return out;
}

} // namespace privacy
} // namespace smatchet
