// Android: the steps that bring the drawing surface back after the app was in the background (#3142). The host is a
// fake that records the calls; the EGL side needs a device.

#include "../../Source/Mobile/Android/SurfaceBringUpPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

namespace {

struct FakeHost {
    bool contextExists = false;
    bool contextLost = false;
    bool imguiReady = false;
    bool windowUsable = true;
    std::vector<std::string> calls;

    bool HasContext() { return contextExists; }
    bool CreateContext() {
        calls.push_back("context");
        contextExists = true;
        contextLost = false;
        return true;
    }
    bool CreateSurface() {
        calls.push_back("surface");
        return contextExists && !contextLost && windowUsable;
    }
    bool ImGuiReady() { return imguiReady; }
    bool RebuildWithImGui() {
        calls.push_back("rebuild-imgui");
        contextLost = false;
        return windowUsable;
    }
    void DropContext() {
        calls.push_back("drop");
        contextExists = false;
    }
};

using Calls = std::vector<std::string>;

} // namespace

TEST_CASE("BringUpSurface: first window makes the context, then the surface") {
    FakeHost host;
    CHECK(smatchet::mobile::BringUpSurface(host));
    CHECK(host.calls == Calls{"context", "surface"});
}

TEST_CASE("BringUpSurface: a kept context is only given a new surface") {
    FakeHost host;
    host.contextExists = true;
    host.imguiReady = true;
    CHECK(smatchet::mobile::BringUpSurface(host));
    CHECK(host.calls == Calls{"surface"});
}

TEST_CASE("BringUpSurface: a context lost in the background is rebuilt with ImGui's backend (#3142)") {
    FakeHost host;
    host.contextExists = true;
    host.contextLost = true;
    host.imguiReady = true;
    CHECK(smatchet::mobile::BringUpSurface(host));
    CHECK(host.calls == Calls{"surface", "rebuild-imgui"});
}

TEST_CASE("BringUpSurface: without ImGui a lost context is dropped and made again (#3142)") {
    FakeHost host;
    host.contextExists = true;
    host.contextLost = true;
    CHECK(smatchet::mobile::BringUpSurface(host));
    CHECK(host.calls == Calls{"surface", "drop", "context", "surface"});
}

TEST_CASE("BringUpSurface: a window that takes no surface is tried once more, not for ever") {
    FakeHost host;
    host.contextExists = true;
    host.windowUsable = false;
    CHECK_FALSE(smatchet::mobile::BringUpSurface(host));
    CHECK(host.calls == Calls{"surface", "drop", "context", "surface"});

    FakeHost fresh;
    fresh.windowUsable = false;
    CHECK_FALSE(smatchet::mobile::BringUpSurface(fresh));
    CHECK(fresh.calls == Calls{"context", "surface"});
}
