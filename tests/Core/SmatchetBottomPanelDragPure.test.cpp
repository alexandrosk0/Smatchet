// Pure-logic coverage for the bottom-panel drag-to-hide / drag-to-reveal gesture
// thresholds (SmatchetBottomPanelDragPure.h). These pin the P4V-style contract the
// impure driver (SmatchetBottomPanelDrag.cpp) feeds live dock geometry into: the
// splitter must be dragged deliberately past the panel's min-height clamp to hide it,
// the reveal grip must travel meaningfully upward to open it, and reveal/restore
// heights stay inside the splitter's own clamp range.

#include "Ui/SmatchetBottomPanelDragPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

namespace pure = SmatchetBottomPanelDragPure;

TEST_CASE("HideArmBandPx sits below the splitter's min-height clamp and never degenerates") {
    // Default style (WindowMinSize.y = 32): the band is 24px — inside the bottom 32px
    // the splitter clamp reserves, so the mouse only enters it by dragging past the clamp.
    CHECK(pure::HideArmBandPx(32.0f) == doctest::Approx(24.0f));
    CHECK(pure::HideArmBandPx(32.0f) < 32.0f);
    // A tiny/zero style min still leaves a usable band (floor at 12px).
    CHECK(pure::HideArmBandPx(0.0f) == doctest::Approx(12.0f));
    CHECK(pure::HideArmBandPx(10.0f) == doctest::Approx(12.0f));
    // A scaled-up style scales the band with it.
    CHECK(pure::HideArmBandPx(64.0f) == doctest::Approx(48.0f));
}

TEST_CASE("ShouldArmHide arms only inside the band hugging the panel's bottom edge") {
    const float panelBottom = 1000.0f;
    const float band = 24.0f;
    CHECK(pure::ShouldArmHide(976.0f, panelBottom, band));       // exactly on the band edge
    CHECK(pure::ShouldArmHide(999.0f, panelBottom, band));       // deep in the band
    CHECK(pure::ShouldArmHide(1040.0f, panelBottom, band));      // dragged past the edge (status bar / off-window)
    CHECK_FALSE(pure::ShouldArmHide(975.0f, panelBottom, band)); // just above the band — plain resize
    CHECK_FALSE(pure::ShouldArmHide(700.0f, panelBottom, band)); // mid-panel
}

TEST_CASE("RevealDragCrossedThreshold requires meaningful upward travel") {
    const float start = 900.0f;
    // A click or wiggle never opens the panel.
    CHECK_FALSE(pure::RevealDragCrossedThreshold(start, start));
    CHECK_FALSE(pure::RevealDragCrossedThreshold(start, start - 5.0f));
    // Downward travel never opens it either.
    CHECK_FALSE(pure::RevealDragCrossedThreshold(start, start + 50.0f));
    // At/past the threshold it opens.
    CHECK(pure::RevealDragCrossedThreshold(start, start - pure::kRevealDragThresholdPx));
    CHECK(pure::RevealDragCrossedThreshold(start, start - 200.0f));
}

TEST_CASE("ShouldCollapseOnRevealRelease needs a real open before a release-in-band cancels") {
    const float workBottom = 1000.0f;
    const float band = 24.0f;
    // The open threshold (12px) sits INSIDE the band: a minimal open-drag released
    // immediately (peak ~12-20px) must NOT re-collapse, or the panel flashes open/shut.
    CHECK_FALSE(pure::ShouldCollapseOnRevealRelease(12.0f, 988.0f, workBottom, band));
    CHECK_FALSE(pure::ShouldCollapseOnRevealRelease(40.0f, 985.0f, workBottom, band));
    // A drag that genuinely opened the panel (peak well above the band) and came back
    // down inside the band cancels the reveal.
    CHECK(pure::ShouldCollapseOnRevealRelease(300.0f, 990.0f, workBottom, band));
    // Same peak released ABOVE the band keeps the panel open at the released height.
    CHECK_FALSE(pure::ShouldCollapseOnRevealRelease(300.0f, 700.0f, workBottom, band));
}

TEST_CASE("RevealHeightForMouseY tracks the mouse and clamps to the splitter's own limits") {
    const float workBottom = 1000.0f;
    const float minH = 32.0f;
    const float maxH = 850.0f;
    // Panel top edge tracks the mouse: mouse at 700 -> 300px tall.
    CHECK(pure::RevealHeightForMouseY(700.0f, workBottom, minH, maxH) == doctest::Approx(300.0f));
    // Below the work bottom (drag started, barely moved) -> min height, never negative.
    CHECK(pure::RevealHeightForMouseY(1050.0f, workBottom, minH, maxH) == doctest::Approx(minH));
    // Dragged to the very top -> capped at maxH, the panel can't swallow the viewport.
    CHECK(pure::RevealHeightForMouseY(0.0f, workBottom, minH, maxH) == doctest::Approx(maxH));
}

TEST_CASE("RestoreHeight prefers a sane remembered height and falls back to the default") {
    const float minH = 32.0f;
    const float workH = 1000.0f;
    // Remembered height wins when it is a real (>-min) height.
    CHECK(pure::RestoreHeight(400.0f, minH, workH) == doctest::Approx(400.0f));
    // Never remembered (0) or degenerate (<= min) -> the default reveal height.
    CHECK(pure::RestoreHeight(0.0f, minH, workH) == doctest::Approx(pure::kDefaultRevealHeightPx));
    CHECK(pure::RestoreHeight(20.0f, minH, workH) == doctest::Approx(pure::kDefaultRevealHeightPx));
    // A huge remembered height (the work area shrank since the hide) is capped to the
    // work-share ceiling instead of swallowing the viewport.
    CHECK(pure::RestoreHeight(5000.0f, minH, workH) == doctest::Approx(workH * pure::kMaxRevealWorkShare));
    // A degenerate work area still returns at least the minimum.
    CHECK(pure::RestoreHeight(400.0f, minH, 0.0f) == doctest::Approx(minH));
}

// The Views side column reuses the same helpers with X values: it anchors at the right
// edge of its parent split, so "extent" is width and "far edge" is the parent's right.
TEST_CASE("Views column (X axis): hide arms in the band hugging the column's right edge") {
    const float columnRight = 1900.0f;
    const float band = pure::HideArmBandPx(32.0f);
    CHECK(pure::ShouldArmHide(1880.0f, columnRight, band));
    CHECK(pure::ShouldArmHide(1920.0f, columnRight, band)); // dragged past the viewport edge
    CHECK_FALSE(pure::ShouldArmHide(1700.0f, columnRight, band));
}

TEST_CASE("Views column (X axis): reveal opens on leftward travel and width tracks the mouse") {
    const float start = 1895.0f;
    CHECK_FALSE(pure::RevealDragCrossedThreshold(start, start - 5.0f));
    CHECK_FALSE(pure::RevealDragCrossedThreshold(start, start + 50.0f)); // rightward never opens
    CHECK(pure::RevealDragCrossedThreshold(start, start - pure::kRevealDragThresholdPx));

    const float parentRight = 1900.0f;
    const float minW = 32.0f;
    const float maxW = 1700.0f;
    // Column's left edge tracks the mouse: mouse at 1500 -> 400px wide.
    CHECK(pure::RevealHeightForMouseY(1500.0f, parentRight, minW, maxW) == doctest::Approx(400.0f));
    CHECK(pure::RevealHeightForMouseY(1950.0f, parentRight, minW, maxW) == doctest::Approx(minW));
    CHECK(pure::RevealHeightForMouseY(0.0f, parentRight, minW, maxW) == doctest::Approx(maxW));
}

TEST_CASE("Views column (X axis): release back inside the band cancels only a real reveal") {
    const float parentRight = 1900.0f;
    const float band = 24.0f;
    CHECK_FALSE(pure::ShouldCollapseOnRevealRelease(12.0f, 1890.0f, parentRight, band));
    CHECK(pure::ShouldCollapseOnRevealRelease(400.0f, 1890.0f, parentRight, band));
    CHECK_FALSE(pure::ShouldCollapseOnRevealRelease(400.0f, 1500.0f, parentRight, band));
}

TEST_CASE("ShouldDrawRevealGrip lets only the most recently collapsed coincident grip draw") {
    const float tol = pure::kRevealGripHeightPx * 0.5f;
    // Views (seq 1) hid first, then the Assistant column (seq 2): both grips sit at the
    // viewport edge. LIFO - the later collapse wins, regardless of nesting depth.
    CHECK(pure::ShouldDrawRevealGrip(1920.0f, 2, 1920.0f, 1, tol));
    CHECK_FALSE(pure::ShouldDrawRevealGrip(1920.0f, 1, 1920.0f, 2, tol));
    // Exactly one of any coincident pair draws.
    CHECK(pure::ShouldDrawRevealGrip(1920.0f, 2, 1919.0f, 1, tol) !=
          pure::ShouldDrawRevealGrip(1919.0f, 1, 1920.0f, 2, tol));
    // Grips at different x never suppress each other (inner grip at the seam).
    CHECK(pure::ShouldDrawRevealGrip(1300.0f, 1, 1920.0f, 2, tol));
}

TEST_CASE("RevealDragCommits needs leftward travel that clearly beats vertical travel") {
    const float start = 1900.0f;
    const float thr = pure::kRevealDragThresholdPx;
    // A click or a short wiggle never commits.
    CHECK_FALSE(pure::RevealDragCommits(start, start, 0.0f));
    CHECK_FALSE(pure::RevealDragCommits(start, start - (thr - 1.0f), 0.0f));
    // Rightward travel never commits.
    CHECK_FALSE(pure::RevealDragCommits(start, start + 50.0f, 0.0f));
    // Clean leftward drag commits.
    CHECK(pure::RevealDragCommits(start, start - thr, 0.0f));
    // A scrollbar-style vertical drag (big dy, small dx) does not.
    CHECK_FALSE(pure::RevealDragCommits(start, start - thr, 200.0f));
    CHECK_FALSE(pure::RevealDragCommits(start, start - 30.0f, -100.0f));
    // Diagonal that is clearly more horizontal than vertical commits, either direction.
    CHECK(pure::RevealDragCommits(start, start - 60.0f, 20.0f));
    CHECK(pure::RevealDragCommits(start, start - 60.0f, -20.0f));
}

TEST_CASE("ShouldYieldToActiveItem protects horizontal-drag and structural interactions only") {
    // Nothing special active (empty background, grid cell, vertical scrollbar): stealable.
    CHECK_FALSE(pure::ShouldYieldToActiveItem(false, false, false, false, false, false, false));
    // Each protected case alone yields.
    CHECK(pure::ShouldYieldToActiveItem(true, false, false, false, false, false, false)); // dock splitter / tab bar
    CHECK(pure::ShouldYieldToActiveItem(false, true, false, false, false, false, false)); // text input
    CHECK(pure::ShouldYieldToActiveItem(false, false, true, false, false, false, false)); // drag and drop
    CHECK(pure::ShouldYieldToActiveItem(false, false, false, true, false, false, false)); // horizontal scrollbar
    CHECK(pure::ShouldYieldToActiveItem(false, false, false, false, true, false, false)); // window move
    CHECK(pure::ShouldYieldToActiveItem(false, false, false, false, false, true, false)); // table column drag
    CHECK(pure::ShouldYieldToActiveItem(false, false, false, false, false, false, true)); // bottom reveal grip
}

TEST_CASE("SideStripReachable needs the mouse over dockspace content with nothing above it") {
    CHECK(pure::SideStripReachable(false, false, true, false));
    CHECK_FALSE(pure::SideStripReachable(true, false, true, false));   // modal open
    CHECK_FALSE(pure::SideStripReachable(false, true, true, false));   // a window is being dragged
    CHECK_FALSE(pure::SideStripReachable(false, false, false, false)); // floating window / status bar above
    CHECK_FALSE(pure::SideStripReachable(false, false, true, true));   // drag and drop in flight
}

TEST_CASE("PlanSideBarShow reopens remembered tabs, else falls back only where a fallback exists") {
    using Plan = pure::SideBarShowPlan;
    // Primary side bar (has the Views fallback).
    CHECK(pure::PlanSideBarShow(true, true) == Plan::ExpandRemembered);
    CHECK(pure::PlanSideBarShow(false, true) == Plan::FallbackToViews);
    // Secondary side bar (no fallback): nothing remembered means a no-op.
    CHECK(pure::PlanSideBarShow(true, false) == Plan::ExpandRemembered);
    CHECK(pure::PlanSideBarShow(false, false) == Plan::Nothing);
}

TEST_CASE("SideBarFlagAfterCollapse stays true only while leftovers keep a column visible") {
    CHECK_FALSE(pure::SideBarFlagAfterCollapse(false));
    CHECK(pure::SideBarFlagAfterCollapse(true));
}

TEST_CASE("ShouldKeepRestoreKey drops a remembered tab once its window is open again") {
    CHECK(pure::ShouldKeepRestoreKey(false));
    CHECK_FALSE(pure::ShouldKeepRestoreKey(true));
}

TEST_CASE("ShouldHideOnDragEnd hides only on a release while armed, and never after Esc cancelled the drag") {
    CHECK(pure::ShouldHideOnDragEnd(/*armed=*/true, /*released=*/true, /*escCancelled=*/false));
    CHECK_FALSE(pure::ShouldHideOnDragEnd(true, true, /*escCancelled=*/true));
    CHECK_FALSE(pure::ShouldHideOnDragEnd(/*armed=*/false, true, false));
    CHECK_FALSE(pure::ShouldHideOnDragEnd(true, /*released=*/false, false));
    CHECK_FALSE(pure::ShouldHideOnDragEnd(false, false, true));
}

TEST_CASE("RevealTipText names the key only when one is bound") {
    CHECK(pure::RevealTipText("Drag up to show the panel", "Ctrl+J") == "Drag up to show the panel (Ctrl+J)");
    CHECK(pure::RevealTipText("Drag up to show the panel", "") == "Drag up to show the panel");
}

TEST_CASE("NudgeTargetExtent moves the extent by one step and holds it inside the parent split") {
    // Room both ways: the step is taken as asked.
    CHECK(pure::NudgeTargetExtent(300.0f, 32.0f, 40.0f, 900.0f) == doctest::Approx(332.0f));
    CHECK(pure::NudgeTargetExtent(300.0f, -32.0f, 40.0f, 900.0f) == doctest::Approx(268.0f));
    // The minimum holds a shrink, and the parent less one minimum holds a grow.
    CHECK(pure::NudgeTargetExtent(50.0f, -32.0f, 40.0f, 900.0f) == doctest::Approx(40.0f));
    CHECK(pure::NudgeTargetExtent(850.0f, 32.0f, 40.0f, 900.0f) == doctest::Approx(860.0f));
    // A request already at a bound stays there (a repeat press at the limit changes nothing).
    CHECK(pure::NudgeTargetExtent(40.0f, -32.0f, 40.0f, 900.0f) == doctest::Approx(40.0f));
    CHECK(pure::NudgeTargetExtent(860.0f, 32.0f, 40.0f, 900.0f) == doctest::Approx(860.0f));
    // A parent too small for two panes leaves only the minimum, whichever way the step points.
    CHECK(pure::NudgeTargetExtent(200.0f, 32.0f, 40.0f, 70.0f) == doctest::Approx(40.0f));
    CHECK(pure::NudgeTargetExtent(20.0f, -32.0f, 40.0f, 70.0f) == doctest::Approx(40.0f));
    // The result is the same bound ApplyPendingExtent uses, so writing it changes nothing further.
    const float target = pure::NudgeTargetExtent(300.0f, 5000.0f, 40.0f, 900.0f);
    CHECK(pure::NudgeTargetExtent(target, 0.0f, 40.0f, 900.0f) == doctest::Approx(target));
}

TEST_CASE("NextUncoveredSpan walks the parts of a line that nothing lies over") {
    const auto parts = [](const std::vector<pure::EdgeSpan>& covers) {
        std::string text;
        pure::EdgeSpan rest{0.0f, 100.0f};
        pure::EdgeSpan part{0.0f, 0.0f};
        while (pure::NextUncoveredSpan(rest, covers.data(), covers.size(), part)) {
            text += std::to_string(static_cast<int>(part.from)) + "-" + std::to_string(static_cast<int>(part.to)) + " ";
            rest.from = part.to;
        }
        return text;
    };
    CHECK(parts({}) == "0-100 ");
    CHECK(parts({{-5.0f, 20.0f}}) == "20-100 ");                                // a banner over the top end
    CHECK(parts({{93.0f, 120.0f}}) == "0-93 ");                                 // a strip over the bottom end
    CHECK(parts({{40.0f, 60.0f}}) == "0-40 60-100 ");                           // a dialog in the middle
    CHECK(parts({{50.0f, 70.0f}, {30.0f, 55.0f}}) == "0-30 70-100 ");           // overlapping, not in order
    CHECK(parts({{60.0f, 80.0f}, {0.0f, 30.0f}, {30.0f, 60.0f}}) == "80-100 "); // end to end
    CHECK(parts({{0.0f, 100.0f}}).empty());
    CHECK(parts({{40.0f, 40.0f}}) == "0-100 "); // covers nothing
}
