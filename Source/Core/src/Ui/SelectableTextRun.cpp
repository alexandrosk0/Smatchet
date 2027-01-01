// SelectableTextRun — see SelectableTextRun.h for the contract.

#include "SelectableTextRun.h"

#include "SelectableTextRun_detail.h"

#include "SmatchetLocalizedImGui.h"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace SelectableText {

namespace {

constexpr const char* kMenuPopup = "##selectable_text_menu";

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

// The byte offset of the character boundary nearest to local pixel x: never inside a UTF-8 sequence.
int HitTestCharOffset(const Segment& s, float localX) {
    if (!s.font || s.textOwned.empty() || localX <= 0.0f) {
        return 0;
    }
    const char* const begin = s.textOwned.data();
    const char* const end = begin + s.textOwned.size();
    const char* under = end; // the character at x
    const float pxL = s.font->CalcTextSizeA(s.fontSize, localX, 0.0f, begin, end, &under).x;
    if (under == end) {
        return static_cast<int>(s.textOwned.size());
    }
    unsigned int codepoint = 0;
    const char* const next = under + ImTextCharFromUtf8(&codepoint, under, end);
    // Snap to the nearer side so the cursor doesn't jitter at half-glyph boundaries.
    const float pxR = CharOffsetToPx(s, static_cast<int>(next - begin));
    return static_cast<int>((localX - pxL < pxR - localX ? under : next) - begin);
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
        const float clipTop = dl->GetClipRectMin().y;
        const float clipBottom = dl->GetClipRectMax().y;
        for (int i = aSeg; i <= bSeg; ++i) {
            const Segment& s = ctx.segments[i];
            if (s.pos.y > clipBottom || s.pos.y + s.lineH < clipTop) {
                continue; // a run keeps its unseen lines too while they are selected
            }
            const int segLen = static_cast<int>(s.textOwned.size());
            const detail::SegmentSpan span = detail::ComputeSegmentSpan(i, aSeg, aChar, bSeg, bChar, segLen);
            const float xFrom = (std::max)(s.pos.x + CharOffsetToPx(s, span.from), s.clipMinX);
            const float xTo = (std::min)(s.pos.x + CharOffsetToPx(s, span.to), s.clipMaxX);
            if (xTo > xFrom) {
                dl->AddRectFilled(ImVec2(xFrom, s.pos.y), ImVec2(xTo, s.pos.y + s.lineH), selCol);
            }
        }
    } else if (ctx.hasSelection) {
        // Endpoints stale — clear silently.
        ctx.hasSelection = false;
        ctx.selStartSeg = -1;
        ctx.selEndSeg = -1;
    }
}

} // namespace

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

bool NeedsWholeText(const Context& ctx) {
    const bool selected = ctx.hasSelection && (ctx.selStartSeg != ctx.selEndSeg || ctx.selStartChar != ctx.selEndChar);
    if (selected || ctx.dragging || ImGui::IsPopupOpen(kMenuPopup)) {
        return true;
    }
    // A press on the scrollbar, and a press or a Ctrl key meant for another window, select nothing here.
    const ImGuiIO& io = ImGui::GetIO();
    const bool pressed = ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
                         ImGui::GetCurrentWindow()->InnerRect.Contains(io.MouseClickedPos[ImGuiMouseButton_Left]);
    return (pressed || (io.KeyCtrl && ImGui::IsKeyDown(ImGuiKey_A))) &&
           (ImGui::IsWindowFocused() || ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem));
}

void EndBlock(Context& ctx) { ++ctx.currentBlockId; }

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
        ctx.hoveredChar = HitTestCharOffset(s, mouse.x - s.pos.x);
    }
    if (hovered && ctx.hoveredSeg >= 0) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    }

    // Selection initiation: ButtonBehavior with PressedOnClick + LeftMouseButton
    // sets `held` true on the same frame the press lands. `ImGui::IsItemActive()`
    // returns true while the press is held — used for the drag-extend loop.
    const bool justPressed = hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ctx.hoveredSeg >= 0;
    if (justPressed) {
        ctx.dragging = true;
        ctx.hasSelection = true;
        ctx.selStartSeg = ctx.hoveredSeg;
        ctx.selStartChar = ctx.hoveredChar;
        ctx.selEndSeg = ctx.hoveredSeg;
        ctx.selEndChar = ctx.hoveredChar;
    } else if (ctx.dragging && mouseDown && ctx.hoveredSeg >= 0) {
        ctx.selEndSeg = ctx.hoveredSeg;
        ctx.selEndChar = ctx.hoveredChar;
    }
    if (!mouseDown) {
        ctx.dragging = false;
    }
}

// A left press outside the run (`hitBb`) drops its selection, as in any text view, so an old one cannot be copied
// later. The press that picks from the run's own context menu, and one on its window's scrollbar, keep it.
static void ClearSelectionOnOutsidePress(Context& ctx, const ImRect& hitBb) {
    if (!ctx.hasSelection || !ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsPopupOpen(kMenuPopup)) {
        return;
    }
    const ImGuiWindow* window = ImGui::GetCurrentWindow();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
        (hitBb.Contains(mouse) || !window->InnerRect.Contains(mouse))) {
        return;
    }
    ctx.hasSelection = false;
    ctx.selStartSeg = -1;
    ctx.selEndSeg = -1;
    ctx.dragging = false;
}

// Which of the two keys are this run's in this frame.
struct KeyOwnership {
    bool SelectAll = false;
    bool Copy = false;
};

// The run used last: it had the keyboard, or Ctrl+A or its menu selected it. UI thread.
static ImGuiID s_lastUsedRunId = 0;

// Both keys are the run's while it has the keyboard (a click on it gives it focus, and Tab or the arrows reach its hit
// box, so a keyboard-only user can use it too). While its window has the keyboard on another item, and no text field
// has the caret, Ctrl+C copies from the run used last, and Ctrl+A selects the hovered run, unless another run holds the
// keyboard. Everything else is left to whatever owns the keys: the ticket grid, a text field (#3183, #3218).
static KeyOwnership ResolveKeyOwnership(ImGuiID hitId, bool focused, bool hovered) {
    if (focused) {
        s_lastUsedRunId = hitId;
    }
    KeyOwnership keys;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    // A read-only text field does not ask for text input, but the keys are its own too.
    if (g.IO.WantTextInput || (g.ActiveId != 0 && g.ActiveId == g.InputTextState.ID)) {
        return keys;
    }
    const bool windowFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    const bool otherRunFocused = s_lastUsedRunId != 0 && s_lastUsedRunId != hitId && g.NavId == s_lastUsedRunId;
    keys.SelectAll = focused || (hovered && !otherRunFocused && (windowFocused || g.NavWindow == nullptr));
    keys.Copy = focused || (s_lastUsedRunId == hitId && (windowFocused || g.NavWindow == nullptr));
    return keys;
}

// Keyboard shortcuts for select-all and copy, plus the right-click context menu, for the End path. Split out for
// function-size compliance.
static void HandleSelectionKeyboardAndMenu(Context& ctx, ImGuiID hitId, bool hovered, const KeyOwnership& keys,
                                           int segCount, const ImGuiIO& io) {
    const bool ctrl = io.KeyCtrl;
    if (keys.SelectAll && ctrl && ImGui::IsKeyPressed(ImGuiKey_A, false) && segCount > 0) {
        // Select all — span from start of first segment to end of last.
        detail::SelectAllSegments(ctx, segCount);
        ctx.dragging = false;
        s_lastUsedRunId = hitId;
    }
    if (keys.Copy && ctrl && ImGui::IsKeyPressed(ImGuiKey_C, false) && HasSelection(ctx)) {
        const std::string sel = GetSelectedText(ctx);
        if (!sel.empty()) {
            ImGui::SetClipboardText(sel.c_str());
        }
    }

    // Right-click context menu. ButtonBehavior above set up the hitId; opening
    // the popup with that same ID makes BeginPopupContextItem(NULL, RightButton)
    // pick it up. Inside the popup we offer Copy + Select All.
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        ImGui::OpenPopup(kMenuPopup);
    }
    if (ImGui::BeginPopup(kMenuPopup)) {
        const bool canCopy = HasSelection(ctx);
        // Explicit wrapper calls (no TU-wide alias): this TU renders user text runs, so only
        // these two fixed menu labels route through localization.
        if (SmatchetLocalizedImGui::MenuItem("Copy", "Ctrl+C", false, canCopy)) {
            const std::string sel = GetSelectedText(ctx);
            if (!sel.empty()) {
                ImGui::SetClipboardText(sel.c_str());
            }
        }
        if (SmatchetLocalizedImGui::MenuItem("Select all", "Ctrl+A", false, segCount > 0)) {
            detail::SelectAllSegments(ctx, segCount);
            s_lastUsedRunId = hitId;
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

    ClearSelectionOnOutsidePress(ctx, hitBb);
    HandleSelectionPointerInput(ctx, hovered, mouse, mouseDown);
    // The run has the keyboard: its hit box is the nav item and this window has focus. The nav cursor marks
    // it, the same rectangle every other focused item gets.
    const bool focused = ImGui::IsItemFocused();
    ImGui::RenderNavCursor(hitBb, hitId);
    const KeyOwnership keys = ResolveKeyOwnership(hitId, focused, hovered);
    // Held flag is used implicitly via ButtonBehavior — also signal to ImGui
    // that we own the active state during a drag so window-drag stays off.
    (void)held;

    // Draw selection overlay. Selection invalidated if either endpoint refers
    // to a segment that no longer exists (e.g. content shrank between frames).
    const int segCount = static_cast<int>(ctx.segments.size());
    DrawSelectionOverlay(ctx);

    HandleSelectionKeyboardAndMenu(ctx, hitId, hovered, keys, segCount, io);
}

bool HasSelection(const Context& ctx) {
    if (!ctx.hasSelection) {
        return false;
    }
    const int segCount = static_cast<int>(ctx.segments.size());
    if (ctx.selStartSeg < 0 || ctx.selStartSeg >= segCount || ctx.selEndSeg < 0 || ctx.selEndSeg >= segCount) {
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
    for (int i = aSeg; i <= bSeg; ++i) {
        const Segment& s = ctx.segments[i];
        const int segLen = static_cast<int>(s.textOwned.size());
        const detail::SegmentSpan span = detail::ComputeSegmentSpan(i, aSeg, aChar, bSeg, bChar, segLen);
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
