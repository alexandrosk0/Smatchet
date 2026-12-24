#ifndef SMATCHET_UI_SCREENSHOT_REQUEST_H
#define SMATCHET_UI_SCREENSHOT_REQUEST_H

// The answer to a command that waits for a screenshot (UiDrawSession::screenshotResult). The host's capture path calls
// it once per request, after the file was written or could not be.

#include "SmatchetUiSession.h"

#include <future>
#include <memory>
#include <string>
#include <utility>

namespace smatchet {
namespace ui {

/// UI thread. `path` is the file the host just handled and `error` is empty when it was written. A command whose
/// request was replaced by another capture before the frame ended is told so, never that its file exists.
inline void FinishScreenshotRequest(UiDrawSession& d, const std::string& path, const std::string& error) {
    const std::shared_ptr<std::promise<std::string>> waiting = std::move(d.screenshotResult);
    d.screenshotResult.reset();
    if (waiting) {
        waiting->set_value(path == d.screenshotResultPath ? error : "Another screenshot replaced this one.");
    }
}

} // namespace ui
} // namespace smatchet

#endif // SMATCHET_UI_SCREENSHOT_REQUEST_H
