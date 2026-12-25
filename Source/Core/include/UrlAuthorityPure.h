#ifndef SMATCHET_URL_AUTHORITY_PURE_H
#define SMATCHET_URL_AUTHORITY_PURE_H

#include "StringUtil.h"

#include <algorithm>
#include <cstddef>
#include <string>

namespace smatchet {
namespace url_authority {

/// True when two URL parsers could read a different host out of `authority` (the part between "://" and the
/// first '/', '?' or '#'): '@' puts a user name and password in front of the real host, a NUL ends the URL for
/// a C API such as curl's, and a backslash, '%', space or other control character may or may not end the host.
/// Anything but a port after the host ("[site].other", "site:.other") is refused for the same reason.
/// A host allowlist that decides who receives the tracker credentials refuses such a URL, never interprets it.
inline bool IsAmbiguous(const std::string& authority) {
    const bool badByte = std::any_of(authority.begin(), authority.end(), [](char ch) {
        const unsigned char c = static_cast<unsigned char>(ch);
        return c <= 0x20 || c == 0x7F || c == '@' || c == '\\' || c == '%';
    });
    if (badByte) {
        return true;
    }
    std::size_t hostEnd = authority.find(':');
    if (!authority.empty() && authority.front() == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos) {
            return true;
        }
        hostEnd = close + 1;
    }
    if (hostEnd == std::string::npos || hostEnd == authority.size()) {
        return false; // no port
    }
    return authority[hostEnd] != ':' || authority.find_first_not_of("0123456789", hostEnd + 1) != std::string::npos;
}

/// "scheme://host[:port]" of an http(s) URL, lowercased and without the scheme's default port. Empty for any other
/// scheme, a missing host or an ambiguous authority. Two spellings of one host may compare unequal, which only
/// costs a request its credentials.
inline std::string OriginOf(const std::string& url) {
    const std::size_t schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) {
        return std::string();
    }
    const std::string scheme = ToLowerAsciiCopy(url.substr(0, schemeEnd));
    const bool https = scheme == "https";
    if (!https && scheme != "http") {
        return std::string();
    }
    const std::size_t start = schemeEnd + 3;
    const std::size_t end = url.find_first_of("/?#", start);
    std::string authority = url.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (authority.empty() || IsAmbiguous(authority)) {
        return std::string();
    }
    const std::string defaultPort = https ? ":443" : ":80";
    if (authority.size() > defaultPort.size() &&
        authority.compare(authority.size() - defaultPort.size(), defaultPort.size(), defaultPort) == 0) {
        authority.resize(authority.size() - defaultPort.size());
    }
    return scheme + "://" + ToLowerAsciiCopy(authority);
}

enum class RedirectStep {
    Refuse,          ///< do not request the target at all
    DropCredentials, ///< another scheme, host or port: request it without the credentials
    KeepCredentials  ///< the same origin
};

/// How a request that may carry credentials follows a redirect. A step from https to http is refused, so neither
/// the credentials nor the file travel in the clear, and so is a target that is not an unambiguous http(s) URL.
inline RedirectStep DecideRedirect(const std::string& fromUrl, const std::string& toUrl) {
    const std::string from = OriginOf(fromUrl);
    const std::string to = OriginOf(toUrl);
    if (from.empty() || to.empty() || (from.rfind("https://", 0) == 0 && to.rfind("https://", 0) != 0)) {
        return RedirectStep::Refuse;
    }
    return from == to ? RedirectStep::KeepCredentials : RedirectStep::DropCredentials;
}

/// True when a `Location` value, exactly as the server sent it, names a host in a way that is ambiguous
/// (IsAmbiguous). Read as loosely as the HTTP library reads it: libcurl takes one to three slashes or
/// backslashes after "scheme:" as the start of the host, so "https:/a@b/" counts as naming one here too.
/// A relative reference names no host and is never ambiguous.
inline bool IsAmbiguousLocation(const std::string& location) {
    const auto isAlpha = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
    const auto isSlash = [](char c) { return c == '/' || c == '\\'; };
    const std::size_t size = location.size();
    std::size_t i = location.find_first_not_of(" \t");
    if (i == std::string::npos) {
        return false;
    }
    std::size_t minSlashes = 2; // a scheme-relative reference: "//host"
    if (isAlpha(location[i])) {
        // A scheme: a letter, then letters, digits, '+', '-' or '.', then ':'.
        std::size_t j = i + 1;
        while (j < size && (isAlpha(location[j]) || (location[j] >= '0' && location[j] <= '9') || location[j] == '+' ||
                            location[j] == '-' || location[j] == '.')) {
            ++j;
        }
        if (j >= size || location[j] != ':') {
            return false; // a relative path
        }
        i = j + 1;
        minSlashes = 1;
    }
    std::size_t authorityStart = i;
    while (authorityStart < size && isSlash(location[authorityStart])) {
        ++authorityStart;
    }
    if (authorityStart - i < minSlashes) {
        return false;
    }
    std::size_t end = location.find_first_of("/?#", authorityStart);
    if (end == std::string::npos) {
        end = size;
    }
    while (end > authorityStart && (location[end - 1] == ' ' || location[end - 1] == '\t')) {
        --end; // trailing blanks of a value that is only an origin
    }
    return IsAmbiguous(location.substr(authorityStart, end - authorityStart));
}

/// True when any `Location` header in a raw response header block is ambiguous (IsAmbiguousLocation).
///
/// DecideRedirect judges the target as the HTTP library resolved it, and a library may tidy the address
/// first: libcurl 8 drops a user name and password from a redirect target, so "https://site@other/" arrives
/// as "https://other/" and no longer shows what was sent. The rule is to refuse such an address, never to
/// interpret it, so the header is also judged as received. Every Location line counts: which of several a
/// library acts on is its own choice.
inline bool AnyLocationHeaderIsAmbiguous(const std::string& rawHeaders) {
    static const char kName[] = "location:";
    const std::size_t nameLength = sizeof(kName) - 1;
    std::size_t lineStart = 0;
    while (lineStart < rawHeaders.size()) {
        std::size_t lineEnd = rawHeaders.find('\n', lineStart);
        if (lineEnd == std::string::npos) {
            lineEnd = rawHeaders.size();
        }
        std::size_t valueEnd = lineEnd;
        if (valueEnd > lineStart && rawHeaders[valueEnd - 1] == '\r') {
            --valueEnd;
        }
        if (valueEnd - lineStart >= nameLength && ToLowerAsciiCopy(rawHeaders.substr(lineStart, nameLength)) == kName &&
            IsAmbiguousLocation(rawHeaders.substr(lineStart + nameLength, valueEnd - lineStart - nameLength))) {
            return true;
        }
        lineStart = lineEnd + 1;
    }
    return false;
}

} // namespace url_authority
} // namespace smatchet

#endif // SMATCHET_URL_AUTHORITY_PURE_H
