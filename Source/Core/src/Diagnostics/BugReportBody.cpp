// BugReportBody — the PURE half of BugReportService: dev-repo/PAT resolution,
// the title and the relay request. No cpr / no host symbols / no AppController, so the
// doctest rig links this TU directly. The heavy gather/submit half lives in
// BugReportService.cpp. docs/plans/shipped/log-a-bug-github.md.

#include "BugReportService.h"

#include "GitHubClientHelpers.h"
#include "StringUtil.h"
#include "Json/BoundedJsonParse.h"
#include "TextRedaction.h"
#include "Tracker/TrackerWebAddressPure.h"
#include "TrackerHttpPure.h"
#include "UrlAuthorityPure.h"
#include "Utf8RepairPure.h"

#include <algorithm>

namespace smatchet {
namespace diagnostics {

namespace {

// Split "owner/repo" -> {owner, repo}. Returns false on malformed input.
bool SplitOwnerRepo(const std::string& s, std::string& owner, std::string& repo) {
    const std::size_t slash = s.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= s.size()) {
        return false;
    }
    owner = s.substr(0, slash);
    repo = s.substr(slash + 1);
    return owner.find('/') == std::string::npos && repo.find('/') == std::string::npos;
}

// A report carries logs, a screenshot and sometimes a crash dump, so it never travels in clear text over a network.
bool IsUsableRelayUrl(const std::string& url) {
    const bool cleanBytes = std::none_of(url.begin(), url.end(), [](char ch) {
        const unsigned char c = static_cast<unsigned char>(ch);
        return c <= 0x20 || c == 0x7F;
    });
    const std::string origin = smatchet::url_authority::OriginOf(url);
    return cleanBytes && !origin.empty() &&
           (origin.compare(0, 8, "https://") == 0 || TrackerHttpPure::IsLoopbackHost(origin));
}

} // namespace

void TruncateUtf8(std::string& s, std::size_t cap) {
    if (s.size() <= cap) {
        return;
    }
    // Back off past continuation bytes (0b10xxxxxx) so the cut never splits a
    // UTF-8 sequence — GitHub 422s an invalid body/title (#989).
    std::size_t cut = cap;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    s.resize(cut);
}

std::string BuildIssueTitle(const std::string& userDescription) {
    // GitHub rejects titles over 256 chars; keep headroom for the prefix + an
    // ellipsis marker.
    const std::size_t kTitleCap = 200;
    const std::size_t nl = userDescription.find('\n');
    std::string firstLine = utf8::ReplaceInvalid(
        privacy::RedactUserFolders((nl == std::string::npos) ? userDescription : userDescription.substr(0, nl)));
    if (firstLine.empty()) {
        return "[Bug] Report from Smatchet";
    }
    if (firstLine.size() > kTitleCap) {
        TruncateUtf8(firstLine, kTitleCap);
        firstLine += u8"…";
    }
    return std::string("[Bug] ") + firstLine;
}

namespace {

const char* const kGitHubComApi = "https://api.github.com";

bool TrackerIsOnGitHubCom(const TrackerConfig& cfg) {
    const std::string url = TrimCopyAsciiWhitespace(cfg.GitHubBaseUrl);
    return url.empty() || smatchet::url_authority::OriginOf(url) == kGitHubComApi;
}

} // namespace

ResolvedBugTarget ResolveBugReportTarget(const TrackerConfig& cfg, const std::string& envToken) {
    ResolvedBugTarget out;

    // Relay mode (preferred for external distribution) — the server holds the
    // token, so the client needs no owner/repo/PAT. Overrides the direct path.
    if (!cfg.BugReportRelayUrl.empty()) {
        if (!IsUsableRelayUrl(cfg.BugReportRelayUrl)) {
            out.Error = "The bug-report relay address (bugreport_relay_url) must be an https:// address.";
            return out;
        }
        out.UseRelay = true;
        out.RelayUrl = cfg.BugReportRelayUrl;
        out.RelayKey = cfg.BugReportRelayKey;
        out.Ok = true;
        return out;
    }

    if (cfg.BugReportGitHubOwner.empty() || cfg.BugReportGitHubRepo.empty()) {
        out.Error = "Bug-report dev repo is not configured (set bugreport_github_owner and bugreport_github_repo, or "
                    "bugreport_relay_url, in smatchet_config.json; the Preferences window has no bug-report page).";
        return out;
    }
    out.Owner = cfg.BugReportGitHubOwner;
    out.Repo = cfg.BugReportGitHubRepo;

    // PAT: env -> opt-in persisted bug-report PAT ONLY. The bug reporter must NEVER
    // borrow the user's tracker GitHub PAT (cfg.GitHubPat) — that is a separate,
    // personal credential for a different purpose; conflating them would file under
    // the wrong identity / leak its scope. Dedicated token, or use relay mode.
    if (!envToken.empty()) {
        out.Pat = envToken;
    } else if (!cfg.BugReportGitHubPat.empty()) {
        out.Pat = cfg.BugReportGitHubPat;
    }
    if (out.Pat.empty()) {
        out.Error = "No bug-report GitHub token configured (set $SMATCHET_BUGREPORT_GITHUB_TOKEN, a dedicated "
                    "BugReportGitHubPat, or use relay mode). The tracker GitHub PAT is intentionally NOT used.";
        return out;
    }

    // baseUrl: the bug-report address, or github.com. The token is sent there, so the tracker's own server never stands
    // in for it: with a tracker elsewhere, which of the two the token belongs to has to be said.
    std::string baseUrl = cfg.BugReportGitHubBaseUrl;
    if (baseUrl.empty()) {
        if (!TrackerIsOnGitHubCom(cfg)) {
            out.Error = "Set bugreport_github_base_url in smatchet_config.json: https://api.github.com, "
                        "https://api.<name>.ghe.com, or https://<host>/api/v3 for GitHub Enterprise. The tracker uses "
                        "another server than github.com, so the server for bug reports has to be named.";
            return out;
        }
        baseUrl = kGitHubComApi;
    }
    const auto baseUrlValid = smatchet::github::IsValidGitHubBaseUrl(baseUrl);
    if (!baseUrlValid) {
        out.Error = "Bug-report GitHub base URL invalid: " + baseUrlValid.error();
        return out;
    }
    out.BaseUrl = baseUrl;

    // Assets target: explicit "owner/repo" -> reuse the issue repo.
    if (!cfg.BugReportAssetsRepo.empty()) {
        if (!SplitOwnerRepo(cfg.BugReportAssetsRepo, out.AssetsOwner, out.AssetsRepo)) {
            out.Error = "Bug-report assets repo must be 'owner/repo' (got '" + cfg.BugReportAssetsRepo + "').";
            return out;
        }
    } else {
        out.AssetsOwner = out.Owner;
        out.AssetsRepo = out.Repo;
    }

    out.Ok = true;
    return out;
}

bool IsTrustedUploadUrl(const std::string& baseUrl, const std::string& uploadUrl) {
    const std::string base = smatchet::url_authority::OriginOf(baseUrl);
    const std::string upload = smatchet::url_authority::OriginOf(uploadUrl);
    if (base == "https://api.github.com") {
        return upload == "https://uploads.github.com";
    }
    const std::string residency = base.compare(0, 8, "https://") == 0
                                      ? smatchet::web_address::GitHubResidencyWebHost(base.substr(8))
                                      : std::string();
    if (!residency.empty() && upload == "https://uploads." + residency) {
        return true; // assumed from uploads.github.com; the name is the configured customer's own
    }
    return upload == base && upload.compare(0, 8, "https://") == 0;
}

std::string BuildBugReportBrowseUrl(const std::string& baseUrl, const std::string& issueKey) {
    smatchet::github::ParsedIssueKey parsed;
    if (!smatchet::github::ParseGitHubIssueKey(issueKey, parsed)) {
        return std::string();
    }
    return smatchet::web_address::GitHubWebHost(baseUrl) + "/" + parsed.Owner + "/" + parsed.Repo + "/issues/" +
           std::to_string(parsed.Number);
}

nlohmann::json BuildRelayRequest(const std::string& title, const std::string& body, const std::string& screenshotBase64,
                                 bool censored, const std::string& dumpBase64, const std::string& dumpName) {
    nlohmann::json out = nlohmann::json::object();
    out["title"] = title;
    out["body"] = body;
    out["censored"] = censored;
    if (!screenshotBase64.empty()) {
        out["screenshotBase64"] = screenshotBase64;
    }
    if (!dumpBase64.empty()) {
        out["dumpBase64"] = dumpBase64;
        out["dumpName"] = dumpName.empty() ? std::string("crash.dmp") : dumpName;
    }
    return out;
}

bool RepoResponseSaysPrivate(long statusCode, const std::string& responseBody) {
    if (statusCode != 200) {
        return false;
    }
    std::string parseErr;
    const nlohmann::json j = smatchet::json_safe::ParseBounded(responseBody, parseErr);
    if (!parseErr.empty()) {
        return false;
    }
    // Check the type explicitly instead of `j.value("private", false)`: `value` returns
    // the fallback only for a MISSING key — for a present-but-wrong-typed one
    // (`"private": "true"`, `1`, `null`) it THROWS type_error.302. Callers treat a throw
    // as "not private", so the gate held either way, but by accident rather than by
    // design. find + is_boolean answers false for every non-boolean shape without
    // throwing, so the fail-closed rule is the code's own behaviour.
    if (!j.is_object()) {
        return false;
    }
    const auto it = j.find("private");
    return it != j.end() && it->is_boolean() && it->get<bool>();
}

std::string BuildCrashDumpMarkdown(const std::string& dumpName, const std::string& url) {
    const std::string name = dumpName.empty() ? std::string("crash.dmp") : dumpName;
    if (url.empty()) {
        return "_Crash minidump `" + name + "` kept locally (not uploaded)._";
    }
    return "[Crash minidump](" + url + ")";
}

} // namespace diagnostics
} // namespace smatchet
