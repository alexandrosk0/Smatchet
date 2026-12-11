// ExternalUrlOpen.cpp — the single OS hand-off for links from ticket and Markdown content: the shared
// scheme policy (ExternalUrlPolicyPure.h), the refusal report, and the per-platform launch. The launch
// and toast code moved here from AppController_HostIntegration.cpp so the Markdown preview, which has
// no AppController, opens links through the same gate as AppController::OpenUrl.

#include "Ui/ExternalUrlOpen.h"

#include "ExternalUrlPolicyPure.h"
#include "Logger.h"
#include "SmatchetLocalization.h"
#include "StringUtil.h"
#include "UiThreadAffinity.h"
#include "Ui/SmatchetToast.h"

#include <cstddef>
#include <cstdint>
#include <string>

#if defined(_WIN32)
#include "FileIo.h"
#include <windows.h>
#include <shellapi.h>
#elif defined(__APPLE__) || defined(__linux__)
#include <cerrno>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

using smatchet::urlpolicy::ExternalUrlCheck;
using smatchet::urlpolicy::ExternalUrlVerdict;

#if defined(__APPLE__) || defined(__linux__)

// SMATCHET_DEVIATION(rule=duplication; reason=file-local no-shell launcher, a twin of the one in AttachmentAppUpdateService.cpp — this copy now double-forks and reaps its child so a link click leaves no zombie; neither TU grows a header dependency on the other for a short fork-exec wrapper; owner=orchestrator; revisit=when a shared process-spawn utility header exists)
bool LaunchCommandNoShell(const char* exe, const std::string& arg) {

    if (!exe || arg.empty()) {

        return false;
    }

    // Double fork: the intermediate child exits at once and is reaped here, so a link click never leaves a
    // zombie; the grandchild running the opener is re-parented to init. The wait is for one fork() only.
    const pid_t child = fork();

    if (child < 0) {

        return false;
    }

    if (child == 0) {

        const pid_t grandchild = fork();
        if (grandchild == 0) {
            execlp(exe, exe, arg.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        _exit(grandchild < 0 ? 1 : 0);
    }

    int status = 0;
    pid_t waited = -1;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);

    if (waited < 0 && errno == ECHILD) {
        // SIGCHLD set to SIG_IGN elsewhere: the kernel reaped the child itself; the launch went ahead.
        return true;
    }
    return waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

#endif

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
        // An in-app @-mention href is never a link to open: the preview handles it itself, and one that
        // reaches here is refused like any other non-web scheme, but it is not an error worth a toast.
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

// Launch an already-checked URL with the OS default handler.
bool LaunchChecked(const std::string& url, const char* caller) {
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
#elif defined(__linux__)
    const char* const opener = "xdg-open";
#else
    const char* const opener = nullptr;
#endif
#if defined(__APPLE__) || defined(__linux__)
    // The policy check guarantees the URL starts with a scheme letter, so it can never be read as an option.
    if (LaunchCommandNoShell(opener, url)) {
        return true;
    }
#endif
    LOG_ERROR("%s failed to launch %s url=%s", caller, opener ? opener : "(no opener)",
              TruncateForLog(url, 300).c_str());
    ToastLinkNotOpened(SmatchetLocalization::T("openurl.failed.generic",
                                               "The system could not open the link. Copy it and paste it into "
                                               "your browser."));
    return false;
#endif
}

} // namespace

namespace ExternalUrlOpen {

bool CheckOrNotify(const std::string& url, const char* caller) {
    const ExternalUrlCheck check = smatchet::urlpolicy::CheckExternalUrl(url);
    if (check.verdict == ExternalUrlVerdict::Allowed) {
        return true;
    }
    ReportRefusal(url, check, caller);
    return false;
}

bool Open(const std::string& url, const char* caller) {
    if (!CheckOrNotify(url, caller)) {
        return false;
    }
    return LaunchChecked(url, caller);
}

} // namespace ExternalUrlOpen
