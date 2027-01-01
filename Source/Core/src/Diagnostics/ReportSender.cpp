// Sends a composed report: to the relay, or straight to GitHub with the bug-report token. Worker thread only, every
// call here waits for the network.

#include "Diagnostics/ReportSender.h"

#include "Diagnostics/BugReportService.h"

#include "GitHubRestHeaders.h"

#include "ConfigManager.h"
#include "GitHubClient.h"
#include "GitHubClientHelpers.h"
#include "IssueCreatePipeline.h"
#include "IssueDraft.h"
#include "Json/BoundedJsonParse.h"
#include "JsonParseUtil.h"
#include "Logger.h"
#include "SecureRandom.h"
#include "StringUtil.h" // Base64Encode — single-sourced base64
#include "Tracker/TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <cpr/cpr.h>
#include <ghc/filesystem.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <vector>

namespace fs = ghc::filesystem;

namespace smatchet {
namespace diagnostics {

std::string UtcNowIso8601() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tmv;
#if defined(_WIN32)
    gmtime_s(&tmv, &t);
#else
    gmtime_r(&t, &tmv);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tmv);
    return std::string(buf);
}

namespace {

const char* const kAssetsBranch = "bug-report-assets";

// GitHub REST headers for the bug-report dev client (shared recipe, bug-report User-Agent).
cpr::Header BugReportGitHubHeaders(const std::string& pat) {
    return smatchet::github::GitHubRestHeaders(pat, "Smatchet-BugReport");
}

// "20260530-120000", for the names of uploaded files.
std::string TimestampStamp() {
    std::string stamp;
    for (const char c : UtcNowIso8601()) {
        if (c >= '0' && c <= '9') {
            stamp += c;
        } else if (c == 'T') {
            stamp += '-';
        }
    }
    return stamp;
}

// Byte-buffer front-end for StringUtil.h's Base64Encode. This TU used to carry a third,
// independently-written RFC 4648 encoder — same output, different code, so the duplication
// gate (which detects copy-paste, not semantic twins) never saw it.
std::string Base64EncodeBytes(const std::vector<unsigned char>& in) {
    return Base64Encode(std::string(in.begin(), in.end()));
}

bool ReadFileBytes(const std::string& path, std::vector<unsigned char>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return false;
    }
    f.seekg(0, std::ios::end);
    const std::streamoff sz = f.tellg();
    if (sz <= 0) {
        return false;
    }
    f.seekg(0, std::ios::beg);
    out.resize(static_cast<std::size_t>(sz));
    f.read(reinterpret_cast<char*>(out.data()), sz);
    return static_cast<bool>(f);
}

// Best-effort ensure the dedicated assets branch exists. Returns true if it
// exists (or was created). Any failure -> false (caller degrades to local save).
bool EnsureAssetsBranch(const std::string& baseUrl, const std::string& pat, const std::string& owner,
                        const std::string& repo) {
    const cpr::Header headers = BugReportGitHubHeaders(pat);
    const std::string repoUrl = baseUrl + "/repos/" + owner + "/" + repo;

    const cpr::Response existing = TrackerGetLogged("BugReport", repoUrl + "/git/ref/heads/" + kAssetsBranch, headers);
    if (existing.status_code == 200) {
        return true;
    }
    if (existing.status_code != 404) {
        LOG_WARN("BugReport: assets-branch probe HTTP %ld", existing.status_code);
        return false;
    }

    // Resolve default branch + its head SHA, then create refs/heads/<assets>.
    std::string defaultBranch;
    {
        const cpr::Response repoMeta = TrackerGetLogged("BugReport", repoUrl, headers);
        if (repoMeta.status_code != 200) {
            return false;
        }
        try {
            std::string parseErr;
            const nlohmann::json j = smatchet::json_safe::ParseBounded(repoMeta.text, parseErr);
            if (!parseErr.empty()) {
                return false;
            }
            defaultBranch = j.value("default_branch", std::string());
        } catch (const std::exception&) {
            return false;
        }
    }
    if (defaultBranch.empty()) {
        return false;
    }
    std::string headSha;
    {
        const cpr::Response baseRef =
            TrackerGetLogged("BugReport", repoUrl + "/git/ref/heads/" + defaultBranch, headers);
        if (baseRef.status_code != 200) {
            return false;
        }
        try {
            std::string parseErr;
            const nlohmann::json j = smatchet::json_safe::ParseBounded(baseRef.text, parseErr);
            if (!parseErr.empty()) {
                return false;
            }
            // CPP_CODE_AUDIT.md #33: index-then-value on unvalidated network JSON — a response
            // missing "object" (or where it's not an object) previously threw type_error, caught
            // below and degraded to local staging (not a crash, but fragile vs guarded siblings).
            if (j.contains("object") && j["object"].is_object()) {
                headSha = j["object"].value("sha", std::string());
            }
        } catch (const std::exception&) {
            return false;
        }
    }
    if (headSha.empty()) {
        return false;
    }
    nlohmann::json createBody = nlohmann::json::object();
    createBody["ref"] = std::string("refs/heads/") + kAssetsBranch;
    createBody["sha"] = headSha;
    const cpr::Response created = TrackerPostLogged("BugReport", repoUrl + "/git/refs", headers, createBody.dump());
    if (created.status_code == 201) {
        return true;
    }
    LOG_WARN("BugReport: create assets-branch HTTP %ld", created.status_code);
    return false;
}

// A file already on GitHub, and what removing it again needs.
struct UploadedFile {
    std::string Url;   // what the issue links to; empty: no link
    std::string Where; // for the person, when it cannot be removed; empty: nothing is on GitHub
    std::string DeleteUrl;
    std::string DeleteBody;
    bool Confirmed = false; // GitHub said that it is there
};

// The file of a Contents API answer. Its web page with "?raw=true" shows the picture to whoever may read the
// repository; download_url of a private one carries a short-lived token, which must not get into the issue.
UploadedFile PictureFromContents(const nlohmann::json& content, UploadedFile file) {
    const std::string page = JsonStringFieldOr(content, "html_url");
    if (!page.empty()) {
        file.Url = page + "?raw=true";
        file.Where = page;
    }
    file.Confirmed = true;
    nlohmann::json remove = nlohmann::json::object();
    remove["message"] = "remove bug-report screenshot";
    remove["sha"] = JsonStringFieldOr(content, "sha");
    remove["branch"] = kAssetsBranch;
    file.DeleteBody = remove.dump();
    return file;
}

// After an upload whose answer was lost or not understood: looks whether the picture is there.
UploadedFile FindPicture(const std::string& url, const std::string& pat, const UploadedFile& unknown) {
    const cpr::Response resp =
        TrackerGetLogged("BugReport", url + "?ref=" + kAssetsBranch, BugReportGitHubHeaders(pat));
    if (resp.status_code == 404) {
        return UploadedFile();
    }
    std::string parseErr;
    const nlohmann::json j = smatchet::json_safe::ParseBounded(resp.text, parseErr);
    return resp.status_code == 200 && parseErr.empty() && j.is_object() ? PictureFromContents(j, unknown) : unknown;
}

// Upload a PNG via the Contents API to the assets branch.
UploadedFile UploadScreenshotAsset(const std::string& baseUrl, const std::string& pat, const std::string& owner,
                                   const std::string& repo, const std::string& localPath, const std::string& stamp) {
    if (!EnsureAssetsBranch(baseUrl, pat, owner, repo)) {
        return UploadedFile();
    }
    std::vector<unsigned char> bytes;
    if (!ReadFileBytes(localPath, bytes)) {
        LOG_WARN("BugReport: cannot read screenshot for upload: %s", localPath.c_str());
        return UploadedFile();
    }
    const std::string repoPath =
        "bug-assets/" + stamp + "-" + SecureRandomHex(8) + ".png"; // found under this name, it is ours
    const std::string url = baseUrl + "/repos/" + owner + "/" + repo + "/contents/" + repoPath;
    nlohmann::json body = nlohmann::json::object();
    body["message"] = std::string("bug-report screenshot ") + stamp;
    body["content"] = Base64EncodeBytes(bytes);
    body["branch"] = kAssetsBranch;
    const cpr::Response resp = TrackerPutLogged("BugReport", url, BugReportGitHubHeaders(pat), body.dump());
    UploadedFile file;
    file.Where = owner + "/" + repo + "/" + repoPath + " (" + kAssetsBranch + ")";
    file.DeleteUrl = url;
    if (resp.status_code == 201 || resp.status_code == 200) {
        std::string parseErr;
        const nlohmann::json j = smatchet::json_safe::ParseBounded(resp.text, parseErr);
        const auto content = parseErr.empty() && j.is_object() ? j.find("content") : j.end();
        if (content != j.end() && content->is_object()) {
            return PictureFromContents(*content, file);
        }
    }
    LOG_WARN("BugReport: screenshot upload HTTP %ld", resp.status_code);
    if (resp.status_code == 401 || resp.status_code == 404) {
        return UploadedFile(); // no try of it can have arrived
    }
    // The client tries again after a lost answer, so a refusal (the file exists, too many requests) can hide an upload
    // that did arrive. Without a sign of it, a refusal is taken at its word.
    const UploadedFile found = FindPicture(url, pat, file);
    const bool refused = resp.status_code == 403 || resp.status_code == 429;
    return refused && !found.Confirmed ? UploadedFile() : found;
}

// True only when the repo is confirmed PRIVATE. The decision itself lives in the pure
// layer (RepoResponseSaysPrivate, BugReportBody.cpp) so the fail-closed rule is
// unit-tested; this wrapper only supplies the HTTP response. A throw from the client
// is caught here and answers "not private" — same fail-closed direction.
bool IsRepoPrivate(const std::string& baseUrl, const std::string& pat, const std::string& owner,
                   const std::string& repo) {
    try {
        const cpr::Response resp =
            TrackerGetLogged("BugReport", baseUrl + "/repos/" + owner + "/" + repo, BugReportGitHubHeaders(pat));
        return RepoResponseSaysPrivate(resp.status_code, resp.text);
    } catch (const std::exception&) {
        return false;
    }
}

// Upload a minidump as a GitHub Release asset (binaries off the git tree).
// Ensures a `crash-dumps` prerelease exists, then uploads the .dmp. Returns an
// empty file on any failure. cloud + Enterprise both work — the
// upload host comes from the release JSON's `upload_url`.
//
// Refuses outright when the destination repo is public: a Release asset there is
// world-downloadable with no auth, and a minidump carries every application thread's stack
// memory. The relay enforces the same rule server-side (tools/bug-report-relay).
UploadedFile UploadCrashDumpRelease(const std::string& baseUrl, const std::string& pat, const std::string& owner,
                                    const std::string& repo, const std::string& dumpPath, const std::string& dumpName) {
    if (!IsRepoPrivate(baseUrl, pat, owner, repo)) {
        LOG_WARN("BugReport: refusing to upload crash dump — %s/%s is not a private repo", owner.c_str(), repo.c_str());
        return UploadedFile();
    }
    std::vector<unsigned char> bytes;
    if (!ReadFileBytes(dumpPath, bytes)) {
        LOG_WARN("BugReport: cannot read crash dump for upload: %s", dumpPath.c_str());
        return UploadedFile();
    }
    const cpr::Header headers = BugReportGitHubHeaders(pat);
    const std::string relBase = baseUrl + "/repos/" + owner + "/" + repo + "/releases";

    // Ensure the crash-dumps release exists; capture its upload_url.
    std::string uploadUrl;
    {
        const cpr::Response existing = TrackerGetLogged("BugReport", relBase + "/tags/crash-dumps", headers);
        if (existing.status_code == 200) {
            try {
                std::string parseErr;
                const nlohmann::json j = smatchet::json_safe::ParseBounded(existing.text, parseErr);
                if (parseErr.empty()) {
                    uploadUrl = j.value("upload_url", std::string());
                }
            } catch (const std::exception& ex) {
                LOG_WARN("BugReport: crash-dumps release answer not understood: %s", ex.what());
            }
        } else if (existing.status_code == 404) {
            nlohmann::json create = nlohmann::json::object();
            create["tag_name"] = "crash-dumps";
            create["name"] = "Crash dumps";
            create["body"] = "Minidumps attached automatically by the Smatchet crash reporter.";
            create["prerelease"] = true;
            const cpr::Response made = TrackerPostLogged("BugReport", relBase, headers, create.dump());
            if (made.status_code == 201) {
                try {
                    std::string parseErr;
                    const nlohmann::json j = smatchet::json_safe::ParseBounded(made.text, parseErr);
                    if (parseErr.empty()) {
                        uploadUrl = j.value("upload_url", std::string());
                    }
                } catch (const std::exception& ex) {
                    LOG_WARN("BugReport: new crash-dumps release answer not understood: %s", ex.what());
                }
            } else {
                LOG_WARN("BugReport: create crash-dumps release HTTP %ld", made.status_code);
            }
        }
    }
    if (uploadUrl.empty()) {
        return UploadedFile();
    }
    if (!IsTrustedUploadUrl(baseUrl, uploadUrl)) {
        LOG_WARN(
            "BugReport: refusing to upload the crash dump — the release answer names a server other than GitHub's");
        return UploadedFile();
    }
    // upload_url is a URI template ".../assets{?name,label}" — strip the template + add name.
    const std::size_t brace = uploadUrl.find('{');
    if (brace != std::string::npos) {
        uploadUrl = uploadUrl.substr(0, brace);
    }
    uploadUrl += "?name=" + UrlEncode(dumpName); // encode spaces / specials in the filename

    cpr::Header up = headers;
    up["Content-Type"] = "application/octet-stream";
    const std::string bin(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const cpr::Response resp = TrackerPostLogged("BugReport", uploadUrl, up, bin);
    UploadedFile file;
    if (resp.status_code == 201 || resp.status_code == 200) {
        std::string parseErr;
        const nlohmann::json j = smatchet::json_safe::ParseBounded(resp.text, parseErr);
        if (parseErr.empty() && j.is_object()) {
            file.Url = JsonStringFieldOr(j, "browser_download_url");
            const auto id = j.find("id");
            if (id != j.end() && id->is_number_integer()) {
                file.DeleteUrl = relBase + "/assets/" + std::to_string(id->get<std::int64_t>());
            }
        }
    } else {
        LOG_WARN("BugReport: crash-dump asset upload HTTP %ld", resp.status_code);
        if (resp.status_code >= 400 && resp.status_code < 500) {
            return file; // refused: nothing is there
        }
    }
    file.Where = file.Url.empty() ? "release crash-dumps of " + owner + "/" + repo : file.Url;
    return file;
}

// "" when the file could be read into `out`, else the line that tells the reader of the issue that it is missing.
std::string ReadForRelay(const std::string& path, const char* what, std::string& outBase64) {
    std::vector<unsigned char> bytes;
    if (path.empty()) {
        return std::string();
    }
    if (ReadFileBytes(path, bytes)) {
        outBase64 = Base64EncodeBytes(bytes);
        return std::string();
    }
    LOG_WARN("BugReport: cannot read the %s for the relay", what);
    return std::string("\n\n_The ") + what + " could not be read, so it is not attached._";
}

// Text of a server, short and on one line, to show to the person.
std::string ServerText(std::string text) {
    const std::size_t kCap = 300;
    std::replace_if(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20u; }, ' ');
    TruncateUtf8(text, kCap);
    return text;
}

// Relay path — POST the report to the server-side relay (tools/bug-report-relay).
// The relay holds the GitHub token and does the issue create + screenshot upload,
// so no GitHub credential is needed on the client.
SubmitResult SendViaRelay(const ResolvedBugTarget& target, const ComposedReport& report, const ReportFiles& files) {
    SubmitResult result;

    std::string screenshotBase64;
    std::string dumpBase64; // the relay uploads it as a Release asset
    const std::string body = report.Body + ReadForRelay(files.ScreenshotPath, "screenshot", screenshotBase64) +
                             ReadForRelay(files.DumpPath, "crash minidump", dumpBase64);
    const std::string dumpName = dumpBase64.empty() ? std::string() : fs::path(files.DumpPath).filename().string();
    const nlohmann::json payload =
        BuildRelayRequest(report.Title, body, screenshotBase64, !screenshotBase64.empty(), dumpBase64, dumpName);

    cpr::Header headers{{"Content-Type", "application/json"}, {"User-Agent", "Smatchet-BugReport"}};
    if (!target.RelayKey.empty()) {
        headers["x-relay-key"] = target.RelayKey;
    }
    const cpr::Response resp =
        TrackerPostLogged("BugReportRelay", target.RelayUrl, headers,
                          payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));

    if (resp.status_code < 200 || resp.status_code >= 300) {
        std::string msg = "HTTP " + std::to_string(resp.status_code);
        try {
            std::string parseErr;
            const nlohmann::json j = smatchet::json_safe::ParseBounded(resp.text, parseErr);
            if (parseErr.empty() && j.contains("error") && j["error"].is_string()) {
                msg = ServerText(j.value("error", msg));
            }
        } catch (const std::exception&) {
            // keep the HTTP-status message
        }
        result.Error = "Bug-report relay failed: " + msg;
        // An answer of the kind 5xx says nothing about the issue: the relay may have failed after it was made.
        result.MayHaveArrived = !ClassifyRejectedTrackerResponse(resp, msg).ProvablyNotApplied();
        return result;
    }

    result.MayHaveArrived = true; // until the answer names the issue
    try {
        std::string parseErr;
        const nlohmann::json j = smatchet::json_safe::ParseBounded(resp.text, parseErr);
        if (!parseErr.empty()) {
            LOG_WARN("BugReportService: relay response parse failed: %s", parseErr.c_str());
            result.Error = "The bug-report relay returned an unexpected response — try again in a few minutes.";
            return result;
        }
        if (!j.value("ok", false)) {
            result.Error = "Bug-report relay rejected: " + ServerText(j.value("error", std::string("unknown error")));
            return result;
        }
        result.IssueKey = ServerText(j.value("issueKey", std::string()));
        result.Url = j.value("url", std::string());
        if (result.IssueKey.empty()) {
            // Defend against a malformed relay reply ({ok:true} with no key) — never
            // report a false-positive "submitted".
            result.Error = "Bug-report relay returned success but no issue key.";
            return result;
        }
        result.Ok = true;
        result.MayHaveArrived = false;
        return result;
    } catch (const std::exception& ex) {
        LOG_WARN("BugReportService: relay response parse failed: %s", ex.what());
        result.Error = "The bug-report relay returned an unexpected response — try again in a few minutes.";
        return result;
    }
}

// The line about the screenshot that follows the report. Without an upload the picture is kept in a local folder.
std::string ScreenshotMarkdown(const UploadedFile& uploaded, const std::string& screenshotPath,
                               const std::string& stamp) {
    if (!uploaded.Url.empty()) {
        return "![screenshot](" + uploaded.Url + ")";
    }
    if (!uploaded.Where.empty()) {
        return "_The screenshot may be at " + uploaded.Where + "; GitHub did not confirm the upload._";
    }
    std::error_code ec;
    const std::string stageDir = ConfigManager::GetUserDataDirectory() + "bug_reports/" + stamp + "/";
    fs::create_directories(fs::path(stageDir), ec);
    const std::string destName = "screenshot-censored.png";
    fs::copy_file(fs::path(screenshotPath), fs::path(stageDir + destName), fs::copy_options::overwrite_existing, ec);
    if (!ec) {
        return "_Screenshot saved locally (upload unavailable): `" + destName + "`_";
    }
    LOG_WARN("BugReport: screenshot local-stage failed: %s", ec.message().c_str());
    return "_Screenshot capture present but could not be uploaded or saved._";
}

// Takes a file off GitHub again after its issue was refused. Returns what to tell the person about it.
std::string RemoveUploaded(const ResolvedBugTarget& target, const UploadedFile& file, const char* what,
                           const char* afterRemoval) {
    if (file.Where.empty()) {
        return std::string();
    }
    if (!file.DeleteUrl.empty()) {
        const cpr::Response resp = TrackerDeleteWithBodyLogged("BugReport", file.DeleteUrl,
                                                               BugReportGitHubHeaders(target.Pat), file.DeleteBody);
        if (resp.status_code == 200 || resp.status_code == 204 || resp.status_code == 404) {
            return file.Confirmed ? afterRemoval : "";
        }
        LOG_WARN("BugReport: removing the uploaded %s failed: HTTP %ld", what, resp.status_code);
    }
    return std::string(" The ") + what + " may still be on GitHub: " + file.Where;
}

// Build the github.com browse URL for a created issue key, mapping the API base URL back to the
// web host. The public api host maps to github.com and an Enterprise api/v3 base maps to its host.
std::string BuildBugReportBrowseUrl(const ResolvedBugTarget& target, const std::string& issueKey) {
    smatchet::github::ParsedIssueKey parsed;
    if (!smatchet::github::ParseGitHubIssueKey(issueKey, parsed)) {
        return std::string();
    }
    std::string host = "https://github.com";
    if (target.BaseUrl != "https://api.github.com") {
        const std::string apiSuffix = "/api/v3";
        if (target.BaseUrl.size() > apiSuffix.size() &&
            target.BaseUrl.compare(target.BaseUrl.size() - apiSuffix.size(), apiSuffix.size(), apiSuffix) == 0) {
            host = target.BaseUrl.substr(0, target.BaseUrl.size() - apiSuffix.size());
        }
    }
    return host + "/" + parsed.Owner + "/" + parsed.Repo + "/issues/" + std::to_string(parsed.Number);
}

// Direct path: the issue and its attachments are made with the configured token. The uploads come first, because the
// issue links to them, and are removed again when GitHub refuses the issue.
SubmitResult SendDirect(const ResolvedBugTarget& target, const ComposedReport& report, const ReportFiles& files) {
    SubmitResult result;
    std::string body = report.Body;

    UploadedFile screenshot;
    if (!files.ScreenshotPath.empty()) {
        const std::string stamp = TimestampStamp();
        screenshot = UploadScreenshotAsset(target.BaseUrl, target.Pat, target.AssetsOwner, target.AssetsRepo,
                                           files.ScreenshotPath, stamp);
        body += "\n\n" + ScreenshotMarkdown(screenshot, files.ScreenshotPath, stamp);
    }
    UploadedFile dump;
    if (!files.DumpPath.empty()) {
        const std::string dumpName = fs::path(files.DumpPath).filename().string();
        dump = UploadCrashDumpRelease(target.BaseUrl, target.Pat, target.AssetsOwner, target.AssetsRepo, files.DumpPath,
                                      dumpName);
        body += "\n\n" + BuildCrashDumpMarkdown(dumpName, dump.Url);
    }

    const IssueCreateResult created = CreateBugReportIssue(target, report.Title, body);
    if (created.Ok) {
        result.Ok = true;
        result.IssueKey = created.IssueKey;
        // Built from the key: IAppMeta's browse URL is the active tracker's, not this repository's.
        result.Url = BuildBugReportBrowseUrl(target, created.IssueKey);
        return result;
    }
    result.Error = created.Error.empty() ? "Bug report submit failed" : created.Error;
    result.MayHaveArrived = created.ReplayMayDuplicate;
    if (!result.MayHaveArrived) { // an issue that may exist keeps what it links to
        result.Error += RemoveUploaded(target, screenshot, "screenshot",
                                       " The uploaded screenshot was removed, but it stays in the history of the "
                                       "branch bug-report-assets.");
        result.Error += RemoveUploaded(target, dump, "crash minidump", "");
    }
    return result;
}

} // namespace

IssueCreateResult CreateBugReportIssue(const ResolvedBugTarget& target, const std::string& title,
                                       const std::string& body) {
    IssueDraft draft;
    draft.ProjectKey = target.Owner + "/" + target.Repo;
    draft.FieldValues["summary"] = title;
    draft.FieldValues["description"] = body;

    GitHubClient devClient(target.BaseUrl, target.Pat, GitHubClient::Account::Own);

    RequiredFieldSet required;          // GitHub has no issue type; do NOT read the active backend's metadata.
    required.RequiresIssueType = false; // FieldIds intentionally empty.
    return IssueCreatePipeline::Run(devClient, /*cache*/ nullptr, /*cacheBackendKey*/ std::string(), draft, required,
                                    {});
}

SubmitResult SendReport(const ResolvedBugTarget& target, const ComposedReport& report, const ReportFiles& files) {
    if (!target.Ok) {
        SubmitResult result;
        result.Error = target.Error;
        return result;
    }
    if (!files.ScreenshotPath.empty() && !files.ScreenshotRedacted) {
        LOG_ERROR("BugReport: the screenshot was not redacted; nothing is sent");
        SubmitResult result;
        result.Error = "The screenshot was not redacted, so nothing was sent.";
        return result;
    }
    return target.UseRelay ? SendViaRelay(target, report, files) : SendDirect(target, report, files);
}

} // namespace diagnostics
} // namespace smatchet
