#pragma once

// ConflictResolveRun: the one conflict resolution a worker is writing (#2984), from the pick in the resolver until its
// answer is shown. It decides where the answer belongs, because the resolver can be closed, or opened on another edit,
// in the meantime.

#include "Ui/BusyToken.h"

#include <cstdint>
#include <string>
#include <utility>

namespace smatchet {
namespace ui {

/// UI thread only.
class ConflictResolveRun {
  public:
    struct Pick {
        std::int64_t DbId = 0;           ///< the edit the user resolved
        bool CaretBackOnRefusal = false; ///< the pick came from the keyboard, out of the resolved field
        std::string SuccessMsg;
        std::string FailureMsg;
    };

    enum class Place {
        Nowhere,  ///< no answer has come
        Resolver, ///< the open resolver shows this edit: close it, or show the refusal in it
        Panel,    ///< the resolver was closed, or shows another edit, which must stay as it is
    };

    struct Answer {
        Place Where = Place::Nowhere;
        bool Requeued = false;
        Pick Of;
    };

    /// True from a pick until its answer is taken: the resolver accepts no other pick, and keeps its text.
    bool InProgress() const { return writing_.IsBusy() || answered_; }

    /// Begins a run. The callback that reports the answer holds the token: one that is never called ends the run.
    /// Null when a run is in progress; nothing changes then.
    BusyToken::Held Start(Pick pick) {
        if (InProgress()) {
            return BusyToken::Held();
        }
        pick_ = std::move(pick);
        return writing_.Begin();
    }

    void SetAnswer(bool requeued) {
        writing_.End(); // now, not when the worker drops its copy of the callback
        requeued_ = requeued;
        answered_ = true;
    }

    /// Hands the answer over, once. `resolverDrawn`: called from inside the open resolver, which shows `shownDbId`.
    Answer TakeAnswer(bool resolverDrawn, std::int64_t shownDbId) {
        Answer out;
        if (!answered_) {
            return out;
        }
        answered_ = false;
        out.Where = resolverDrawn && shownDbId == pick_.DbId ? Place::Resolver : Place::Panel;
        out.Requeued = requeued_;
        out.Of = std::move(pick_);
        pick_ = Pick();
        return out;
    }

  private:
    BusyToken writing_;
    Pick pick_;
    bool answered_ = false;
    bool requeued_ = false;
};

/// What the panel says about an answer that came after the resolver was closed. `shown` is its text so far: when the
/// close said that the typed text was dropped (`droppedNote`), a refusal must not hide that.
inline std::string PanelAnswerText(bool requeued, const std::string& successMsg, const std::string& refusal,
                                   const std::string& shown, const std::string& droppedNote) {
    if (requeued) {
        return successMsg;
    }
    return !shown.empty() && shown == droppedNote ? refusal + " " + droppedNote : refusal;
}

/// "This text is too long to keep, press Cancel again": which text was warned about. It lives in the resolver's one
/// message line, so whatever writes that line must call `Forget`: a warning nobody can see must not let a Cancel drop
/// the text. UI thread only.
class ConflictCancelWarning {
  public:
    void Warn(const std::string& text) { text_ = text; }
    void Forget() { text_.clear(); }
    bool Shown() const { return !text_.empty(); }
    /// By content, because dictated text reports no edit.
    bool WarnedAbout(const std::string& text) const { return !text.empty() && text_ == text; }

    /// A refused save writes its reason into the line.
    void ShowRefusal(std::string& line, const std::string& reason) {
        Forget();
        line = reason;
    }

  private:
    std::string text_;
};

} // namespace ui
} // namespace smatchet
