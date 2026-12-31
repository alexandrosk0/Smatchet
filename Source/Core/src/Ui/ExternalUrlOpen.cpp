// ExternalUrlOpen.cpp — the single OS hand-off for links from ticket and Markdown content: the shared
// scheme policy (ExternalUrlPolicyPure.h), the refusal report, and the per-platform launch. The launch
// and toast code moved here from AppController_HostIntegration.cpp so the Markdown preview, which has
// no AppController, opens links through the same gate as AppController::OpenUrl.

#include "Ui/ExternalUrlOpen.h"

#include "ExternalUrlPolicyPure.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "StringUtil.h"
#include "SystemOpener.h"
#include "UiThreadAffinity.h"
#include "Ui/SmatchetToast.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <mutex>
#include <string>
#include <utility>

#if defined(_WIN32)
#include "FileIo.h"
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

using smatchet::urlpolicy::ExternalUrlCheck;
using smatchet::urlpolicy::ExternalUrlVerdict;

// Says why a link was not opened (INPUT_UX_AUDIT.md #128): the click used to do nothing and leave one log line.
// The toast manager belongs to the UI thread, so a caller on a worker (a Lua or MCP command) still gets only the
// log line; every click handler runs on the UI thread and gets the toast.
void ToastLinkNotOpened(const std::string& cause) {
    if (!UiThreadAffinity::IsOnUiThread()) {
        return;
    }
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("openurl.refused.title", "Link not opened"), cause,
                                          ToastType::Warning);
}

void ToastMalformedLink() {
    ToastLinkNotOpened(SmatchetLocalization::T(
        "openurl.refused.malformed",
        "This link is not a valid web or email address, so it was not opened. Check the link text."));
}

std::string LinkSnippet(const std::string& text, std::size_t maxShown) {
    return text.size() > maxShown ? text.substr(0, maxShown) + "..." : text;
}

void ReportRefusal(const std::string& url, const ExternalUrlCheck& check, const char* caller) {
    if (check.verdict == ExternalUrlVerdict::SchemeNotAllowed && check.scheme == "mention") {
        // `mention:` is the in-app @-mention reference scheme: never a link for the OS, so it is refused like
        // any other non-web scheme, but logged at INFO without a toast (the Wave 3 preview routes mention
        // hrefs through here and handles them itself).
        LOG_INFO("%s ignored in-app mention link url=%s", caller, TruncateForLog(url, 200).c_str());
        return;
    }
    LOG_WARN("%s rejected link: %s (scheme='%s') url=%s", caller,
             smatchet::urlpolicy::ExternalUrlVerdictName(check.verdict), LinkSnippet(check.scheme, 32).c_str(),
             TruncateForLog(url, 200).c_str());
    switch (check.verdict) {
    case ExternalUrlVerdict::NoScheme:
        // The control-character and backslash checks run first, so the echoed text is printable.
        ToastLinkNotOpened(SmatchetLocalization::Format(
            "openurl.refused.no_scheme", "\"%s\" needs https:// at the start. Fix the link and try again.",
            LinkSnippet(url, 80).c_str()));
        return;
    case ExternalUrlVerdict::SchemeNotAllowed:
        ToastLinkNotOpened(SmatchetLocalization::Format(
            "openurl.refused.scheme", "Links starting with \"%s:\" are not opened. Use an https:// or http:// link.",
            LinkSnippet(check.scheme, 32).c_str()));
        return;
    case ExternalUrlVerdict::MailtoAttachment:
        ToastLinkNotOpened(
            SmatchetLocalization::T("openurl.refused.mailto_attach",
                                    "This email link asks to attach a file from your computer, so it was not opened."));
        return;
    default:
        ToastMalformedLink();
        return;
    }
}

std::mutex& LauncherMutex() {
    static std::mutex mutex;
    return mutex;
}

ExternalUrlOpen::SystemLauncher& HostLauncher() {
    static ExternalUrlOpen::SystemLauncher launcher;
    return launcher;
}

void ToastSystemCouldNotOpen() {
    ToastLinkNotOpened(SmatchetLocalization::T("openurl.failed.generic",
                                               "The system could not open the link. Copy it and paste it into "
                                               "your browser."));
}

// The host's launcher, when one is installed. It is copied out and called without the lock: it may block in the
// host (a JNI call), and a link opened on another thread must not wait for it.
bool LaunchWithHost(const ExternalUrlOpen::SystemLauncher& launcher, const std::string& url, const char* caller) {
    bool opened = false;
    try {
        opened = launcher(url);
    } catch (const std::exception& ex) {
        LOG_ERROR("%s: the host's link launcher threw: %s", caller, ex.what());
    }
    if (!opened) {
        LOG_ERROR("%s: the host could not open url=%s", caller, TruncateForLog(url, 300).c_str());
        ToastSystemCouldNotOpen();
    }
    return opened;
}

// Launch an already-checked URL with the host's launcher, else the OS default handler.
bool LaunchChecked(const std::string& url, const char* caller) {
    ExternalUrlOpen::SystemLauncher hostLauncher;
    {
        std::lock_guard<std::mutex> lock(LauncherMutex());
        hostLauncher = HostLauncher();
    }
    if (hostLauncher) {
        return LaunchWithHost(hostLauncher, url, caller);
    }
#if defined(_WIN32)
    const std::wstring wideUrl = smatchet::fileio::Utf8ToWide(url);
    if (wideUrl.empty()) {
        LOG_WARN("%s could not convert link to UTF-16 url=%s", caller, TruncateForLog(url, 200).c_str());
        ToastMalformedLink();
        return false;
    }
    const HINSTANCE openResult = ShellExecuteW(nullptr, L"open", wideUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<intptr_t>(openResult) <= 32) {
        // ShellExecuteW reports its error through the returned value (<= 32), not GetLastError.
        LOG_ERROR("%s failed to open url=%s code=%d", caller, TruncateForLog(url, 300).c_str(),
                  static_cast<int>(reinterpret_cast<intptr_t>(openResult)));
        ToastLinkNotOpened(SmatchetLocalization::T("openurl.failed",
                                                   "Windows could not open the link. Copy it and paste it into your "
                                                   "browser."));
        return false;
    }
    return true;
#else
#if defined(__APPLE__)
    const char* const opener = "open";
#else
    const char* const opener = "xdg-open";
#endif
    // The policy check guarantees the URL starts with a scheme letter, so it can never be read as an option.
    if (smatchet::system_opener::Launch(opener, url)) {
        return true;
    }
#if defined(__ANDROID__)
    LOG_ERROR("%s has no system opener on Android; the host installs one with SetSystemLauncher. url=%s", caller,
              TruncateForLog(url, 300).c_str());
#else
    LOG_ERROR("%s failed to launch %s url=%s", caller, opener, TruncateForLog(url, 300).c_str());
#endif
    ToastSystemCouldNotOpen();
    return false;
#endif
}

} // namespace

namespace ExternalUrlOpen {

bool PrepareOrNotify(const std::string& url, const char* caller, std::string& outLaunchUrl) {
    const ExternalUrlCheck check = smatchet::urlpolicy::PrepareExternalUrlForLaunch(url, outLaunchUrl);
    if (check.verdict == ExternalUrlVerdict::Allowed) {
        return true;
    }
    ReportRefusal(url, check, caller);
    return false;
}

bool Open(const std::string& url, const char* caller) {
    std::string launchUrl;
    return PrepareOrNotify(url, caller, launchUrl) && LaunchChecked(launchUrl, caller);
}

void SetSystemLauncher(SystemLauncher launcher) {
    std::lock_guard<std::mutex> lock(LauncherMutex());
    HostLauncher() = std::move(launcher);
}

void NotifyNoLink(const char* caller) {
    LOG_INFO("%s: the item has no web address to open.", caller);
    ToastLinkNotOpened(SmatchetLocalization::T("openurl.none", "This item has no web address."));
}

} // namespace ExternalUrlOpen
