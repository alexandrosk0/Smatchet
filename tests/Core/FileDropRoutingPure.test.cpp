// FileDropRoutingPure.test.cpp — bucket-A coverage for the pure half of the OS file-drop seam
// (Ui/FileDropRoutingPure.h; plan input-ux-w3-attachments-drop-paste, contract 15, slice S6).
//
// The ImGui half (SmatchetFileDrop.cpp) only turns the window stack into two booleans; every rule
// that decides where a drop goes is here: rect containment and its edges, the top-window rule, the
// modal block, the one-frame wait, first claimant wins, and the fallback for an unclaimed drop.

#include "FileDropRoutingPure.h"

#include <doctest/doctest.h>

#include <limits>
#include <string>
#include <vector>

using smatchet::ui::filedrop::DropRect;
using smatchet::ui::filedrop::FileDropRouter;
using smatchet::ui::filedrop::kMaxQueuedDrops;
using smatchet::ui::filedrop::RectContains;
using smatchet::ui::filedrop::ZoneMayClaim;

namespace {

DropRect Rect(float minX, float minY, float maxX, float maxY) {
    DropRect r;
    r.MinX = minX;
    r.MinY = minY;
    r.MaxX = maxX;
    r.MaxY = maxY;
    return r;
}

std::vector<std::string> Paths(const char* a, const char* b = nullptr) {
    std::vector<std::string> out;
    out.push_back(a);
    if (b != nullptr) {
        out.push_back(b);
    }
    return out;
}

} // namespace

TEST_SUITE("FileDropRoutingPure") {

    TEST_CASE("RectContains — half-open edges, empty and inverted rects, NaN") {
        const DropRect r = Rect(10.0f, 20.0f, 110.0f, 70.0f);
        CHECK(RectContains(r, 10.0f, 20.0f));        // min corner inside
        CHECK(RectContains(r, 109.9f, 69.9f));       // just inside the max corner
        CHECK_FALSE(RectContains(r, 110.0f, 30.0f)); // max x edge outside
        CHECK_FALSE(RectContains(r, 50.0f, 70.0f));  // max y edge outside
        CHECK_FALSE(RectContains(r, 9.99f, 30.0f));
        CHECK_FALSE(RectContains(r, 50.0f, 19.99f));

        CHECK_FALSE(RectContains(Rect(5.0f, 5.0f, 5.0f, 50.0f), 5.0f, 10.0f));     // zero width
        CHECK_FALSE(RectContains(Rect(50.0f, 50.0f, 10.0f, 10.0f), 20.0f, 20.0f)); // inverted

        const float nan = std::numeric_limits<float>::quiet_NaN();
        CHECK_FALSE(RectContains(r, nan, 30.0f));
        CHECK_FALSE(RectContains(r, 50.0f, nan));
        CHECK_FALSE(RectContains(Rect(nan, 0.0f, 100.0f, 100.0f), 50.0f, 50.0f));
    }

    TEST_CASE("ZoneMayClaim — inside, topmost and unblocked, all three required") {
        const DropRect r = Rect(0.0f, 0.0f, 100.0f, 100.0f);
        CHECK(ZoneMayClaim(r, 50.0f, 50.0f, /*top*/ true, /*modal*/ false));
        CHECK_FALSE(ZoneMayClaim(r, 50.0f, 50.0f, false, false)); // another window covers the point
        CHECK_FALSE(ZoneMayClaim(r, 50.0f, 50.0f, true, true));   // a modal sits above the zone's window
        CHECK_FALSE(ZoneMayClaim(r, 150.0f, 50.0f, true, false)); // outside the zone
    }

    TEST_CASE("A drop waits one frame and goes to the first zone that may claim it") {
        FileDropRouter router;
        CHECK(router.Idle());
        REQUIRE(router.PostDrop(Paths("C:/a.png", "C:/b.log"), 12.0f, 34.0f));
        CHECK_FALSE(router.HasFrameDrop()); // posted between frames: not offered until the next frame begins
        CHECK(router.Idle());

        router.BeginFrame();
        REQUIRE(router.HasFrameDrop());
        CHECK_FALSE(router.Idle());
        CHECK(router.DropX() == doctest::Approx(12.0f));
        CHECK(router.DropY() == doctest::Approx(34.0f));

        std::vector<std::string> out;
        CHECK_FALSE(router.TryClaim(false, out)); // a zone that may not claim takes nothing
        CHECK(out.empty());
        REQUIRE(router.TryClaim(true, out));
        REQUIRE(out.size() == 2u);
        CHECK(out[0] == "C:/a.png");
        CHECK(out[1] == "C:/b.log");

        std::vector<std::string> second;
        CHECK_FALSE(router.TryClaim(true, second)); // first claimant wins: the second zone gets nothing
        CHECK(second.empty());
        CHECK(router.EndFrameTakeUnclaimed().empty()); // claimed, so no fallback
        CHECK(router.Idle());
    }

    TEST_CASE("A drop no zone claims is handed back at the end of the frame") {
        FileDropRouter router;
        REQUIRE(router.PostDrop(Paths("C:/plan.md"), 1.0f, 1.0f));
        router.BeginFrame();
        std::vector<std::string> out;
        CHECK_FALSE(router.TryClaim(false, out));
        const std::vector<std::string> unclaimed = router.EndFrameTakeUnclaimed();
        REQUIRE(unclaimed.size() == 1u);
        CHECK(unclaimed[0] == "C:/plan.md");

        // The next frame has nothing left to offer: a zone drawn later cannot claim a past drop.
        router.BeginFrame();
        CHECK_FALSE(router.HasFrameDrop());
        CHECK_FALSE(router.TryClaim(true, out));
        CHECK(router.EndFrameTakeUnclaimed().empty());
    }

    TEST_CASE("A frame that skips the end-of-frame hand-off does not lose the drop") {
        FileDropRouter router;
        REQUIRE(router.PostDrop(Paths("C:/first.md"), 0.0f, 0.0f));
        REQUIRE(router.PostDrop(Paths("C:/second.md"), 0.0f, 0.0f));
        router.BeginFrame(); // offers first.md; the frame then returns early without EndFrame
        router.BeginFrame(); // first.md moves to the fallback; second.md is offered
        REQUIRE(router.HasFrameDrop());
        const std::vector<std::string> unclaimed = router.EndFrameTakeUnclaimed();
        REQUIRE(unclaimed.size() == 2u);
        CHECK(unclaimed[0] == "C:/first.md");
        CHECK(unclaimed[1] == "C:/second.md");
    }

    TEST_CASE("Drops queue one per frame, in order, up to the cap") {
        FileDropRouter router;
        for (std::size_t i = 0; i < kMaxQueuedDrops; ++i) {
            CHECK(router.PostDrop(Paths("C:/f.txt"), static_cast<float>(i), 0.0f));
        }
        CHECK_FALSE(router.PostDrop(Paths("C:/over.txt"), 99.0f, 0.0f)); // full: not kept
        CHECK(router.QueuedDropCount() == kMaxQueuedDrops);

        for (std::size_t i = 0; i < kMaxQueuedDrops; ++i) {
            router.BeginFrame();
            REQUIRE(router.HasFrameDrop());
            CHECK(router.DropX() == doctest::Approx(static_cast<float>(i)));
            std::vector<std::string> out;
            CHECK(router.TryClaim(true, out));
            CHECK(router.EndFrameTakeUnclaimed().empty());
        }
        router.BeginFrame();
        CHECK_FALSE(router.HasFrameDrop());
    }

    TEST_CASE("An empty batch is not queued") {
        FileDropRouter router;
        CHECK_FALSE(router.PostDrop(std::vector<std::string>(), 5.0f, 5.0f));
        router.BeginFrame();
        CHECK_FALSE(router.HasFrameDrop());
        CHECK(router.EndFrameTakeUnclaimed().empty());
    }

    TEST_CASE("Hover: one outline per frame, cleared by leave and by the drop") {
        FileDropRouter router;
        router.PostDragOver(40.0f, 60.0f);
        router.BeginFrame();
        CHECK(router.HoverActive());
        CHECK_FALSE(router.Idle());
        CHECK(router.HoverX() == doctest::Approx(40.0f));
        CHECK(router.HoverY() == doctest::Approx(60.0f));
        CHECK_FALSE(router.TryTakeHoverOutline(false)); // a zone that may not claim the point draws nothing
        CHECK(router.TryTakeHoverOutline(true));
        CHECK_FALSE(router.TryTakeHoverOutline(true)); // an overlapping zone drawn later does not outline too

        router.BeginFrame(); // a new frame: the first zone may outline again
        CHECK(router.TryTakeHoverOutline(true));

        router.PostDragLeave();
        CHECK_FALSE(router.HoverActive());
        router.BeginFrame();
        CHECK(router.Idle());
        CHECK_FALSE(router.TryTakeHoverOutline(true));

        router.PostDragOver(1.0f, 2.0f);
        REQUIRE(router.PostDrop(Paths("C:/x.png"), 1.0f, 2.0f)); // OLE sends no DragLeave after a drop
        CHECK_FALSE(router.HoverActive());
        router.PostDragOver(1.0f, 2.0f);
        CHECK_FALSE(router.PostDrop(std::vector<std::string>(), 1.0f, 2.0f)); // an empty drop still ends the hover
        CHECK_FALSE(router.HoverActive());
    }

} // TEST_SUITE
