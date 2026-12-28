#include "SmatchetGridSaveToast.h"

#include "SmatchetGridUiSupport.h" // UndoGridEntryById
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"

#include <functional>
#include <map>
#include <string>
#include <utility>

namespace {

constexpr int kSavedToastMs = 6000;

void RememberToastOf(UiDrawSession& d, std::uint64_t entryId, std::uint64_t toastUndoId) {
    const std::map<std::uint64_t, GridUndoContext>::iterator ctx = d.gridUndoContext.find(entryId);
    if (ctx != d.gridUndoContext.end()) {
        ctx->second.ToastUndoId = toastUndoId;
    }
}

std::function<void()> UndoOf(AppController& app, UiDrawSession& d, std::uint64_t entryId) {
    UiDrawSession* session = &d;
    AppController* controller = &app;
    return [session, controller, entryId]() { UndoGridEntryById(*controller, *session, entryId); };
}

// What the toast says for a run: how many edits, and which of them its Undo takes back when that is not all of them.
// `withBulk`: the last step also made a bulk edit, which the run does not count, so no number is given for it.
std::string SavedRunMessage(const smatchet::grid::SavedToastRun& run, const PendingFieldEdit& last, bool withBulk) {
    if (run.Edits <= 1) {
        return SmatchetLocalization::T("toast.field_update_saved", "Field update saved to Tracker.");
    }
    std::string message =
        SmatchetLocalization::Format("grid.saved_run.count", "%d field updates saved to Tracker.", run.Edits);
    if (run.LastStep == run.Edits) {
        return message;
    }
    message += "\n";
    if (withBulk) {
        message += SmatchetLocalization::T("grid.saved_run.undo_together",
                                           "Undo takes back everything the last action changed.");
    } else if (run.LastStep > 1) {
        message += SmatchetLocalization::Format("grid.saved_run.undo_step",
                                                "Undo takes back the last %d, made together.", run.LastStep);
    } else {
        const std::string& field = last.Field->Name.empty() ? last.Field->Id : last.Field->Name;
        message += SmatchetLocalization::Format("grid.saved_run.undo_last", "Undo takes back the last one: %s, %s.",
                                                last.IssueId.c_str(), field.c_str());
    }
    return message;
}

} // namespace

void PushUndoToast(AppController& app, UiDrawSession& d, std::uint64_t entryId, const std::string& title,
                   const std::string& message, bool opensCenter, ToastType type, int durationMs,
                   ToastRowAction rowAction) {
    RememberToastOf(d, entryId,
                    SmatchetToastManager::Instance().PushUndoable(title, message, durationMs, UndoOf(app, d, entryId),
                                                                  std::function<void()>(), opensCenter, type,
                                                                  std::move(rowAction)));
}

void PushSavedToast(AppController& app, UiDrawSession& d, const PendingFieldEdit& edit, bool bulkRow) {
    if (bulkRow) {
        return;
    }
    SmatchetToastManager& toasts = SmatchetToastManager::Instance();
    if (edit.IsUndo) {
        toasts.Push(SmatchetLocalization::T("grid.undo.done_title", "Undone"),
                    SmatchetLocalization::T("grid.undo.done_message", "The previous value was restored."),
                    ToastType::Success);
        return;
    }
    const bool undoable = edit.UndoEntryId != 0 && d.gridUndo.Contains(edit.UndoEntryId);
    if (edit.IsRedo) {
        const std::string title = SmatchetLocalization::T("grid.redo.done_title", "Redone");
        const std::string message = SmatchetLocalization::T("grid.redo.done_message", "The change was applied again.");
        if (undoable) {
            PushUndoToast(app, d, edit.UndoEntryId, title, message, false, ToastType::Success, kSavedToastMs,
                          ToastRowAction());
        } else {
            toasts.Push(title, message, ToastType::Success);
        }
        return;
    }
    const std::string title = SmatchetLocalization::T("toast.success", "Success");
    if (!undoable) {
        toasts.Push(title, SmatchetLocalization::T("toast.field_update_saved", "Field update saved to Tracker."),
                    ToastType::Success);
        return;
    }
    const std::uint64_t shown = d.savedToastRun.ToastUndoId;
    smatchet::grid::SavedToastRun run = smatchet::grid::NextSavedToastRun(d.savedToastRun, toasts.IsUndoLive(shown),
                                                                          d.gridUndo.GroupOf(edit.UndoEntryId));
    const std::string message = SavedRunMessage(run, edit, d.gridUndo.StepHasBulk(edit.UndoEntryId));
    run.ToastUndoId =
        run.Edits > 1 ? toasts.ReplaceUndoable(shown, title, message, kSavedToastMs, UndoOf(app, d, edit.UndoEntryId))
                      : toasts.PushUndoable(title, message, kSavedToastMs, UndoOf(app, d, edit.UndoEntryId),
                                            std::function<void()>());
    d.savedToastRun = run;
    RememberToastOf(d, edit.UndoEntryId, run.ToastUndoId);
}

void SettleTakenEntryToast(UiDrawSession& d, std::uint64_t toastUndoId) {
    if (toastUndoId != 0 && toastUndoId == d.savedToastRun.ToastUndoId && d.savedToastRun.Edits > 1) {
        SmatchetToastManager::Instance().DismissUndoable(toastUndoId);
        return;
    }
    SmatchetToastManager::Instance().CommitUndo(toastUndoId);
}
