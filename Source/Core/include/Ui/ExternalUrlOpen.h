#pragma once

#include <functional>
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

/// Opens a link on a host that has no desktop opener (Android: an Intent sent by the Activity). It receives only a URL
/// that passed the policy and is already encoded for launch, and returns false when nothing could take it; Open then
/// reports that as it does a failed launch. It may be called from any thread that calls Open (the UI thread, a Lua or
/// MCP worker) and must not throw.
using SystemLauncher = std::function<bool(const std::string& checkedUrl)>;

/// Replaces the launch step of Open with `launcher`; an empty one restores the platform's own. Any thread. A call
/// already inside the previous launcher finishes with it, so the host clears this before it destroys what the
/// launcher uses and makes that object safe against one late call.
void SetSystemLauncher(SystemLauncher launcher);

/// Says that an item has no address to open, for a click that would otherwise do nothing.
void NotifyNoLink(const char* caller);

} // namespace ExternalUrlOpen
