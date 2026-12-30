#pragma once

// Reads web addresses out of untrusted text: where one starts and ends, and which host it names. The Jira links
// (JiraLinkGesturePure.h) and the links of the other trackers use the same rules. Pure: no I/O, no logging.

#include <cstddef>
#include <string>

namespace smatchet {
namespace web_address {

constexpr std::size_t kMaxAuthorityBytes = 253;
constexpr std::size_t kHttpsLen = 8; ///< "https://"

/// The bytes of "https://" (8) or "http://" (7) at the start of the text, in any case; 0 for neither.
std::size_t SchemeLength(const char* text, std::size_t len);

/// The end of the authority that starts at `begin`: the first '/', '?' or '#', or the end of `url`.
std::size_t AuthorityEnd(const std::string& url, std::size_t begin);

/// The grammar of ParseHttpsAuthority on the authority alone ("host" or "host:port"). Lower-cases on success.
bool NormalizeAuthority(const std::string& raw, std::string& out);

/// The authority of an https URL, by a strict grammar. `url` must start with "https://" (any case). The
/// authority ends at the first '/', '?' or '#', or at the end of `url`. Its bytes may only be a-z A-Z 0-9
/// '.' '-' ':'. False for: an empty or over-long authority; an empty label (a leading dot, "..", a trailing
/// dot); a label over 63 bytes or with a '-' at either end; more than one ':'; a port outside 1-65535 or
/// written with a leading zero.
/// So user-info ('@'), '%', a backslash, brackets and non-ASCII bytes all fail. Fills the lower-cased authority.
bool ParseHttpsAuthority(const std::string& url, std::string& outAuthority);

/// One http or https address in a text.
struct UrlSpan {
    std::size_t Begin = 0;
    std::size_t End = 0;  ///< without the punctuation that follows a link in a sentence
    std::size_t Next = 0; ///< the first byte after it, punctuation included: where a scan goes on
    bool Https = false;
    bool ReachesCut = false; ///< it touches the end of a cut text, so its own end is unknown
};

/// Reads the address that starts at text[at]. False when none does: no scheme, or in the middle of a word.
bool ReadUrlSpan(const char* text, std::size_t len, bool truncated, std::size_t at, UrlSpan& out);

} // namespace web_address
} // namespace smatchet
