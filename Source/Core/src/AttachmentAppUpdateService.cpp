#include "AttachmentAppUpdateService.h"

#include "AppUpdateInternal.h"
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
#include "FileIo.h"
#include "TunableLimits.h"
#include "Json/BoundedJsonParse.h"
#include "JsonParseUtil.h"
#include "Logger.h"
#include "SemanticVersionPure.h"
#include "SmatchetLocalization.h"
#include "StringUtil.h"
#include "SystemOpener.h"
#include "TrackerHttpUtils.h"
#include "UrlAuthorityPure.h"

#include <cpr/cpr.h>
#include <ghc/filesystem.hpp>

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
bool IsAllowedJiraAttachmentHost(const std::string& host, const std::string& jiraDomain,
                                 const std::string& trackerType) {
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
    // Atlassian's media host, for Jira only: the request carries the tracker's credential, and another
    // tracker's token has no business at an Atlassian host.
    return host == "api.media.atlassian.com" && ToLowerAsciiCopy(trackerType) == "jira";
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
    if (finalHost.empty() || !IsAllowedJiraAttachmentHost(finalHost, jiraDomain, cfg.TrackerType)) {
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

#if defined(_WIN32)
std::string FileNameFromUrl(const std::string& url) {
    const size_t slash = url.find_last_of('/');
    if (slash == std::string::npos || slash + 1 >= url.size()) {
        return std::string();
    }
    return url.substr(slash + 1);
}

// Closes a Win32 file handle on scope exit.
class ScopedFileHandle {
  public:
    explicit ScopedFileHandle(HANDLE handle) : handle_(handle) {}
    ~ScopedFileHandle() {
        if (Valid()) {
            CloseHandle(handle_);
        }
    }
    ScopedFileHandle(const ScopedFileHandle&) = delete;
    ScopedFileHandle& operator=(const ScopedFileHandle&) = delete;
    bool Valid() const { return handle_ != INVALID_HANDLE_VALUE && handle_ != nullptr; }
    HANDLE Get() const { return handle_; }

  private:
    HANDLE handle_; // C-ABI handle
};

// The outcome of one Authenticode verification: the raw WinVerifyTrust status (kInstallerTrustOk, 0,
// means the signature is valid and chains to a trusted root) and, when it verified, the X.500 subject
// of the certificate that signed the file.
struct AuthenticodeResult {
    long Status = static_cast<long>(0x80004005UL); // E_FAIL until verified
    std::string SignerSubject;
};

std::string WideToUtf8ForSubject(const std::wstring& wide) {
    if (wide.empty()) {
        return std::string();
    }
    const int bytes =
        WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return std::string();
    }
    std::string out(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), &out[0], bytes, nullptr, nullptr);
    return out;
}

// The subject of the signing certificate of a file WinVerifyTrust has just verified. `stateData` is
// WINTRUST_DATA::hWVTStateData, still open. Empty when the provider data holds no signer certificate.
std::string SignerSubjectFromVerifiedState(HANDLE stateData) {
    if (stateData == nullptr) {
        return std::string();
    }
    CRYPT_PROVIDER_DATA* const provider = WTHelperProvDataFromStateData(stateData);
    if (provider == nullptr) {
        return std::string();
    }
    CRYPT_PROVIDER_SGNR* const signer = WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0);
    if (signer == nullptr) {
        return std::string();
    }
    const CRYPT_PROVIDER_CERT* const signerCert = WTHelperGetProvCertFromChain(signer, 0);
    if (signerCert == nullptr || signerCert->pCert == nullptr || signerCert->pCert->pCertInfo == nullptr) {
        return std::string();
    }
    CERT_NAME_BLOB* const subject = &signerCert->pCert->pCertInfo->Subject;
    const DWORD chars = CertNameToStrW(X509_ASN_ENCODING, subject, CERT_X500_NAME_STR, nullptr, 0);
    if (chars <= 1) {
        return std::string();
    }
    std::wstring wide(static_cast<size_t>(chars), L'\0');
    const DWORD written = CertNameToStrW(X509_ASN_ENCODING, subject, CERT_X500_NAME_STR, &wide[0], chars);
    if (written <= 1) {
        return std::string();
    }
    wide.resize(static_cast<size_t>(written) - 1); // drop the terminating NUL the count includes
    return WideToUtf8ForSubject(wide);
}

// Verify a file's Authenticode signature chain with no UI. `file` may be an open handle to the same
// path, so the bytes verified are the bytes of that handle; pass INVALID_HANDLE_VALUE to verify by
// path alone. With `checkRevocation` the chain (root excluded) is looked up in the issuers' revocation
// lists, which may need the network; without it only cached data is used.
AuthenticodeResult VerifyAuthenticode(const std::wstring& widePath, HANDLE file, bool checkRevocation) {
    AuthenticodeResult out;
    WINTRUST_FILE_INFO fileInfo = {};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = widePath.c_str();
    fileInfo.hFile = (file == INVALID_HANDLE_VALUE) ? nullptr : file;

    WINTRUST_DATA trustData = {};
    trustData.cbStruct = sizeof(trustData);
    trustData.dwUIChoice = WTD_UI_NONE;
    trustData.fdwRevocationChecks = checkRevocation ? WTD_REVOKE_WHOLECHAIN : WTD_REVOKE_NONE;
    trustData.dwUnionChoice = WTD_CHOICE_FILE;
    trustData.pFile = &fileInfo;
    trustData.dwStateAction = WTD_STATEACTION_VERIFY;
    trustData.dwProvFlags = checkRevocation ? WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT : WTD_CACHE_ONLY_URL_RETRIEVAL;

    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(nullptr, &policy, &trustData);
    out.Status = static_cast<long>(status);
    if (out.Status == smatchet::app_update::kInstallerTrustOk) {
        out.SignerSubject = SignerSubjectFromVerifiedState(trustData.hWVTStateData);
    }
    trustData.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &policy, &trustData);
    return out;
}

// The downloaded installer's verification: with the revocation lookup, and without it when that
// lookup could not be done (a proxy that blocks the revocation servers). A certificate reported
// revoked is a normal failing status and is never retried.
AuthenticodeResult VerifyDownloadedInstaller(const std::wstring& widePath, HANDLE file) {
    const AuthenticodeResult withRevocation = VerifyAuthenticode(widePath, file, /*checkRevocation=*/true);
    if (!smatchet::app_update::IsInstallerRevocationUnreachable(withRevocation.Status)) {
        return withRevocation;
    }
    LOG_WARN("VerifyDownloadedInstaller: the revocation servers could not be reached (status=0x%08lx); verifying "
             "the signature without that lookup.",
             static_cast<unsigned long>(withRevocation.Status));
    return VerifyAuthenticode(widePath, file, /*checkRevocation=*/false);
}

// The signer of the application that is running this update: what the installer's signer is compared
// with. `outSigned` is false for a build that carries no valid signature (a developer build).
std::string RunningAppSignerSubject(bool& outSigned) {
    outSigned = false;
    std::wstring exePath(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, &exePath[0], static_cast<DWORD>(exePath.size()));
    if (length == 0 || length >= exePath.size()) {
        return std::string();
    }
    exePath.resize(length);
    const AuthenticodeResult self = VerifyAuthenticode(exePath, INVALID_HANDLE_VALUE, /*checkRevocation=*/false);
    if (self.Status != smatchet::app_update::kInstallerTrustOk || self.SignerSubject.empty()) {
        return std::string();
    }
    outSigned = true;
    return self.SignerSubject;
}

// Downloads the installer to `localPath`. Stops at the size cap, on cancel, and when the download ends
// anywhere but GitHub's release hosts. On failure the partial file is removed and the reason returned.
// `maxBytes` can lower the cap, never raise it.
VoidResult DownloadInstallerFileImpl(const std::string& downloadUrl, const std::wstring& localPath,
                                     const std::string& appVersion, const std::function<bool()>& cancelled,
                                     std::size_t maxBytes) {
    const std::size_t sizeCap = (std::min)(maxBytes, smatchet::app_update::kMaxInstallerBytes);
    ghc::filesystem::ofstream ofs(ghc::filesystem::path(localPath), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return VoidResult::Err("Failed to create installer download file: " +
                               ghc::filesystem::path(localPath).u8string());
    }
    if (cancelled()) {
        ofs.close();
        DeleteFileW(localPath.c_str());
        return VoidResult::Err("Download cancelled.");
    }
    cpr::Header headers{{"Accept", "application/octet-stream"}, {"User-Agent", "SmatchetUpdater/" + appVersion}};
    // Follow GitHub's redirect to its file host; nothing here carries credentials to forward.
    cpr::Redirect redirect(true, false);
    bool tooLarge = false;
    std::size_t received = 0;
    cpr::WriteCallback writeCb{[&](const std::string& data, intptr_t) -> bool {
        if (cancelled()) {
            return false;
        }
        if (data.size() > sizeCap - received) {
            tooLarge = true;
            return false;
        }
        received += data.size();
        ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
        return ofs.good();
    }};
    // Called about once a second also while no bytes arrive, so a stalled transfer sees the cancel too.
    cpr::ProgressCallback progressCb{
        [&](cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t, cpr::cpr_off_t, intptr_t) -> bool { return !cancelled(); }};
    cpr::Response resp = cpr::Get(cpr::Url{downloadUrl}, headers, redirect, writeCb, progressCb,
                                  cpr::ConnectTimeout{5000}, cpr::Timeout{120000});
    ofs.close();
    std::string failure;
    if (cancelled()) {
        failure = "Download cancelled.";
    } else if (tooLarge) {
        failure = "Update was not applied: the installer is larger than the updater accepts.";
    } else if (resp.error.code != cpr::ErrorCode::OK || resp.status_code < 200 || resp.status_code >= 300) {
        failure = "Failed to download installer.";
        if (!resp.error.message.empty()) {
            failure += " " + resp.error.message;
        } else if (resp.status_code > 0) {
            failure += " HTTP " + std::to_string(resp.status_code);
        }
    } else if (!smatchet::app_update::IsTrustedInstallerFinalUrl(resp.url.str())) {
        LOG_ERROR("DownloadInstallerFile: the download was redirected outside GitHub's release hosts.");
        failure = "Update was not applied: the download was redirected to a host that is not GitHub's.";
    }
    if (!failure.empty()) {
        DeleteFileW(localPath.c_str());
        return VoidResult::Err(failure);
    }
    return VoidOk();
}

// The production judge of a downloaded installer: empty when it may run, otherwise why not.
// GitHub HTTPS authenticates the transport, not the file: a replaced release asset would otherwise
// run with the user's rights. The signature must chain to a trusted root, must not be revoked, and
// must be the publisher's (the signer of this running application). Nothing in the environment or
// the settings relaxes any of it.
std::string JudgeInstallerBySignature(const std::wstring& localPath, void* heldFile) {
    const AuthenticodeResult verified = VerifyDownloadedInstaller(localPath, static_cast<HANDLE>(heldFile));
    std::string refusal;
    if (smatchet::app_update::ShouldLaunchDownloadedInstaller(verified.Status, refusal)) {
        bool runningSigned = false;
        const std::string runningSubject = RunningAppSignerSubject(runningSigned);
        std::string publisherError;
        if (!smatchet::app_update::InstallerPublisherAccepted(verified.SignerSubject, runningSigned, runningSubject,
                                                              publisherError)) {
            refusal = publisherError;
        }
    }
    if (!refusal.empty()) {
        LOG_ERROR("VerifyAndLaunchInstaller: refusing installer status=0x%08lx",
                  static_cast<unsigned long>(verified.Status));
    }
    return refusal;
}

// Verifies the downloaded installer and starts it. The file is held open, shared for reading only,
// from before the verification until after the launch, so the bytes that were verified are the bytes
// that run: nothing can rewrite or replace the file in between. A file that fails is removed.
// `judge` decides whether the held file may run; `launch` starts it and is reached only when the
// judge accepted it.
VoidResult VerifyAndLaunchInstallerImpl(const std::wstring& localPath, const std::string& filenameForLog,
                                        const std::function<bool()>& cancelled,
                                        const smatchet::app_update::internal::InstallerLauncher& launch,
                                        const smatchet::app_update::internal::InstallerJudge& judge) {
    std::string refusal;
    bool launched = false;
    {
        const ScopedFileHandle held(CreateFileW(localPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!held.Valid()) {
            refusal = "Update was not applied: the downloaded installer could not be opened for verification.";
        } else {
            refusal = judge ? judge(localPath, held.Get())
                            : std::string("Update was not applied: the downloaded installer could not be verified.");
            // The checks take a moment: the dialog may have been closed, or the app told to quit, meanwhile.
            const bool stopped = refusal.empty() && cancelled();
            if (stopped) {
                refusal = "Download cancelled.";
            } else if (refusal.empty()) {
                launched = launch && launch(localPath);
            } else {
                LOG_ERROR("VerifyAndLaunchInstaller: refusing installer asset=%s",
                          TruncateForLog(filenameForLog, 200).c_str());
            }
        }
    } // the handle is released here, after the launch (or before the failed file is removed)
    if (!refusal.empty()) {
        DeleteFileW(localPath.c_str());
        return VoidResult::Err(refusal);
    }
    if (!launched) {
        return VoidResult::Err("Failed to launch downloaded installer.");
    }
    return VoidOk();
}

// The production launch: the installer opens through the shell, as if the user had started it.
bool LaunchInstallerThroughShell(const std::wstring& localPath) {
    const HINSTANCE openResult = ShellExecuteW(nullptr, L"open", localPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<intptr_t>(openResult) > 32;
}

// Mark-of-the-Web: the `Zone.Identifier` alternate data stream a browser writes beside a download.
// With it, Windows SmartScreen, the "this file came from another computer" prompt and Office Protected
// View apply to the attachment exactly as if the user had downloaded it in a browser; without it a file
// Smatchet wrote looks locally created and none of them fire. False when the stream could not be
// written (a FAT or network volume has no data streams).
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

// What "open" may do with the downloaded copy at `filePath`: the allow-list decides (AttachmentOpenPolicyPure.h). On
// Windows the copy is first marked as downloaded, which is what switches on the OS warnings when it is opened.
smatchet::attachments::AttachmentOpenVerdict DecideAttachmentOpen(const std::string& filePath) {
    bool marked = true;
#if defined(_WIN32)
    marked = MarkDownloadedFromInternet(smatchet::fileio::Utf8ToWide(filePath));
    if (!marked) {
        LOG_WARN("DecideAttachmentOpen: could not mark the download with its origin zone.");
    }
#endif
    return smatchet::attachments::ClassifyAttachmentForOpen(filePath, marked);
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

std::string AttachmentRevealMessage(smatchet::attachments::AttachmentOpenVerdict verdict, const std::string& filename) {
    if (verdict == smatchet::attachments::AttachmentOpenVerdict::RevealUnmarked) {
        return SmatchetLocalization::Format("attachment.open.unmarked",
                                            "\"%s\" could not be marked as a download, so opening it would skip the "
                                            "usual security warnings. Its folder "
                                            "is shown instead. Check the file before you open it.",
                                            filename.c_str());
    }
    return SmatchetLocalization::Format("attachment.open.revealed",
                                        "\"%s\" is not a type Smatchet opens directly, so its folder is shown instead. "
                                        "Check the file before you run it.",
                                        filename.c_str());
}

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
    if (!IsAllowedJiraAttachmentHost(ExtractHostFromUrl(url), jiraDomain, cfg.TrackerType)) {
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

AttachmentOpenOutcome AttachmentAppUpdateService::OpenAttachment(const std::string& url, const std::string& filename,
                                                                 const std::string& mimeType) {
    const auto openUrl = [this, &url]() {
        return deps_.OpenUrl(url) ? AttachmentOpenOutcome::OpenedInBrowser : AttachmentOpenOutcome::NotOpened;
    };
    if (url.empty()) {
        return AttachmentOpenOutcome::NotOpened;
    }

    // If no file-based path exists, fall back to regular URL opening.
    if (!deps_.Host().AttachmentViewer && !deps_.Host().AttachmentPreview) {
        LOG_INFO("OpenAttachment: no attachment handler, opening URL directly.");
        return openUrl();
    }

    Result<smatchet::attachments::LocalAttachment> downloaded = ResolveLocalAttachment(url, filename, mimeType);
    if (!downloaded.has_value()) {
        LOG_WARN("OpenAttachment: %s; falling back to URL open.", downloaded.error().c_str());
        return openUrl();
    }
    const std::string& outFilePath = downloaded.value().FilePath;
    const std::string& outMime = downloaded.value().Mime;
    if (deps_.Host().AttachmentViewer) {
        // The host viewer hands the file to the OS open verb, so the same type gate applies.
        const smatchet::attachments::AttachmentOpenVerdict verdict = DecideAttachmentOpen(outFilePath);
        if (verdict != smatchet::attachments::AttachmentOpenVerdict::OpenInViewer) {
            LOG_INFO("OpenAttachment: %s.", smatchet::attachments::AttachmentOpenVerdictName(verdict));
            if (!RevealAttachmentFolder(outFilePath)) {
                LOG_WARN("OpenAttachment: could not show the attachment folder.");
                return AttachmentOpenOutcome::NotOpened;
            }
            return AttachmentOpenOutcome::ShownInFolder;
        }
        LOG_INFO("OpenAttachment: dispatching to host attachment viewer.");
        deps_.Host().AttachmentViewer(outFilePath, outMime, filename);
        return AttachmentOpenOutcome::OpenedInViewer;
    }

    if (deps_.Host().AttachmentPreview && IsSupportedImageMime(outMime)) {
        if (deps_.Host().AttachmentPreview(outFilePath, outMime, filename, url)) {
            LOG_INFO("OpenAttachment: queued in-app image preview.");
            return AttachmentOpenOutcome::OpenedInViewer;
        }
        LOG_WARN("OpenAttachment: in-app preview rejected; falling back to URL open.");
    }

    LOG_INFO("OpenAttachment: opening attachment via URL fallback.");
    return openUrl();
}

bool AttachmentAppUpdateService::OpenAttachmentInSystemViewer(const std::string& url, const std::string& filename,
                                                              const std::string& mimeType, std::string* outError,
                                                              bool* outFellBackToUrl, std::string* outRevealMessage) {
    const auto setError = [outError](const std::string& message) {
        if (outError != nullptr) {
            *outError = message;
        }
    };
    if (outFellBackToUrl != nullptr) {
        *outFellBackToUrl = false;
    }
    if (outRevealMessage != nullptr) {
        outRevealMessage->clear();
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
    const smatchet::attachments::AttachmentOpenVerdict verdict = DecideAttachmentOpen(outFilePath);
    if (verdict != smatchet::attachments::AttachmentOpenVerdict::OpenInViewer) {
        const bool revealed = RevealAttachmentFolder(outFilePath);
        if (outRevealMessage != nullptr && revealed) {
            *outRevealMessage = AttachmentRevealMessage(verdict, filename);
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

namespace smatchet {
namespace app_update {
namespace internal {

namespace {

// Reads the boolean `object[key]` into `out`. False when the key is missing or is not a boolean.
bool JsonBool(const nlohmann::json& object, const char* key, bool& out) {
    const nlohmann::json::const_iterator found = object.find(key);
    if (found == object.end() || !found->is_boolean()) {
        return false;
    }
    out = found->get<bool>();
    return true;
}

} // namespace

AppUpdateInfo SelectUpdateFromReleaseListing(const std::string& listing, const std::string& currentVersion,
                                             const std::string& repo, bool includePrerelease) {
    AppUpdateInfo out;
    out.CurrentVersion = currentVersion;

    // The GitHub release listing is a remote response; parse it through the
    // depth/node-bounded helper so a hostile / oversized body can't crash the process.
    // ParseBounded never throws; failure is a non-empty parseErr (stable, input-free).
    std::string parseErr;
    const nlohmann::json releases = smatchet::json_safe::ParseBounded(listing, parseErr);
    if (!parseErr.empty()) {
        out.Error = std::string("Update check failed to parse GitHub response: ") + parseErr;
        return out;
    }
    if (!releases.is_array()) {
        out.Error = "Update check failed: unexpected GitHub response shape.";
        return out;
    }

    const SemanticVersion current = ParseSemanticVersion(out.CurrentVersion);
    std::size_t unreadable = 0;
    for (const auto& release : releases) {
        if (!release.is_object()) {
            ++unreadable;
            continue;
        }
        // Every field is read by its type: a value of another type (GitHub answers `"body": null`
        // for a release without notes) is never an exception. An entry that is not an object, whose
        // draft or prerelease flag is missing or not a boolean, or whose tag is missing or not text
        // is passed over and counted: it is not offered, and it is not evidence of "up to date".
        bool draft = true;
        bool prerelease = true;
        if (!JsonBool(release, "draft", draft) || !JsonBool(release, "prerelease", prerelease)) {
            ++unreadable;
            continue;
        }
        if (draft || (prerelease && !includePrerelease)) {
            continue;
        }

        const nlohmann::json::const_iterator tagField = release.find("tag_name");
        if (tagField == release.end() || !tagField->is_string()) {
            ++unreadable;
            continue;
        }
        // A tag that is text but no version (a nightly build's) is a release this check does not
        // offer, not an entry it cannot read.
        const std::string tag = tagField->get<std::string>();
        const SemanticVersion candidate = ParseSemanticVersion(tag);
        if (!candidate.Valid) {
            continue;
        }

        out.Ok = true;
        out.ReleaseTag = tag;
        out.LatestVersion = !tag.empty() && tag.front() == 'v' ? tag.substr(1) : tag;
        out.ReleaseUrl = JsonStringFieldOr(release, "html_url");
        out.ReleaseNotes = TrimCopyAsciiWhitespace(JsonStringFieldOr(release, "body"));

        if (release.contains("assets") && release["assets"].is_array()) {
            for (const auto& asset : release["assets"]) {
                if (!asset.is_object()) {
                    continue;
                }
                const std::string assetName = JsonStringFieldOr(asset, "name");
                if (assetName.find("-windows-setup.exe") != std::string::npos) {
                    const std::string assetUrl = JsonStringFieldOr(asset, "browser_download_url");
                    // Only a release file of this repository on github.com is offered as an update.
                    if (!smatchet::app_update::IsTrustedInstallerDownloadUrl(assetUrl, repo)) {
                        LOG_WARN("CheckForAppUpdate: ignoring an installer asset whose address is outside the "
                                 "release repository.");
                        continue;
                    }
                    out.InstallerAsset.Name = assetName;
                    out.InstallerAsset.DownloadUrl = assetUrl;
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

    if (unreadable > 0) {
        // No entry could be judged and some were not releases as GitHub lists them: saying "up to
        // date" would hide a listing this build can no longer read.
        LOG_WARN("SelectUpdateFromReleaseListing: %zu listing entries could not be read as releases.", unreadable);
        out.Error = "Update check failed: unexpected GitHub response shape.";
        return out;
    }
    out.Ok = true;
    out.UpdateAvailable = false;
    return out;
}

AppUpdateInfo CheckForAppUpdateAt(const std::string& listingUrl, const std::string& repo,
                                  const std::string& currentVersion, bool includePrerelease) {
    AppUpdateInfo out;
    out.CurrentVersion = currentVersion;

    cpr::Header headers{{"Accept", "application/vnd.github+json"}, {"User-Agent", "SmatchetUpdater/" + currentVersion}};

    // Bound the response body before it is buffered: a hostile / misconfigured endpoint could
    // otherwise stream an unbounded body straight into memory (OOM) before ParseBounded ever
    // runs. The transfer aborts once the cap would be crossed (same accumulator as the attachment
    // download in TrackerDownloadLogged).
    CappedBodyAccumulator body(kMaxReleaseListingBytes);
    cpr::WriteCallback writeCb{[&body](const std::string& data, intptr_t) { return body.Append(data); }};

    cpr::Response response = cpr::Get(cpr::Url{listingUrl}, headers, cpr::Redirect{true, false}, writeCb,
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
    return SelectUpdateFromReleaseListing(body.Body(), currentVersion, repo, includePrerelease);
}

#if defined(_WIN32)
VoidResult DownloadInstallerFile(const std::string& downloadUrl, const std::wstring& localPath,
                                 const std::string& appVersion, const std::function<bool()>& cancelled,
                                 std::size_t maxBytes) {
    return DownloadInstallerFileImpl(downloadUrl, localPath, appVersion, cancelled, maxBytes);
}

VoidResult VerifyAndLaunchInstaller(const std::wstring& localPath, const std::string& filenameForLog,
                                    const std::function<bool()>& cancelled, const InstallerLauncher& launch) {
    return VerifyAndLaunchInstallerImpl(localPath, filenameForLog, cancelled, launch, JudgeInstallerBySignature);
}

#if defined(SMATCHET_UPDATER_TEST_SEAM)
VoidResult LaunchInstallerJudgedBy(const std::wstring& localPath, const std::string& filenameForLog,
                                   const std::function<bool()>& cancelled, const InstallerLauncher& launch,
                                   const InstallerJudge& judge) {
    return VerifyAndLaunchInstallerImpl(localPath, filenameForLog, cancelled, launch, judge);
}
#endif
#endif

} // namespace internal
} // namespace app_update
} // namespace smatchet

AppUpdateInfo AttachmentAppUpdateService::CheckForAppUpdate(bool includePrerelease) const {
    const std::string currentVersion = GetAppVersion();
    const TrackerConfig cfg = ConfigManager::Load();
    const std::string repo = cfg.UpdateGithubRepo.empty() ? GetGitHubReleaseRepo() : cfg.UpdateGithubRepo;
    if (repo.empty()) {
        AppUpdateInfo out;
        out.CurrentVersion = currentVersion;
        out.Error = "No GitHub release repository configured.";
        return out;
    }
    // The one address the application asks: GitHub's release list of the configured repository.
    return smatchet::app_update::internal::CheckForAppUpdateAt(
        "https://api.github.com/repos/" + repo + "/releases?per_page=10", repo, currentVersion, includePrerelease);
}

VoidResult AttachmentAppUpdateService::DownloadAndLaunchInstallerUpdate(
    const std::string& downloadUrl, const std::string& assetName, std::shared_ptr<std::atomic<bool>> cancelFlag) const {
    if (downloadUrl.empty()) {
        return VoidResult::Err("Missing installer download URL.");
    }
    // The dialog was closed, or the app is closing: nothing is downloaded or started any more.
    const std::function<bool()> cancelled = [this, &cancelFlag]() {
        return deps_.IsShuttingDown() || (cancelFlag && cancelFlag->load(std::memory_order_acquire));
    };
    if (cancelled()) {
        return VoidResult::Err("Download cancelled.");
    }
    // The address comes from the release listing, a remote response: only a release asset of the
    // configured repository on github.com is fetched.
    const TrackerConfig cfg = ConfigManager::Load();
    const std::string repo = cfg.UpdateGithubRepo.empty() ? GetGitHubReleaseRepo() : cfg.UpdateGithubRepo;
    if (!smatchet::app_update::IsTrustedInstallerDownloadUrl(downloadUrl, repo)) {
        LOG_ERROR("DownloadAndLaunchInstallerUpdate: refusing a download address outside the release repository.");
        return VoidResult::Err("Update was not applied: the download address is not a release file of " + repo +
                               " on github.com.");
    }
#if defined(_WIN32)
    // Wide API throughout: the temporary folder holds the user name, and the ANSI call replaces every letter the
    // system code page lacks with '?', a path that cannot be created.
    wchar_t tempPathBuf[MAX_PATH + 1] = {};
    const DWORD tempPathLen = GetTempPathW(MAX_PATH + 1, tempPathBuf);
    if (tempPathLen == 0 || tempPathLen > MAX_PATH) {
        return VoidResult::Err("Failed to resolve temp directory.");
    }

    const std::string rawFilename = assetName.empty() ? FileNameFromUrl(downloadUrl) : assetName;
    // The asset name is attacker-influenced (GitHub release metadata) and is concatenated onto the
    // temp dir below. Sanitize to a bare basename so a name like "..\\..\\...\\Startup\\x-windows-
    // setup.exe" cannot escape %TEMP% and be ShellExecute-launched from an arbitrary location.
    const std::string filename = smatchet::app_update::SanitizeInstallerFilename(rawFilename);
    const std::wstring localPath = std::wstring(tempPathBuf, tempPathLen) + smatchet::fileio::Utf8ToWide(filename);

    const VoidResult downloaded = DownloadInstallerFileImpl(downloadUrl, localPath, GetAppVersion(), cancelled,
                                                            smatchet::app_update::kMaxInstallerBytes);
    if (!downloaded.has_value()) {
        return downloaded;
    }
    const VoidResult launched = smatchet::app_update::internal::VerifyAndLaunchInstaller(localPath, filename, cancelled,
                                                                                         LaunchInstallerThroughShell);
    if (!launched.has_value()) {
        return launched;
    }
    deps_.RequestAppQuit();
    return VoidOk();
#else
    (void)assetName;
    return VoidResult::Err("Installer updates are currently supported only on Windows.");
#endif
}
