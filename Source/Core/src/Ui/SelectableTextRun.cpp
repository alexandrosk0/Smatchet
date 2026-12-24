// SelectableTextRun — see SelectableTextRun.h for the contract.

#include "SelectableTextRun.h"

#include "SelectableTextRun_detail.h"

#include "SmatchetLocalizedImGui.h"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace SelectableText {

namespace {

std::unordered_map<ImGuiID, Context>& ContextMap() {
    static std::unordered_map<ImGuiID, Context> s_map;
    return s_map;
}

// Lazy per-segment cumulative-width compute. For MVP we recompute every
// hit-test; the result is small (one segment is one styled word in
// MarkdownPreviewRender's word loop). If bucket-C shows it matters, promote to
// a cache keyed by (font, size, textPtr) on the Segment itself.
float CharOffsetToPx(const Segment& s, int charOffset) {
    if (!s.font || s.textOwned.empty() || charOffset <= 0) {
        return 0.0f;
    }
    const int len = static_cast<int>(s.textOwned.size());
    if (charOffset >= len) {
        return s.totalWidth;
    }
    const char* slice = s.textOwned.data();
    return s.font->CalcTextSizeA(s.fontSize, FLT_MAX, 0.0f, slice, slice + charOffset).x;
}

// Normalise selection endpoints so (aSeg, aChar) <= (bSeg, bChar) in doc-order.
void NormaliseSelection(int& aSeg, int& aChar, int& bSeg, int& bChar) {
    if (aSeg > bSeg || (aSeg == bSeg && aChar > bChar)) {
        std::swap(aSeg, bSeg);
        std::swap(aChar, bChar);
    }
}

// Draw the selection overlay rects when the persisted endpoints are still
// in-range; otherwise silently clear the stale selection. Factored out of End()
// to keep that function under the branch cap. Behaviour is byte-identical to the
// inline block it replaced.
void DrawSelectionOverlay(Context& ctx) {
    if (detail::SelectionEndpointsInRange(ctx)) {
        int aSeg = ctx.selStartSeg;
        int aChar = ctx.selStartChar;
        int bSeg = ctx.selEndSeg;
        int bChar = ctx.selEndChar;
        NormaliseSelection(aSeg, aChar, bSeg, bChar);

        const ImU32 selCol = ImGui::GetColorU32(ImGuiCol_TextSelectedBg);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (std::size_t i = detail::LowerBoundSegment(ctx.segments, aSeg);
             i < ctx.segments.size() && ctx.segments[i].docOrder <= bSeg; ++i) {
            const Segment& s = ctx.segments[i];
            const int segLen = static_cast<int>(s.textOwned.size());
            const detail::SegmentSpan span = detail::ComputeSegmentSpan(s.docOrder, aSeg, aChar, bSeg, bChar, segLen);
            const float xFrom = s.pos.x + CharOffsetToPx(s, span.from);
            const float xTo = s.pos.x + CharOffsetToPx(s, span.to);
            if (xTo > xFrom) {
                dl->AddRectFilled(ImVec2(xFrom, s.pos.y), ImVec2(xTo, s.pos.y + s.lineH), selCol);
            }
        }
    } else if (ctx.hasSelection) {
        // Endpoints stale — clear silently.
        detail::ClearSelection(ctx);
    }
}

} // namespace

namespace detail {

int HitTestCharOffset(const Segment& s, float localX) {
    if (!s.font || s.textOwned.empty() || localX <= 0.0f) {
        return 0;
    }
    const char* const begin = s.textOwned.data();
    const char* const end = begin + s.textOwned.size();
    float x = 0.0f;
    // Whole characters only: an offset inside one would copy half of it.
    for (const char* p = begin; p < end;) {
        if (*p == '\n') {
            return static_cast<int>(p - begin); // a line's own end is not under the mouse
        }
        unsigned int codepoint = 0;
        const char* const next = (std::min)(p + (std::max)(1, ImTextCharFromUtf8(&codepoint, p, end)), end);
        const float width = s.font->CalcTextSizeA(s.fontSize, FLT_MAX, 0.0f, p, next).x;
        if (localX < x + width * 0.5f) {
            return static_cast<int>(p - begin);
        }
        x += width;
        p = next;
    }
    return static_cast<int>(s.textOwned.size());
}

} // namespace detail

Context& Begin(const char* strId) {
    const ImGuiID id = ImGui::GetID(strId);
    Context& ctx = ContextMap()[id];
    // Reset per-frame state. Selection state persists.
    ctx.segments.clear();
    ctx.nextDocOrder = 0;
    ctx.currentBlockId = 0;
    ctx.hoveredSeg = -1;
    ctx.hoveredChar = 0;
    return ctx;
}

void EndBlock(Context& ctx) { ++ctx.currentBlockId; }

void SkipSegments(Context& ctx, int count) {
    if (count > 0 && ctx.nextDocOrder <= (std::numeric_limits<int>::max)() - count) {
        ctx.nextDocOrder += count;
    }
    EndBlock(ctx);
}

bool WantsAllSegments(const Context& ctx) { return ctx.copyPending; }

void RegisterSegment(Context& ctx, const char* begin, const char* end, ImVec2 screenPos, float lineH, ImFont* font,
                     float totalWidth, void* hrefOpaque) {
    if (begin == nullptr || end == nullptr || end <= begin || font == nullptr) {
        return;
    }
    Segment seg;
    seg.docOrder = ctx.nextDocOrder++;
    seg.blockId = ctx.currentBlockId;
    seg.pos = screenPos;
    seg.lineH = lineH;
    seg.textOwned.assign(begin, end);
    seg.font = font;
    seg.fontSize = ImGui::GetFontSize();
    seg.href = hrefOpaque;
    seg.totalWidth = totalWidth;
    ctx.segments.push_back(std::move(seg));
}

constexpr const char* kMenuPopupId = "##selectable_text_menu";

// A left click outside the text drops the selection, as in any text view. Two clicks do not: one in the run's own
// menu, which acts on the selection, and one on the scrollbar of its window, which only moves the view.
static bool ClickDropsSelection() {
    if (ImGui::IsPopupOpen(kMenuPopupId)) {
        return false;
    }
    ImGuiWindow* const window = ImGui::GetCurrentWindow();
    const ImGuiID active = ImGui::GetActiveID();
    // Not GetWindowScrollbarID: it hashes with the current ID stack, while Begin() made these ids with the window's
    // own.
    return active == 0 ||
           (active != ImHashStr("#SCROLLY", 0, window->ID) && active != ImHashStr("#SCROLLX", 0, window->ID));
}

// Puts the selection on the clipboard. When part of it is skipped content, the copy is taken in the next frame, for
// which WantsAllSegments asks the caller to register everything.
static void CopySelection(Context& ctx) {
    if (!detail::SelectionFullyRegistered(ctx) && !ctx.copyPending) {
        ctx.copyPending = true;
        return;
    }
    ctx.copyPending = false;
    const std::string sel = GetSelectedText(ctx);
    if (!sel.empty()) {
        ImGui::SetClipboardText(sel.c_str());
    }
}

// Pointer hit-testing + drag-selection state machine for End(). Updates the hovered segment/char,
// sets the text cursor, and initiates/extends/ends the drag selection. Split out for
// function-size compliance.
static void HandleSelectionPointerInput(Context& ctx, bool hovered, const ImVec2& mouse, bool mouseDown) {
    // Hit-test the mouse against registered segments — needed for the char
    // offset within the segment under the cursor. Tracks hover for the
    // GetHoveredHref accessor too.
    ctx.hoveredSeg = detail::HitTestSegmentIndex(ctx.segments, mouse.x, mouse.y);
    ctx.hoveredChar = 0;
    if (ctx.hoveredSeg >= 0) {
        const Segment& s = ctx.segments[ctx.hoveredSeg];
        ctx.hoveredChar = detail::HitTestCharOffset(s, mouse.x - s.pos.x);
    }
    if (hovered && ctx.hoveredSeg >= 0) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    }

    // Selection initiation: ButtonBehavior with PressedOnClick + LeftMouseButton
    // sets `held` true on the same frame the press lands. `ImGui::IsItemActive()`
    // returns true while the press is held — used for the drag-extend loop.
    const bool justPressed = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ctx.hoveredSeg >= 0;
    if (justPressed) {
        const Segment& s = ctx.segments[ctx.hoveredSeg];
        ctx.dragging = true;
        ctx.hasSelection = true;
        ctx.copyPending = false;
        ctx.selStartSeg = s.docOrder;
        ctx.selStartChar = ctx.hoveredChar;
        ctx.selStartText = s.textOwned;
        ctx.selEndSeg = s.docOrder;
        ctx.selEndChar = ctx.hoveredChar;
        ctx.selEndText = s.textOwned;
    } else if (ctx.dragging && mouseDown && ctx.hoveredSeg >= 0) {
        const Segment& s = ctx.segments[ctx.hoveredSeg];
        ctx.selEndSeg = s.docOrder;
        ctx.selEndChar = ctx.hoveredChar;
        ctx.selEndText = s.textOwned;
    } else if (ctx.hasSelection && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ClickDropsSelection()) {
        detail::ClearSelection(ctx);
    }
    if (!mouseDown) {
        ctx.dragging = false;
    }
}

// Which of the shortcuts are this run's in the current frame.
struct ShortcutOwnership {
    bool selectAll = false;
    bool copy = false;
};

// Decides whether Ctrl+A and Ctrl+C belong to this run. Another panel's grid or text field handles the same keys in
// the same frame, so a run takes them only when it is the thing the user works in:
//  - Ctrl+C: the run has the keyboard, or its window has it and this run was the last one used in it.
//  - Ctrl+A: the run has the keyboard (a click on it gives it focus, and Tab or the arrows reach its hit box, so a
//    keyboard-only user can select it too), or the mouse is over it and no other run and no other window has it.
// A text field that wants the keys always keeps them.
static ShortcutOwnership ResolveShortcutOwnership(ImGuiID hitId, bool focused, bool hovered, const ImGuiIO& io) {
    // Which run last held the keyboard, so hovering run B while run A still has it does not select both.
    static ImGuiID s_focusedRunId = 0;
    if (focused) {
        s_focusedRunId = hitId;
    }
    ShortcutOwnership owns;
    if (io.WantTextInput) {
        return owns;
    }
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const bool otherRunFocused = s_focusedRunId != 0 && s_focusedRunId != hitId && g.NavId == s_focusedRunId;
    const bool ownWindowFocused =
        g.NavWindow == nullptr || ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    owns.selectAll = focused || (hovered && !otherRunFocused && ownWindowFocused);
    owns.copy = focused || (s_focusedRunId == hitId && (ImGui::IsWindowFocused() || ImGui::IsPopupOpen(kMenuPopupId)));
    return owns;
}

// Keyboard shortcuts for select-all and copy, plus the right-click context menu, for the End path. Split out for
// function-size compliance.
static void HandleSelectionKeyboardAndMenu(Context& ctx, bool hovered, const ShortcutOwnership& owns,
                                           const ImGuiIO& io) {
    const int segCount = detail::DocSegmentCount(ctx);
    if (owns.selectAll && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
        detail::SelectAllSegments(ctx, segCount);
        ctx.dragging = false;
    }
    if (ctx.copyPending || (owns.copy && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false) && HasSelection(ctx))) {
        CopySelection(ctx);
    }

    // Right-click context menu. ButtonBehavior above set up the hitId; opening
    // the popup with that same ID makes BeginPopupContextItem(NULL, RightButton)
    // pick it up. Inside the popup we offer Copy + Select All.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        ImGui::OpenPopup(kMenuPopupId);
    }
    if (ImGui::BeginPopup(kMenuPopupId)) {
        const bool canCopy = HasSelection(ctx);
        // Explicit wrapper calls (no TU-wide alias): this TU renders user text runs, so only
        // these two fixed menu labels route through localization.
        if (SmatchetLocalizedImGui::MenuItem("Copy", "Ctrl+C", false, canCopy)) {
            CopySelection(ctx);
        }
        if (SmatchetLocalizedImGui::MenuItem("Select all", "Ctrl+A", false, segCount > 0)) {
            detail::SelectAllSegments(ctx, segCount);
        }
        ImGui::EndPopup();
    }
}

void End(Context& ctx) {
    if (ctx.segments.empty()) {
        return;
    }

    // Compute the bounding box across all registered segments. The hit-test
    // ItemAdd below uses this rectangle to claim the area so the parent
    // window's drag-to-move doesn't fire when the user clicks inside the
    // selectable text. Width covers the widest line; height spans first
    // segment's top to last segment's bottom.
    const detail::BoundingBox bb = detail::ComputeBoundingBox(ctx.segments);
    const ImVec2 bbMin = bb.min;
    const ImVec2 bbMax = bb.max;

    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (!window) {
        return;
    }

    // Stable per-region ID so ImGui's active-widget machinery routes input to
    // us. The context lives in ContextMap's node storage, whose address is stable
    // for as long as the region exists, so the ID is too. One ID per region (not
    // per window) matters for keyboard focus: a window holding several regions
    // (a list of comments) must select-all only the region the user focused.
    const ImGuiID hitId = window->GetID(static_cast<const void*>(&ctx));
    const ImRect hitBb(bbMin, bbMax);

    // ItemAdd registers the hit-test rect on the window's draw list. Without
    // this, ImGui treats clicks inside the segments as "empty space" on the
    // parent window, which then drags the popup / modal. AllowOverlap lets
    // sibling widgets such as links inside the text still get hover events. We then call
    // ButtonBehavior below to actually claim input on press.
    ImGui::ItemAdd(hitBb, hitId, NULL, ImGuiItemFlags_AllowOverlap);
    bool hovered = false;
    bool held = false;
    ImGui::ButtonBehavior(hitBb, hitId, &hovered, &held,
                          ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
                              ImGuiButtonFlags_PressedOnClick | ImGuiButtonFlags_AllowOverlap);

    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const bool mouseDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);

    // One menu per run: a window can hold several, and they must not add their entries to the same popup.
    ImGui::PushOverrideID(hitId);
    detail::DropSelectionIfTextChanged(ctx);
    HandleSelectionPointerInput(ctx, hovered, mouse, mouseDown);
    // The run has the keyboard: its hit box is the nav item and this window has focus. The nav cursor marks
    // it, the same rectangle every other focused item gets.
    const bool focused = ImGui::IsItemFocused();
    ImGui::RenderNavCursor(hitBb, hitId);
    // Held flag is used implicitly via ButtonBehavior — also signal to ImGui
    // that we own the active state during a drag so window-drag stays off.
    (void)held;

    // Draw selection overlay. Selection invalidated if either endpoint refers
    // to a segment that no longer exists (e.g. content shrank between frames).
    DrawSelectionOverlay(ctx);

    HandleSelectionKeyboardAndMenu(ctx, hovered, ResolveShortcutOwnership(hitId, focused, hovered, io), io);
    ImGui::PopID();
}

bool HasSelection(const Context& ctx) {
    if (!detail::SelectionEndpointsInRange(ctx)) {
        return false;
    }
    if (ctx.selStartSeg == ctx.selEndSeg && ctx.selStartChar == ctx.selEndChar) {
        return false;
    }
    return true;
}

std::string GetSelectedText(const Context& ctx) {
    std::string out;
    if (!HasSelection(ctx)) {
        return out;
    }
    int aSeg = ctx.selStartSeg;
    int aChar = ctx.selStartChar;
    int bSeg = ctx.selEndSeg;
    int bChar = ctx.selEndChar;
    NormaliseSelection(aSeg, aChar, bSeg, bChar);
    out.reserve(64);
    int prevBlockId = -1;
    for (std::size_t i = detail::LowerBoundSegment(ctx.segments, aSeg);
         i < ctx.segments.size() && ctx.segments[i].docOrder <= bSeg; ++i) {
        const Segment& s = ctx.segments[i];
        const int segLen = static_cast<int>(s.textOwned.size());
        const detail::SegmentSpan span = detail::ComputeSegmentSpan(s.docOrder, aSeg, aChar, bSeg, bChar, segLen);
        // Block boundary → emit a newline before the next block's bytes (skip on
        // the very first segment so we don't lead with one).
        if (prevBlockId >= 0 && s.blockId != prevBlockId) {
            out.push_back('\n');
        }
        if (span.to > span.from) {
            out.append(s.textOwned.data() + span.from, static_cast<std::size_t>(span.to - span.from));
        }
        prevBlockId = s.blockId;
    }
    return out;
}

void* GetHoveredHref(const Context& ctx) {
    if (ctx.hoveredSeg < 0 || ctx.hoveredSeg >= static_cast<int>(ctx.segments.size())) {
        return nullptr;
    }
    return ctx.segments[ctx.hoveredSeg].href;
}

} // namespace SelectableText
