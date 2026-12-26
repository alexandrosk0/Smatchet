#pragma once

/// The run of saved grid edits that one "saved" toast stands for. While the toast is up, the next saved edit updates it
/// instead of adding another; its Undo always takes back the last step. No ImGui, no toast manager here.

#include <cstdint>

namespace smatchet {
namespace grid {

struct SavedToastRun {
    std::uint64_t ToastUndoId = 0; ///< the toast's undo (SmatchetToastManager); 0 = no toast yet
    int Edits = 0;                 ///< saved edits the toast stands for
    int LastStep = 0;              ///< how many of them its Undo takes back: more than one when one key press made them
    std::uint64_t LastGroup = 0;   ///< the undo-history group of the last edit; 0 = on its own
};

/// The run after one more saved edit. `toastLive`: the run's toast is still up with its Undo; otherwise a new run
/// starts.
inline SavedToastRun NextSavedToastRun(const SavedToastRun& run, bool toastLive, std::uint64_t groupId) {
    SavedToastRun next;
    if (toastLive) {
        next = run;
    }
    const bool sameStep = next.Edits > 0 && groupId != 0 && groupId == next.LastGroup;
    ++next.Edits;
    next.LastStep = sameStep ? next.LastStep + 1 : 1;
    next.LastGroup = groupId;
    return next;
}

} // namespace grid
} // namespace smatchet
