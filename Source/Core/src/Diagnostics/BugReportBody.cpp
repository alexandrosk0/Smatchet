// BugReportBody — the PURE half of BugReportService: dev-repo/PAT resolution +
// markdown body assembly. No cpr / no host symbols / no AppController, so the
// doctest rig links this TU directly. The heavy gather/submit half lives in
// BugReportService.cpp. docs/plans/shipped/log-a-bug-github.md.

#include "BugReportService.h"

#include "GitHubClientHelpers.h"
#include "StringUtil.h"
#include "Json/BoundedJsonParse.h"
#include "TextRedaction.h"
#include "TrackerHttpPure.h"
#include "UrlAuthorityPure.h"
#include "Utf8RepairPure.h"

#include <algorithm>
#include <sstream>

namespace smatchet {
namespace diagnostics {

namespace {

// GitHub rejects issue bodies over 65536 bytes. Leave headroom for the closing
// markdown we always append after the (potentially truncated) log block.
const std::size_t kBodyHardCap = 60000;

// Per-block caps so no single input can starve the others (issue #989: an
// uncapped crash-mode description — it embeds a 200-line log tail — or a large
// audit-event dump pushed the body past 65536, and the byte-level backstop cut
// mid-UTF-8 → GitHub 422 "Validation Failed" → relay 502).
const std::size_t kDescriptionCap = 24000;
const std::size_t kAuditJsonCap = 12000;

// Paths and log text can hold bytes that are not UTF-8, on which a plain dump throws.
std::string DumpForReport(const nlohmann::json& value) {
    return value.dump(2, ' ', false, nlohmann::json::error_handler_t::replace);
}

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
            out.Error = "Set bugreport_github_base_url in smatchet_config.json: https://api.github.com, or "
                        "https://<host>/api/v3 for GitHub Enterprise. The tracker uses another server than github.com, "
                        "so the server for bug reports has to be named.";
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
    return upload == base && upload.compare(0, 8, "https://") == 0;
}

bool HasScreenshotToSend(const BugReportOptions& opts) {
    return opts.IncludeScreenshot && opts.Censored && !opts.ScreenshotAbsPath.empty();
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

std::string BuildMarkdownBody(const BugReportOptions& opts, const ContextBundle& bundle,
                              const std::string& screenshotMarkdown) {
    const nlohmann::json& env = bundle.Env;
    auto envStr = [&env](const char* key) -> std::string {
        return env.is_object() ? env.value(key, std::string()) : std::string();
    };

    std::ostringstream head;
    head << "## Bug report\n\n";
    head << "| Field | Value |\n|---|---|\n";
    head << "| Version | " << envStr("version") << " |\n";
    head << "| Build | " << envStr("build_tag") << " |\n";
    // Arch cell = compile-time build target, annotated with the native silicon
    // when the process is emulated (x86_64 under Prism on arm64) or the host
    // machine otherwise differs. Both annotation inputs are optional.
    const std::string buildArch = envStr("arch");
    std::string archCell = buildArch;
    if (env.is_object()) {
        const std::string hostArch = env.value("host_arch", std::string());
        if (env.value("emulated", false) && !hostArch.empty()) {
            archCell += " (emulated on " + hostArch + ")";
        } else if (!hostArch.empty() && hostArch != buildArch) {
            archCell += " (native host " + hostArch + ")";
        }
    }
    head << "| OS / Arch | " << envStr("os") << " / " << archCell << " |\n";
    head << "| Active tracker | " << envStr("tracker") << " |\n";
    head << "| Captured (UTC) | " << envStr("utc") << " |\n\n";
    head << "### Description\n\n";
    // The repository may be public, so no part of the report names the user's folder. After a crash the description
    // holds a log tail and the dump's path.
    std::string desc = opts.UserDescription.empty()
                           ? "_(no description provided)_"
                           : utf8::ReplaceInvalid(privacy::RedactUserFolders(opts.UserDescription));
    if (desc.size() > kDescriptionCap) {
        TruncateUtf8(desc, kDescriptionCap);
        desc += "\n\n… _(description truncated — full text exceeded the issue-body budget)_";
    }
    head << desc << "\n\n";
    if (!screenshotMarkdown.empty()) {
        head << screenshotMarkdown << "\n\n";
    }

    // Tail = audit + env blocks, each capped (audit dumps scale with the trail).
    std::ostringstream tail;
    if (bundle.AuditEvents.is_array() && !bundle.AuditEvents.empty()) {
        std::string auditJson = privacy::RedactUserFolders(DumpForReport(bundle.AuditEvents));
        const bool auditCut = auditJson.size() > kAuditJsonCap;
        if (auditCut) {
            TruncateUtf8(auditJson, kAuditJsonCap);
        }
        tail << "<details><summary>Recent audit events (" << bundle.AuditEvents.size() << ")</summary>\n\n";
        tail << "```json\n" << auditJson << (auditCut ? "\n… (truncated)" : "") << "\n```\n\n</details>\n\n";
    }
    if (env.is_object() && env.contains("summary")) {
        tail << "<details><summary>Environment</summary>\n\n";
        tail << "```json\n" << privacy::RedactUserFolders(DumpForReport(env["summary"])) << "\n```\n\n</details>\n\n";
    }

    const std::string headStr = head.str();
    const std::string tailStr = tail.str();

    // Budget for the redacted log block (the only part we truncate).
    std::size_t used = headStr.size() + tailStr.size();
    const std::string logOpenFmt = "<details><summary>Recent log</summary>\n\n```\n";
    const std::string logClose = "\n```\n\n</details>\n";
    used += logOpenFmt.size() + logClose.size() + 32; // +32 slack for the count text + truncation marker
    std::size_t logBudget = (used < kBodyHardCap) ? (kBodyHardCap - used) : 0;

    // Keep newest lines (end of vector); drop from the front until it fits.
    std::vector<std::string> redacted;
    redacted.reserve(bundle.LogLines.size());
    for (const std::string& line : bundle.LogLines) {
        redacted.push_back(utf8::ReplaceInvalid(privacy::RedactLogLine(line)));
    }
    std::size_t total = 0;
    std::size_t firstKept = redacted.size();
    for (std::size_t i = redacted.size(); i-- > 0;) {
        const std::size_t lineCost = redacted[i].size() + 1; // +newline
        if (total + lineCost > logBudget) {
            break;
        }
        total += lineCost;
        firstKept = i;
    }
    const bool truncated = firstKept > 0;

    std::ostringstream out;
    out << headStr;
    out << "<details><summary>Recent log (" << (redacted.size() - firstKept) << " of " << redacted.size()
        << " lines)</summary>\n\n```\n";
    if (truncated) {
        out << "… (truncated)\n";
    }
    for (std::size_t i = firstKept; i < redacted.size(); ++i) {
        out << redacted[i] << "\n";
    }
    out << "```\n\n</details>\n\n";
    out << tailStr;

    // The request is JSON, whose writer throws on a byte that is not UTF-8.
    std::string result = utf8::ReplaceInvalid(out.str());
    // Absolute backstop — UTF-8-safe so a trip can never produce an invalid
    // body (GitHub 422s on broken UTF-8, issue #989).
    TruncateUtf8(result, 65536);
    return result;
}

} // namespace diagnostics
} // namespace smatchet
