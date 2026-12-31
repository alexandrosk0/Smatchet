#ifndef SMATCHET_DIAGNOSTICS_BUG_REPORT_SERVICE_H
#define SMATCHET_DIAGNOSTICS_BUG_REPORT_SERVICE_H

#include <cstddef>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "ConfigManager.h"

// BugReportService — captures runtime context and files a bug report as a new
// GitHub issue on a FIXED, configured dev repo (never the active tracker).
// Layered so the pure pieces (target/PAT resolution, markdown body) are
// unit-testable without network, and the heavy pieces (context gather, HTTP
// submit, screenshot upload) live in a separate TU that the doctest rig skips.
//
// docs/plans/shipped/log-a-bug-github.md.

struct IssueCreateResult;
class IAppMeta; // narrow AppController facet — the service reads only the app version

namespace smatchet {
namespace diagnostics {

struct BugReportOptions {
    std::string UserDescription;
    std::string ScreenshotAbsPath; // filled by the standalone UI; empty otherwise (no live frame in CLI/MCP)
    std::string DumpAbsPath;       // phase-2 crash: minidump to upload as a GitHub Release asset
    // When non-empty, this exact text is the issue body (the user-edited egress
    // preview — WYSIWYG consent). When empty, the body is built via BuildMarkdownBody.
    std::string BodyOverride;
    bool IncludeScreenshot = true;
    bool Censored = false; // the screenshot was redacted when it was drawn; any other one never leaves the machine
    std::size_t MaxLogLines = 200;
    std::size_t MaxAuditEvents = 50;
};

// Volatile context snapshot, gathered once on the worker thread. BuildMarkdownBody
// is a pure function of (options, bundle) so it can be unit-tested with a
// hand-built bundle.
struct ContextBundle {
    nlohmann::json Env = nlohmann::json::object();        // version/build/os/arch/tracker/utc + redacted env summary
    std::vector<std::string> LogLines;                    // newest-last, already trimmed to MaxLogLines
    nlohmann::json AuditEvents = nlohmann::json::array(); // already redacted by BackendAuditTrail::RedactJson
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

struct SubmitResult {
    bool Ok = false;
    std::string IssueKey; // owner/repo#N
    std::string Url;      // browse URL
    std::string Error;
    std::string LocalStageDir; // set when a screenshot degraded to local save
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
/// GitHub's own upload host over https, or, for GitHub Enterprise, on the server of the configured base URL. Pure.
bool IsTrustedUploadUrl(const std::string& baseUrl, const std::string& uploadUrl);

/// Build the GitHub-flavored markdown issue body from a gathered bundle. Pure;
/// applies log redaction and takes the user's name out of folder paths; emits a header table + <details> log/audit/env
/// blocks; hard-caps total length at ~60KB (GitHub body limit is 65536) and truncates the log slice with a "…
/// (truncated)" marker. `screenshotMarkdown`, when non-empty, is inserted verbatim (e.g. `![screenshot](url)` or a
/// local-path note).
std::string BuildMarkdownBody(const BugReportOptions& opts, const ContextBundle& bundle,
                              const std::string& screenshotMarkdown);

/// Build the "[Bug] <first description line>" issue title, capped UTF-8-safely
/// under GitHub's 256-char title limit (a longer title 422s the create — #989).
/// Pure; takes the user's name out of folder paths; falls back to "Report from Smatchet" on an empty
/// description.
std::string BuildIssueTitle(const std::string& userDescription);

/// Truncate `s` to at most `cap` bytes without splitting a UTF-8 sequence
/// (backs off continuation bytes). A byte-level resize can produce invalid
/// UTF-8 that GitHub rejects with 422 Validation Failed (#989). Pure.
void TruncateUtf8(std::string& s, std::size_t cap);

/// Whether the report carries a screenshot that may leave the machine: asked for, taken and redacted. Pure.
bool HasScreenshotToSend(const BugReportOptions& opts);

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
/// directory (`C:\Users\<name>\...`), and this markdown is appended after the egress
/// preview, so the user never sees it to redact it. `url` empty (upload skipped or
/// failed) yields a local-only note that still names no path.
std::string BuildCrashDumpMarkdown(const std::string& dumpName, const std::string& url);

// ---- heavy (BugReportService.cpp — linked into SmatchetCommandsTests only) ----

/// Gather runtime context: app version, build tag, OS/arch, active tracker, UTC,
/// the recent log tail (trimmed), and recent audit events (redacted).
ContextBundle GatherContext(const IAppMeta& app, const BugReportOptions& opts);

/// Create the report's issue in `target`'s repository, with `target`'s own server and token, never the tracker's
/// (#3451). `target` is taken as resolved: its address is not checked here. Blocks on HTTP.
IssueCreateResult CreateBugReportIssue(const ResolvedBugTarget& target, const std::string& title,
                                       const std::string& body);

/// Blocking submit — construct a dedicated GitHubClient against the dev repo and
/// run IssueCreatePipeline. Worker-thread only (blocks on HTTP). Uploads the
/// screenshot (if any) via the Contents API, degrading to local stage on failure.
SubmitResult SubmitBugReport(IAppMeta& app, const BugReportOptions& opts);

} // namespace diagnostics
} // namespace smatchet

#endif // SMATCHET_DIAGNOSTICS_BUG_REPORT_SERVICE_H
