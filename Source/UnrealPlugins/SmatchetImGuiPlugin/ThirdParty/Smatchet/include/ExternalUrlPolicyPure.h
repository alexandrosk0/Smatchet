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
// up are allowed after the scheme (an IRI host or path). Header-only so the Unreal plugin shares the same check through
// its curated include set.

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
    };
    static_assert(sizeof(kNames) / sizeof(kNames[0]) ==
                      static_cast<std::size_t>(ExternalUrlVerdict::MailtoAttachment) + 1,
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

// True when a mailto query names a parameter that could attach a local file. Several mail clients have
// honoured `attach`, `attachment` or `file`; a percent-encoded name could spell any of them, so a name with
// '%' is refused too. Parameter names are matched case-insensitively; `queryPos` indexes the first '?'.
inline bool MailtoQueryHasAttachParam(const std::string& url, std::size_t queryPos) {
    std::size_t end = url.find('#', queryPos);
    if (end == std::string::npos) {
        end = url.size();
    }
    std::size_t start = queryPos + 1;
    while (start <= end) {
        // '?' splits too: RFC 6068 allows it inside a value, but a client that splits on it would see a new name.
        std::size_t amp = url.find_first_of("&?", start);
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
        const std::size_t hash = url.find('#', rest);
        if (query != std::string::npos && query < hash && detail::MailtoQueryHasAttachParam(url, query)) {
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

} // namespace urlpolicy
} // namespace smatchet

#endif // SMATCHET_EXTERNAL_URL_POLICY_PURE_H
