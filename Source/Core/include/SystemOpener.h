#ifndef SMATCHET_SYSTEM_OPENER_H
#define SMATCHET_SYSTEM_OPENER_H

#include <cstddef>
#include <string>

// Starts the desktop's opener (`xdg-open`, `open`) for a link or a downloaded attachment on Linux and
// macOS, without a shell and without waiting for it. Shared by Ui/ExternalUrlOpen.cpp and
// AttachmentAppUpdateService.cpp. Windows uses ShellExecuteW at the call sites, and Android has no opener
// program, so there Launch always returns false. Thread-safe: links open on the UI thread, attachments on
// a worker.
namespace smatchet {
namespace system_opener {

/// Start `exe arg` (`exe` is looked up on PATH). False when it could not be started, a missing program
/// included. Says nothing about what the opener does afterwards: it is not waited for.
bool Launch(const char* exe, const std::string& arg);

/// Reap the openers that have finished, without blocking; one that failed is logged. Called once per frame so a
/// finished opener does not stay a zombie; costs one atomic load while no opener is outstanding.
void ReapFinished();

/// Test seam: openers started and not yet reaped.
std::size_t OutstandingForTest();

} // namespace system_opener
} // namespace smatchet

#endif // SMATCHET_SYSTEM_OPENER_H
