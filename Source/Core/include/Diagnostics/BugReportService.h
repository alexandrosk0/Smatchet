#ifndef SMATCHET_DIAGNOSTICS_BUG_REPORT_SERVICE_H
#define SMATCHET_DIAGNOSTICS_BUG_REPORT_SERVICE_H

#include <cstddef>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "ConfigManager.h"
#include "Diagnostics/ReportDocument.h"
#include "Diagnostics/ReportSender.h"

// BugReportService — captures runtime context and files a bug report as a new
// GitHub issue on a FIXED, configured dev repo (never the active tracker).
// The text of a report is ReportDocument's, sending it is ReportSender's.
//
// docs/plans/shipped/log-a-bug-github.md.

class IAppMeta; // narrow AppController facet — the service reads only the app version

namespace smatchet {
namespace diagnostics {

// What the app knows at one moment, gathered on a worker. MakeReportParts turns it into the parts of a report.
struct ContextBundle {
    nlohmann::json Env = nlohmann::json::object();        // version, build, system, tracker kind and state, time
    std::vector<std::string> LogLines;                    // newest last, not redacted yet
    nlohmann::json AuditEvents = nlohmann::json::array(); // newest last; secret fields already taken out by their name
};

// Resolved dev-repo destination + assets target + PAT. Produced by the pure
// resolver below; consumed by SubmitBugReport.
struct ResolvedBugTarget {
    bool Ok = false;
    std::string Error;
    // Relay mode — when UseRelay is true the client POSTs to RelayUrl and the
    // direct GitHub fields below are unused (no token needed on the client).
    bool UseRelay = false;
    std::string RelayUrl, RelayKey;
    std::string Owner, Repo, BaseUrl, Pat;
    std::string AssetsOwner, AssetsRepo; // screenshot upload target (defaults to the issue repo)
};

// ---- pure (BugReportBody.cpp — linked into the doctest rig) ----

/// Resolve the dev-repo target + PAT + assets repo from config. `envToken` is the
/// caller-supplied value of $SMATCHET_BUGREPORT_GITHUB_TOKEN (empty if unset) —
/// passed in (not read here) so the resolver stays pure/testable. PAT order:
/// envToken -> cfg.BugReportGitHubPat (a DEDICATED bug-report token only). The
/// tracker GitHub PAT (cfg.GitHubPat) is intentionally NEVER used. baseUrl:
/// BugReportGitHubBaseUrl, validated with IsValidGitHubBaseUrl, or
/// https://api.github.com when it is empty. The tracker's own server is never
/// used: with one that is not github.com the address must be set. Relay mode (BugReportRelayUrl set) needs
/// no client token, but its URL must be https (http only to this machine) with an
/// unambiguous host. Missing owner/repo, no PAT, or an invalid URL -> Ok=false.
ResolvedBugTarget ResolveBugReportTarget(const TrackerConfig& cfg, const std::string& envToken);

/// Where a crash dump and the GitHub token may be uploaded: `uploadUrl` (from the release answer) must be on
/// GitHub's own upload host over https (at <name>.ghe.com the one of that name), or, for GitHub Enterprise, on the
/// server of the configured base URL. Pure.
bool IsTrustedUploadUrl(const std::string& baseUrl, const std::string& uploadUrl);

/// The web page of the issue `issueKey` ("owner/repo#12") on the server with the API address `baseUrl`. Empty when the
/// key has another form. Pure.
std::string BuildBugReportBrowseUrl(const std::string& baseUrl, const std::string& issueKey);

/// Build the "[Bug] <first description line>" issue title, capped UTF-8-safely
/// under GitHub's 256-char title limit (a longer title 422s the create — #989).
/// Pure; takes the user's name out of folder paths; falls back to "Report from Smatchet" on an empty
/// description.
std::string BuildIssueTitle(const std::string& userDescription);

/// Truncate `s` to at most `cap` bytes without splitting a UTF-8 sequence
/// (backs off continuation bytes). A byte-level resize can produce invalid
/// UTF-8 that GitHub rejects with 422 Validation Failed (#989). Pure.
void TruncateUtf8(std::string& s, std::size_t cap);

/// Build the JSON payload POSTed to the bug-report relay (`tools/bug-report-relay`).
/// Pure. `screenshotBase64` is included only when non-empty. The relay re-files
/// the issue + uploads the screenshot server-side, so no GitHub token is needed
/// on the client.
nlohmann::json BuildRelayRequest(const std::string& title, const std::string& body, const std::string& screenshotBase64,
                                 bool censored, const std::string& dumpBase64 = std::string(),
                                 const std::string& dumpName = std::string());

/// Decide, from a GitHub `GET /repos/{owner}/{repo}` response, whether the repo is
/// PRIVATE. Pure, so the fail-closed rule is testable without network.
/// A minidump carries every application thread's stack memory, and a Release asset on a
/// public repo is world-downloadable with no auth — so this is the gate that keeps a
/// dump off the open internet. It answers true ONLY for a 200 whose body says
/// `"private": true`. Every other shape — non-200, unparseable body, missing or
/// non-boolean `private` — answers false, dropping the dump. Losing a dump costs a
/// debugging session; publishing one cannot be undone.
bool RepoResponseSaysPrivate(long statusCode, const std::string& responseBody);

/// Build the issue-body markdown for a crash minidump. Pure. `dumpName` must be the
/// FILE NAME only, never the absolute path: the path runs through the user's home
/// directory (`C:\Users\<name>\...`), and this markdown is appended after the text
/// the dialog shows, so the user never sees it to redact it. `url` empty (upload skipped or
/// failed) yields a local-only note that still names no path.
std::string BuildCrashDumpMarkdown(const std::string& dumpName, const std::string& url);

// ---- needs the running app (BugReportService.cpp — linked into SmatchetCommandsTests only) ----

/// The newest log lines and change history, the version and the system. Reads files: worker thread only.
ContextBundle GatherContext(const IAppMeta& app);

/// The parts Smatchet adds to `doc`, redacted, and short enough to fit beside its own text. Reads files: worker only.
std::vector<ReportPart> GatherReportParts(const IAppMeta& app, const ReportDocument& doc);

/// ResolveBugReportTarget with the token of this process's environment.
ResolvedBugTarget CurrentBugReportTarget(const TrackerConfig& cfg);

/// Sends `doc` as it is shown. Parts that were never shown are gathered first. Blocks on HTTP: worker thread only.
/// Whatever goes wrong comes back as a result: the caller's "sending" state always ends.
SubmitResult SubmitBugReport(const IAppMeta& app, ReportDocument doc, const ReportFiles& files);

} // namespace diagnostics
} // namespace smatchet

#endif // SMATCHET_DIAGNOSTICS_BUG_REPORT_SERVICE_H
