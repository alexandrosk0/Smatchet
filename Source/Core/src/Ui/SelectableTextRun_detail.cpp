// SelectableTextRun pure-geometry / selection-math helpers — see
// SelectableTextRun_detail.h for the contract.

#include "SelectableTextRun_detail.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <string>
#include <utility>

namespace SelectableText {
namespace detail {

BoundingBox ComputeBoundingBox(const std::vector<Segment>& segments) {
    BoundingBox bb;
    bb.min = segments[0].pos;
    bb.max = ImVec2(bb.min.x + segments[0].totalWidth, bb.min.y + segments[0].lineH);
    for (std::size_t i = 1; i < segments.size(); ++i) {
        const Segment& s = segments[i];
        if (s.pos.x < bb.min.x) {
            bb.min.x = s.pos.x;
        }
        if (s.pos.y < bb.min.y) {
            bb.min.y = s.pos.y;
        }
        const float rx = s.pos.x + s.totalWidth;
        const float ry = s.pos.y + s.lineH;
        if (rx > bb.max.x) {
            bb.max.x = rx;
        }
        if (ry > bb.max.y) {
            bb.max.y = ry;
        }
    }
    return bb;
}

bool PointInSegment(const Segment& s, float x, float y) {
    const bool yIn = (y >= s.pos.y && y <= s.pos.y + s.lineH);
    const bool xIn = (x >= s.pos.x && x <= s.pos.x + s.totalWidth);
    return yIn && xIn;
}

int HitTestSegmentIndex(const std::vector<Segment>& segments, float x, float y) {
    for (int i = 0; i < static_cast<int>(segments.size()); ++i) {
        if (PointInSegment(segments[i], x, y)) {
            return i;
        }
    }
    return -1;
}

SegmentSpan ComputeSegmentSpan(int i, int aSeg, int aChar, int bSeg, int bChar, int segLen) {
    SegmentSpan span;
    span.from = (i == aSeg) ? aChar : 0;
    span.to = (i == bSeg) ? bChar : segLen;
    if (span.from > span.to) {
        std::swap(span.from, span.to);
    }
    // Clamp both endpoints fully into [0, segLen] so the helper honors its
    // header contract even for unordered/out-of-range inputs (CR #736).
    if (span.from < 0) {
        span.from = 0;
    }
    if (span.from > segLen) {
        span.from = segLen;
    }
    if (span.to < 0) {
        span.to = 0;
    }
    if (span.to > segLen) {
        span.to = segLen;
    }
    return span;
}

int DocSegmentCount(const Context& ctx) {
    const int registered = ctx.segments.empty() ? 0 : ctx.segments.back().docOrder + 1;
    return (std::max)(ctx.nextDocOrder, registered);
}

std::size_t LowerBoundSegment(const std::vector<Segment>& segments, int docOrder) {
    const auto it = std::lower_bound(segments.begin(), segments.end(), docOrder,
                                     [](const Segment& s, int order) { return s.docOrder < order; });
    return static_cast<std::size_t>(it - segments.begin());
}

const Segment* FindSegment(const std::vector<Segment>& segments, int docOrder) {
    const std::size_t i = LowerBoundSegment(segments, docOrder);
    return i < segments.size() && segments[i].docOrder == docOrder ? &segments[i] : nullptr;
}

bool SelectionFullyRegistered(const Context& ctx) {
    const int first = (std::min)(ctx.selStartSeg, ctx.selEndSeg);
    const int last = (std::max)(ctx.selStartSeg, ctx.selEndSeg);
    const std::size_t from = LowerBoundSegment(ctx.segments, first);
    const std::size_t to = LowerBoundSegment(ctx.segments, last);
    // docOrder values are unique and ascending, so no segment is missing when the count matches.
    return to < ctx.segments.size() && ctx.segments[to].docOrder == last && from < ctx.segments.size() &&
           ctx.segments[from].docOrder == first && to - from == static_cast<std::size_t>(last - first);
}

void ClearSelection(Context& ctx) {
    ctx.hasSelection = false;
    ctx.selStartSeg = -1;
    ctx.selEndSeg = -1;
    ctx.dragging = false;
    ctx.copyPending = false;
}

void DropSelectionIfTextChanged(Context& ctx) {
    if (!ctx.hasSelection) {
        return;
    }
    // A streamed answer makes the last word longer, which leaves the selected part as it was.
    const auto unchanged = [&ctx](int docOrder, const std::string& chosen) {
        const Segment* s = FindSegment(ctx.segments, docOrder);
        return s == nullptr || s->textOwned.compare(0, chosen.size(), chosen) == 0;
    };
    if (!unchanged(ctx.selStartSeg, ctx.selStartText) || !unchanged(ctx.selEndSeg, ctx.selEndText)) {
        ClearSelection(ctx);
    }
}

bool SelectionEndpointsInRange(const Context& ctx) {
    const int segCount = DocSegmentCount(ctx);
    return ctx.hasSelection && ctx.selStartSeg >= 0 && ctx.selStartSeg < segCount && ctx.selEndSeg >= 0 &&
           ctx.selEndSeg < segCount;
}

void SelectAllSegments(Context& ctx, int segCount) {
    if (segCount <= 0) {
        return;
    }
    ctx.hasSelection = true;
    ctx.selStartSeg = 0;
    ctx.selStartChar = 0;
    ctx.selEndSeg = segCount - 1;
    const Segment* first = FindSegment(ctx.segments, 0);
    const Segment* last = FindSegment(ctx.segments, segCount - 1);
    // The length of a skipped last segment is not known here; ComputeSegmentSpan clamps to it.
    ctx.selEndChar = last != nullptr ? static_cast<int>(last->textOwned.size()) : (std::numeric_limits<int>::max)();
    ctx.selStartText = first != nullptr ? first->textOwned : std::string();
    ctx.selEndText = last != nullptr ? last->textOwned : std::string();
}

} // namespace detail
} // namespace SelectableText
