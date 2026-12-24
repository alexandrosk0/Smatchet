#ifndef SMATCHET_SELECTABLE_TEXT_RUN_DETAIL_H
#define SMATCHET_SELECTABLE_TEXT_RUN_DETAIL_H

// SelectableTextRun pure-geometry / selection-math helpers — no ImGui-context
// dependency (only ImVec2 PODs + the Segment vector), so the bucket-A doctest
// rig exercises them directly. End() composes them to keep the emit half thin.

#include "SelectableTextRun.h"

#include "imgui.h"

#include <cstddef>
#include <vector>

namespace SelectableText {
namespace detail {

// Axis-aligned bounding box result for the registered segments.
struct BoundingBox {
    ImVec2 min = ImVec2(0, 0);
    ImVec2 max = ImVec2(0, 0);
};

// Per-segment [from,to) byte span selected for segment `i`, already clamped to
// [0, segLen] and ordered (from <= to).
struct SegmentSpan {
    int from = 0;
    int to = 0;
};

// Compute the union bounding box across all segments: min covers the top-left
// extreme, max covers (pos + width/lineH) extreme. Caller guarantees non-empty.
BoundingBox ComputeBoundingBox(const std::vector<Segment>& segments);

// Pure point-in-segment test: true when (x,y) falls inside the segment's
// [pos, pos+width] x [pos, pos+lineH] rect.
bool PointInSegment(const Segment& s, float x, float y);

// Index of the first segment containing (x,y), or -1 if none. Mirrors the
// first-hit-wins loop in End() (no sub-glyph offset — that needs the ImFont).
int HitTestSegmentIndex(const std::vector<Segment>& segments, float x, float y);

// Per-segment selection span for segment `i` within a normalised selection
// [(aSeg,aChar) .. (bSeg,bChar)]. `segLen` is segment `i`'s byte length.
// Endpoints are clamped to [0, segLen] and ordered. Shared by the overlay-rect
// loop and GetSelectedText so both agree byte-for-byte.
SegmentSpan ComputeSegmentSpan(int i, int aSeg, int aChar, int bSeg, int bChar, int segLen);

// Number of segments in the document, skipped ones included. Valid docOrder values are below it.
int DocSegmentCount(const Context& ctx);

// Index in `segments` of the first segment at or after `docOrder` (segments.size() when there is none).
std::size_t LowerBoundSegment(const std::vector<Segment>& segments, int docOrder);

// The registered segment with this docOrder, or nullptr when it is skipped or past the end.
const Segment* FindSegment(const std::vector<Segment>& segments, int docOrder);

// True when every segment of the selection is registered this frame, so its text can be copied now.
bool SelectionFullyRegistered(const Context& ctx);

// Drops a selection whose endpoint segments now hold other text than when they were chosen. An endpoint in skipped
// content is checked once it is registered again.
void DropSelectionIfTextChanged(Context& ctx);

// Clears the selection.
void ClearSelection(Context& ctx);

// Byte offset in `s` of the character boundary nearest to `localX` pixels from the segment's left edge. Never inside
// a UTF-8 character. Needs the segment's font.
int HitTestCharOffset(const Segment& s, float localX);

// True when the persisted selection endpoints lie inside the document (both in
// [0, DocSegmentCount)). Pure — gates the overlay draw in End().
bool SelectionEndpointsInRange(const Context& ctx);

// Mutate `ctx` to select every byte across all `segCount` segments of the document. No-op when
// `segCount <= 0`. Pure (no ImGui) — shared by the Ctrl+A and context-menu
// "Select all" paths so they stay byte-identical.
void SelectAllSegments(Context& ctx, int segCount);

} // namespace detail
} // namespace SelectableText

#endif // SMATCHET_SELECTABLE_TEXT_RUN_DETAIL_H
