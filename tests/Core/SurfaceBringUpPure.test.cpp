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
    bool contextAvailable = true; // eglCreateContext succeeds
    std::vector<std::string> calls;

    bool HasContext() { return contextExists; }
    bool CreateContext() {
        calls.push_back("context");
        contextExists = contextAvailable;
        contextLost = false;
        return contextAvailable;
    }
    bool CreateSurface() {
        calls.push_back("surface");
        return contextExists && !contextLost && windowUsable;
    }
    bool ImGuiReady() { return imguiReady; }
    bool RebuildWithImGui() {
        calls.push_back("rebuild-imgui");
        contextLost = false;
        imguiReady = windowUsable; // a failed rebuild tears ImGui down, see RecreateAfterContextLoss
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

TEST_CASE("BringUpSurface: start-up without a context reports failure and asks for no surface") {
    FakeHost host;
    host.contextAvailable = false;
    CHECK_FALSE(smatchet::mobile::BringUpSurface(host));
    CHECK(host.calls == Calls{"context"});

    // The next window starts from the beginning.
    host.contextAvailable = true;
    host.calls.clear();
    CHECK(smatchet::mobile::BringUpSurface(host));
    CHECK(host.calls == Calls{"context", "surface"});
}

TEST_CASE("BringUpSurface: going to the background and back keeps the context every time") {
    FakeHost host;
    REQUIRE(smatchet::mobile::BringUpSurface(host));
    host.imguiReady = true;
    host.calls.clear();
    for (int i = 0; i < 3; ++i) {
        CHECK(smatchet::mobile::BringUpSurface(host));
    }
    CHECK(host.calls == Calls{"surface", "surface", "surface"});
}

TEST_CASE("BringUpSurface: a rebuild that fails is not repeated for this window; the next window recovers") {
    FakeHost host;
    host.contextExists = true;
    host.contextLost = true;
    host.imguiReady = true;
    host.windowUsable = false;
    CHECK_FALSE(smatchet::mobile::BringUpSurface(host));
    CHECK(host.calls == Calls{"surface", "rebuild-imgui"});

    host.windowUsable = true;
    host.calls.clear();
    CHECK(smatchet::mobile::BringUpSurface(host));
    CHECK(host.calls == Calls{"surface"});
}
