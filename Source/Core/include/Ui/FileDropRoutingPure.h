// FileDropRoutingPure.h — the pure half of the OS file-drop seam (Ui/SmatchetFileDrop.h).
//
// Plan input-ux-w3-attachments-drop-paste, contract 15 (audit findings #54 / #137). A host posts a
// drop (paths plus the drop point in main-viewport client coordinates). The drop waits one frame:
// during that frame's draw each drop zone asks whether it may claim the point, and the first zone
// that may claims every path. A drop no zone claimed is handed back at the end of the frame for the
// fallback (today's Plan Docs routing). A file held over the window (native drag-hover, S6b) is a
// point too: the first zone that may claim it draws the hover outline.
//
// ImGui-free and header-light on purpose: the bucket-A test (tests/Core/FileDropRoutingPure.test.cpp)
// links only FileDropRoutingPure.cpp. The ImGui half — the hit test against the topmost window and
// the modal block — lives in SmatchetFileDrop.cpp and feeds this file plain booleans.
//
// Not thread-safe: every call is made on the UI thread (the GLFW drop callback and the OLE drop
// target both run inside the host's message pump, on that thread).

#pragma once

#include <cstddef>
#include <deque>
#include <string>
#include <vector>

namespace smatchet {
namespace ui {
namespace filedrop {

/// A zone's rectangle in main-viewport client coordinates (the space of `io.MousePos`).
struct DropRect {
    float MinX = 0.0f;
    float MinY = 0.0f;
    float MaxX = 0.0f;
    float MaxY = 0.0f;
};

/// Half-open containment, as `ImRect::Contains`: min edges inside, max edges outside. An empty or
/// inverted rect contains nothing, and a NaN coordinate is never inside.
bool RectContains(const DropRect& rect, float x, float y);

/// Whether a zone may take a drop (or outline a hover) at (x, y): the point is inside its rect, the
/// zone's window is the topmost window at that point (same root window as the one ImGui would
/// hover there), and no modal above the zone's window blocks it.
bool ZoneMayClaim(const DropRect& rect, float x, float y, bool zoneWindowIsTopAtPoint, bool blockedByModal);

/// Drops held while no frame has run yet. A host that posts more (no frame for a long time) loses
/// the newest, and `PostDrop` says so.
constexpr std::size_t kMaxQueuedDrops = 16;

/// The per-frame state machine. One instance lives behind the seam in SmatchetFileDrop.cpp; tests
/// drive their own.
class FileDropRouter {
  public:
    /// Queue a drop. False when the queue is full (the drop is not kept) or the batch is empty.
    /// A drop also ends any hover, so no outline outlives the gesture.
    bool PostDrop(std::vector<std::string> paths, float x, float y);
    void PostDragOver(float x, float y);
    void PostDragLeave();

    /// Start of a frame: the oldest queued drop becomes this frame's drop. Any drop still held from
    /// the previous frame (EndFrame not called) is moved back to the unclaimed hand-off first, so a
    /// frame that returned early never loses paths.
    void BeginFrame();

    /// Nothing for a zone to do this frame: no drop and no hover. The zone fast path.
    bool Idle() const { return !frameDropLive_ && !hoverActive_; }

    bool HasFrameDrop() const { return frameDropLive_; }
    float DropX() const { return frameDrop_.X; }
    float DropY() const { return frameDrop_.Y; }

    bool HoverActive() const { return hoverActive_; }
    float HoverX() const { return hoverX_; }
    float HoverY() const { return hoverY_; }

    /// A zone asks for this frame's drop. First claimant wins: true (and `outPaths` filled) only for
    /// the first zone with `mayClaim` set while the drop is unclaimed.
    bool TryClaim(bool mayClaim, std::vector<std::string>& outPaths);

    /// A zone asks to outline the hover point. Only the first zone that may claim it in a frame
    /// draws, so overlapping zones never show two outlines.
    bool TryTakeHoverOutline(bool mayClaim);

    /// End of a frame: the paths of a drop no zone claimed, for the fallback. Empty otherwise.
    std::vector<std::string> EndFrameTakeUnclaimed();

    std::size_t QueuedDropCount() const { return queue_.size(); }

  private:
    struct Drop {
        std::vector<std::string> Paths;
        float X = 0.0f;
        float Y = 0.0f;
    };
    std::deque<Drop> queue_;
    Drop frameDrop_;
    bool frameDropLive_ = false; // a drop is offered to this frame's zones and not yet claimed
    std::vector<std::string> carriedUnclaimed_;
    bool hoverActive_ = false;
    float hoverX_ = 0.0f;
    float hoverY_ = 0.0f;
    bool hoverOutlineTaken_ = false;
};

} // namespace filedrop
} // namespace ui
} // namespace smatchet
