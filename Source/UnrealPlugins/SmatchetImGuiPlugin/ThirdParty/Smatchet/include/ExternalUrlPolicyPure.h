#ifndef SMATCHET_EXTERNAL_URL_POLICY_PURE_H
#define SMATCHET_EXTERNAL_URL_POLICY_PURE_H

// Pure C++14, header-only, no platform headers. Decides whether a URL may be handed to the operating
// system's open verb (ShellExecuteW, open, xdg-open, FPlatformProcess::LaunchURL). Link text in ticket
// descriptions and comments is written by other people, and the OS open verb runs whatever handler a
// scheme or path maps to: file URLs and UNC paths open local or remote files, the ms-* and search-ms
// schemes start protocol handlers, a bare path runs a program. Every such path goes through this one
// check, which allows only http, https and mailto and parses strictly. The scheme must start at byte 0
// and follow the RFC 3986 grammar, so leading whitespace or a control character leaves no scheme. No
// control character, DEL, space or backslash may appear anywhere: Windows reads a backslash as a slash
// in a URL, and browsers drop tab, CR and LF, so either can disguise where a link really goes. http and
// https need two slashes and a non-empty host; mailto needs a non-empty address and may not carry a file-attach
// parameter; the whole URL is capped at kMaxExternalUrlBytes. The scheme is matched case-insensitively. Bytes from 0x80
// up are allowed after the scheme (an IRI host or path), but an http(s) authority may not hold an invisible or
// text-direction character, literal or percent-encoded, nor a "user@" part: either would show one host and open
// another. An allowed URL
// goes through EncodeExternalUrlForLaunch on its way to the launcher. Header-only so the Unreal plugin shares the same
// check through its curated include set.

#include <cstddef>
#include <string>

namespace smatchet {
namespace urlpolicy {

constexpr std::size_t kMaxExternalUrlBytes = 8192;

enum class ExternalUrlVerdict {
    Allowed,
    Empty,
    TooLong,
    ControlOrSpace,   // a C0 control, DEL or space anywhere (covers leading whitespace)
    Backslash,        // `\` anywhere (UNC paths, `https:\\host`)
    NoScheme,         // no RFC 3986 scheme before the first ':' (relative or rooted paths)
    SchemeNotAllowed, // a well-formed scheme other than http / https / mailto (a `C:` drive letter lands here)
    MissingHost,      // http(s) without `//` or with an empty host
    MissingAddress,   // `mailto:` with no address before any `?` or `#`
    MailtoAttachment, // a mailto parameter that some mail clients read as "attach this local file"
    DeceptiveHost,    // http(s) with an invisible or text-direction character, or a "user@" part, before the path
};

struct ExternalUrlCheck {
    ExternalUrlVerdict verdict = ExternalUrlVerdict::Empty;
    std::string scheme; // lower-cased; empty when no scheme was parsed
};

inline const char* ExternalUrlVerdictName(ExternalUrlVerdict v) {
    // Indexed by the enumerator order above; keep the two lists in step.
    static const char* const kNames[] = {
        "allowed",
        "empty",
        "too-long",
        "control-or-space",
        "backslash",
        "no-scheme",
        "scheme-not-allowed",
        "missing-host",
        "missing-address",
        "mailto-attachment",
        "deceptive-host",
    };
    static_assert(sizeof(kNames) / sizeof(kNames[0]) == static_cast<std::size_t>(ExternalUrlVerdict::DeceptiveHost) + 1,
                  "ExternalUrlVerdictName: one name per verdict");
    const std::size_t i = static_cast<std::size_t>(v);
    return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "unknown";
}

namespace detail {

inline bool IsAsciiAlpha(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

inline bool IsSchemeChar(unsigned char c) {
    return IsAsciiAlpha(c) || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
}

inline char AsciiLower(unsigned char c) { return static_cast<char>((c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c); }

// Host of an http(s) authority that starts at `pos` (just past "//"): everything up to the first '/', '?'
// or '#', minus any "userinfo@" prefix and any ":port" suffix (an IPv6 literal keeps its brackets).
inline bool HasNonEmptyHost(const std::string& url, std::size_t pos) {
    std::size_t end = url.find_first_of("/?#", pos);
    if (end == std::string::npos) {
        end = url.size();
    }
    if (pos >= end) {
        return false;
    }
    const std::size_t at = url.rfind('@', end - 1);
    if (at != std::string::npos && at >= pos) {
        pos = at + 1;
    }
    if (pos >= end) {
        return false;
    }
    if (url[pos] == '[') {
        const std::size_t close = url.find(']', pos);
        return close != std::string::npos && close < end && close > pos + 1;
    }
    const std::size_t colon = url.find(':', pos);
    const std::size_t hostEnd = (colon != std::string::npos && colon < end) ? colon : end;
    return hostEnd > pos;
}

// True when the http(s) authority that starts at `pos` has a "userinfo@" part. A link such as
// `https://accounts.example.com@203.0.113.7/login` shows a trusted name first and goes to the host
// after the '@'; browsers warn about or strip it, and a ticket link never needs it.
inline bool AuthorityHasUserInfo(const std::string& url, std::size_t pos) {
    std::size_t end = url.find_first_of("/?#", pos);
    if (end == std::string::npos) {
        end = url.size();
    }
    const std::size_t at = url.find('@', pos);
    return at != std::string::npos && at < end;
}

inline int HexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
}

// Code points that draw nothing or reorder the text around them: soft hyphen, combining grapheme joiner,
// Arabic letter mark, Hangul fillers, Mongolian variation selectors and vowel separator, zero-width space /
// joiners / direction marks, line and paragraph separators, embeddings and overrides, word joiner and
// invisible operators, isolates and deprecated format controls, variation selectors, BOM, the blank
// Braille pattern, and the tag block.
inline bool IsInvisibleOrBidi(unsigned long cp) {
    return cp == 0x00AD || cp == 0x034F || cp == 0x061C || cp == 0x115F || cp == 0x1160 ||
           (cp >= 0x180B && cp <= 0x180F) || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x2028 && cp <= 0x202E) ||
           (cp >= 0x2060 && cp <= 0x206F) || cp == 0x2800 || cp == 0x3164 || (cp >= 0xFE00 && cp <= 0xFE0F) ||
           cp == 0xFEFF || cp == 0xFFA0 || (cp >= 0xE0000 && cp <= 0xE0FFF);
}

// True when the authority that starts at `pos` (just past "//", userinfo and port included) holds such a
// character. Browsers percent-decode a host, so `%E2%80%8B` counts as the character it spells. Every code
// point above takes two to four UTF-8 bytes; other sequences are skipped byte by byte.
inline bool AuthorityHasInvisibleOrBidi(const std::string& url, std::size_t pos) {
    std::size_t end = url.find_first_of("/?#", pos);
    if (end == std::string::npos) {
        end = url.size();
    }
    std::string bytes;
    bytes.reserve(end - pos);
    for (std::size_t i = pos; i < end; ++i) {
        if (url[i] == '%' && end - i > 2 && HexValue(url[i + 1]) >= 0 && HexValue(url[i + 2]) >= 0) {
            bytes.push_back(static_cast<char>(HexValue(url[i + 1]) * 16 + HexValue(url[i + 2])));
            i += 2;
        } else {
            bytes.push_back(url[i]);
        }
    }
    const auto at = [&bytes](std::size_t i) -> unsigned long {
        return i < bytes.size() ? static_cast<unsigned char>(bytes[i]) : 0UL;
    };
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const unsigned long b0 = at(i);
        const unsigned long b1 = at(i + 1);
        const unsigned long b2 = at(i + 2);
        const unsigned long b3 = at(i + 3);
        if ((b1 & 0xC0U) != 0x80U) {
            continue;
        }
        if ((b0 & 0xE0U) == 0xC0U && IsInvisibleOrBidi(((b0 & 0x1FU) << 6) | (b1 & 0x3FU))) {
            return true;
        }
        if ((b0 & 0xF0U) == 0xE0U && (b2 & 0xC0U) == 0x80U &&
            IsInvisibleOrBidi(((b0 & 0x0FU) << 12) | ((b1 & 0x3FU) << 6) | (b2 & 0x3FU))) {
            return true;
        }
        if ((b0 & 0xF8U) == 0xF0U && (b2 & 0xC0U) == 0x80U && (b3 & 0xC0U) == 0x80U &&
            IsInvisibleOrBidi(((b0 & 0x07U) << 18) | ((b1 & 0x3FU) << 12) | ((b2 & 0x3FU) << 6) | (b3 & 0x3FU))) {
            return true;
        }
    }
    return false;
}

// True when a mailto query names a parameter that could attach a local file. Several mail clients have
// honoured `attach`, `attachment` or `file`; a percent-encoded name could spell any of them, so a name with
// '%' is refused too. Parameter names are matched case-insensitively; `queryPos` indexes the first '?'.
inline bool MailtoQueryHasAttachParam(const std::string& url, std::size_t queryPos) {
    // Scan to the end of the URL, not just to '#': a client that takes everything after the first '?' as the
    // query would read a name placed after a fragment. '?' and '#' split like '&' for the same reason.
    const std::size_t end = url.size();
    std::size_t start = queryPos + 1;
    while (start <= end) {
        std::size_t amp = url.find_first_of("&?#", start);
        if (amp == std::string::npos || amp > end) {
            amp = end;
        }
        std::size_t nameEnd = url.find('=', start);
        if (nameEnd == std::string::npos || nameEnd > amp) {
            nameEnd = amp;
        }
        std::string name;
        name.reserve(nameEnd - start);
        for (std::size_t i = start; i < nameEnd; ++i) {
            name.push_back(AsciiLower(static_cast<unsigned char>(url[i])));
        }
        if (name.find('%') != std::string::npos || name.find("attach") != std::string::npos || name == "file") {
            return true;
        }
        start = amp + 1;
    }
    return false;
}

} // namespace detail

inline ExternalUrlCheck CheckExternalUrl(const std::string& url) {
    ExternalUrlCheck out;
    if (url.empty()) {
        out.verdict = ExternalUrlVerdict::Empty;
        return out;
    }
    if (url.size() > kMaxExternalUrlBytes) {
        out.verdict = ExternalUrlVerdict::TooLong;
        return out;
    }
    for (const char ch : url) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c <= 0x20 || c == 0x7F) {
            out.verdict = ExternalUrlVerdict::ControlOrSpace;
            return out;
        }
        if (c == '\\') {
            out.verdict = ExternalUrlVerdict::Backslash;
            return out;
        }
    }

    // RFC 3986 scheme from byte 0. A first byte that is not ALPHA, or any non-scheme byte before the
    // first ':', means no scheme (a relative path, `/etc/x`, `//host/share`, `?q`, ...).
    if (!detail::IsAsciiAlpha(static_cast<unsigned char>(url[0]))) {
        out.verdict = ExternalUrlVerdict::NoScheme;
        return out;
    }
    std::size_t colon = 0;
    while (colon < url.size() && url[colon] != ':') {
        if (!detail::IsSchemeChar(static_cast<unsigned char>(url[colon]))) {
            out.verdict = ExternalUrlVerdict::NoScheme;
            return out;
        }
        ++colon;
    }
    if (colon == url.size()) {
        out.verdict = ExternalUrlVerdict::NoScheme;
        return out;
    }
    out.scheme.reserve(colon);
    for (std::size_t i = 0; i < colon; ++i) {
        out.scheme.push_back(detail::AsciiLower(static_cast<unsigned char>(url[i])));
    }

    const std::size_t rest = colon + 1;
    if (out.scheme == "http" || out.scheme == "https") {
        if (url.compare(rest, 2, "//") != 0 || !detail::HasNonEmptyHost(url, rest + 2)) {
            out.verdict = ExternalUrlVerdict::MissingHost;
            return out;
        }
        if (detail::AuthorityHasInvisibleOrBidi(url, rest + 2) || detail::AuthorityHasUserInfo(url, rest + 2)) {
            out.verdict = ExternalUrlVerdict::DeceptiveHost;
            return out;
        }
        out.verdict = ExternalUrlVerdict::Allowed;
        return out;
    }
    if (out.scheme == "mailto") {
        const std::size_t addrEnd = url.find_first_of("?#", rest);
        if ((addrEnd == std::string::npos ? url.size() : addrEnd) == rest) {
            out.verdict = ExternalUrlVerdict::MissingAddress;
            return out;
        }
        const std::size_t query = url.find('?', rest);
        if (query != std::string::npos && detail::MailtoQueryHasAttachParam(url, query)) {
            out.verdict = ExternalUrlVerdict::MailtoAttachment;
            return out;
        }
        out.verdict = ExternalUrlVerdict::Allowed;
        return out;
    }
    out.verdict = ExternalUrlVerdict::SchemeNotAllowed;
    return out;
}

inline bool IsExternalUrlAllowed(const std::string& url) {
    return CheckExternalUrl(url).verdict == ExternalUrlVerdict::Allowed;
}

// An allowed URL as it is handed to a launcher. The characters RFC 3986 never allows in a URL but
// CheckExternalUrl lets through are percent-encoded, because a launcher or the handler it starts may build a
// command line from the URL, where a quote ends the argument. Existing escapes and bytes from 0x80 up are left
// alone, so encoding twice changes nothing.
inline std::string EncodeExternalUrlForLaunch(const std::string& url) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(url.size());
    for (const char ch : url) {
        const unsigned char c = static_cast<unsigned char>(ch);
        const bool unsafe = c <= 0x20 || c == 0x7F || c == '"' || c == '<' || c == '>' || c == '\\' || c == '^' ||
                            c == '`' || c == '{' || c == '|' || c == '}';
        if (unsafe) {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0FU]);
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

// Check `url` and write its launch form to `outLaunchUrl` (empty unless the verdict is Allowed). The encoded form
// is checked too: encoding can push a URL over the length cap or put a '%' in a mailto parameter name, and a host
// opener that repeats the check would then refuse it silently.
inline ExternalUrlCheck PrepareExternalUrlForLaunch(const std::string& url, std::string& outLaunchUrl) {
    outLaunchUrl.clear();
    ExternalUrlCheck check = CheckExternalUrl(url);
    if (check.verdict != ExternalUrlVerdict::Allowed) {
        return check;
    }
    std::string encoded = EncodeExternalUrlForLaunch(url);
    check = CheckExternalUrl(encoded);
    if (check.verdict == ExternalUrlVerdict::Allowed) {
        outLaunchUrl.swap(encoded);
    }
    return check;
}

} // namespace urlpolicy
} // namespace smatchet

#endif // SMATCHET_EXTERNAL_URL_POLICY_PURE_H
