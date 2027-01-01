#pragma once

// GroupReloadMarks: which user groups of the User Info window must be read from the tracker again although their
// members are on screen, and whether the running read was cut short by a close.

#include <set>
#include <string>

namespace smatchet {
namespace ui {

/// UI thread only. One read runs at a time.
class GroupReloadMarks {
  public:
    /// The user pressed Reload or Retry: the next read asks the tracker, not the names the pane already knows.
    void Ask(const std::string& group) { asked_.insert(group); }
    bool IsAsked(const std::string& group) const { return asked_.count(group) != 0; }
    void Forget(const std::string& group) { asked_.erase(group); }

    /// A read of `group` starts; true when it must ask the tracker.
    bool Begin(const std::string& group) {
        running_ = group;
        return asked_.erase(group) != 0;
    }
    void Finish() { running_.clear(); }

    /// The window closed: the answer of a running read is dropped, so its group is asked for again. The old names stay
    /// on screen until then, and without this mark they would pass for the reloaded ones.
    void CutShort() {
        if (!running_.empty()) {
            asked_.insert(running_);
            running_.clear();
        }
    }

    /// The window shows another user.
    void Clear() {
        asked_.clear();
        running_.clear();
    }

  private:
    std::set<std::string> asked_;
    std::string running_; ///< group of the read whose answer will be used, empty when there is none
};

} // namespace ui
} // namespace smatchet
