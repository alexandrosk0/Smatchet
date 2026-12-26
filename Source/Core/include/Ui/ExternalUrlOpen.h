#pragma once

#include <string>

// The one place a URL from ticket or Markdown content is handed to the operating system. Both entry
// points run smatchet::urlpolicy::CheckExternalUrl (ExternalUrlPolicyPure.h) first; a refused URL is
// logged with LOG_WARN and, on the UI thread, reported with a "Link not opened" toast — never dropped
// silently. The one exception is the in-app `mention:` scheme, which is refused with only a LOG_INFO line,
// since a mention href is an in-app reference, never meant for the OS. `caller` names the call site in the log
// line (a string literal; must not be null).
namespace ExternalUrlOpen {

/// smatchet::urlpolicy::PrepareExternalUrlForLaunch, with a refusal reported. For callers that hand the URL
/// to a host-provided opener instead of the OS.
bool PrepareOrNotify(const std::string& url, const char* caller, std::string& outLaunchUrl);

/// Check, then open with the OS default handler: ShellExecuteW on the UTF-16 URL (Windows), `open`
/// (macOS) or `xdg-open` (Linux), never through a shell. Returns true when the launch was started.
bool Open(const std::string& url, const char* caller);

/// Says that an item has no address to open, for a click that would otherwise do nothing.
void NotifyNoLink(const char* caller);

} // namespace ExternalUrlOpen
