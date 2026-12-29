#ifndef SMATCHET_APP_UPDATE_INTERNAL_H
#define SMATCHET_APP_UPDATE_INTERNAL_H

// The steps of the in-app updater, declared for AttachmentAppUpdateService.cpp and for the tests of
// those steps. Not part of the application's interface: this header sits beside the source file, no
// other product file includes it (scripts/dev/test-updater-seam.sh), and nothing here is chosen at
// run time. The scheme and host of the listing address and the launcher are fixed by
// AttachmentAppUpdateService (GitHub's API over HTTPS, the launch through the shell) and the size
// limits are constants: no setting, environment variable or build option reaches those.
//
// That is not everything that reaches the updater from outside. As before these steps had names:
// the repository name, and with it the path of the listing address, is the setting
// `UpdateGithubRepo` (its default is in ConfigManager.h; set to empty, the build's
// `SMATCHET_GITHUB_RELEASE_REPO` is used); the prerelease choice is a setting; the installer's file
// name and address come from the listing (the address is checked by the listing step and again by
// the service before the download, and the download step checks the address it ends on); and the
// environment variable `SMATCHET_UPDATE_ALLOW_UNSIGNED`, read by the verify step, forgives a failed
// signature or publisher check (see VerifyAndLaunchInstallerImpl). The listing request follows
// redirects.

#include "AttachmentAppUpdateService.h"

#include <cstddef>
#include <functional>
#include <string>

namespace smatchet {
namespace app_update {
namespace internal {

// The most a release listing may weigh. A longer answer is cut off while it arrives.
const std::size_t kMaxReleaseListingBytes = 8u * 1024u * 1024u;

// Judges a release listing (the body GitHub answers for `releases?per_page=10`): the first entry
// that is not a draft, is not a prerelease unless `includePrerelease`, and has a version tag is
// compared with `currentVersion`. A body that does not parse or is not a list is a failed check
// (`Ok` false). When no entry is compared: a failed check (`Ok` false) if any
// entry could not be read (not an object, no boolean flags, or no text tag where the tag was
// needed), otherwise "up to date". Makes no request and keeps no state.
AppUpdateInfo SelectUpdateFromReleaseListing(const std::string& listing, const std::string& currentVersion,
                                             const std::string& repo, bool includePrerelease);

// Fetches the listing from `listingUrl` and judges it. A failed request is an answer with `Ok`
// false and the reason in `Error`; nothing is remembered between calls.
AppUpdateInfo CheckForAppUpdateAt(const std::string& listingUrl, const std::string& repo,
                                  const std::string& currentVersion, bool includePrerelease);

#if defined(_WIN32)
// Downloads the installer to `localPath`. `maxBytes` can lower the updater's size limit
// (kMaxInstallerBytes), never raise it. A download that ends anywhere but GitHub's release hosts is
// refused, whatever the caller. On failure the partial file is removed.
VoidResult DownloadInstallerFile(const std::string& downloadUrl, const std::wstring& localPath,
                                 const std::string& appVersion, const std::function<bool()>& cancelled,
                                 std::size_t maxBytes);

// Starts the verified file; true when it started. Called at most once, after every check passed and
// while the file is still held open.
typedef std::function<bool(const std::wstring& localPath)> InstallerLauncher;

// Verifies the downloaded installer, then hands it to `launch`. A file that fails is removed and
// `launch` is not called.
VoidResult VerifyAndLaunchInstaller(const std::wstring& localPath, const std::string& filenameForLog,
                                    const std::function<bool()>& cancelled, const InstallerLauncher& launch);
#endif

} // namespace internal
} // namespace app_update
} // namespace smatchet

#endif // SMATCHET_APP_UPDATE_INTERNAL_H
