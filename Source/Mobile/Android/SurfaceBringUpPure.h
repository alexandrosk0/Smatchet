#pragma once

// The order of steps that brings a drawing surface up on APP_CMD_INIT_WINDOW, kept apart from EGL and the NDK so
// tests/Core/SurfaceBringUpPure.test.cpp can run it on the desktop.

namespace smatchet {
namespace mobile {

/// Returns true once a surface is bound. An existing context may have been lost while the app had no surface (a GPU
/// reset or power event in the background): nothing reported it then, and every later attempt to make it current
/// fails, so a failure on an existing context rebuilds the context and tries once more (#3142).
///
/// `Host` provides:
///   bool HasContext();       a context object exists (it may be lost)
///   bool CreateContext();
///   bool CreateSurface();    creates the surface and makes the context current on it
///   bool ImGuiReady();
///   bool RebuildWithImGui(); rebuilds context, surface and ImGui's GL backend; needs a live ImGui context
///   void DropContext();      forgets the GL objects made without ImGui and destroys the context
template <typename Host> bool BringUpSurface(Host& host) {
    if (!host.HasContext()) {
        return host.CreateContext() && host.CreateSurface();
    }
    if (host.CreateSurface()) {
        return true;
    }
    if (host.ImGuiReady()) {
        return host.RebuildWithImGui();
    }
    host.DropContext();
    return host.CreateContext() && host.CreateSurface();
}

} // namespace mobile
} // namespace smatchet
