#pragma once

#include <string>

// The one place a URL from ticket or Markdown content is handed to the operating system. Both entry
// points run smatchet::urlpolicy::CheckExternalUrl (ExternalUrlPolicyPure.h) first; a refused URL is
// logged with LOG_WARN and, on the UI thread, reported with a "Link not opened" toast — never dropped
// silently. The one exception is the in-app `mention:` scheme, which is refused with only a LOG_INFO line,
// since a mention href is handled by the preview and never meant for the OS. `caller` names the call site in the log
// line (a string literal; must not be null).
namespace ExternalUrlOpen {

/// Run the policy check only. Returns true when `url` may be opened; reports the refusal otherwise.
/// For callers that hand an allowed URL to a host-provided opener instead of the OS.
bool CheckOrNotify(const std::string& url, const char* caller);

/// Check, then open with the OS default handler: ShellExecuteW on the UTF-16 URL (Windows), `open`
/// (macOS) or `xdg-open` (Linux), never through a shell. Returns true when the launch was started.
bool Open(const std::string& url, const char* caller);

} // namespace ExternalUrlOpen
