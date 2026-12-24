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

} // namespace url_authority
} // namespace smatchet

#endif // SMATCHET_URL_AUTHORITY_PURE_H
