#include "StandaloneBoot_detail.h"

#include "Commands/Scenarios/ScenarioCaptureSizing.h"
#include "ConfigManager.h"
#include "Imaging/ScreenshotCensor.h"
#include "Logger.h"
#include "SmatchetImGuiFonts.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetFileDrop.h"
#include "Ui/SmatchetLinkGesture.h"
#include "Win32FileDropTarget.h"

// stb_image_write single-TU implementation. Lives here, not in the two boot TUs:
// both used to carry their own STATIC copy purely to write the screenshot PNG, and
// WriteCapturePng below is now the only caller in the standalone target.
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#endif
#if defined(_MSC_VER)
// Third-party stb header — silence ALL MSVC warnings for the impl block (4996
// sprintf, 4505 unused-static under reduced-feature/Debug configs, …) so
// first-party /WX stays strict without whack-a-mole per warning code.
#pragma warning(push, 0)
#endif
#include <stb/stb_image_write.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

#include "imgui.h"
#include "imgui_impl_glfw.h"

#include <GLFW/glfw3.h>
#if defined(_WIN32)
#ifndef GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#endif
#include <GLFW/glfw3native.h>
#endif

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <system_error>
#include <utility>

namespace smatchet {
namespace standalone {
namespace boot_detail {

std::string NormalizeDirectory(std::string path) {
    if (path.empty()) {
        return path;
    }
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path.back() != '/') {
        path.push_back('/');
    }
    return path;
}

void EnsureDirectoryExists(const std::string& path) {
    if (path.empty()) {
        return;
    }
    std::error_code ec;
    ghc::filesystem::create_directories(ghc::filesystem::path(path), ec);
}

namespace {

void AbsolutizeExplicitDbPath(bool cliHasDbPath, std::string& dbPath) {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* const envDbPath = std::getenv("SMATCHET_DB_PATH");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    const bool explicitOverride = cliHasDbPath || (envDbPath != nullptr && envDbPath[0] != '\0');
    if (!explicitOverride || dbPath.empty()) {
        return;
    }
    const ghc::filesystem::path configured = ghc::filesystem::u8path(dbPath);
    if (!configured.is_relative()) {
        return;
    }
    std::error_code ec;
    const ghc::filesystem::path absolute = ghc::filesystem::absolute(configured, ec);
    if (ec) {
        LOG_WARN("db-path: could not make '%s' absolute (%s); keeping it as given", dbPath.c_str(),
                 ec.message().c_str());
        return;
    }
    dbPath = absolute.lexically_normal().string();
}

} // namespace

TrackerConfig LoadBootConfig(const ConfigManager::CliOverrides& cli) {
    TrackerConfig cfg = ConfigManager::Load(cli);
    AbsolutizeExplicitDbPath(cli.HasDbPath, cfg.DbPath);
    return cfg;
}

std::string ResolveStandaloneUserDataDir(const std::string& exeDir) {
    const ConfigManager::StoragePreference pref =
        ConfigManager::GetStoragePreference(exeDir, ConfigManager::StoragePreference::Shared);
    if (pref == ConfigManager::StoragePreference::Portable) {
        return exeDir;
    }
    std::string osDir = ConfigManager::GetPlatformSharedUserDataDirectory();
    if (!osDir.empty()) {
        return osDir;
    }
    return exeDir;
}

const char* UserDataEnvOverride() {
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4996) // getenv: cross-platform — _dupenv_s is MSVC-only
#endif
    const char* envUserData = std::getenv("SMATCHET_USER_DATA");
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    return (envUserData != nullptr && envUserData[0] != '\0') ? envUserData : nullptr;
}

void ApplyUserDataEnvOverride() {
    const char* envUserData = UserDataEnvOverride();
    if (envUserData != nullptr) {
        const std::string userDataDir = NormalizeDirectory(std::string(envUserData));
        EnsureDirectoryExists(userDataDir);
        ConfigManager::SetUserDataDirectory(userDataDir);
    }
}

void KeypadEnterBridgeCallback(GLFWwindow* window, int key, int scancode, int action, int mods) {
    if (key == GLFW_KEY_KP_ENTER) {
        ImGui_ImplGlfw_KeyCallback(window, GLFW_KEY_ENTER, scancode, action, mods);
    }
    ImGui_ImplGlfw_KeyCallback(window, key, scancode, action, mods);
}

namespace {
double g_lastCursorX = 0.0;
double g_lastCursorY = 0.0;
bool g_haveCursorPos = false;
} // namespace

void InstallFileDrop(GLFWwindow* window) {
#if defined(_WIN32)
    if (window == nullptr) {
        return;
    }
    smatchet::FileDropTargetSink sink;
    sink.Drop = [](std::vector<std::string> paths, float x, float y) {
        smatchet::ui::PostFileDrop(std::move(paths), x, y);
    };
    sink.Over = [](float x, float y) { smatchet::ui::PostFileDragOver(x, y); };
    sink.Leave = []() { smatchet::ui::PostFileDragLeave(); };
    // A dragged link or dragged text goes to the Jira link gesture, as a paste does; the cursor refuses it while the
    // gesture cannot take it (a dialog is open, a gesture is running, or the window is mid-frame).
    sink.Text = [](std::string utf8, bool truncatedAtSource) {
        smatchet::ui::PostLinkTextDrop(std::move(utf8), truncatedAtSource);
    };
    // Also refused while a text is already waiting for the next frame: the slot keeps the first one, so a second drop
    // would be read and thrown away while the cursor said it was taken.
    sink.TextBlocked = []() { return !smatchet::ui::LinkTextDropAcceptable() || smatchet::ui::LinkTextPending(); };
    smatchet::InstallFileDropTarget(glfwGetWin32Window(window), std::move(sink));
#else
    (void)window;
#endif
}

void RemoveFileDrop(GLFWwindow* window) {
#if defined(_WIN32)
    if (window != nullptr) {
        smatchet::RemoveFileDropTarget(glfwGetWin32Window(window));
    }
#else
    (void)window;
#endif
}

void RecordCursorPos(double x, double y) {
    g_lastCursorX = x;
    g_lastCursorY = y;
    g_haveCursorPos = true;
}

void MarkdownFileDropCallback(GLFWwindow* window, int count, const char** paths) {
    if (smatchet::FileDropTargetActive()) {
        return; // the OLE drop target delivers drops; WM_DROPFILES is off, this is belt and braces
    }
    std::vector<std::string> dropped;
    dropped.reserve(count > 0 ? static_cast<std::size_t>(count) : 0u);
    for (int i = 0; i < count; ++i) {
        if (paths[i] != nullptr) {
            dropped.push_back(paths[i]);
        }
    }
    // GLFW reports the drop point through the cursor-position callback just before this callback
    // (win32_window.c, WM_DROPFILES: DragQueryPoint, then _glfwInputCursorPos), and the input bridge
    // records it (RecordCursorPos). glfwGetCursorPos would read the live OS cursor instead, which can
    // have moved on since the release. Client coordinates: the space of io.MousePos. The next frame
    // offers the drop to the drop zones; one no zone claims goes to the Plan Docs viewer, as every
    // drop did before (Ui/SmatchetFileDrop.h).
    double x = g_lastCursorX;
    double y = g_lastCursorY;
    if (!g_haveCursorPos && window != nullptr) {
        glfwGetCursorPos(window, &x, &y);
    }
    smatchet::ui::PostFileDrop(std::move(dropped), static_cast<float>(x), static_cast<float>(y));
}

void PackRgbDropAlpha(const unsigned char* rgbaSrc, int w, int h, bool flipVertical, std::vector<unsigned char>& rgb) {
    const std::size_t rowBytesRgb = static_cast<std::size_t>(w) * 3u;
    rgb.assign(static_cast<std::size_t>(h) * rowBytesRgb, 0);
    for (int y = 0; y < h; ++y) {
        const int srcRow = flipVertical ? (h - 1 - y) : y;
        const unsigned char* src = &rgbaSrc[static_cast<std::size_t>(srcRow) * static_cast<std::size_t>(w) * 4u];
        unsigned char* dst = &rgb[static_cast<std::size_t>(y) * rowBytesRgb];
        for (int x = 0; x < w; ++x) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
            dst += 3;
            src += 4;
        }
    }
}

bool WriteCapturePng(const std::string& path, const std::vector<unsigned char>& rgb, int w, int h) {
    stbi_write_png_compression_level = 8;
    const int rc = stbi_write_png(path.c_str(), w, h, 3, rgb.data(), w * 3);
    if (rc == 0) {
        LOG_ERROR("debug.window.screenshot: stbi_write_png failed for %s", path.c_str());
        return false;
    }
    g_ui.lastCaptureWidth = w;
    g_ui.lastCaptureHeight = h;
    LOG_INFO("debug.window.screenshot: saved %s (%dx%d, PNG)", path.c_str(), w, h);
    ReportCaptureSizeContract(w, h);
    return true;
}

bool WriteBugReportPng(const std::string& path, std::vector<unsigned char>& rgb, int w, int h) {
    std::error_code ec;
    ghc::filesystem::create_directories(ghc::filesystem::path(path).parent_path(), ec);
    if (ec) {
        LOG_WARN("Bug report: cannot create the screenshot folder: %s", ec.message().c_str());
    }
    const int kMaxDimension = 1280;
    smatchet::imaging::DownscaleToMaxDimension(rgb, w, h, 3, kMaxDimension);
    return WriteCapturePng(path, rgb, w, h);
}

bool BugReportFrameIsRedacted(GLFWwindow* window) {
    int width = 0;
    int height = 0;
    glfwGetFramebufferSize(window, &width, &height);
    const ImDrawData* const frame = ImGui::GetDrawData(); // null unless a frame was rendered
    const bool presented =
        width > 0 && height > 0 && frame != nullptr && frame->DisplaySize.x > 0.0f && frame->DisplaySize.y > 0.0f;
    if (presented && SmatchetRedactionFontsActive()) {
        return true;
    }
    LOG_WARN("Bug report: no text-redacted frame to capture (presented=%d); the screenshot is dropped",
             presented ? 1 : 0);
    return false;
}

void FinishBugReportShot(bool saved) {
    g_ui.bugReportShotDropped = !saved;
    g_ui.bugReportShotReady = true;
}

RedactedFrameScope::RedactedFrameScope() : active_(g_ui.requestRedactFontThisFrame) {
    g_ui.requestRedactFontThisFrame = false;
    if (active_) {
        SmatchetPushRedactionFonts();
    }
}

RedactedFrameScope::~RedactedFrameScope() {
    if (active_) {
        SmatchetPopRedactionFonts();
    }
}

void ReportCaptureSizeContract(int capturedWidth, int capturedHeight) {
    if (g_ui.expectedCaptureWidth <= 0 || g_ui.expectedCaptureHeight <= 0) {
        return; // no scenario contract armed — nothing to hold this capture to
    }
    smatchet::cmd::ScenarioCaptureSize expected;
    expected.Width = g_ui.expectedCaptureWidth;
    expected.Height = g_ui.expectedCaptureHeight;
    // One-shot: disarm before returning so a later unrelated capture (a bug-report shot)
    // is never judged against this scenario's contract.
    g_ui.expectedCaptureWidth = -1;
    g_ui.expectedCaptureHeight = -1;
    const smatchet::cmd::ScenarioCaptureSizeVerdict verdict =
        smatchet::cmd::VerifyScenarioCaptureSize(expected, capturedWidth, capturedHeight);
    if (!verdict.Ok) {
        LOG_ERROR("debug.window.screenshot: %s", verdict.Message.c_str());
    }
}

} // namespace boot_detail
} // namespace standalone
} // namespace smatchet
