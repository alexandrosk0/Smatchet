// FileDropRoutingPure.cpp — see Ui/FileDropRoutingPure.h. ImGui-free; no logging (the seam logs).

#include "FileDropRoutingPure.h"

#include <utility>

namespace smatchet {
namespace ui {
namespace filedrop {

bool RectContains(const DropRect& rect, float x, float y) {
    // Written as positive comparisons so a NaN coordinate or a NaN edge fails every one of them.
    return x >= rect.MinX && x < rect.MaxX && y >= rect.MinY && y < rect.MaxY;
}

bool ZoneMayClaim(const DropRect& rect, float x, float y, bool zoneWindowIsTopAtPoint, bool blockedByModal) {
    if (blockedByModal || !zoneWindowIsTopAtPoint) {
        return false;
    }
    return RectContains(rect, x, y);
}

bool FileDropRouter::PostDrop(std::vector<std::string> paths, float x, float y) {
    hoverActive_ = false; // the gesture is over, whatever happens to the batch
    if (paths.empty() || queue_.size() >= kMaxQueuedDrops) {
        return false;
    }
    Drop drop;
    drop.Paths = std::move(paths);
    drop.X = x;
    drop.Y = y;
    queue_.push_back(std::move(drop));
    return true;
}

void FileDropRouter::PostDragOver(float x, float y) {
    hoverActive_ = true;
    hoverX_ = x;
    hoverY_ = y;
}

void FileDropRouter::PostDragLeave() { hoverActive_ = false; }

void FileDropRouter::BeginFrame() {
    if (frameDropLive_) {
        // The last frame ended without EndFrameTakeUnclaimed: keep its drop for the fallback.
        for (std::string& p : frameDrop_.Paths) {
            carriedUnclaimed_.push_back(std::move(p));
        }
    }
    frameDrop_ = Drop();
    frameDropLive_ = false;
    hoverOutlineTaken_ = false;
    if (!queue_.empty()) {
        frameDrop_ = std::move(queue_.front());
        queue_.pop_front();
        frameDropLive_ = true;
    }
}

bool FileDropRouter::TryClaim(bool mayClaim, std::vector<std::string>& outPaths) {
    if (!mayClaim || !frameDropLive_) {
        return false;
    }
    outPaths = std::move(frameDrop_.Paths);
    frameDrop_ = Drop();
    frameDropLive_ = false;
    return true;
}

bool FileDropRouter::TryTakeHoverOutline(bool mayClaim) {
    if (!mayClaim || !hoverActive_ || hoverOutlineTaken_) {
        return false;
    }
    hoverOutlineTaken_ = true;
    return true;
}

std::vector<std::string> FileDropRouter::EndFrameTakeUnclaimed() {
    std::vector<std::string> out = std::move(carriedUnclaimed_);
    carriedUnclaimed_.clear();
    if (frameDropLive_) {
        for (std::string& p : frameDrop_.Paths) {
            out.push_back(std::move(p));
        }
        frameDrop_ = Drop();
        frameDropLive_ = false;
    }
    return out;
}

} // namespace filedrop
} // namespace ui
} // namespace smatchet
