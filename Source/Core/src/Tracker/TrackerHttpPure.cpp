#include "TrackerHttpPure.h"

#include "AiErrorRedact.h"
#include "Json/BoundedJsonParse.h"
#include "StringUtil.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace TrackerHttpPure {

namespace {

// Strip scheme, userinfo, path/query, and an optional :port from a base URL, leaving the
// bare host. Handles bracketed IPv6 (`[::1]:443`). Returns lowercased host.
std::string HostFromBase(const std::string& rawBase) {
    std::string s = TrimCopyIsspace(rawBase);
    const std::size_t scheme = s.find("://");
    if (scheme != std::string::npos) {
        s = s.substr(scheme + 3);
    }
    // Cut at the first path/query/fragment delimiter.
    const std::size_t pathCut = s.find_first_of("/?#");
    if (pathCut != std::string::npos) {
        s = s.substr(0, pathCut);
    }
    // Drop userinfo (user:pass@host). The last '@' ends it, as libcurl reads it: with the first one,
    // "x@localhost:1@host" would pass for this machine.
    const std::size_t at = s.rfind('@');
    if (at != std::string::npos) {
        s = s.substr(at + 1);
    }
    return ToLowerAsciiCopy(s);
}

} // namespace

SslConfig ResolveSslConfig(const std::string& caBundlePath) {
    SslConfig out;
    if (caBundlePath.empty()) {
        return out; // {"", false} — keep libcurl's default CAINFO (desktop / system store).
    }
    out.caInfoPath = caBundlePath;
    out.attach = true;
    return out;
}

namespace {
// Set once at boot before the first tracker HTTP request, then read-only for the process
// lifetime. Function-local static so init order is well-defined across TUs; not synchronized
// (set-once-before-use contract — see header).
std::string& CaBundlePathStorage() {
    static std::string path;
    return path;
}
} // namespace

void SetCaBundlePath(const std::string& path) { CaBundlePathStorage() = path; }

const std::string& GetCaBundlePath() { return CaBundlePathStorage(); }

bool IsLoopbackHost(const std::string& host) {
    std::string h = HostFromBase(host); // also handles a bare host with no scheme.
    if (h.empty()) {
        return false;
    }
    // Bracketed IPv6 — strip brackets and an optional :port outside them.
    if (h.front() == '[') {
        const std::size_t close = h.find(']');
        if (close != std::string::npos) {
            h = h.substr(1, close - 1);
        }
    } else {
        // Strip a trailing port suffix (IPv4 or hostname). A bare IPv6 loopback has colons
        // but no port, so treat the last colon as a port separator only when there is one.
        const std::size_t firstColon = h.find(':');
        const std::size_t lastColon = h.rfind(':');
        if (firstColon != std::string::npos && firstColon == lastColon) {
            h = h.substr(0, firstColon);
        }
    }
    if (h == "localhost" || h == "::1") {
        return true;
    }
    // 127.0.0.0/8 — require a dotted-quad of digits so a hostname like "127.example.com"
    // (which merely starts with "127.") is NOT mistaken for the loopback block.
    if (h.compare(0, 4, "127.") == 0) {
        int dots = 0;
        for (char c : h) {
            if (c == '.') {
                ++dots;
            } else if (c < '0' || c > '9') {
                return false; // a non-digit, non-dot char => it's a hostname, not 127.x.x.x.
            }
        }
        return dots == 3;
    }
    return false;
}

namespace {

constexpr std::size_t kHttpPrefixLen = 7; // strlen("http://")

bool HasHttpPrefix(const std::string& trimmed) {
    return ToLowerAsciiCopy(trimmed.substr(0, kHttpPrefixLen)) == "http://";
}

// "scheme://" in front of the authority. A "://" further on (in a path or a query) is not a scheme.
bool HasScheme(const std::string& trimmed) {
    const std::size_t sep = trimmed.find("://");
    return sep != std::string::npos && sep > 0 && trimmed.find_first_of("/?#") == sep + 1;
}

} // namespace

bool ShouldUpgradeCleartextBase(const std::string& rawBase) {
    const std::string s = TrimCopyIsspace(rawBase);
    // libcurl sends a URL without a scheme over http://, so "tracker.example.com" is as cleartext as
    // "http://tracker.example.com".
    if (HasScheme(s) ? !HasHttpPrefix(s) : HostFromBase(s).empty()) {
        return false; // another scheme, or nothing that names a host
    }
    return !IsLoopbackHost(s);
}

std::string UpgradeCleartextBase(const std::string& rawBase) {
    if (!ShouldUpgradeCleartextBase(rawBase)) {
        return rawBase;
    }
    const std::string trimmed = TrimCopyIsspace(rawBase);
    return "https://" + (HasHttpPrefix(trimmed) ? trimmed.substr(kHttpPrefixLen) : trimmed);
}

long ParseRetryAfterSeconds(const std::string& value) {
    const std::string s = TrimCopyIsspace(value);
    // Delta-seconds form only: 1-6 digits (999999 s ≈ 11.5 days is already far past any
    // real throttle window; longer runs are garbage and would overflow smaller longs).
    if (s.empty() || s.size() > 6) {
        return -1;
    }
    for (char c : s) {
        if (c < '0' || c > '9') {
            return -1; // HTTP-date form or garbage — callers fall back to plain backoff
        }
    }
    return std::stol(s);
}

long ComputeTrackerRetryDelayMs(int attempt, long baseMs, long expCapMs, long retryAfterSec, long honorCapMs) {
    long delayMs = baseMs;
    for (int i = 1; i < attempt; ++i) {
        delayMs *= 2;
        if (delayMs >= expCapMs) {
            delayMs = expCapMs;
            break;
        }
    }
    if (retryAfterSec >= 0) {
        long honoredMs = (retryAfterSec > honorCapMs / 1000) ? honorCapMs : retryAfterSec * 1000;
        if (honoredMs > delayMs) {
            delayMs = honoredMs;
        }
    }
    return delayMs;
}

Result<bool, TrackerError> ClassifyIssueExistsProbe(long statusCode) {
    using ProbeResult = Result<bool, TrackerError>;
    if (statusCode == 200) {
        return ProbeResult::Ok(true);
    }
    if (statusCode == 404) {
        return ProbeResult::Ok(false);
    }
    if (statusCode >= 200 && statusCode < 300) {
        return ProbeResult::Err(TrackerErrorUnknown("ProbeIssueExists: unexpected 2xx", static_cast<int>(statusCode)));
    }
    return ProbeResult::Err(TrackerErrorFromHttpStatus(static_cast<int>(statusCode), "ProbeIssueExists HTTP error"));
}

Result<bool, TrackerError> ClassifyGitHubIssueExistsProbe(long statusCode, const std::string& body) {
    using ProbeResult = Result<bool, TrackerError>;
    if (statusCode != 410) {
        return ClassifyIssueExistsProbe(statusCode);
    }
    // Only GitHub's own deletion message counts. A 410 also answers for a repository whose Issues are
    // disabled, and a substring test would read a message such as "...was not deleted" as a deletion
    // and purge cached issues that still exist.
    std::string parseErr;
    const nlohmann::json parsed = smatchet::json_safe::ParseBounded(body, parseErr);
    if (parseErr.empty() && parsed.is_object()) {
        const auto message = parsed.find("message");
        if (message != parsed.end() && message->is_string()) {
            std::string lowered = message->get<std::string>();
            std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lowered == "this issue was deleted") {
                return ProbeResult::Ok(false);
            }
        }
    }
    return ProbeResult::Err(
        TrackerErrorInvalidRequest("ProbeIssueExists: 410 Gone without a deletion (are Issues disabled?)", 410));
}

} // namespace TrackerHttpPure

// IsTrackerTransportErrorText was deleted here in N12 slice 3 — see TrackerHttpPure.h.

std::string RedactHttpBodyForLog(const std::string& body) {
    // Strip reflected tokens (Bearer / api_key / Authorization / sk- / ghp_ …) via the
    // shared cpr-free redactor, which also caps length to kMaxProviderErrorBodyChars.
    return smatchet::ai::pure::RedactProviderErrorBody(body);
}
