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
#elif defined(__APPLE__) || (defined(__linux__) && !defined(__ANDROID__))
// Desktop POSIX only. Android defines __linux__ but has no xdg-open, and posix_spawnp needs API 28 (the
// minimum here is 24), so an Android build takes the "no opener" branch and relies on its host handler.
#define SMATCHET_URL_OPENER_POSIX 1
#include <mutex>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char** environ;
#endif

namespace {

using smatchet::urlpolicy::ExternalUrlCheck;
using smatchet::urlpolicy::ExternalUrlVerdict;

#if defined(SMATCHET_URL_OPENER_POSIX)

// Opener children not yet reaped. posix_spawnp does not copy the page tables the way fork() does, so the
// launch itself costs the UI thread little; the child is then reaped without blocking (WNOHANG) on the next
// launch instead of being waited for. At most a few links' worth of finished openers linger as zombies until
// that next click — no wait on the UI thread and no detached thread. Guarded because a Lua or MCP worker
// can reach AppController::OpenUrl too.
std::mutex g_openerChildrenMutex;
std::vector<pid_t> g_openerChildren;

void ReapFinishedOpenersLocked() {
    std::vector<pid_t>::iterator it = g_openerChildren.begin();
    while (it != g_openerChildren.end()) {
        int status = 0;
        const pid_t r = waitpid(*it, &status, WNOHANG);
        // r == 0: still running. r < 0 (ECHILD): someone else reaped it, or SIGCHLD is ignored.
        it = (r == 0) ? it + 1 : g_openerChildren.erase(it);
    }
}

// Start `exe arg` without a shell and without waiting for it.
bool LaunchCommandNoShell(const char* exe, const std::string& arg) {
    if (!exe || arg.empty()) {
        return false;
    }
    std::string exeArg(exe);
    std::string urlArg(arg);
    char* const argv[] = {&exeArg[0], &urlArg[0], nullptr};
    std::lock_guard<std::mutex> lock(g_openerChildrenMutex);
    ReapFinishedOpenersLocked();
    pid_t child = -1;
    const int rc = posix_spawnp(&child, exe, nullptr, nullptr, argv, environ);
    if (rc != 0) {
        LOG_WARN("ExternalUrlOpen: posix_spawnp(%s) failed rc=%d", exe, rc);
        return false;
    }
    g_openerChildren.push_back(child);
    return true;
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
#elif defined(SMATCHET_URL_OPENER_POSIX)
    const char* const opener = "xdg-open";
#else
    const char* const opener = nullptr;
#endif
#if defined(SMATCHET_URL_OPENER_POSIX)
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
