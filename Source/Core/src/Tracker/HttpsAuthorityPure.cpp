#include "Tracker/HttpsAuthorityPure.h"

#include "StringUtil.h"
#include "Tracker/UrlTokenBreakPure.h"

#include <cstddef>
#include <string>

namespace smatchet {
namespace web_address {

namespace {

const char kHttps[] = "https://";
const char kHttp[] = "http://";
const std::size_t kHttpLen = sizeof(kHttp) - 1;
const std::size_t kMaxLabelBytes = 63;

bool IsDigit(char c) { return c >= '0' && c <= '9'; }
bool IsAlnum(char c) { return IsDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
char ToLower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

/// True when [text, text + len) starts with `prefix` (lower case), compared without regard to ASCII case.
bool StartsWithNoCase(const char* text, std::size_t len, const char* prefix, std::size_t prefixLen) {
    if (len < prefixLen) {
        return false;
    }
    for (std::size_t i = 0; i < prefixLen; ++i) {
        if (ToLower(text[i]) != prefix[i]) {
            return false;
        }
    }
    return true;
}

/// Punctuation that follows a link in a sentence and is not part of it.
bool IsTrailingPunctuation(char c) { return c == '.' || c == ',' || c == ';' || c == ':' || c == '!' || c == '?'; }

/// One host label: 1-63 bytes of letters, digits and '-', with no '-' at either end.
bool ValidHostLabel(const std::string& host, std::size_t begin, std::size_t end) {
    if (end <= begin || end - begin > kMaxLabelBytes || host[begin] == '-' || host[end - 1] == '-') {
        return false;
    }
    for (std::size_t i = begin; i < end; ++i) {
        if (!IsAlnum(host[i]) && host[i] != '-') {
            return false;
        }
    }
    return true;
}

/// Every label of `host` is valid; an empty host, a leading dot, ".." and a trailing dot all fail.
bool ValidHost(const std::string& host) {
    std::size_t begin = 0;
    while (true) {
        const std::size_t dot = host.find('.', begin);
        const std::size_t end = dot == std::string::npos ? host.size() : dot;
        if (!ValidHostLabel(host, begin, end)) {
            return false;
        }
        if (dot == std::string::npos) {
            return true;
        }
        begin = dot + 1;
    }
}

/// 1-5 digits naming a port from 1 to 65535, with no leading zero (one spelling per port).
bool ValidPort(const std::string& port) {
    if (port.empty() || port.size() > 5 || port[0] == '0') {
        return false;
    }
    unsigned long value = 0;
    for (char c : port) {
        if (!IsDigit(c)) {
            return false;
        }
        value = value * 10 + static_cast<unsigned long>(c - '0');
    }
    return value >= 1 && value <= 65535;
}

} // namespace

std::size_t SchemeLength(const char* text, std::size_t len) {
    if (StartsWithNoCase(text, len, kHttps, kHttpsLen)) {
        return kHttpsLen;
    }
    return StartsWithNoCase(text, len, kHttp, kHttpLen) ? kHttpLen : 0;
}

std::size_t AuthorityEnd(const std::string& url, std::size_t begin) {
    const std::size_t end = url.find_first_of("/?#", begin);
    return end == std::string::npos ? url.size() : end;
}

bool NormalizeAuthority(const std::string& raw, std::string& out) {
    out.clear();
    if (raw.empty() || raw.size() > kMaxAuthorityBytes) {
        return false;
    }
    const std::size_t colon = raw.find(':');
    const std::string host = raw.substr(0, colon);
    if (!ValidHost(host)) {
        return false;
    }
    if (colon != std::string::npos && !ValidPort(raw.substr(colon + 1))) {
        return false;
    }
    out = ToLowerAsciiCopy(raw);
    return true;
}

bool ParseHttpsAuthority(const std::string& url, std::string& outAuthority) {
    outAuthority.clear();
    if (!StartsWithNoCase(url.data(), url.size(), kHttps, kHttpsLen)) {
        return false;
    }
    const std::size_t end = AuthorityEnd(url, kHttpsLen);
    return NormalizeAuthority(url.substr(kHttpsLen, end - kHttpsLen), outAuthority);
}

bool ReadUrlSpan(const char* text, std::size_t len, bool truncated, std::size_t at, UrlSpan& out) {
    if (at >= len || (at != 0 && IsAlnum(text[at - 1]))) {
        return false;
    }
    const std::size_t scheme = SchemeLength(text + at, len - at);
    if (scheme == 0) {
        return false;
    }
    std::size_t next = at + scheme;
    while (next < len && !jira_links::EndsUrlToken(text[next])) {
        ++next;
    }
    std::size_t end = next;
    while (end > at && IsTrailingPunctuation(text[end - 1])) {
        --end;
    }
    out.Begin = at;
    out.End = end;
    out.Next = next;
    out.Https = scheme == kHttpsLen;
    out.ReachesCut = next == len && truncated;
    return true;
}

} // namespace web_address
} // namespace smatchet
