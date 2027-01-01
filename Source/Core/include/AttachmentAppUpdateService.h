#pragma once

// AttachmentAppUpdateService — owns the attachment-open + GitHub app-update logic extracted verbatim
// from AppController per the AppController god-object decomposition plan (Phase 4), mirroring the
// OfflineQueueService / TicketSyncService / EditMetaCacheService / FieldEditPipelineService /
// ConnectivityMonitorService template. The service holds an IAttachmentAppUpdateDeps& (typically
// backed by GridContextDepsAdapter) for the AppController-side state it reaches: the optional host
// callbacks, the URL-open fallback, and the app-quit request. AppController's public attachment +
// app-update surface keeps the same eight signatures but its bodies become thin delegators that
// forward into this service.
// One combined service rather than two: the attachment cluster and the app-update cluster share the
// same tiny dependency surface (the host callbacks + OpenUrl + RequestAppQuit) and neither holds a
// mutex across a call, so a single service keeps one interface, one adapter base, one fake, and one
// test file — splitting would double the wiring for no behavioural or testability gain.
// Concurrency: the only member state is the attachment disk cache handle, guarded by a mutex and rebound
// when the user data folder moves (the cache itself is thread-safe). Every other method is a function of
// its arguments plus the host callbacks read live through the deps interface. The cpr HTTP downloads run
// synchronously on the calling thread (callers already dispatch the blocking downloads via
// LaunchBackgroundTask). The file-local download / semantic-version helpers live in the service .cpp; the
// uncached-copy fallback lives in AttachmentUncachedStore.
// Lifetime contract mirrors the sibling services: AppController owns the service via std::unique_ptr
// and outlives it; the IAttachmentAppUpdateDeps& (GridContextDepsAdapter) outlives this service
// (declared after it, destroyed after it).

#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "AttachmentDiskCache.h"        // attachment disk cache (Pillar 6)
#include "SmatchetResult.h"             // VoidResult (DownloadAndLaunchInstallerUpdate)
#include "Types/AppUpdateTypes.h"       // AppUpdateInfo
#include "AttachmentOpenPolicyPure.h"   // AttachmentOpenVerdict
#include "Interfaces/IAppAttachments.h" // AttachmentOpenOutcome
#include "Types/AttachmentTypes.h"      // AttachmentDescriptor

class IAttachmentAppUpdateDeps;

/// What to tell the user when `filename` was only shown in its folder because of `verdict`, which is not OpenInViewer.
std::string AttachmentRevealMessage(smatchet::attachments::AttachmentOpenVerdict verdict, const std::string& filename);

class AttachmentAppUpdateService {
  public:
    explicit AttachmentAppUpdateService(IAttachmentAppUpdateDeps& deps);

    /// Dispatch a multi-attachment collection to the host collection handler when present; otherwise
    /// open the first attachment via OpenAttachment. No-op for an empty collection.
    void ShowAttachmentCollection(const std::vector<AttachmentDescriptor>& attachments);

    /// Open one attachment without leaking Basic-Auth headers to a browser: when a viewer/preview
    /// handler exists, fetch a local copy (ResolveLocalAttachment) then dispatch to the viewer (or in-app
    /// image preview); otherwise fall back to OpenUrl. Download failure also falls back to OpenUrl.
    AttachmentOpenOutcome OpenAttachment(const std::string& url, const std::string& filename,
                                         const std::string& mimeType);

    /// Fetch a local copy (ResolveLocalAttachment) then open it in the OS default app (matches the Unreal attachment
    /// viewer). Download failure falls back to OpenUrl (reported via *outFellBackToUrl when that started, so the UI
    /// can say so — P2-H8). Only a display-only file type is handed to the OS open verb
    /// (AttachmentOpenPolicyPure.h): the name and bytes are another person's, and the open verb runs
    /// whatever the extension maps to. Any other type is shown in its folder and nothing is launched,
    /// and *outRevealMessage then says so and why (empty otherwise). On Windows the copy is first marked as downloaded
    /// from the Internet, so SmartScreen and Office Protected View apply to it. Returns true when the viewer was
    /// launched or the folder was shown; failure detail lands in *outError when provided.
    bool OpenAttachmentInSystemViewer(const std::string& url, const std::string& filename, const std::string& mimeType,
                                      std::string* outError = nullptr, bool* outFellBackToUrl = nullptr,
                                      std::string* outRevealMessage = nullptr);

    /// Fetch a local copy of a supported image attachment and hand it to the in-app preview handler.
    /// Returns false (with an optional reason via outError) when no preview handler is set, the mime
    /// is unsupported, the download fails, or the handler rejects the file.
    bool DownloadAttachmentForPreview(const std::string& url, const std::string& filename, const std::string& mimeType,
                                      std::string* outError = nullptr);

    /// Compile-time app version (SMATCHET_APP_VERSION) or "0.0.0" when undefined.
    std::string GetAppVersion() const;

    /// Compile-time default GitHub release repo (SMATCHET_GITHUB_RELEASE_REPO) or the hard-coded
    /// fallback when undefined.
    std::string GetGitHubReleaseRepo() const;

    /// Query the GitHub releases API for the newest non-draft release and compare against the current
    /// version. Blocking HTTP; the result reports whether an update is available + the Windows
    /// installer asset. includePrerelease admits prerelease tags into the comparison.
    AppUpdateInfo CheckForAppUpdate(bool includePrerelease = false) const;

    /// Download the installer to the temp dir, verify its Authenticode signature (WinVerifyTrust —
    /// an unverified installer is deleted and refused, with no override; see
    /// smatchet::app_update::ShouldLaunchDownloadedInstaller),
    /// then launch it via ShellExecute and request app quit. Blocking — callers dispatch this on a
    /// worker thread. The optional cancelFlag is polled inside the cpr write callback; when set the
    /// download aborts cleanly, the partial file is removed, and the method returns
    /// `VoidResult::Err("Download cancelled.")`. `VoidOk()` on a launched installer. Windows-only;
    /// other platforms return `Err` with an unsupported-platform message.
    VoidResult DownloadAndLaunchInstallerUpdate(const std::string& downloadUrl, const std::string& assetName,
                                                std::shared_ptr<std::atomic<bool>> cancelFlag = {}) const;

    /// The attachment disk cache for the CURRENT user data directory. Created on first use, and rebuilt when
    /// ConfigManager::GetUserDataDirectory() has moved since (a storage-mode switch), so a copy is never read
    /// from or written to the previous location. The returned handle keeps its cache alive for the caller even
    /// if a later call rebinds. Safe from any thread; the cache's own methods do file I/O (worker only).
    std::shared_ptr<smatchet::attachments::AttachmentDiskCache> AttachmentCache();

    /// Deletes every downloaded attachment copy: the cache entries and the copies written outside the cache
    /// (best effort; a file a viewer holds open is skipped). Returns how many were removed. Worker only: it does file
    /// I/O.
    std::size_t PurgeLocalAttachmentCache();

  private:
    /// A local copy of the attachment: the cached one when it was downloaded before (so it opens
    /// offline), else a fresh download, saved to the cache. The host allowlist, the size cap and the
    /// redirect check apply before anything is read or written. Blocking; call it from a worker.
    Result<smatchet::attachments::LocalAttachment>
    ResolveLocalAttachment(const std::string& url, const std::string& filename, const std::string& mimeType);

    IAttachmentAppUpdateDeps& deps_;
    std::mutex attachmentCacheMutex_; ///< guards attachmentCache_ (rebound when the user data folder moves)
    std::shared_ptr<smatchet::attachments::AttachmentDiskCache> attachmentCache_;
};

namespace smatchet {
namespace app_update {

// Reduce an untrusted GitHub release-asset name to a bare, separator-free filename that is safe to
// concatenate directly onto the %TEMP% directory before the installer is written and ShellExecute-
// launched. Strips any directory prefix (both '/' and '\\'), neutralizes Windows path/reserved
// metacharacters and control bytes, and rejects pure-traversal tokens ("." / ".."), substituting a
// fixed fallback when nothing safe remains. This blocks a crafted asset such as
// "..\\..\\...\\Startup\\x-windows-setup.exe" (which still satisfies the "-windows-setup.exe"
// substring filter) from escaping %TEMP%. Pure string logic: lives inline in the header so the
// doctest rig exercises it without linking the cpr-coupled service TU.
inline std::string SanitizeInstallerFilename(const std::string& rawName) {
    std::string base = rawName;
    const std::string::size_type lastSep = base.find_last_of("/\\");
    if (lastSep != std::string::npos) {
        base = base.substr(lastSep + 1);
    }
    for (char& ch : base) {
        const unsigned char uch = static_cast<unsigned char>(ch);
        const bool reserved = ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' ||
                              ch == '<' || ch == '>' || ch == '|';
        if (reserved || uch < 0x20) {
            ch = '_';
        }
    }
    if (base.empty() || base == "." || base == "..") {
        return std::string("SmatchetUpdateSetup.exe");
    }
    return base;
}

// Authenticode trust policy for the downloaded installer. The Win32 side (WinVerifyTrust in
// AttachmentAppUpdateService.cpp) reduces signature verification to a single status code; the pure
// functions below map that code to the launch decision plus a user-facing reason, so the policy is
// unit-testable off-Windows. The constants mirror the wintrust/wincrypt HRESULT values (the macros
// themselves are Windows-only headers).
const long kInstallerTrustOk = 0L;                                            // ERROR_SUCCESS
const long kInstallerTrustNoSignature = static_cast<long>(0x800B0100UL);      // TRUST_E_NOSIGNATURE
const long kInstallerTrustExpiredCert = static_cast<long>(0x800B0101UL);      // CERT_E_EXPIRED
const long kInstallerTrustUntrustedRoot = static_cast<long>(0x800B0109UL);    // CERT_E_UNTRUSTEDROOT
const long kInstallerTrustExplicitDistrust = static_cast<long>(0x800B0111UL); // TRUST_E_EXPLICIT_DISTRUST
const long kInstallerTrustBadDigest = static_cast<long>(0x80096010UL);        // TRUST_E_BAD_DIGEST
const long kInstallerTrustSecurityPolicy = static_cast<long>(0x80092026UL);   // CRYPT_E_SECURITY_SETTINGS

inline std::string DescribeInstallerTrustStatus(long status) {
    if (status == kInstallerTrustNoSignature) {
        return std::string("the installer is not code-signed");
    }
    if (status == kInstallerTrustExpiredCert) {
        return std::string("a certificate in the installer's signing chain has expired");
    }
    if (status == kInstallerTrustUntrustedRoot) {
        return std::string("the installer's signing certificate does not chain to a trusted root");
    }
    if (status == kInstallerTrustExplicitDistrust) {
        return std::string("the installer's signing certificate is explicitly distrusted");
    }
    if (status == kInstallerTrustBadDigest) {
        return std::string("the installer's contents do not match its signature (corrupt or tampered file)");
    }
    if (status == kInstallerTrustSecurityPolicy) {
        return std::string("signature verification was blocked by local security policy");
    }
    if (status == static_cast<long>(0x800B010CUL)) { // CERT_E_REVOKED (kInstallerTrustRevoked)
        return std::string("the installer's signing certificate has been revoked by its issuer");
    }
    return std::string("signature verification failed (status ") + std::to_string(status) + ")";
}

// Revocation. The installer's chain is checked against the publisher's revocation lists, so a signing
// certificate that was stolen and then revoked no longer passes. A machine that cannot reach the
// revocation servers (a proxy that blocks them, common inside an organisation) gets a soft answer:
// the chain is verified again without the lookup, and that result decides. A certificate that IS
// reported revoked never passes.
const long kInstallerTrustRevoked = static_cast<long>(0x800B010CUL);           // CERT_E_REVOKED
const long kInstallerTrustRevocationFailure = static_cast<long>(0x800B010EUL); // CERT_E_REVOCATION_FAILURE
const long kInstallerTrustRevocationOffline = static_cast<long>(0x80092013UL); // CRYPT_E_REVOCATION_OFFLINE
const long kInstallerTrustNoRevocationCheck = static_cast<long>(0x80092012UL); // CRYPT_E_NO_REVOCATION_CHECK

/// True when the status says the revocation lookup itself could not be done (not that it said "revoked").
inline bool IsInstallerRevocationUnreachable(long statusWithRevocation) {
    return statusWithRevocation == kInstallerTrustRevocationFailure ||
           statusWithRevocation == kInstallerTrustRevocationOffline ||
           statusWithRevocation == kInstallerTrustNoRevocationCheck;
}

// Publisher pin. "Signed by someone Windows trusts" is not "signed by Smatchet's publisher": any
// code-signing certificate from any authority passes the chain check. The installer must also carry
// the same signer subject as the application that is running the update. A build that is not itself
// signed (a developer build) has nothing to compare against and falls back to the chain check alone.
// On refusal, outError carries the user-facing reason.
inline bool InstallerPublisherAccepted(const std::string& installerSignerSubject, bool runningAppSigned,
                                       const std::string& runningAppSignerSubject, std::string& outError) {
    outError.clear();
    if (!runningAppSigned) {
        return true;
    }
    if (!installerSignerSubject.empty() && installerSignerSubject == runningAppSignerSubject) {
        return true;
    }
    outError = "Update was not applied: the installer is not signed by the publisher of this application. "
               "The downloaded installer was discarded. Download the update from the project's releases page "
               "and check its signature before running it.";
    return false;
}

// Where the installer may come from. The release listing is a remote response: the download address
// in it is checked before anything is fetched, and the address the download ended at (after
// redirects) is checked before the file is looked at.

/// Largest installer the updater will download; the transfer is cut off beyond it.
const std::size_t kMaxInstallerBytes = 512u * 1024u * 1024u;

/// Splits a strict `https://host/path` URL into its lower-cased host and its path. False for any
/// other scheme, user info (`user@`), an explicit port, an empty or malformed host, a backslash, or
/// a space or control byte anywhere.
inline bool SplitStrictHttpsUrl(const std::string& url, std::string& outHost, std::string& outPath) {
    outHost.clear();
    outPath.clear();
    static const char kScheme[] = "https://";
    const std::size_t schemeLen = sizeof(kScheme) - 1;
    if (url.size() <= schemeLen || url.compare(0, schemeLen, kScheme) != 0) {
        return false;
    }
    for (const char ch : url) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c <= 0x20u || c == 0x7Fu || ch == '\\') {
            return false;
        }
    }
    const std::size_t hostEnd = url.find_first_of("/?#", schemeLen);
    std::string host = url.substr(schemeLen, hostEnd == std::string::npos ? std::string::npos : hostEnd - schemeLen);
    if (host.empty() || host.front() == '.' || host.back() == '.' || host.front() == '-') {
        return false;
    }
    for (char& ch : host) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-';
        if (!ok) { // also refuses '@' (user info) and ':' (a port)
            return false;
        }
    }
    outHost = std::move(host);
    if (hostEnd != std::string::npos && url[hostEnd] == '/') {
        const std::size_t pathEnd = url.find_first_of("?#", hostEnd);
        outPath = url.substr(hostEnd, pathEnd == std::string::npos ? std::string::npos : pathEnd - hostEnd);
    }
    return true;
}

/// True for the address of a release asset of `ownerRepo` ("owner/name") on github.com:
/// `https://github.com/<owner>/<name>/releases/download/<tag>/<file>`. Owner and name compare without
/// regard to ASCII case, as GitHub does. A path with a `.` or `..` segment, or an encoded dot, slash
/// or backslash, is refused: it could resolve to another repository's asset.
inline bool IsTrustedInstallerDownloadUrl(const std::string& url, const std::string& ownerRepo) {
    std::string host;
    std::string path;
    if (!SplitStrictHttpsUrl(url, host, path) || host != "github.com") {
        return false;
    }
    const auto lower = [](std::string s) {
        for (char& ch : s) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
        return s;
    };
    const std::size_t slash = ownerRepo.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= ownerRepo.size() ||
        ownerRepo.find('/', slash + 1) != std::string::npos) {
        return false;
    }
    const std::string lowerPath = lower(path);
    const std::string prefix = "/" + lower(ownerRepo) + "/releases/download/";
    if (lowerPath.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    if (lowerPath.find("/./") != std::string::npos || lowerPath.find("/../") != std::string::npos ||
        lowerPath.find("//") != std::string::npos || lowerPath.find("%2e") != std::string::npos ||
        lowerPath.find("%2f") != std::string::npos || lowerPath.find("%5c") != std::string::npos) {
        return false;
    }
    // "<tag>/<file>": exactly two non-empty segments after the prefix.
    const std::string rest = lowerPath.substr(prefix.size());
    const std::size_t sep = rest.find('/');
    return sep != std::string::npos && sep != 0 && sep + 1 < rest.size() &&
           rest.find('/', sep + 1) == std::string::npos && rest.substr(0, sep) != ".." && rest.substr(sep + 1) != "..";
}

/// True when a download that started at a trusted address also ended at one: github.com itself or
/// the hosts GitHub serves release files from.
inline bool IsTrustedInstallerFinalUrl(const std::string& finalUrl) {
    std::string host;
    std::string path;
    if (!SplitStrictHttpsUrl(finalUrl, host, path)) {
        return false;
    }
    return host == "github.com" || host == "objects.githubusercontent.com" ||
           host == "release-assets.githubusercontent.com";
}

// Decide whether the downloaded installer may be launched given its Authenticode verification
// status. GitHub HTTPS authenticates the transport, not the artifact, so anything other than a
// signature chaining to a trusted root fails closed. There is no override: a release pipeline that
// signs with a test certificate trusts that certificate's root on its own machine instead. On
// refusal, outError carries the user-facing reason.
inline bool ShouldLaunchDownloadedInstaller(long trustStatus, std::string& outError) {
    outError.clear();
    if (trustStatus == kInstallerTrustOk) {
        return true;
    }
    outError = "Update was not applied: " + DescribeInstallerTrustStatus(trustStatus) +
               ". The downloaded installer was discarded.";
    return false;
}

/// The whole verdict on a downloaded installer: empty when it may run, otherwise the user-facing
/// reason. Both checks must pass, the signature first and then the publisher, and no argument forgives
/// either.
inline std::string InstallerRefusal(long trustStatus, const std::string& installerSignerSubject, bool runningAppSigned,
                                    const std::string& runningAppSignerSubject) {
    std::string refusal;
    if (ShouldLaunchDownloadedInstaller(trustStatus, refusal)) {
        InstallerPublisherAccepted(installerSignerSubject, runningAppSigned, runningAppSignerSubject, refusal);
    }
    return refusal;
}

} // namespace app_update
} // namespace smatchet
