#pragma once

// UrlTokenBreakPure — which bytes end a URL inside free text, and the percent-encoding that keeps a whole URL
// together (work item 02, spec B1). Header-only and pure, so the link parser (JiraLinkGesturePure.cpp) and the
// drop splitter (DroppedTextPure.cpp) share one definition and cannot drift apart.
//
// Why both need it: a dragged link arrives as one entry of a URI list, so its end is known. But GLFW on X11
// percent-decodes the entry before the drop callback, so "?jql=project%20%3D%20EX&selectedIssue=ABC-1" reaches the
// parser with literal spaces, and the parser, which reads free text, would end the URL at the first one. The
// splitter encodes those bytes back before it hands the entry on.

#include <cstddef>
#include <string>

namespace smatchet {
namespace jira_links {

/// A byte that ends a URL inside free text: whitespace, a control byte or NUL, any non-ASCII byte, or one of
/// the brackets and quotes that text formats wrap links in.
inline bool EndsUrlToken(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u <= 0x20 || u >= 0x7F) {
        return true;
    }
    switch (c) {
    case '<':
    case '>':
    case '"':
    case '\'':
    case '`':
    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
    case '|':
        return true;
    default:
        return false;
    }
}

/// `url` with every byte that EndsUrlToken percent-encoded ("%20"), upper-case hex. A URL that has none of them is
/// returned unchanged. Linear; the result is at most three times as long.
inline std::string EncodeUrlTokenBreaks(const std::string& url) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(url.size());
    for (const char c : url) {
        if (EndsUrlToken(c)) {
            const unsigned char u = static_cast<unsigned char>(c);
            out.push_back('%');
            out.push_back(kHex[u >> 4]);
            out.push_back(kHex[u & 0x0F]);
        } else {
            out.push_back(c);
        }
    }
    return out;
}

} // namespace jira_links
} // namespace smatchet
