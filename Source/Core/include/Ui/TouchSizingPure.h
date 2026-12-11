#pragma once

#include <algorithm>
#include <cmath>

// Touch-sized hit targets for the desktop hosts. Two pure pieces, both ImGui-free so they are unit
// tested (tests/Core/TouchSizingPure.test.cpp):
//   - TouchSizingDetector decides, in Auto mode, whether the UI should currently be touch-sized:
//     on at the first touch, then on for the rest of the app session. It never switches back on
//     mouse, touchpad or keyboard use: the overlay moves content (frame padding, scrollbar width,
//     tab close buttons), so flipping it on every change of input device made the layout jump on
//     every switch. A touch user sees the layout change once; nothing is persisted across restarts.
//   - ComputeTouchTargetStyle enlarges the style fields that set how big a hit target is. Every
//     field takes the max of its current value and a touch minimum, so applying it twice is the
//     same as applying it once and a style that is already roomy (Comfortable density, Mobile
//     mode) is left alone. Font size is never touched.
// The ImGui glue copies ImGuiStyle fields into TouchStyleFields and back (SmatchetTheme.cpp).
namespace SmatchetTouchSizingPure {

class TouchSizingDetector {
  public:
    void OnTouch() { active_ = true; }

    bool Active() const { return active_; }

    // Back to the mouse layout. Not reached by any input: only the UI test harness calls it (through
    // TouchInputRouter::ResetTouchSizingForTesting) so one test's touches do not leak into the next.
    void Reset() { active_ = false; }

  private:
    bool active_ = false;
};

// Touch minimums, logical pixels (multiplied by the host density scale).
constexpr float kTouchExtraPaddingMaxPx = 6.0f;
constexpr float kTouchScrollbarSizePx = 20.0f;
constexpr float kTouchGrabMinSizePx = 20.0f;
// With a 16 px font and the theme's 6 px item spacing this gives a 40 px tall hit box on a 40 px
// pitch (the Windows touch-target guidance).
constexpr float kTouchFramePaddingYPx = 9.0f;
constexpr float kTouchWindowBorderHoverPaddingPx = 8.0f;

// The subset of ImGuiStyle that sets hit-target size.
struct TouchStyleFields {
    float itemSpacingX = 0.0f;
    float itemSpacingY = 0.0f;
    float touchExtraPaddingX = 0.0f;
    float touchExtraPaddingY = 0.0f;
    float scrollbarSize = 0.0f;
    float grabMinSize = 0.0f;
    float framePaddingY = 0.0f;
    float windowBorderHoverPadding = 0.0f;
    float tabCloseButtonMinWidthUnselected = 0.0f;
};

inline TouchStyleFields ComputeTouchTargetStyle(const TouchStyleFields& in, float scale) {
    const float s = (scale > 0.0f) ? scale : 1.0f;
    TouchStyleFields out = in;
    // Half the item spacing on each side, so the padded hit boxes of two neighbours meet but never
    // overlap (ImGui does not arbitrate overlapping TouchExtraPadding).
    const float padCap = kTouchExtraPaddingMaxPx * s;
    const float padX = std::min(padCap, std::max(0.0f, std::floor(in.itemSpacingX * 0.5f)));
    const float padY = std::min(padCap, std::max(0.0f, std::floor(in.itemSpacingY * 0.5f)));
    out.touchExtraPaddingX = std::max(in.touchExtraPaddingX, padX);
    out.touchExtraPaddingY = std::max(in.touchExtraPaddingY, padY);
    out.scrollbarSize = std::max(in.scrollbarSize, kTouchScrollbarSizePx * s);
    out.grabMinSize = std::max(in.grabMinSize, kTouchGrabMinSizePx * s);
    out.framePaddingY = std::max(in.framePaddingY, std::round(kTouchFramePaddingYPx * s));
    out.windowBorderHoverPadding = std::max(in.windowBorderHoverPadding, kTouchWindowBorderHoverPaddingPx * s);
    // A finger cannot hover a tab to reveal its close button, so always show it.
    out.tabCloseButtonMinWidthUnselected = -1.0f;
    return out;
}

} // namespace SmatchetTouchSizingPure
