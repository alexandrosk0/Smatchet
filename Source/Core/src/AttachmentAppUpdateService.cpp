#include "AttachmentAppUpdateService.h"

#include "IAttachmentAppUpdateDeps.h"
#include "Types/HostCallbacks.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "AttachmentOpenPolicyPure.h"
#include "AttachmentUncachedStore.h"
#include "AttachmentMimeUtils.h"
#include "CacheBackendKeyPure.h"
#include "CappedBodyAccumulator.h"
#include "ConfigManager.h"
#include "EnvUtil.h"
#include "FileIo.h"
#include "TunableLimits.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "SemanticVersionPure.h"
#include "SmatchetLocalization.h"
#include "StringUtil.h"
#include "SystemOpener.h"
#include "TrackerHttpUtils.h"
#include "UrlAuthorityPure.h"

#include <cpr/cpr.h>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#include <wintrust.h> // WinVerifyTrust / WINTRUST_DATA — requires windows.h first
#include <softpub.h>  // WINTRUST_ACTION_GENERIC_VERIFY_V2 — requires wintrust.h first
#endif

// File-local helpers moved verbatim from AppController_Attachments.cpp (attachment download path)
// and AppController.cpp (semantic-version + url helpers). All were used only by the eight methods
// relocated into this service.
namespace {
std::string NormalizeDomain(const std::string& rawDomain) {
    std::string value = TrimCopyAsciiWhitespace(rawDomain);
    const size_t schemeSep = value.find("://");
    if (schemeSep != std::string::npos) {
        value = value.substr(schemeSep + 3);
    }
    // SMATCHET_DEVIATION(rule=duplication; reason=older copy of the MCP plugin host helpers, which treat userinfo differently, and Core cannot depend on a plugin; owner=orchestrator; revisit=2027-07-20)
    const size_t slashPos = value.find('/');
    if (slashPos != std::string::npos) {
        value.resize(slashPos);
    }
    const size_t atPos = value.rfind('@');
    if (atPos != std::string::npos) {
        value = value.substr(atPos + 1);
    }
    const size_t colonPos = value.find(':');
    if (colonPos != std::string::npos) {
        value.resize(colonPos);
    }
    return ToLowerAsciiCopy(value);
}

// The lower-case host of `url`, without port or brackets. Empty, which every caller refuses, when there is none
// or it is ambiguous.
std::string ExtractHostFromUrl(const std::string& url) {
    const size_t schemeSep = url.find("://");
    if (schemeSep == std::string::npos) {
        return std::string();
    }
    const size_t hostStart = schemeSep + 3;
    const size_t hostEnd = url.find_first_of("/?#", hostStart);
    const std::string hostPort = url.substr(hostStart, hostEnd - hostStart);
    if (hostPort.empty() || smatchet::url_authority::IsAmbiguous(hostPort)) {
        return std::string();
    }
    // SMATCHET_DEVIATION(rule=duplication; reason=older copy of the MCP plugin host helpers, which treat userinfo differently, and Core cannot depend on a plugin; owner=orchestrator; revisit=2027-07-20)
    if (hostPort.front() == '[') {
        const size_t closePos = hostPort.find(']');
        if (closePos == std::string::npos) {
            return std::string();
        }
        return ToLowerAsciiCopy(hostPort.substr(1, closePos - 1));
    }
    const size_t colonPos = hostPort.find(':');
    return ToLowerAsciiCopy(colonPos == std::string::npos ? hostPort : hostPort.substr(0, colonPos));
}

// SMATCHET_DEVIATION(rule=duplication; reason=the MCP plugin keeps its own copy and Core cannot depend on a plugin; owner=orchestrator; revisit=2027-07-20)
bool IsAllowedJiraAttachmentHost(const std::string& host, const std::string& jiraDomain) {
    if (host.empty() || jiraDomain.empty()) {
        return false;
    }
    if (host == jiraDomain) {
        return true;
    }
    const std::string suffix = "." + jiraDomain;
    if (host.size() > suffix.size() && host.compare(host.size() - suffix.size(), suffix.size(), suffix) == 0) {
        return true;
    }
    return host == "api.media.atlassian.com";
}

// The bytes of an allowlisted attachment. The caller has checked the URL (HTTPS, allowlisted host); this
// adds the size cap, the check of the host the redirects landed on, and the error kind (an unreachable
// host is Transport, so the attachment reads as unavailable offline).
Result<smatchet::attachments::FetchedAttachment, TrackerError> FetchAllowlistedAttachment(const TrackerConfig& cfg,
                                                                                          const std::string& url,
                                                                                          const std::string& jiraDomain,
                                                                                          const std::string& mimeType) {
    using FetchResult = Result<smatchet::attachments::FetchedAttachment, TrackerError>;
    if (cfg.ApiToken.empty()) {
        return FetchResult::Err(TrackerErrorInvalidRequest("Missing Jira credentials/domain."));
    }
    const cpr::Header headers{{"Accept", "*/*"},
                              {"Authorization", BuildTrackerBasicAuthHeader(cfg)},
                              {"User-Agent", "Smatchet/1.0 Attachment-Downloader"}};
    const smatchet::limits::LimitsConfig lim = smatchet::limits::Get();
    const std::size_t maxAttachmentDownloadBytes = smatchet::limits::MiB(lim.AttachmentDownloadMaxMiB);
    const long attachmentDownloadTimeoutMs = static_cast<long>(lim.AttachmentDownloadTimeoutMs);
    TrackerDownloadResult download =
        TrackerDownloadLogged("Attachment", url, headers, maxAttachmentDownloadBytes, attachmentDownloadTimeoutMs);
    if (download.SizeExceeded) {
        return FetchResult::Err(TrackerErrorInvalidRequest("Attachment exceeds max allowed size."));
    }
    if (download.Http.Error.Kind == TrackerErrorKind::Transport) {
        return FetchResult::Err(download.Http.Error);
    }
    // Only the INITIAL url was allowlisted. A tracker 30x to an internal host must not be persisted
    // (limited SSRF), so re-validate the effective url libcurl landed on, mirroring the post-redirect host
    // recheck in Whisper/ModelDownloader.cpp. An empty or unparseable host fails closed.
    const std::string finalHost = ExtractHostFromUrl(download.Http.Response.url.str());
    if (finalHost.empty() || !IsAllowedJiraAttachmentHost(finalHost, jiraDomain)) {
        return FetchResult::Err(TrackerErrorInvalidRequest("Attachment redirected to a non-allowlisted host."));
    }
    if (!download.Http.IsOk()) {
        TrackerError failed = download.Http.Error;
        failed.Detail = "Download failed: HTTP " + std::to_string(download.Http.Status());
        return FetchResult::Err(failed);
    }
    smatchet::attachments::FetchedAttachment fetched;
    const auto contentType = download.Http.Response.header.find("Content-Type");
    fetched.Mime = (contentType != download.Http.Response.header.end() && !contentType->second.empty())
                       ? contentType->second
                       : mimeType;
    if (fetched.Mime.empty()) {
        fetched.Mime = "application/octet-stream";
    }
    fetched.Bytes = std::move(download.Body);
    return FetchResult::Ok(std::move(fetched));
}

// SemanticVersion + ParseSemanticVersion/CompareSemanticVersion moved to the cpr-free pure seam
// SemanticVersionPure.{h,cpp} so the untrusted release-tag parse (CPP_CODE_AUDIT.md #17) can be
// fuzzed without this service's heavy deps. Aliased in so the call sites below stay unchanged.
using smatchet::version::CompareSemanticVersion;
using smatchet::version::ParseSemanticVersion;
using smatchet::version::SemanticVersion;

std::string FileNameFromUrl(const std::string& url) {
    const size_t slash = url.find_last_of('/');
    if (slash == std::string::npos || slash + 1 >= url.size()) {
        return std::string();
    }
    return url.substr(slash + 1);
}

#if defined(_WIN32)
// Verify the downloaded installer's Authenticode signature chain (no UI, no online revocation
// fetch — the machine may be mid-update on a flaky network; a revoked-but-cached cert still
// fails). Returns the raw WinVerifyTrust status; kInstallerTrustOk (0) means the signature is
// valid and chains to a trusted root. The -A path is converted via CP_ACP to match the GetTempPathA
// + ShellExecuteA path handling around it.
long VerifyInstallerAuthenticodeStatus(const std::string& filePath) {
    const int wideLen = MultiByteToWideChar(CP_ACP, 0, filePath.c_str(), -1, nullptr, 0);
    if (wideLen <= 0) {
        // An unconvertible path can't be verified — fail closed with E_INVALIDARG.
        return static_cast<long>(0x80070057UL);
    }
    std::wstring widePath(static_cast<size_t>(wideLen), L'\0');
    MultiByteToWideChar(CP_ACP, 0, filePath.c_str(), -1, &widePath[0], wideLen);

    WINTRUST_FILE_INFO fileInfo = {};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = widePath.c_str();

    WINTRUST_DATA trustData = {};
    trustData.cbStruct = sizeof(trustData);
    trustData.dwUIChoice = WTD_UI_NONE;
    trustData.fdwRevocationChecks = WTD_REVOKE_NONE;
    trustData.dwUnionChoice = WTD_CHOICE_FILE;
    trustData.pFile = &fileInfo;
    trustData.dwStateAction = WTD_STATEACTION_VERIFY;
    trustData.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(nullptr, &policy, &trustData);
    trustData.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &policy, &trustData);
    return static_cast<long>(status);
}

bool IsUpdateUnsignedOverrideSet() {
    const std::string value =
        ToLowerAsciiCopy(TrimCopyAsciiWhitespace(smatchet::env::ReadVar("SMATCHET_UPDATE_ALLOW_UNSIGNED")));
    return value == "1" || value == "true" || value == "yes";
}

// Mark-of-the-Web: the `Zone.Identifier` alternate data stream a browser writes beside a download.
// With it, Windows SmartScreen, the "this file came from another computer" prompt and Office Protected
// View apply to the attachment exactly as if the user had downloaded it in a browser; without it a file
// Smatchet wrote looks locally created and none of them fire. False when the stream could not be
// written (a FAT or network volume has no data streams), and the caller then opens nothing directly.
bool MarkDownloadedFromInternet(const std::wstring& widePath) {
    const std::wstring streamPath = widePath + L":Zone.Identifier";
    // C-ABI handle
    const HANDLE stream = CreateFileW(streamPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (stream == INVALID_HANDLE_VALUE) {
        return false;
    }
    static const char kInternetZone[] = "[ZoneTransfer]\r\nZoneId=3\r\n";
    const DWORD length = static_cast<DWORD>(sizeof(kInternetZone) - 1);
    DWORD written = 0;
    const BOOL wrote = WriteFile(stream, kInternetZone, length, &written, nullptr);
    CloseHandle(stream);
    return wrote != FALSE && written == length;
}
#endif

// What "open" may do with the downloaded copy at `filePath`. The allow-list decides
// (AttachmentOpenPolicyPure.h); on Windows a copy that cannot be marked as downloaded is never opened
// directly either, because the OS warnings the mark switches on are part of what makes opening safe.
smatchet::attachments::AttachmentOpenVerdict DecideAttachmentOpen(const std::string& filePath) {
    smatchet::attachments::AttachmentOpenVerdict verdict = smatchet::attachments::ClassifyAttachmentForOpen(filePath);
#if defined(_WIN32)
    if (!MarkDownloadedFromInternet(smatchet::fileio::Utf8ToWide(filePath))) {
        LOG_WARN("DecideAttachmentOpen: could not mark the download with its origin zone; showing it in its folder.");
        verdict = smatchet::attachments::AttachmentOpenVerdict::RevealInFolder;
    }
#endif
    return verdict;
}

// Show the folder that holds a downloaded attachment in the file manager. Opens a directory, never the
// attachment: the user decides what to do with the file, with the operating system's own prompts.
bool RevealAttachmentFolder(const std::string& filePath) {
    const std::string folder = smatchet::attachments::AttachmentContainingFolder(filePath);
    if (folder.empty()) {
        return false;
    }
#if defined(_WIN32)
    const std::wstring wideFolder = smatchet::fileio::Utf8ToWide(folder);
    // "explore" is a folder-only verb: it cannot run a file even if the path were not a directory.
    const HINSTANCE shellResult =
        ShellExecuteW(nullptr, L"explore", wideFolder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<intptr_t>(shellResult) > 32;
#elif defined(__APPLE__)
    return smatchet::system_opener::Launch("open", folder);
#else
    return smatchet::system_opener::Launch("xdg-open", folder);
#endif
}
} // namespace

AttachmentAppUpdateService::AttachmentAppUpdateService(IAttachmentAppUpdateDeps& deps) : deps_(deps) {}

std::shared_ptr<smatchet::attachments::AttachmentDiskCache> AttachmentAppUpdateService::AttachmentCache() {
    // Created on first use (the host may still be setting the user data folder when the service is built) and
    // rebound when the folder moves, so a copy is never read from or written to a stale location.
    const std::string userDataDir = ConfigManager::GetUserDataDirectory();
    std::lock_guard<std::mutex> lock(attachmentCacheMutex_);
    if (!attachmentCache_ || attachmentCache_->UserDataDir() != userDataDir) {
        attachmentCache_ = std::make_shared<smatchet::attachments::AttachmentDiskCache>(userDataDir);
    }
    return attachmentCache_;
}

std::size_t AttachmentAppUpdateService::PurgeLocalAttachmentCache() {
    const std::shared_ptr<smatchet::attachments::AttachmentDiskCache> cache = AttachmentCache();
    std::size_t removed = cache->PurgeAll();
    // Copies written outside the cache (when it could not hold a download) are downloaded copies too.
    removed += smatchet::attachments::SweepUncachedAttachments(
        smatchet::attachments::ResolveUncachedAttachmentDir(cache->UserDataDir()), /*maxAgeSeconds=*/0);
    return removed;
}

Result<smatchet::attachments::LocalAttachment>
AttachmentAppUpdateService::ResolveLocalAttachment(const std::string& url, const std::string& filename,
                                                   const std::string& mimeType) {
    using LocalResult = Result<smatchet::attachments::LocalAttachment>;
    if (url.empty()) {
        return LocalResult::Err("Attachment URL is empty.");
    }
    const TrackerConfig cfg = ConfigManager::Load();
    if (cfg.Domain.empty()) {
        return LocalResult::Err("Missing Jira credentials/domain.");
    }
    if (url.rfind("https://", 0) != 0) {
        return LocalResult::Err("Attachment URL must use HTTPS.");
    }
    // Checked before the cache too, so a saved copy is only ever served for the tracker now configured.
    const std::string jiraDomain = NormalizeDomain(cfg.Domain);
    if (!IsAllowedJiraAttachmentHost(ExtractHostFromUrl(url), jiraDomain)) {
        return LocalResult::Err("Attachment host is not allowlisted.");
    }
    smatchet::attachments::AttachmentRequest request;
    request.Url = url;
    // A saved copy is served only for the Jira site and account it was downloaded for: another account on the
    // same site must not open this account's file offline.
    request.Namespace = smatchet::cache_keys::JiraSiteCacheKey(cfg, jiraDomain);
    request.FileName = filename;
    request.Offline = deps_.IsTrackerOffline();
    request.OfflineMissMessage = SmatchetLocalization::T("attachment.unavailable_offline",
                                                         "Not downloaded yet \xE2\x80\x94 available once online");
    const std::shared_ptr<smatchet::attachments::AttachmentDiskCache> cache = AttachmentCache();
    Result<smatchet::attachments::LocalAttachment, TrackerError> local = smatchet::attachments::ResolveAttachment(
        *cache, request,
        [&cfg, &url, &jiraDomain, &mimeType]() { return FetchAllowlistedAttachment(cfg, url, jiraDomain, mimeType); },
        [&filename](const smatchet::attachments::FetchedAttachment& fetched) {
            return smatchet::attachments::WriteUncachedAttachment(ConfigManager::GetUserDataDirectory(), filename,
                                                                  fetched);
        });
    if (!local.has_value()) {
        return LocalResult::Err(local.error().Detail);
    }
    LOG_INFO("ResolveLocalAttachment: mime=%s path=%s", local.value().Mime.c_str(), local.value().FilePath.c_str());
    return LocalResult::Ok(std::move(local.value()));
}

void AttachmentAppUpdateService::ShowAttachmentCollection(const std::vector<AttachmentDescriptor>& attachments) {
    if (attachments.empty()) {
        return;
    }
    if (deps_.Host().AttachmentCollection) {
        deps_.Host().AttachmentCollection(attachments);
        return;
    }

    const AttachmentDescriptor& first = attachments.front();
    if (!first.Url.empty()) {
        OpenAttachment(first.Url, first.Filename, first.MimeType);
    }
}

void AttachmentAppUpdateService::OpenAttachment(const std::string& url, const std::string& filename,
                                                const std::string& mimeType) {
    if (url.empty()) {
        return;
    }

    // If no file-based path exists, fall back to regular URL opening.
    if (!deps_.Host().AttachmentViewer && !deps_.Host().AttachmentPreview) {
        LOG_INFO("OpenAttachment: no attachment handler, opening URL directly.");
        deps_.OpenUrl(url);
        return;
    }

    Result<smatchet::attachments::LocalAttachment> downloaded = ResolveLocalAttachment(url, filename, mimeType);
    if (!downloaded.has_value()) {
        LOG_WARN("OpenAttachment: %s; falling back to URL open.", downloaded.error().c_str());
        deps_.OpenUrl(url);
        return;
    }
    const std::string& outFilePath = downloaded.value().FilePath;
    const std::string& outMime = downloaded.value().Mime;
    if (deps_.Host().AttachmentViewer) {
        // The host viewer hands the file to the OS open verb, so the same type gate applies.
        if (DecideAttachmentOpen(outFilePath) != smatchet::attachments::AttachmentOpenVerdict::OpenInViewer) {
            LOG_INFO("OpenAttachment: not a display-only file type; showing it in its folder.");
            if (!RevealAttachmentFolder(outFilePath)) {
                LOG_WARN("OpenAttachment: could not show the attachment folder.");
            }
            return;
        }
        LOG_INFO("OpenAttachment: dispatching to host attachment viewer.");
        deps_.Host().AttachmentViewer(outFilePath, outMime, filename);
        return;
    }

    if (deps_.Host().AttachmentPreview && IsSupportedImageMime(outMime)) {
        if (deps_.Host().AttachmentPreview(outFilePath, outMime, filename, url)) {
            LOG_INFO("OpenAttachment: queued in-app image preview.");
            return;
        }
        LOG_WARN("OpenAttachment: in-app preview rejected; falling back to URL open.");
    }

    LOG_INFO("OpenAttachment: opening attachment via URL fallback.");
    deps_.OpenUrl(url);
}

bool AttachmentAppUpdateService::OpenAttachmentInSystemViewer(const std::string& url, const std::string& filename,
                                                              const std::string& mimeType, std::string* outError,
                                                              bool* outFellBackToUrl, bool* outRevealedInFolder) {
    const auto setError = [outError](const std::string& message) {
        if (outError != nullptr) {
            *outError = message;
        }
    };
    if (outFellBackToUrl != nullptr) {
        *outFellBackToUrl = false;
    }
    if (outRevealedInFolder != nullptr) {
        *outRevealedInFolder = false;
    }
    if (url.empty()) {
        setError("Attachment has no URL.");
        return false;
    }
    Result<smatchet::attachments::LocalAttachment> downloaded = ResolveLocalAttachment(url, filename, mimeType);
    if (!downloaded.has_value()) {
        LOG_WARN("OpenAttachmentInSystemViewer: %s; falling back to URL open.", downloaded.error().c_str());
        const bool openedUrl = deps_.OpenUrl(url);
        if (outFellBackToUrl != nullptr) {
            *outFellBackToUrl = openedUrl;
        }
        setError(openedUrl ? downloaded.error()
                           : SmatchetLocalization::Format(
                                 "attachment.open.download_failed",
                                 "The download failed (%s), and the link could not be opened in your browser either.",
                                 downloaded.error().c_str()));
        return false;
    }
    const std::string& outFilePath = downloaded.value().FilePath;
    // Only a display-only type reaches the open verb below; anything else is shown, not run.
    if (DecideAttachmentOpen(outFilePath) != smatchet::attachments::AttachmentOpenVerdict::OpenInViewer) {
        const bool revealed = RevealAttachmentFolder(outFilePath);
        if (outRevealedInFolder != nullptr) {
            *outRevealedInFolder = revealed;
        }
        if (!revealed) {
            LOG_ERROR("OpenAttachmentInSystemViewer: could not show the folder for path=%s",
                      TruncateForLog(outFilePath, 300).c_str());
            setError("The file downloaded but its folder could not be shown.");
        }
        return revealed;
    }
    bool launchOk = false;
#if defined(_WIN32)
    // Wide API: the cache stores the file under its real (UTF-8) name, which an ANSI call would mangle
    // for any non-ASCII character (an accented name, the U+202F in a macOS screenshot name).
    const std::wstring widePath = smatchet::fileio::Utf8ToWide(outFilePath);
    const HINSTANCE shellResult = ShellExecuteW(nullptr, L"open", widePath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    launchOk = reinterpret_cast<intptr_t>(shellResult) > 32;
    if (!launchOk) {
        // ShellExecuteW reports its error through the returned value (<= 32), not GetLastError.
        LOG_ERROR("OpenAttachmentInSystemViewer: ShellExecute failed path=%s code=%d",
                  TruncateForLog(outFilePath, 300).c_str(), static_cast<int>(reinterpret_cast<intptr_t>(shellResult)));
    }
#elif defined(__APPLE__)
    launchOk = smatchet::system_opener::Launch("open", outFilePath);
    if (!launchOk) {
        LOG_ERROR("OpenAttachmentInSystemViewer: open failed path=%s", TruncateForLog(outFilePath, 300).c_str());
    }
#else
    launchOk = smatchet::system_opener::Launch("xdg-open", outFilePath);
    if (!launchOk) {
        LOG_ERROR("OpenAttachmentInSystemViewer: xdg-open failed path=%s", TruncateForLog(outFilePath, 300).c_str());
    }
#endif
    if (!launchOk) {
        setError("The file downloaded but the system viewer failed to launch.");
    }
    return launchOk;
}

bool AttachmentAppUpdateService::DownloadAttachmentForPreview(const std::string& url, const std::string& filename,
                                                              const std::string& mimeType, std::string* outError) {
    auto fail = [outError](const std::string& errorMessage) {
        if (outError != nullptr) {
            *outError = errorMessage;
        }
        return false;
    };
    if (!deps_.Host().AttachmentPreview || !IsSupportedImageMime(mimeType)) {
        return fail(!deps_.Host().AttachmentPreview ? std::string("Preview handler is unavailable.")
                                                    : std::string("Attachment is not a supported image type."));
    }
    Result<smatchet::attachments::LocalAttachment> downloaded = ResolveLocalAttachment(url, filename, mimeType);
    if (!downloaded.has_value()) {
        LOG_WARN("DownloadAttachmentForPreview: %s", downloaded.error().c_str());
        return fail(downloaded.error());
    }
    const std::string& outFilePath = downloaded.value().FilePath;
    const std::string& outMime = downloaded.value().Mime;
    if (!deps_.Host().AttachmentPreview(outFilePath, outMime, filename, url)) {
        LOG_WARN("DownloadAttachmentForPreview: preview handler rejected file=%s mime=%s", filename.c_str(),
                 outMime.c_str());
        return fail("Preview handler rejected the attachment.");
    }
    if (outError != nullptr) {
        outError->clear();
    }
    return true;
}

std::string AttachmentAppUpdateService::GetAppVersion() const {
#ifdef SMATCHET_APP_VERSION
    return SMATCHET_APP_VERSION;
#else
    return "0.0.0";
#endif
}

std::string AttachmentAppUpdateService::GetGitHubReleaseRepo() const {
#ifdef SMATCHET_GITHUB_RELEASE_REPO
    return SMATCHET_GITHUB_RELEASE_REPO;
#else
    return "alexandrosk0/Smatchet";
#endif
}

AppUpdateInfo AttachmentAppUpdateService::CheckForAppUpdate(bool includePrerelease) const {
    AppUpdateInfo out;
    out.CurrentVersion = GetAppVersion();

    const TrackerConfig cfg = ConfigManager::Load();
    const std::string repo = cfg.UpdateGithubRepo.empty() ? GetGitHubReleaseRepo() : cfg.UpdateGithubRepo;
    if (repo.empty()) {
        out.Error = "No GitHub release repository configured.";
        return out;
    }

    const std::string url = "https://api.github.com/repos/" + repo + "/releases?per_page=10";
    cpr::Header headers{{"Accept", "application/vnd.github+json"},
                        {"User-Agent", "SmatchetUpdater/" + out.CurrentVersion}};

    // Bound the response body before it is buffered: a hostile / misconfigured endpoint could
    // otherwise stream an unbounded body straight into memory (OOM) before ParseBounded ever
    // runs. The transfer aborts once the cap would be crossed (same accumulator as the attachment
    // download in TrackerDownloadLogged).
    constexpr size_t kMaxUpdateCheckBytes = 8u * 1024u * 1024u;
    CappedBodyAccumulator body(kMaxUpdateCheckBytes);
    cpr::WriteCallback writeCb{[&body](const std::string& data, intptr_t) { return body.Append(data); }};

    cpr::Response response = cpr::Get(cpr::Url{url}, headers, cpr::Redirect{true, true}, writeCb,
                                      cpr::ConnectTimeout{5000}, cpr::Timeout{15000});
    if (body.Exceeded()) {
        out.Error = "Update check failed: GitHub response exceeds the maximum allowed size.";
        return out;
    }
    if (response.error.code != cpr::ErrorCode::OK) {
        out.Error = "Update check failed: " + response.error.message;
        return out;
    }
    if (response.status_code < 200 || response.status_code >= 300) {
        out.Error = "Update check failed: GitHub returned HTTP " + std::to_string(response.status_code);
        return out;
    }

    // The GitHub release listing is a remote response; parse it through the
    // depth/node-bounded helper so a hostile / oversized body can't crash the process.
    // ParseBounded never throws; failure is a non-empty parseErr (stable, input-free).
    std::string parseErr;
    nlohmann::json releases = smatchet::json_safe::ParseBounded(body.Body(), parseErr);
    if (!parseErr.empty()) {
        out.Error = std::string("Update check failed to parse GitHub response: ") + parseErr;
        return out;
    }
    if (!releases.is_array()) {
        out.Error = "Update check failed: unexpected GitHub response shape.";
        return out;
    }

    const SemanticVersion current = ParseSemanticVersion(out.CurrentVersion);
    for (const auto& release : releases) {
        if (!release.is_object()) {
            continue;
        }
        if (release.value("draft", false)) {
            continue;
        }
        if (!includePrerelease && release.value("prerelease", false)) {
            continue;
        }

        const std::string tag = release.value("tag_name", std::string());
        const SemanticVersion candidate = ParseSemanticVersion(tag);
        if (!candidate.Valid) {
            continue;
        }

        out.Ok = true;
        out.ReleaseTag = tag;
        out.LatestVersion = !tag.empty() && tag.front() == 'v' ? tag.substr(1) : tag;
        out.ReleaseUrl = release.value("html_url", std::string());
        out.ReleaseNotes = TrimCopyAsciiWhitespace(release.value("body", std::string()));

        if (release.contains("assets") && release["assets"].is_array()) {
            for (const auto& asset : release["assets"]) {
                if (!asset.is_object()) {
                    continue;
                }
                const std::string assetName = asset.value("name", std::string());
                if (assetName.find("-windows-setup.exe") != std::string::npos) {
                    out.InstallerAsset.Name = assetName;
                    out.InstallerAsset.DownloadUrl = asset.value("browser_download_url", std::string());
                    break;
                }
            }
        }

        if (current.Valid && CompareSemanticVersion(candidate, current) <= 0) {
            out.UpdateAvailable = false;
            return out;
        }

        out.UpdateAvailable = !out.InstallerAsset.DownloadUrl.empty();
        if (!out.UpdateAvailable && out.Error.empty()) {
            out.Error = "A newer release exists, but no Windows installer asset was found.";
        }
        return out;
    }

    out.Ok = true;
    out.UpdateAvailable = false;
    return out;
}

VoidResult AttachmentAppUpdateService::DownloadAndLaunchInstallerUpdate(
    const std::string& downloadUrl, const std::string& assetName, std::shared_ptr<std::atomic<bool>> cancelFlag) const {
    if (downloadUrl.empty()) {
        return VoidResult::Err("Missing installer download URL.");
    }
#if defined(_WIN32)
    char tempPathBuf[MAX_PATH] = {};
    const DWORD tempPathLen = GetTempPathA(static_cast<DWORD>(sizeof(tempPathBuf)), tempPathBuf);
    if (tempPathLen == 0 || tempPathLen >= sizeof(tempPathBuf)) {
        return VoidResult::Err("Failed to resolve temp directory.");
    }

    const std::string rawFilename = assetName.empty() ? FileNameFromUrl(downloadUrl) : assetName;
    // The asset name is attacker-influenced (GitHub release metadata) and is concatenated onto the
    // temp dir below. Sanitize to a bare basename so a name like "..\\..\\...\\Startup\\x-windows-
    // setup.exe" cannot escape %TEMP% and be ShellExecute-launched from an arbitrary location.
    const std::string filename = smatchet::app_update::SanitizeInstallerFilename(rawFilename);
    const std::string localPath = std::string(tempPathBuf) + filename;
    std::ofstream ofs(localPath, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return VoidResult::Err("Failed to create installer download file: " + localPath);
    }

    cpr::Header headers{{"Accept", "application/octet-stream"}, {"User-Agent", "SmatchetUpdater/" + GetAppVersion()}};
    cpr::Redirect redirect(true, true);
    bool cancelled = false;
    cpr::WriteCallback writeCb{[&](const std::string& data, intptr_t) -> bool {
        if (cancelFlag && cancelFlag->load(std::memory_order_acquire)) {
            cancelled = true;
            return false;
        }
        ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
        return ofs.good();
    }};
    cpr::Response resp =
        cpr::Get(cpr::Url{downloadUrl}, headers, redirect, writeCb, cpr::ConnectTimeout{5000}, cpr::Timeout{120000});
    ofs.close();
    if (cancelled) {
        std::remove(localPath.c_str());
        return VoidResult::Err("Download cancelled.");
    }
    if (resp.error.code != cpr::ErrorCode::OK || resp.status_code < 200 || resp.status_code >= 300) {
        std::remove(localPath.c_str());
        std::string msg = "Failed to download installer.";
        if (!resp.error.message.empty()) {
            msg += " " + resp.error.message;
        } else if (resp.status_code > 0) {
            msg += " HTTP " + std::to_string(resp.status_code);
        }
        return VoidResult::Err(msg);
    }

    // GitHub HTTPS authenticates the transport, not the artifact: a compromised release asset (or
    // tampered bytes anywhere upstream) would otherwise run with full user rights. Fail closed on
    // any Authenticode outcome other than a signature chaining to a trusted root; the env override
    // (release-pipeline validation with self-signed certs) forgives everything except a bad digest.
    const long trustStatus = VerifyInstallerAuthenticodeStatus(localPath);
    const bool allowUnsignedOverride = IsUpdateUnsignedOverrideSet();
    std::string trustError;
    if (!smatchet::app_update::ShouldLaunchDownloadedInstaller(trustStatus, allowUnsignedOverride, trustError)) {
        std::remove(localPath.c_str());
        LOG_ERROR("DownloadAndLaunchInstallerUpdate: refusing unverified installer status=0x%08lx asset=%s",
                  static_cast<unsigned long>(trustStatus), TruncateForLog(filename, 200).c_str());
        return VoidResult::Err(trustError);
    }
    if (trustStatus != smatchet::app_update::kInstallerTrustOk) {
        LOG_WARN("DownloadAndLaunchInstallerUpdate: SMATCHET_UPDATE_ALLOW_UNSIGNED override active — launching "
                 "installer that failed Authenticode verification (status=0x%08lx).",
                 static_cast<unsigned long>(trustStatus));
    }

    const HINSTANCE openResult = ShellExecuteA(nullptr, "open", localPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<intptr_t>(openResult) <= 32) {
        return VoidResult::Err("Failed to launch downloaded installer.");
    }

    deps_.RequestAppQuit();
    return VoidOk();
#else
    (void)assetName;
    (void)downloadUrl;
    (void)cancelFlag;
    return VoidResult::Err("Installer updates are currently supported only on Windows.");
#endif
}
