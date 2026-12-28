#include "Ui/SmatchetQueuedRowDiscardUi.h"

#include "SmatchetLocalization.h"
#include "SmatchetToast.h"

#include <cstdint>
#include <string>
#include <utility>

namespace smatchet {
namespace ui {

namespace {

constexpr int kUndoToastMs = 8000;
constexpr int kProblemToastMs = 8000;

void WarnNotDiscarded(std::size_t count) {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("offline.discard.kept_title", "Not discarded"),
        SmatchetLocalization::Format("offline.discard.kept_body",
                                     "%d queued change(s) could not be discarded and are still queued.",
                                     static_cast<int>(count)),
        ToastType::Warning, kProblemToastMs);
}

void ReportUndo(const smatchet::sync::QueuedRowUndoResult& result) {
    if (result.Gone > 0) {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("offline.discard.undo_partial_title", "Not everything came back"),
            SmatchetLocalization::Format("offline.discard.gone_body",
                                         "%d change(s) had already left the queue: sent, or moved to the failed rows.",
                                         static_cast<int>(result.Gone)),
            ToastType::Warning, kProblemToastMs);
    }
    if (result.Failed > 0) {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("offline.discard.undo_partial_title", "Not everything came back"),
            SmatchetLocalization::Format("offline.discard.undo_failed_body",
                                         "%d change(s) could not be put back. They are in the failed rows; retry them "
                                         "there.",
                                         static_cast<int>(result.Failed)),
            ToastType::Error, kProblemToastMs);
    }
}

void WarnStillQueued(std::size_t count) {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("offline.discard.kept_title", "Not discarded"),
        SmatchetLocalization::Format("offline.discard.still_queued",
                                     "%d edit(s) could not be discarded and are still queued.",
                                     static_cast<int>(count)),
        ToastType::Warning, kProblemToastMs);
}

// 0 when nothing new was discarded: a second click before the rows left the list.
std::uint64_t Discard(smatchet::sync::QueuedRowDiscards* discards,
                      const std::vector<smatchet::sync::QueuedRowRef>& rows) {
    return discards != nullptr && !rows.empty() ? discards->Discard(rows, &WarnNotDiscarded) : 0;
}

void OfferUndo(smatchet::sync::QueuedRowDiscards* discards, std::uint64_t batch, const std::string& title,
               const std::string& body, const std::function<void()>& onDeleted) {
    SmatchetToastManager::Instance().PushUndoable(
        title, body, kUndoToastMs, [discards, batch]() { discards->Undo(batch, &ReportUndo); },
        [discards, batch, onDeleted]() { discards->Commit(batch, &WarnStillQueued, onDeleted); });
}

} // namespace

void DiscardQueuedRowsWithUndo(smatchet::sync::QueuedRowDiscards* discards,
                               const std::vector<smatchet::sync::QueuedRowRef>& rows) {
    const std::uint64_t batch = Discard(discards, rows);
    // Not the rows that an earlier discard still holds. 0 also when every row had to stay queued, which has its own
    // toast.
    const std::size_t count = batch != 0 ? discards->RowsIn(batch) : 0;
    if (count == 0) {
        return;
    }
    OfferUndo(
        discards, batch,
        SmatchetLocalization::Format("offline.discard.done_title", "Discarded %d change(s)", static_cast<int>(count)),
        SmatchetLocalization::T("offline.discard.done_body", "Undo puts them back."), nullptr);
}

void DiscardConflictedEditWithUndo(smatchet::sync::QueuedRowDiscards* discards, std::int64_t id,
                                   std::function<void()> onDeleted) {
    smatchet::sync::QueuedRowRef row;
    row.Queue = SyncQueue::FieldEdits;
    row.Id = id;
    const std::uint64_t batch = Discard(discards, {row});
    if (batch != 0) {
        OfferUndo(discards, batch, SmatchetLocalization::T("offline.conflict.discarded", "Edit discarded"),
                  SmatchetLocalization::T("offline.conflict.discarded_body", "Undo puts it back in the offline queue."),
                  onDeleted);
    }
}

} // namespace ui
} // namespace smatchet
