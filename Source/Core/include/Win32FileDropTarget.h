// Win32FileDropTarget.h — the standalone window's OLE drop target (plan input-ux-w3-attachments-drop-paste,
// contract 20, slice S6b; audit finding #137).
//
// GLFW reports only the drop. To outline a drop zone while a file is still held over the window, the
// standalone host registers an OLE IDropTarget on its window and feeds the UI's file-drop seam
// (Ui/SmatchetFileDrop.h): Over while a file is held over the window, Leave when it leaves, Drop on release.
// The target reads no data while hovering and takes the paths in one call at the drop.
//
// No platform header here. The implementation is under `#if defined(_WIN32)` with a stub in the `#else`
// branch, so the TU compiles into SmatchetCore_DX12 and on Linux, macOS and Android. Unreal and the DX12
// library compile it but never install it: Slate owns the OLE drop registration on that window.
//
// Every function runs on the UI thread, the thread that owns the window.

#pragma once

#include <functional>
#include <string>
#include <vector>

namespace smatchet {

/// The host fills it with calls to the seam of Ui/SmatchetFileDrop.h; tests inject their own.
/// Points are client coordinates of the window, in pixels (the space of io.MousePos).
struct FileDropTargetSink {
    std::function<void(std::vector<std::string>, float, float)> Drop;
    std::function<void(float, float)> Over;
    std::function<void()> Leave;
};

/// Register the drop target on `nativeWindow` (an HWND). On success WM_DROPFILES is switched off for the
/// window, so one drop is never delivered twice. False means nothing was installed and the window is as it
/// was: the process is elevated, the thread is in a multithreaded apartment, the window already has a drop
/// target, or OLE failed. The host then keeps its GLFW drop path and loses only the hover outline.
bool InstallFileDropTarget(void* nativeWindow, FileDropTargetSink sink);

/// Revoke the target, give WM_DROPFILES back to the window and balance OleInitialize. Idempotent. Call
/// before the window is destroyed.
void RemoveFileDropTarget(void* nativeWindow);

/// A target is installed. The GLFW drop callback ignores drops while this is true.
bool FileDropTargetActive();

/// The registered object as an IDropTarget*, so a test drives it without a real drag. Null when none.
void* FileDropTargetForTests(void* nativeWindow);

/// Replace the process-elevation check (nullptr restores the real token query), so a test can take the
/// elevated branch.
void SetFileDropElevationCheckForTests(bool (*isElevated)());

} // namespace smatchet
