#ifndef SMATCHET_STANDALONE_STANDALONEBOOT_DETAIL_H
#define SMATCHET_STANDALONE_STANDALONEBOOT_DETAIL_H

// Shared standalone-boot helpers, de-duplicated from main.cpp (the visible GUI
// boot) and StandaloneAppBootstrap.cpp (the hidden-window / ephemeral boot). Both
// boot paths historically carried byte-for-byte copies of these small path /
// callback / pixel helpers — the dup_audit `duplication` WARN flagged the pairs.
// Behaviour is preserved exactly; the two boot loops still own their distinct
// frame/window lifetimes, only these leaf helpers are now single-sourced.
//
// GLFW / ImGui types are forward-declared so this header stays light — the .cpp
// pulls in <GLFW/glfw3.h> + imgui_impl_glfw.h. Standalone-only (never included by
// Source/Core), so the GLFW forward decl does not threaten the DX12 dual-target.

#include "ConfigManager.h"

#include <string>
#include <vector>

struct GLFWwindow;

namespace smatchet {
namespace standalone {
namespace boot_detail {

/// Normalize a directory path: backslashes -> '/', ensure a trailing '/'. Empty
/// in -> empty out (callers treat "" as "unset").
std::string NormalizeDirectory(std::string path);

/// Best-effort recursive create of `path` (ghc::filesystem::create_directories).
/// Silent on failure (error_code swallowed) — callers fall back gracefully.
void EnsureDirectoryExists(const std::string& path);

/// Load the persisted config with the CLI overrides applied, for both boot paths. An explicit relative
/// `--db-path` / `SMATCHET_DB_PATH` is made absolute against the current working directory here, so it keeps
/// its shell meaning ("relative to where I launched it"); only an explicit value is touched, never the seeded
/// default.
TrackerConfig LoadBootConfig(const ConfigManager::CliOverrides& cli);

/// Resolve the writable standalone user-data dir from the executable directory:
/// the portable marker keeps data beside the exe, otherwise the OS shared dir
/// (falling back to the exe dir when the OS dir can't be resolved).
std::string ResolveStandaloneUserDataDir(const std::string& exeDir);

/// The SMATCHET_USER_DATA value, or null when it is unset or empty.
const char* UserDataEnvOverride();

/// Point ConfigManager at the SMATCHET_USER_DATA directory, creating it when missing; no-op when the
/// variable is unset or empty. A boot path that also resolves the platform directory must call this
/// after it: the last ConfigManager::SetUserDataDirectory wins.
void ApplyUserDataEnvOverride();

/// GLFW key callback that bridges Keypad-Enter to the standard Enter key before
/// forwarding to ImGui's GLFW backend (so numpad Enter confirms dialogs).
void KeypadEnterBridgeCallback(GLFWwindow* window, int key, int scancode, int action, int mods);

/// GLFW file-drop callback: posts the dropped paths and the drop point to the
/// UI's file-drop seam (smatchet::ui::PostFileDrop, Ui/SmatchetFileDrop.h).
/// The next frame offers the drop to the drop zones; a drop no zone claims goes
/// to the Plan Docs viewer (PlanDocViewerOpenDroppedPaths): markdown files
/// (.md/.markdown, case-insensitive) join the picker and the first one becomes
/// the active doc, and any other file is not opened, with one toast saying so.
/// Fires on the main thread inside glfwPollEvents, the thread the seam requires;
/// no file I/O here. ImGui's GLFW backend installs no drop callback, so this
/// registration shadows nothing.
void MarkdownFileDropCallback(GLFWwindow* window, int count, const char** paths);

/// The last point GLFW's cursor-position callback reported (client coordinates). The input bridge's
/// cursor callback records it; MarkdownFileDropCallback posts it as the drop point, because GLFW
/// reports the drop point through that callback just before the drop. Main thread only.
void RecordCursorPos(double x, double y);

/// Install the window's OLE drop target (Win32FileDropTarget.h) feeding the UI's file-drop seam, so a
/// drop zone is outlined while a file is held over the window. Windows only; elsewhere, in an elevated
/// process, or on any OLE failure nothing is installed and the GLFW drop callback stays the only path.
/// While the target is installed WM_DROPFILES is off for the window and MarkdownFileDropCallback
/// ignores drops, so one drop is never delivered twice. Main thread only.
void InstallFileDrop(GLFWwindow* window);

/// Revoke the drop target before the window is destroyed. Idempotent.
void RemoveFileDrop(GLFWwindow* window);

/// Pack a top-left-origin RGBA8 buffer into tightly-packed RGB8, dropping alpha.
/// `flipVertical` reads rows bottom-up (GL front-buffer readback is bottom-left
/// origin; DX12 readback is already top-left, so it passes false).
void PackRgbDropAlpha(const unsigned char* rgbaSrc, int w, int h, bool flipVertical, std::vector<unsigned char>& rgb);

/// Enforce the scenario capture-size contract on a just-written capture, then disarm it. A
/// scenario only *requests* its capture size and cannot check the outcome itself (its OnFinish
/// merely asks for the screenshot, which lands frames later), so this capture path — the first
/// place both the request and the achieved framebuffer are known — is where a window-system
/// clamp is caught. Logged at ERROR (#2092). No-op when no contract is armed.
void ReportCaptureSizeContract(int capturedWidth, int capturedHeight);

/// Encode `rgb` to `path` as a PNG at compression level 8, then record + verify the capture
/// size. Shared tail of both boot paths' screenshot handlers, which otherwise carried
/// byte-identical copies of the write/log/verify block. False when the file could not be written.
bool WriteCapturePng(const std::string& path, const std::vector<unsigned char>& rgb, int w, int h);

/// Write the screenshot of a bug report. `rgb` is scaled down in place so the picture fits the relay's payload cap, and
/// the staging folder is created. Only for a frame BugReportFrameIsRedacted let through. False when nothing was
/// written.
bool WriteBugReportPng(const std::string& path, std::vector<unsigned char>& rgb, int w, int h);

/// Whether the pixels on screen are those of a frame drawn with the redaction fonts. A frame without a size (a
/// minimised window) presents nothing, and a capture would then return the frame before it, whose text is readable:
/// neither the frame just rendered nor `window` may be empty. UI thread, after ImGui::Render and before the fonts are
/// swapped back.
bool BugReportFrameIsRedacted(GLFWwindow* window);

/// Ends the capture for a bug report. Fails closed: unless `saved`, the dialog reports it and sends nothing. UI thread.
void FinishBugReportShot(bool saved);

/// Draws one frame with the redaction fonts when the bug report dialog asked for it: construct it before
/// ImGui::NewFrame, destroy it after the frame was captured. UI thread.
class RedactedFrameScope {
  public:
    RedactedFrameScope();
    ~RedactedFrameScope();
    RedactedFrameScope(const RedactedFrameScope&) = delete;
    RedactedFrameScope& operator=(const RedactedFrameScope&) = delete;

  private:
    bool active_;
};

} // namespace boot_detail
} // namespace standalone
} // namespace smatchet

#endif // SMATCHET_STANDALONE_STANDALONEBOOT_DETAIL_H
