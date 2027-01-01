// Every grid cell commit goes through this pipeline: Source/Core/src/Ui/AGENTS.md § Grid.
#include "SmatchetGridBulkCommit.h"
#include "SmatchetGridSaveToast.h"
#include "SmatchetGridUiSupport.h"

#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "FieldEditPipelineService.h" // FieldEditCommitRequest / FieldEditCommitOutcome (CommitOrQueueFieldEdit)
#include "GridListEdit.h"
#include "KeptFieldEditStore.h"
#include "Logger.h"
#include "MainThreadDispatcher.h"
#include "SmatchetLocalization.h"
#include "SmatchetToast.h"
#include "StringUtil.h"
#include "SmatchetUiSession.h"
#include "OfflineFieldConflictPolicy.h" // SameFieldValue
#include "TicketFieldEditor.h"
#include "TicketFieldEditorLongTextPure.h" // ValuesToSend
#include "TrackerHttpUtils.h"
#include "Ui/BulkFieldEditPure.h"
#include "Ui/GridPastePure.h" // IsFreeValueField
#include "Ui/KeptEditRows.h"
#include "Ui/PendingActionSubmitAsync.h" // WaitsForSiteText
#include "UiPerfMonitor.h"

#include "imgui.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// Transitional shim: AppController::ApplyFieldEditResult flipped to VoidResult (#21 AppController
// public-API flip). This grid pipeline still branches on bool + an error string for its toast /
// cell-feedback, so adapt the VoidResult back here. Converting these two call sites to consume
// VoidResult directly is a follow-up. The result lands in the pane the edit was made in.
bool ApplyFieldEditResultBool(AppController& app, const PendingFieldEdit& edit, const FieldEditResult& result,
                              std::string& outError) {
    const VoidResult r = app.ApplyFieldEditResult(edit.Target, edit.IssueId, result);
    if (!r.has_value()) {
        outError = r.error();
    }
    return r.has_value();
}

// A single-cell edit raises its own toast; a bulk row stays quiet and reports through its job's summary toast.
// UI thread only: set while a save before suspend applies its results, which reports them in one toast of its own.
bool g_singleEditToastsQuiet = false;

void PushUnlessBulk(bool bulkRow, const std::string& title, const std::string& message, ToastType type) {
    if (!bulkRow && !g_singleEditToastsQuiet) {
        SmatchetToastManager::Instance().Push(title, message, type);
    }
}

// --- Grid undo (docs/plans/shipped/input-ux-w3-grid-spreadsheet.md, slice S3) ---
// Every grid write is recorded in `UiDrawSession::gridUndo` when it is enqueued, the commit result marks the change
// landed or failed, and an undo queues the inverse edit through the same pipeline. That inverse is recorded on the
// redo stack, so Ctrl+Y is the same path run the other way.

using smatchet::grid::undo::CellChange;
using smatchet::grid::undo::Stack;

// The cell's display value as the pane's ticket shows it now. Read after the local apply, it is the value we wrote
// and so the ADR-0016 conflict base of the inverse edit. Empty for a cleared field (or an issue that is gone).
std::string DisplayOf(AppController& app, const PendingActionTarget& target, const std::string& issueId,
                      const std::string& fieldId, bool* found = nullptr) {
    if (found != nullptr) {
        *found = false;
    }
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.TicketsSnapshotForTarget(target);
    if (!tickets) {
        return std::string();
    }
    for (const CachedTicket& ticket : *tickets) {
        if (ticket.id == issueId) {
            if (found != nullptr) {
                *found = true;
            }
            return ticket.GetFieldValue(fieldId);
        }
    }
    return std::string();
}

// The cell an edit targets, scoped by tracker (two panes may show the same issue key on different trackers).
std::string QueuedCellKey(const PendingFieldEdit& e) {
    return CellWriteKey(e.Target.BackendKey, e.IssueId, e.Field->Id);
}

// Forgets the context of every entry that has left the history (taken, emptied by failures or pushed out).
void PruneUndoContext(UiDrawSession& d) {
    for (std::map<std::uint64_t, GridUndoContext>::iterator it = d.gridUndoContext.begin();
         it != d.gridUndoContext.end();) {
        if (d.gridUndo.Contains(it->first)) {
            ++it;
        } else {
            it = d.gridUndoContext.erase(it);
        }
    }
}

// The commit result of one recorded edit: the change landed (saved online or queued offline) or it did not.
void SettleUndoChange(AppController& app, UiDrawSession& d, const PendingFieldEdit& edit, bool landed) {
    if (edit.UndoEntryId == 0) {
        return;
    }
    // The enqueue path has no controller; the first commit result does, and the toast's Undo needs it.
    const std::map<std::uint64_t, GridUndoContext>::iterator ctx = d.gridUndoContext.find(edit.UndoEntryId);
    if (ctx != d.gridUndoContext.end() && ctx->second.App == nullptr) {
        ctx->second.App = &app;
    }
    if (landed) {
        bool found = false;
        const std::string shown = DisplayOf(app, edit.Target, edit.IssueId, edit.Field->Id, &found);
        if (found) {
            d.gridUndo.MarkLanded(edit.UndoEntryId, edit.IssueId, edit.Field->Id, shown);
        } else {
            d.gridUndo.MarkLanded(edit.UndoEntryId, edit.IssueId, edit.Field->Id); // the row left the view
        }
    } else {
        d.gridUndo.MarkFailed(edit.UndoEntryId, edit.IssueId, edit.Field->Id);
    }
    PruneUndoContext(d);
}

// An edit that never reached the tracker (superseded in the queue, discarded, never started): its change is dropped.
void DropUndoChange(UiDrawSession& d, const PendingFieldEdit& edit) {
    if (edit.UndoEntryId != 0) {
        d.gridUndo.MarkFailed(edit.UndoEntryId, edit.IssueId, edit.Field->Id);
        PruneUndoContext(d);
    }
}

// The values that put a cell back: option ids for a choice field, the label strings for labels, the displayed text for
// a free-value field (text, number, duration), which is what its editor wrote.
std::vector<std::string> UndoBeforeValues(const TrackerField& field, const std::string& display) {
    const smatchet::grid::bulk::BulkFieldKind kind = smatchet::grid::bulk::ClassifyBulkField(field);
    if (kind == smatchet::grid::bulk::BulkFieldKind::Unsupported) {
        return std::vector<std::string>{display};
    }
    return smatchet::grid::bulk::BeforeValuesFor(field, kind, display);
}

// A write that empties the cell (Delete, Ctrl+X, a picker's Clear).
bool IsClear(const std::vector<std::string>& values) {
    return std::all_of(values.begin(), values.end(), [](const std::string& value) { return value.empty(); });
}

// Whether an undo can write `before` back over `after`, for a single edit and for each row of a bulk job. A clear is
// recorded only when the old value can be written back. A date is recorded: its stored value is what an undo writes
// back. A field of an Unsupported kind is otherwise recorded only when it is a free value (text, number, duration): a
// user, status or select field whose option list is filled lazily is not, its display name is not the value the
// tracker takes. Nor is a write over a name that two options share: the old value cannot be told from its text.
bool IsRecordableChange(const TrackerField& field, const std::string& before, const std::vector<std::string>& after) {
    // A clear asks CanRestore, the same question the confirm dialog asks, so the two cannot disagree.
    if (IsClear(after) && !before.empty()) {
        return smatchet::grid::paste::CanRestore(field, before);
    }
    if (smatchet::grid::paste::IsAmbiguousChoice(field, before)) {
        return false;
    }
    // A date's stored value is what the editor writes, so it restores like a free value.
    return field.Type == "date" || field.Type == "datetime" ||
           smatchet::grid::bulk::ClassifyBulkField(field) != smatchet::grid::bulk::BulkFieldKind::Unsupported ||
           smatchet::grid::paste::IsFreeValueField(field);
}

// Why a queued edit waits for a change of the settings and not for the tracker; null when it does not.
const char* WaitsForSettingsText(bool heldForAccount, bool heldForSite) {
    if (heldForSite) {
        return smatchet::ui::WaitsForSiteText();
    }
    return heldForAccount ? SmatchetLocalization::T("toast.field_edit_waits_for_key",
                                                    "Not sent: the account of the API key has changed or is not known "
                                                    "yet. It waits in the offline queue.")
                          : nullptr;
}

// The value an undo of `edit` puts back: what the cell held when the edit was committed.
const std::string& ValueBefore(const PendingFieldEdit& edit) {
    return edit.HasReplacedValue ? edit.ReplacedValue : edit.OriginalValue;
}

// Which single edits the history records: a scalar write with a captured base, made in a pane, that is not itself an
// undo, a redo or a bulk row (a bulk job records one entry for all its rows), and that an undo can take back.
bool IsRecordable(const PendingFieldEdit& edit) {
    if (!edit.HasOriginalValue || edit.IsUndo || edit.IsRedo || edit.BulkJobId != 0 || edit.UndoEntryId != 0 ||
        edit.Target.PaneId.empty()) {
        return false;
    }
    return IsRecordableChange(*edit.Field, ValueBefore(edit), edit.Values);
}

// A user's new edit in a pane ends that pane's redo chain.
void EndRedoChains(UiDrawSession& d, const std::vector<PendingFieldEdit>& edits) {
    for (const PendingFieldEdit& edit : edits) {
        if (!edit.IsUndo && !edit.IsRedo && !edit.Target.PaneId.empty()) {
            d.gridUndo.ClearRedo(edit.Target.PaneId);
        }
    }
}

// Pushes the history entry of each recordable edit and stamps its id on the edit.
void RecordUndoEntries(UiDrawSession& d, std::vector<PendingFieldEdit>& edits) {
    for (PendingFieldEdit& edit : edits) {
        if (!IsRecordable(edit)) {
            continue;
        }
        smatchet::grid::undo::Entry entry;
        entry.PaneId = edit.Target.PaneId;
        CellChange change;
        change.IssueId = edit.IssueId;
        change.FieldId = edit.Field->Id;
        change.Before = UndoBeforeValues(*edit.Field, ValueBefore(edit));
        change.After = edit.Values;
        change.BeforeDisplay = ValueBefore(edit);
        entry.Changes.push_back(std::move(change));
        edit.UndoEntryId = d.gridUndo.Push(std::move(entry));
        GridUndoContext context;
        context.Target = edit.Target;
        context.Field = *edit.Field;
        d.gridUndoContext[edit.UndoEntryId] = std::move(context);
    }
    PruneUndoContext(d);
}

// Calls `visit` with every edit that a worker is sending and whose result is not applied yet, and its place in the
// batch (0 for a single edit).
template <class Visit> void ForEachInFlightEdit(const UiDrawSession& d, const Visit& visit) {
    if (d.inFlightBatch) {
        for (std::size_t i = 0; i < d.inFlightBatch->size(); ++i) {
            if (i >= d.inFlightBatchApplied.size() || d.inFlightBatchApplied[i] == 0) {
                visit((*d.inFlightBatch)[i], i);
            }
        }
    } else if (d.hasInFlightEdit) {
        visit(d.inFlightEdit, 0);
    }
}

// A newer edit of the cell that has not landed: the ticket does not show it yet, and the inverse would replace it.
bool HasUnlandedEdit(const UiDrawSession& d, const PendingActionTarget& target, const CellChange& change) {
    const auto sameCell = [&target, &change](const PendingFieldEdit& edit) {
        return edit.Target.BackendKey == target.BackendKey && edit.IssueId == change.IssueId &&
               edit.Field->Id == change.FieldId;
    };
    bool inFlight = false;
    ForEachInFlightEdit(d, [&](const PendingFieldEdit& edit, std::size_t) { inFlight = inFlight || sameCell(edit); });
    return inFlight || std::any_of(d.queuedFieldEdits.begin(), d.queuedFieldEdits.end(), sameCell);
}

// ADR-0016 on the online path: the tracker call itself does not compare the base, so an undo drops every change whose
// cell no longer shows the value we wrote (someone else, or the user, changed it since) and says so, instead of
// overwriting it. The rest of the entry still undoes. A row that has left the pane's result set cannot be compared and
// is kept (the queue's own base check still guards the offline path). A display text a later sync rewrote (trimmed,
// reformatted) reads as a change: it fails safe, with the undo refused rather than wrong.
std::vector<CellChange> FilterUndoConflicts(AppController& app, const UiDrawSession& d, const GridUndoContext& context,
                                            Stack from, std::vector<CellChange> inverse) {
    std::vector<CellChange> kept;
    std::size_t conflicts = 0;
    for (CellChange& change : inverse) {
        bool found = false;
        const std::string shown = DisplayOf(app, context.Target, change.IssueId, change.FieldId, &found);
        if (!HasUnlandedEdit(d, context.Target, change) &&
            (!found || OfflineFieldConflictPolicy::SameFieldValue(shown, change.BeforeDisplay))) {
            kept.push_back(std::move(change));
        } else {
            ++conflicts;
        }
    }
    if (conflicts != 0) {
        SmatchetToastManager::Instance().Push(
            from == Stack::Redo ? SmatchetLocalization::T("grid.redo.conflict_title", "Not redone")
                                : SmatchetLocalization::T("grid.undo.conflict_title", "Not undone"),
            SmatchetLocalization::T("grid.undo.conflict_message",
                                    "The value changed since it was saved, so it was left as it is."),
            ToastType::Warning);
    }
    return kept;
}

// Records what an inverse writes as an entry of the other stack, so it can be taken back in turn: the commit results
// settle it like any entry. Returns its id.
std::uint64_t RecordInverse(AppController& app, UiDrawSession& d, const smatchet::grid::undo::Entry& entry,
                            const GridUndoContext& context, const std::vector<CellChange>& inverse, Stack into) {
    smatchet::grid::undo::Entry record;
    record.PaneId = entry.PaneId;
    record.BulkJobId = entry.BulkJobId;
    record.Changes = inverse;
    const std::uint64_t id = d.gridUndo.Push(std::move(record), into);
    GridUndoContext own = context;
    own.App = &app;
    own.ToastUndoId = 0;
    d.gridUndoContext[id] = std::move(own);
    return id;
}

// The inverse of a taken entry, queued as ordinary edits: one edit for a single cell, one per-row bulk job for a
// bulk entry (each row gets its own Before back). Both go to the entry's own target. Each inverse carries the value we
// wrote as its conflict base, so a field someone else changed meanwhile reports a conflict instead of being
// overwritten. `from` is the stack the entry was taken from: an undo's inverse is a redo's entry, and back.
void RunInverse(AppController& app, UiDrawSession& d, const smatchet::grid::undo::Entry& entry, Stack from) {
    const std::map<std::uint64_t, GridUndoContext>::iterator ctxIt = d.gridUndoContext.find(entry.Id);
    if (ctxIt == d.gridUndoContext.end()) {
        return;
    }
    const GridUndoContext context = ctxIt->second;
    d.gridUndoContext.erase(ctxIt);
    // The entry is spent, so its toast (when still up) loses the Undo button instead of keeping a dead one.
    SettleTakenEntryToast(d, context.ToastUndoId);
    const std::vector<CellChange> inverse =
        FilterUndoConflicts(app, d, context, from, smatchet::grid::undo::Inverse(entry));
    if (inverse.empty()) {
        return;
    }
    const bool redo = from == Stack::Redo;
    const std::uint64_t recordId = RecordInverse(app, d, entry, context, inverse, redo ? Stack::Undo : Stack::Redo);
    if (entry.BulkJobId == 0) {
        std::vector<PendingFieldEdit> edits;
        const SharedTrackerField sharedField(context.Field);
        for (const CellChange& change : inverse) {
            PendingFieldEdit edit;
            edit.IssueId = change.IssueId;
            edit.Field = sharedField;
            edit.Values = change.After;
            edit.OriginalValue = change.BeforeDisplay;
            edit.HasOriginalValue = true;
            edit.Target = context.Target;
            edit.IsUndo = !redo;
            edit.IsRedo = redo;
            edit.UndoEntryId = recordId;
            edits.push_back(std::move(edit));
        }
        EnqueueGridFieldEdits(d, edits, false);
        return;
    }
    std::vector<smatchet::grid::bulk::BulkRowInput> rows;
    for (const CellChange& change : inverse) {
        smatchet::grid::bulk::BulkRowInput row;
        row.IssueId = change.IssueId;
        row.Values = change.After;
        row.ConflictBase = change.BeforeDisplay;
        row.HasConflictBase = true;
        rows.push_back(std::move(row));
    }
    BulkInverseJob job;
    job.Target = context.Target;
    job.EntryId = recordId;
    job.Redo = redo;
    StartBulkFieldEdit(app, d, entry.PaneId, context.Field, rows, false, &job);
}

// Runs a taken entry and every entry of its group (one key press recorded them), newest first. What they write is
// one group on the other stack, so one key press takes it back again.
void RunTaken(AppController& app, UiDrawSession& d, smatchet::grid::undo::Entry entry, Stack from) {
    d.gridUndo.BeginGroup();
    do {
        RunInverse(app, d, entry, from);
    } while (d.gridUndo.TakeMate(entry.GroupId, entry, from));
    d.gridUndo.EndGroup();
    PruneUndoContext(d);
}

} // namespace

// Apply the final commit result on the UI thread. Runs from the
// MainThreadDispatcher::Drain at the top of the next frame, which mutates
// `d` (the singleton UiDrawSession via `g_ui`) safely from the UI thread.
//
// This function is intentionally light — every cost here is what the user
// pays after the HTTP roundtrip has already completed off-thread, so the
// post-back cost is "did the commit succeed?" + cache write + toast.
void smatchet::grid::commit::ApplyCommitResultOnUiThread(AppController& app, UiDrawSession& d,
                                                         const PendingFieldEdit& edit, FieldEditCommitResult result) {
    const std::string editKey = QueuedCellKey(edit);
    std::string applyError;
    // A bulk row reports through its job's one summary toast (FoldBulkRowResult), not one toast per row, and
    // never through the single-edit error banner. Its cell badge still shows the row's own outcome.
    const bool bulkRow = edit.BulkJobId != 0;
    smatchet::grid::bulk::BulkRowState bulkState = smatchet::grid::bulk::BulkRowState::Failed;
    std::string bulkMessage;

    if (result.CommitKind != FieldEditCommitResult::Kind::Failed) {
        EraseSavedLongTextDraft(edit);
    }
    if (result.CommitKind == FieldEditCommitResult::Kind::QueuedOffline) {
        // The worker already persisted the edit to the offline queue (CommitOrQueue); only the
        // optimistic local apply is left.
        // The worker really enqueued it: a bulk row is "queued" even if the optimistic local apply below fails.
        bulkState = smatchet::grid::bulk::BulkRowState::Queued;
        if (!ApplyFieldEditResultBool(app, edit, result.ApplyResult, applyError)) {
            bulkMessage = applyError;
            PushUnlessBulk(bulkRow, SmatchetLocalization::T("toast.apply_error", "Apply Error"),
                           applyError.empty() ? std::string(SmatchetLocalization::T(
                                                    "toast.apply_queued_failed", "Failed to apply queued field edit."))
                                              : applyError,
                           ToastType::Error);
            CellWriteFeedback feedback;
            feedback.State = CellWriteState::Error;
            feedback.Message = applyError;
            feedback.FramesRemaining = 0;
            d.cellFeedbackByKey[editKey] = feedback;
            SettleUndoChange(app, d, edit, false);
        } else {
            SettleUndoChange(app, d, edit, true);
            const char* const waits = WaitsForSettingsText(result.HeldForAccount, result.HeldForSite);
            PushUnlessBulk(bulkRow, SmatchetLocalization::T("toast.queued_offline", "Queued Offline"),
                           waits != nullptr
                               ? waits
                               : SmatchetLocalization::T("toast.field_edit_will_sync",
                                                         "Field edit will sync when Tracker is reachable."),
                           waits != nullptr ? ToastType::Warning : ToastType::Info);
            CellWriteFeedback feedback;
            feedback.State = CellWriteState::Success;
            feedback.Message = "Queued";
            feedback.FramesRemaining = 240;
            d.cellFeedbackByKey[editKey] = feedback;
        }
        if (result.QueuedAfterTransportFailure) {
            // The tracker just failed a live request: probe now so the next edit queues first
            // instead of waiting out another retry window before the regular probe notices.
            app.RequestTrackerProbeNow();
        }
    } else if (result.CommitKind == FieldEditCommitResult::Kind::SavedOnline) {
        const bool applied = ApplyFieldEditResultBool(app, edit, result.ApplyResult, applyError);
        bulkState = smatchet::grid::bulk::BulkRowState::Saved; // the tracker took it, whatever the local apply did
        if (!applied) {
            bulkMessage = applyError;
            PushUnlessBulk(bulkRow, SmatchetLocalization::T("toast.save_error", "Save Error"),
                           applyError.empty() ? std::string(SmatchetLocalization::T(
                                                    "toast.apply_saved_failed", "Failed to apply saved field update."))
                                              : applyError,
                           ToastType::Error);
            CellWriteFeedback feedback;
            feedback.State = CellWriteState::Error;
            feedback.Message = applyError;
            feedback.FramesRemaining = 0;
            d.cellFeedbackByKey[editKey] = feedback;
            SettleUndoChange(app, d, edit, false);
        } else {
            SettleUndoChange(app, d, edit, true);
            PushSavedToast(app, d, edit, bulkRow);
            CellWriteFeedback feedback;
            feedback.State = CellWriteState::Success;
            feedback.Message = "Saved";
            feedback.FramesRemaining = 180;
            d.cellFeedbackByKey[editKey] = feedback;
        }
    } else {
        const std::string failText = result.Error.empty()
                                         ? std::string(SmatchetLocalization::T("toast.save_field_failed",
                                                                               "Failed to save Tracker field update."))
                                         : result.Error;
        bulkMessage = failText;
        if (result.Unconfirmed) {
            bulkState = smatchet::grid::bulk::BulkRowState::Unconfirmed;
        }
        if (!bulkRow) {
            d.gridEditError = failText;
            d.gridEditSuccess.clear();
        }
        CellWriteFeedback feedback;
        feedback.State = CellWriteState::Error;
        feedback.Message = failText;
        feedback.FramesRemaining = 0;
        // The value the user typed, so reopening the cell puts it back in the editor with the message (#31).
        feedback.RejectedValue = bulkRow || edit.Values.empty() ? std::string() : edit.Values.front();
        KeepUnsavedLongTextEdit(edit); // the long-text editor reads the draft instead
        d.cellFeedbackByKey[editKey] = feedback;
        SettleUndoChange(app, d, edit, false);
    }

    if (bulkRow) {
        const auto job = d.bulkFieldEditJobs.find(edit.BulkJobId);
        if (job != d.bulkFieldEditJobs.end()) {
            job->second.HeldForAccount = job->second.HeldForAccount || result.HeldForAccount;
            job->second.HeldForSite = job->second.HeldForSite || result.HeldForSite;
        }
        FoldBulkRowResult(d, edit.BulkJobId, edit.IssueId, bulkState, bulkMessage);
    }
}

FieldEditCommitResult smatchet::grid::commit::ToCommitResult(FieldEditCommitOutcome&& o) {
    FieldEditCommitResult result;
    switch (o.Kind) {
    case FieldEditCommitKind::SavedOnline:
        result.CommitKind = FieldEditCommitResult::Kind::SavedOnline;
        break;
    case FieldEditCommitKind::QueuedOffline:
        result.CommitKind = FieldEditCommitResult::Kind::QueuedOffline;
        break;
    case FieldEditCommitKind::Failed:
        result.CommitKind = FieldEditCommitResult::Kind::Failed;
        break;
    }
    result.Ok = o.Kind != FieldEditCommitKind::Failed;
    result.Unconfirmed = o.Unconfirmed;
    result.Error = std::move(o.Error);
    result.ApplyResult = std::move(o.Apply);
    result.QueuedAfterTransportFailure = o.QueuedAfterTransportFailure;
    result.QueueId = o.QueueId;
    result.HeldForAccount = o.HeldForAccount;
    result.HeldForSite = o.HeldForSite;
    return result;
}

void smatchet::grid::commit::SetSavingBadge(UiDrawSession& d, const PendingFieldEdit& edit) {
    CellWriteFeedback feedback;
    feedback.State = CellWriteState::Saving;
    feedback.Message = "Saving to Tracker...";
    feedback.FramesRemaining = 0;
    d.cellFeedbackByKey[QueuedCellKey(edit)] = feedback;
}

// A write that failed for good: the badge stays until the cell is edited again.
static void SetErrorBadge(UiDrawSession& d, const PendingFieldEdit& edit, const std::string& message) {
    CellWriteFeedback failed;
    failed.State = CellWriteState::Error;
    failed.Message = message;
    failed.FramesRemaining = 0;
    d.cellFeedbackByKey[QueuedCellKey(edit)] = failed;
}

bool smatchet::grid::commit::LaunchCommitWorker(AppController& app, UiDrawSession& d, std::function<void()> body) {
    const std::shared_ptr<std::atomic<bool>> started = std::make_shared<std::atomic<bool>>(false);
    d.hasInFlightEdit = true;
    d.inFlightCommitStarted = started;
    try {
        smatchet::grid::commit::ThrowIfFailingForTest(smatchet::grid::commit::CommitStep::StartWorker);
        app.LaunchBackgroundTask([started, body]() {
            started->store(true); // from here the commit sends or queues its edits itself (#2448)
            body();
        });
        return true;
    } catch (const std::exception& ex) {
        // No worker will post back, so the gate opens here (otherwise every later edit waits behind it forever). The
        // edits are reported, not silently queued again: a retry would spin every frame while threads are scarce.
        LOG_ERROR("GridFieldEdit: could not start the commit worker: %s", ex.what());
        d.hasInFlightEdit = false;
        d.inFlightCommitStarted.reset(); // reported as not saved: a quit must not queue them after all
        return false;
    }
}

void smatchet::grid::commit::SettleCommitted(AppController& app, KeptEditRows& rows, std::size_t i,
                                             const FieldEditCommitResult& result) {
    if (result.CommitKind == FieldEditCommitResult::Kind::QueuedOffline && result.QueueId != 0) {
        rows.Settle(i, [&](std::int64_t ticket) { KeptFieldEditStore(app).TakePlaceOfQueued(ticket, result.QueueId); });
    } else if (result.CommitKind != FieldEditCommitResult::Kind::Failed) {
        rows.Settle(i, [&app](std::int64_t ticket) { KeptFieldEditStore(app).Settle(ticket); });
    }
}

// Runs `settle` on a worker, as it writes SQLite. A row that is left when no worker can be made stays held; at the next
// start it is a queued edit, sent again or found to have arrived.
static void SettleOnWorker(AppController& app, std::function<void()> settle) {
    try {
        app.LaunchBackgroundTask(std::move(settle));
    } catch (const std::exception& ex) {
        LOG_WARN("GridFieldEdit: a kept edit's queue row could not be removed: %s", ex.what());
    }
}

void smatchet::grid::commit::SettleShownFailure(AppController& app, const std::shared_ptr<KeptEditRows>& rows,
                                                std::size_t i, const FieldEditCommitResult& result) {
    if (result.CommitKind == FieldEditCommitResult::Kind::Failed && rows->Used()) {
        SettleOnWorker(app, [&app, rows, i]() {
            rows->Settle(i, [&app](std::int64_t ticket) { KeptFieldEditStore(app).Settle(ticket); });
        });
    }
}

void smatchet::grid::commit::ReportCommitNotStarted(UiDrawSession& d, const PendingFieldEdit& edit) {
    DropUndoChange(d, edit);
    KeepUnsavedLongTextEdit(edit);
    d.gridEditSuccess.clear();
    d.gridEditError = "Could not start saving this edit; it was not saved. Edit the cell again to retry.";
    SetErrorBadge(d, edit, d.gridEditError);
    if (edit.BulkJobId != 0) {
        FoldBulkRowResult(d, edit.BulkJobId, edit.IssueId, smatchet::grid::bulk::BulkRowState::Failed, d.gridEditError);
    }
}

void smatchet::grid::commit::ReportApplyThrew(UiDrawSession& d, const PendingFieldEdit& edit,
                                              const FieldEditCommitResult& result) {
    using smatchet::grid::bulk::BulkRowState;
    DropUndoChange(d, edit);
    SetErrorBadge(d, edit, kFieldEditThrewMessage);
    BulkRowState state = result.Unconfirmed ? BulkRowState::Unconfirmed : BulkRowState::Failed;
    if (result.CommitKind == FieldEditCommitResult::Kind::SavedOnline) {
        state = BulkRowState::Saved; // the tracker took it, whatever became of the local copy
    } else if (result.CommitKind == FieldEditCommitResult::Kind::QueuedOffline) {
        state = BulkRowState::Queued;
    }
    if (edit.BulkJobId != 0) {
        FoldBulkRowResult(d, edit.BulkJobId, edit.IssueId, state, kFieldEditThrewMessage);
    }
}

namespace {

// Worker half of the commit: CommitOrQueue decides queue-first (tracker offline at dispatch) or
// network-first with a queue fallback, and persists a queued edit here, off the UI thread. A throw is
// reported as a failed commit so the caller still posts a result back.
FieldEditCommitResult CommitOnWorker(AppController& app, const PendingFieldEdit& edit,
                                     const FieldEditCommitRequest& req) {
    try {
        return smatchet::grid::commit::ToCommitResult(app.CommitOrQueueFieldEdit(req));
    } catch (const std::exception& ex) {
        LOG_ERROR("GridFieldEdit: commit worker threw issue=%s field=%s: %s", edit.IssueId.c_str(),
                  edit.Field->Id.c_str(), ex.what());
    } catch (...) {
        LOG_ERROR("GridFieldEdit: commit worker threw a non-std exception issue=%s field=%s", edit.IssueId.c_str(),
                  edit.Field->Id.c_str());
    }
    FieldEditCommitResult result;
    result.Error = kFieldEditThrewMessage;
    return result;
}

// Worker body — runs OFF the UI thread and posts exactly one completion lambda back via
// MainThreadDispatcher::PostCompletionToMainThread, which a droppable-task overflow never evicts. CommitOnWorker
// contains any exception from the commit, so the post (and with it the UI-thread in-flight gate
// release) is reached on every path.
//
// Captures own value copies of all fields needed; AppController& is the
// only reference and remains valid for the lifetime of the app (workers
// are joined before destruction via BackgroundTaskPool::JoinAll).
void RunCommitWorker(AppController& app, UiDrawSession& d, const PendingFieldEdit& edit,
                     const FieldEditCommitRequest& req,
                     const std::shared_ptr<smatchet::grid::commit::KeptEditRows>& kept) {
    FieldEditCommitResult result = CommitOnWorker(app, edit, req);
    smatchet::grid::commit::SettleCommitted(app, *kept, 0, result);

    // Hand the result back to the UI thread as a completion: it releases the pump's in-flight gate,
    // so a queue full of other posts must not evict it. The dispatcher's BeginShutdown-aware post is
    // safe even if the app is mid-teardown.
    app.mainThreadDispatcher.PostCompletionToMainThread([&app, &d, edit, result, kept]() mutable {
        smatchet::grid::commit::SettleShownFailure(app, kept, 0, result);
        // The next queued edit can go out on the following frame, whatever became of this one.
        d.hasInFlightEdit = false;
        smatchet::grid::commit::ApplyCommitResultOnUiThread(app, d, edit, std::move(result));
    });
}

// Drops every queued edit that one of `incoming` replaces (latest-per-cell). One pass over the queue against a set
// of the incoming cells, because a bulk job enqueues N edits at once and a scan per edit would be O(N^2) string
// builds on the UI thread. A cell is scoped by its tracker too: two panes may show the same issue key on
// different trackers. A dropped bulk row closes its job row so the job can still finish.
void SupersedeQueuedEdits(UiDrawSession& d, const std::vector<PendingFieldEdit>& incoming) {
    if (incoming.empty() || d.queuedFieldEdits.empty()) {
        return;
    }
    std::unordered_set<std::string> cells;
    cells.reserve(incoming.size());
    for (const PendingFieldEdit& edit : incoming) {
        cells.insert(QueuedCellKey(edit));
    }
    for (auto it = d.queuedFieldEdits.begin(); it != d.queuedFieldEdits.end();) {
        if (cells.count(QueuedCellKey(*it)) == 0) {
            ++it;
            continue;
        }
        const std::uint64_t droppedJob = it->BulkJobId;
        const std::string droppedIssue = it->IssueId;
        DropUndoChange(d, *it);
        it = d.queuedFieldEdits.erase(it);
        if (droppedJob != 0) {
            FoldBulkRowResult(d, droppedJob, droppedIssue, smatchet::grid::bulk::BulkRowState::Skipped,
                              SmatchetLocalization::T("grid.bulk.skip_superseded", "replaced by a newer edit"));
        }
    }
}

// Queues `incoming` latest-per-cell: older queued edits for the same cells go (SupersedeQueuedEdits), and when one
// batch holds two edits of a cell only the last is queued. A dropped bulk row closes its job row.
void QueueLatestPerCell(UiDrawSession& d, std::vector<PendingFieldEdit> incoming) {
    if (incoming.empty()) {
        return; // the idle frame: no container is built
    }
    SupersedeQueuedEdits(d, incoming);
    if (incoming.size() == 1) {
        d.queuedFieldEdits.push_back(std::move(incoming.front()));
        return;
    }
    std::unordered_map<std::string, std::size_t> lastOfCell;
    lastOfCell.reserve(incoming.size());
    for (std::size_t i = 0; i < incoming.size(); ++i) {
        lastOfCell[QueuedCellKey(incoming[i])] = i;
    }
    for (std::size_t i = 0; i < incoming.size(); ++i) {
        if (lastOfCell[QueuedCellKey(incoming[i])] == i) {
            d.queuedFieldEdits.push_back(std::move(incoming[i]));
        } else {
            DropUndoChange(d, incoming[i]);
            if (incoming[i].BulkJobId == 0) {
                continue;
            }
            FoldBulkRowResult(d, incoming[i].BulkJobId, incoming[i].IssueId,
                              smatchet::grid::bulk::BulkRowState::Skipped,
                              SmatchetLocalization::T("grid.bulk.skip_superseded", "replaced by a newer edit"));
        }
    }
}

} // namespace

// An undo writes only to the tracker its edit went to. Entries of `paneId` whose pane shows another tracker or site
// (on Jira, or another account) since, or is gone, are dropped, so no Ctrl+Z, menu item or toast writes to a tracker
// the user left. An entry whose pane has the same tracker under another client is bound to that client, so the undo can
// compare and apply there; while the pane has no client yet, it keeps the one it was written through.
void ReconcileUndoTargets(AppController& app, UiDrawSession& d, const std::string& paneId) {
    const PendingActionTarget now = app.LatchPendingActionTargetForPane(paneId);
    d.gridUndo.DropIf(paneId, [&d, &now](const smatchet::grid::undo::Entry& entry) {
        const std::map<std::uint64_t, GridUndoContext>::iterator ctx = d.gridUndoContext.find(entry.Id);
        if (ctx == d.gridUndoContext.end()) {
            return true; // nothing says where it was written
        }
        PendingActionTarget& latched = ctx->second.Target;
        if (smatchet::cache_keys::IsSameLinearSiteIdentified(d.cfg, latched.BackendKey, now.BackendKey)) {
            latched.BackendKey = now.BackendKey; // the same user, known by now
        }
        const smatchet::grid::undo::TargetState state = smatchet::grid::undo::CheckTarget(
            latched.BackendKey, latched.BackendGeneration, now.BackendKey, now.BackendGeneration);
        if (state == smatchet::grid::undo::TargetState::Rebound && now.Backend) {
            smatchet::grid::undo::Rebind(latched, now);
        }
        if (state != smatchet::grid::undo::TargetState::Switched) {
            return false;
        }
        LOG_INFO("GridUndo: pane '%s' switched tracker; entry %llu is dropped", entry.PaneId.c_str(),
                 static_cast<unsigned long long>(entry.Id));
        return true;
    });
    PruneUndoContext(d);
}

void StampReplacedLongText(AppController& app, std::vector<PendingFieldEdit>& edits) {
    for (PendingFieldEdit& edit : edits) {
        if (edit.LongTextDraftScope.empty() || !edit.HasOriginalValue || edit.HasReplacedValue) {
            continue;
        }
        bool found = false;
        std::string shown = DisplayOf(app, edit.Target, edit.IssueId, edit.Field->Id, &found);
        if (found && shown != edit.OriginalValue) {
            edit.ReplacedValue = std::move(shown);
            edit.HasReplacedValue = true;
        }
    }
}

// Enqueue half (called once per visible PANE per frame — review MEDIUM-1 split):
// folds this pane's freshly committed edits into the session queue. No dispatch,
// no chip decay — those run ONCE per frame in PumpGridFieldEdits (host-driven).
void EnqueueGridFieldEdits(UiDrawSession& d, const std::vector<PendingFieldEdit>& pendingEdits, bool readOnlyMode) {
    {
        // Keep queued edits latest-per-cell (drop older queued item for same cell). A cell is scoped
        // by its tracker too: two panes may show the same issue key on different trackers.
        if (!readOnlyMode) {
            EndRedoChains(d, pendingEdits);
            // A recordable edit gets its history entry here, the one choke point every grid write crosses; the
            // stamped copy is what is queued.
            std::vector<PendingFieldEdit> stamped = pendingEdits;
            if (!stamped.empty()) {
                const TrackerConfig cfg = ConfigManager::Load();
                smatchet::grid::bulk::StampAccounts(stamped, [&cfg](const std::string& backendKey) {
                    return smatchet::cache_keys::QueuedAccountMark(cfg, backendKey);
                });
            }
            RecordUndoEntries(d, stamped);
            QueueLatestPerCell(d, std::move(stamped));
        } else if (!pendingEdits.empty()) {
            d.gridEditSuccess.clear();
            d.gridEditError = "Edit skipped: Tracker is in read-only mode.";
            std::for_each(pendingEdits.begin(), pendingEdits.end(), KeepUnsavedLongTextEdit);
        }

        // Pillar 6: only the user's own Read-only preference discards not-yet-sent edits. A tracker
        // error banner also makes the grid read-only, but those edits are held (the pump does not
        // dispatch while read-only) and go out once the tracker is usable again.
        if (readOnlyMode && d.cfg.ReadOnlyMode) {
            const std::deque<PendingFieldEdit> discarded = std::move(d.queuedFieldEdits);
            d.queuedFieldEdits.clear();
            for (const PendingFieldEdit& edit : discarded) {
                DropUndoChange(d, edit);
                KeepUnsavedLongTextEdit(edit);
                if (edit.BulkJobId != 0) {
                    FoldBulkRowResult(d, edit.BulkJobId, edit.IssueId, smatchet::grid::bulk::BulkRowState::Failed,
                                      SmatchetLocalization::T("grid.bulk.fail_read_only", "read-only mode"));
                }
            }
        }
    }

    // Moved from the former ProcessGridFieldEdits tail — behaviour-preserving for
    // the error banner: the worker-completion fold (ApplyCommitResultOnUiThread,
    // which sets gridEditError) runs from MainThreadDispatcher::Drain at the TOP
    // of the frame, before the pane loop, so it precedes this clear in BOTH the
    // old (post-pump) and new (pre-pump) positions. The delta-review concern (an
    // in-flight failure folded the same frame the user produces fresh edits gets
    // wiped) therefore exists in both positions and remains OPEN — tracked for
    // Slice 3's per-pane cue work. readOnlyMode guard: the read-only branch above
    // SETS gridEditError for these same pendingEdits; clearing it three lines
    // later self-wiped the banner before anything rendered it (review M).
    if (!readOnlyMode && !pendingEdits.empty()) {
        d.gridEditError.clear();
    }
}

void DiscardQueuedGridFieldEditsOnBackendSwitch(UiDrawSession& d) {
    // An edit made in a pane carries that pane's target (backend, queue namespace, generation), so it is
    // still sent to, queued for and applied in its own pane after focus moves (#2260) — keep it. Only an
    // unbound edit would bind to whichever pane is focused at dispatch, i.e. the new backend.
    const std::size_t before = d.queuedFieldEdits.size();
    d.queuedFieldEdits.erase(std::remove_if(d.queuedFieldEdits.begin(), d.queuedFieldEdits.end(),
                                            [&d](const PendingFieldEdit& edit) {
                                                const bool unbound = edit.Target.PaneId.empty();
                                                if (unbound) {
                                                    DropUndoChange(d, edit);
                                                }
                                                return unbound;
                                            }),
                             d.queuedFieldEdits.end());
    const std::size_t discarded = before - d.queuedFieldEdits.size();
    if (discarded == 0) {
        return;
    }
    LOG_WARN("GridFieldEdit: discarded %zu unsent unbound edit(s) on tracker backend switch", discarded);
    d.gridEditSuccess.clear();
    d.gridEditError = "Unsent edits discarded: the tracker backend changed before they could be sent.";
}

namespace {

// An edit queued by a tool rather than a pane goes to the focused pane, latched once.
void BindToFocusedPaneIfUnbound(AppController& app, PendingFieldEdit& edit) {
    if (edit.Target.PaneId.empty()) {
        edit.Target = app.LatchPendingActionTarget();
    }
}

} // namespace

void smatchet::grid::commit::FillRowRequest(const PendingFieldEdit& edit, FieldEditRowRequest& row) {
    row.IssueId = edit.IssueId;
    row.OriginalRichValue = edit.OriginalRichValue;
    row.OriginalValue = edit.OriginalValue;
    row.HasOriginalValue = edit.HasOriginalValue;
    row.ReplacedValue = edit.ReplacedValue;
    row.HasReplacedValue = edit.HasReplacedValue;
    row.QueueBehindPending = edit.IsUndo || edit.IsRedo;
}

namespace {

// The commit request for a bound grid edit, with the estimate / issue-type snapshots of the pane it was made in. The
// commit worker and the shutdown queue both send this, so a queued row matches what a live commit would have sent.
FieldEditCommitRequest BuildGridCommitRequest(AppController& app, const PendingFieldEdit& edit) {
    FieldEditCommitRequest req;
    smatchet::grid::commit::FillRowRequest(edit, req);
    req.Field = *edit.Field;
    req.Values = TicketFieldEditorLongTextPure::ValuesToSend(edit.Values, edit.Preformatted);
    req.Target = edit.Target;
    const std::shared_ptr<const std::vector<CachedTicket>> paneTickets = app.TicketsSnapshotForTarget(edit.Target);
    if (paneTickets) {
        const auto snapshotIt = std::find_if(paneTickets->begin(), paneTickets->end(),
                                             [&edit](const CachedTicket& ticket) { return ticket.id == edit.IssueId; });
        if (snapshotIt != paneTickets->end()) {
            FieldEditPipelineService::CaptureTicketSnapshots(*snapshotIt, false, req);
        }
    }
    return req;
}

// Sends the next queued edit, bound to its pane, on a worker.
void DispatchSingleEdit(AppController& app, UiDrawSession& d) {
    PendingFieldEdit edit = d.queuedFieldEdits.front();
    d.queuedFieldEdits.pop_front();
    BindToFocusedPaneIfUnbound(app, edit);
    // Pillar 6: the worker queues first when the last probe says the tracker is unreachable, instead
    // of spending the HTTP retry window before the edit is saved anywhere. Read now, not at enqueue:
    // an edit can wait behind another in flight.
    edit.Target.Connectivity = app.GetLastTrackerConnectivityState();
    const FieldEditCommitRequest req = BuildGridCommitRequest(app, edit);

    // Retained for legacy diagnostics + future inspection (in-flight cell
    // identification). The worker carries its own copies so these are
    // diagnostic-only after dispatch.
    d.inFlightEdit = edit;
    d.inFlightOriginalEstimateSnapshot = req.OriginalEstimateSnapshot;
    d.inFlightRemainingEstimateSnapshot = req.RemainingEstimateSnapshot;
    d.inFlightIssueTypeKeySnapshot = req.IssueTypeKeySnapshot;
    d.inFlightDelayFrames = 0;
    const std::shared_ptr<smatchet::grid::commit::KeptEditRows> kept =
        std::make_shared<smatchet::grid::commit::KeptEditRows>(1);
    d.inFlightKeptRows = kept;

    smatchet::grid::commit::SetSavingBadge(d, edit);

    LOG_TRACE("ProcessGridFieldEdits: dispatching worker for issue=%s field=%s", edit.IssueId.c_str(),
              edit.Field->Id.c_str());

    // The worker posts the result back to the UI thread. AppController owns the worker thread and joins it
    // (BackgroundTaskPool::JoinAll) before it is destroyed.
    if (!smatchet::grid::commit::LaunchCommitWorker(
            app, d, [&app, &d, edit, req, kept]() { RunCommitWorker(app, d, edit, req, kept); })) {
        smatchet::grid::commit::ReportCommitNotStarted(d, edit);
    }
}

// The app came back from the background: the edits that wait are in memory, so the rows that kept them go.
void DropWaitingKeptRows(AppController& app, UiDrawSession& d) {
    const std::shared_ptr<smatchet::grid::commit::KeptEditRows> rows = std::move(d.waitingKeptRows);
    d.waitingKeptRows.reset();
    SettleOnWorker(app, [&app, rows]() {
        rows->SettleAll([&app](std::int64_t ticket) { KeptFieldEditStore(app).Settle(ticket); });
    });
}

} // namespace

// Pump half (called ONCE per frame by the pane-window host — review MEDIUM-1):
// dispatches the next queued edit to a worker and decays success chips. Running this
// per visible pane faded chips N× faster. The edit's estimate bases come from the pane
// it was made in, which need not be the focused one (#2260).
void PumpGridFieldEdits(AppController& app, UiDrawSession& d, bool readOnlyMode) {
    SMATCHET_UI_PERF_SCOPE("grid.cell_commit_pump");

    // A bulk write parked on its confirm goes with its pane: no pane draws the dialog any more, and pane ids are
    // reused, so it would open over an unrelated pane later.
    if (d.pendingBulkConfirm.Active && FindGridPaneById(d.gridPanes, d.pendingBulkConfirm.PaneId) == nullptr) {
        LOG_INFO("GridBulkEdit: dropped the unconfirmed write of closed pane %s", d.pendingBulkConfirm.PaneId.c_str());
        d.pendingBulkConfirm = PendingBulkConfirm();
    }

    if (d.waitingKeptRows && !d.suspendSave) {
        DropWaitingKeptRows(app, d);
    }

    // Dispatch the next queued edit, or the next run of bulk rows that share a value, to a worker thread. Only one of
    // them in flight at a time so the offline-queue ordering matches user intent and the
    // status chip can show progress meaningfully.
    // Nothing goes out while a save before suspend still holds older edits (SaveUnsentGridFieldEditsBeforeSuspend).
    if (!readOnlyMode && !d.hasInFlightEdit && !d.suspendSave && !d.queuedFieldEdits.empty()) {
        std::vector<PendingFieldEdit> run = smatchet::grid::commit::TakeBulkRun(app, d);
        if (run.empty()) {
            DispatchSingleEdit(app, d);
        } else {
            smatchet::grid::commit::DispatchBulkRun(app, d, std::move(run));
        }
    }

    // Decrement frame counters on success chips so they fade after their
    // FramesRemaining window. Runs every frame.
    {
        for (auto it = d.cellFeedbackByKey.begin(); it != d.cellFeedbackByKey.end();) {
            if (it->second.State == CellWriteState::Success && it->second.FramesRemaining > 0) {
                --it->second.FramesRemaining;
            }

            if (it->second.State == CellWriteState::Success && it->second.FramesRemaining <= 0) {
                it = d.cellFeedbackByKey.erase(it);
            } else {
                ++it;
            }
        }
    }
}

// --- Save before suspend ---
// Android stops drawing frames when the app goes to the background and may then kill the process with no clean exit, so
// the shutdown hand-off below never runs. Its host calls SaveUnsentGridFieldEditsBeforeSuspend from APP_CMD_SAVE_STATE.

namespace smatchet {
namespace grid {
namespace commit {

/// An edit that stays in memory through a save, because a worker is sending it, and the newer edit of its cell.
struct UnfinishedEdit {
    FieldEditCommitRequest Request;
    std::size_t Index = 0; ///< in SuspendSave::SendingRows
    bool HasNewer = false;
    FieldEditCommitRequest Newer;
    std::size_t NewerIndex = 0; ///< in SuspendSave::WaitingRows
};

/// The edits one save gave to its worker. The UI thread fills it before the worker exists and reads `Results` only
/// once `Done` is set.
struct SuspendSave {
    std::vector<PendingFieldEdit> Edits;          ///< oldest first
    std::vector<FieldEditCommitRequest> Requests; ///< by index of Edits
    std::vector<FieldEditCommitResult> Results;   ///< by index of Edits; the worker's
    std::vector<UnfinishedEdit> Unfinished;       ///< kept by a row each, and still in memory
    std::shared_ptr<KeptEditRows> SendingRows;
    std::shared_ptr<KeptEditRows> WaitingRows;
    std::shared_ptr<KeptEditRows> EarlierWaitingRows; ///< an earlier save's, which WaitingRows replaces
    bool AllKept = true;                              ///< every one of Unfinished has its row; the worker's
    /// Set by whoever takes the rows: the worker as it starts, or a quit that came before it ran.
    std::atomic<bool> Claimed{false};
    std::mutex Mutex;
    std::condition_variable Finished;
    bool Done = false;    ///< under Mutex: every result is written
    bool Applied = false; ///< UI thread: the results have been applied
};

} // namespace commit
} // namespace grid
} // namespace smatchet

namespace {

using smatchet::grid::commit::SuspendSave;

// Worker: writes the row of an edit that stays in memory. False when there is none.
bool KeepRow(AppController& app, smatchet::grid::commit::KeptEditRows& rows, std::size_t i, const KeptFieldEdit& kept) {
    std::string error = "it cannot be queued"; // its own message can hold what the user typed
    const bool safe = kept.Ok && rows.Keep(i, [&]() { return KeptFieldEditStore(app).Keep(kept.Row, error); });
    if (!safe) {
        LOG_WARN("GridFieldEdit: an unfinished edit has no copy in the offline queue issue=%s field=%s: %s",
                 kept.Row.IssueKey.c_str(), kept.Row.FieldId.c_str(), error.c_str());
    }
    return safe;
}

// Worker: an edit on its way, and then the newer edit of its cell, which starts from what the first one leaves. With
// its own base the replay would take the first one for somebody else's change.
bool KeepUnfinishedEdit(AppController& app, SuspendSave& save, const smatchet::grid::commit::UnfinishedEdit& edit) {
    const KeptFieldEdit sent = KeptFieldEditStore(app).Prepare(edit.Request);
    const bool kept = KeepRow(app, *save.SendingRows, edit.Index, sent);
    if (!edit.HasNewer) {
        return kept;
    }
    FieldEditCommitRequest newer = edit.Newer;
    if (sent.Ok) {
        newer.OriginalValue = sent.Row.SentDisplayValue;
        newer.HasOriginalValue = true;
        newer.OriginalRichValue = sent.SentRichValue;
    }
    KeptFieldEdit waiting = KeptFieldEditStore(app).Prepare(newer);
    waiting.Row.HasSentDisplayValue = false; // it has not been sent
    waiting.Row.SentDisplayValue.clear();
    return KeepRow(app, *save.WaitingRows, edit.NewerIndex, waiting) && kept;
}

// Worker: the unfinished edits, first of all: a kill loses them, while nothing else holds them.
void KeepUnfinishedEdits(AppController& app, SuspendSave& save) {
    for (const smatchet::grid::commit::UnfinishedEdit& edit : save.Unfinished) {
        try {
            save.AllKept = KeepUnfinishedEdit(app, save, edit) && save.AllKept;
        } catch (const std::exception& ex) {
            save.AllKept = false;
            LOG_ERROR("GridFieldEdit: keeping an unfinished edit before suspend threw issue=%s: %s",
                      edit.Request.IssueId.c_str(), ex.what());
        }
    }
}

// Worker, last of all. An earlier save's row may hold an edit that this save wrote as an ordinary queue row, because
// the edit it waited for has finished. Without every new row the earlier ones may be all that is left: they go with
// save.WaitingRows then.
void DropEarlierWaitingRows(AppController& app, SuspendSave& save) {
    const bool allQueued =
        std::all_of(save.Results.begin(), save.Results.end(), [](const FieldEditCommitResult& result) {
            return result.CommitKind == FieldEditCommitResult::Kind::QueuedOffline;
        });
    if (save.EarlierWaitingRows && save.AllKept && allQueued) {
        save.EarlierWaitingRows->SettleAll([&app](std::int64_t ticket) { KeptFieldEditStore(app).Settle(ticket); });
    }
}

// Worker: one offline-queue row per edit, in the order they waited. A throw is that edit's failed result.
void WriteSuspendSave(AppController& app, SuspendSave& save) {
    for (std::size_t i = 0; i < save.Requests.size(); ++i) {
        FieldEditCommitResult result;
        try {
            result = smatchet::grid::commit::ToCommitResult(app.QueueFieldEditRequestWithoutSending(save.Requests[i]));
        } catch (const std::exception& ex) {
            LOG_ERROR("GridFieldEdit: queueing before suspend threw issue=%s field=%s: %s",
                      save.Requests[i].IssueId.c_str(), save.Requests[i].Field.Id.c_str(), ex.what());
            result.Error = kFieldEditThrewMessage;
        } catch (...) {
            LOG_ERROR("GridFieldEdit: queueing before suspend threw a non-std exception issue=%s field=%s",
                      save.Requests[i].IssueId.c_str(), save.Requests[i].Field.Id.c_str());
            result.Error = kFieldEditThrewMessage;
        }
        save.Results[i] = std::move(result);
    }
}

// UI thread, once per save (the wait in the save itself and the worker's completion both come here). A written edit
// is applied as any queued edit is. One the queue did not take goes back to be sent, ahead of the edits made since:
// it is older, and a newer edit of its cell replaces it.
void FinishSuspendSave(AppController& app, UiDrawSession& d, const std::shared_ptr<SuspendSave>& save) {
    if (save->Applied) {
        return;
    }
    save->Applied = true;
    if (d.suspendSave == save) {
        d.suspendSave.reset();
    }
    std::vector<PendingFieldEdit> back;
    // One toast for the whole save, not one per edit; a bulk row still reports through its job.
    struct QuietToasts {
        QuietToasts() { g_singleEditToastsQuiet = true; }
        ~QuietToasts() { g_singleEditToastsQuiet = false; }
    };
    std::size_t written = 0;
    const QuietToasts quiet;
    for (std::size_t i = 0; i < save->Edits.size(); ++i) {
        const PendingFieldEdit& edit = save->Edits[i];
        const FieldEditCommitResult& result = save->Results[i];
        if (result.CommitKind != FieldEditCommitResult::Kind::QueuedOffline) {
            // Not its message, which can hold what the user typed.
            LOG_WARN("GridFieldEdit: not written to the offline queue before suspend, so it stays to be sent "
                     "issue=%s field=%s",
                     edit.IssueId.c_str(), edit.Field->Id.c_str());
            back.push_back(edit);
            continue;
        }
        written += edit.BulkJobId == 0 ? 1 : 0;
        try { // one edit's throw must not cost the others their local value
            smatchet::grid::commit::ApplyCommitResultOnUiThread(app, d, edit, result);
        } catch (const std::exception& ex) {
            LOG_ERROR("GridFieldEdit: applying an edit queued before suspend threw issue=%s: %s", edit.IssueId.c_str(),
                      ex.what());
            smatchet::grid::commit::ReportApplyThrew(d, edit, result);
        } catch (...) {
            LOG_ERROR("GridFieldEdit: applying an edit queued before suspend threw issue=%s (unknown exception)",
                      edit.IssueId.c_str());
            smatchet::grid::commit::ReportApplyThrew(d, edit, result);
        }
    }
    if (written > 0) {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.edits_kept_on_suspend", "Edits kept"),
            SmatchetLocalization::T("toast.edits_kept_on_suspend_detail",
                                    "Edits not sent yet were saved on this device. They are sent from the offline "
                                    "queue."),
            ToastType::Info);
    }
    if (back.empty()) {
        return;
    }
    back.insert(back.end(), std::make_move_iterator(d.queuedFieldEdits.begin()),
                std::make_move_iterator(d.queuedFieldEdits.end()));
    d.queuedFieldEdits.clear();
    QueueLatestPerCell(d, std::move(back));
}

// Blocks the calling thread until the worker is done or `deadline` passes. Only the suspend callback calls it, when
// no frame is drawn any more.
bool WaitForSuspendSave(SuspendSave& save, std::chrono::steady_clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(save.Mutex);
    return save.Finished.wait_until(lock, deadline, [&save]() { return save.Done; });
}

// Starts the worker of `save`. It takes the rows unless a quit took them first, writes them and posts the completion
// that applies the results in case the caller has stopped waiting. Throws when no thread could be made.
void LaunchSuspendSave(AppController& app, UiDrawSession& d, const std::shared_ptr<SuspendSave>& save) {
    smatchet::grid::commit::ThrowIfFailingForTest(smatchet::grid::commit::CommitStep::StartWorker);
    app.LaunchBackgroundTask([&app, &d, save]() {
        try {
            smatchet::grid::commit::ThrowIfFailingForTest(smatchet::grid::commit::CommitStep::RunSuspendSave);
        } catch (const std::exception&) {
            return; // a test stands in for the quit that skips this task
        }
        if (save->Claimed.exchange(true)) {
            return;
        }
        KeepUnfinishedEdits(app, *save);
        WriteSuspendSave(app, *save);
        DropEarlierWaitingRows(app, *save);
        {
            std::lock_guard<std::mutex> lock(save->Mutex);
            save->Done = true;
        }
        save->Finished.notify_all();
        app.mainThreadDispatcher.PostCompletionToMainThread([&app, &d, save]() { FinishSuspendSave(app, d, save); });
    });
}

// UI thread: moves the waiting edits into `save`. An edit that a worker is sending stays in memory, and so does a newer
// edit of its cell: that worker's result is applied after this save and would put the older value back over it. Both
// get a row that only a kill brings into play.
void TakeEditsForSuspendSave(AppController& app, UiDrawSession& d, SuspendSave& save) {
    using smatchet::grid::commit::KeptEditRows;
    std::unordered_map<std::string, std::size_t> sendingCells; // to its place in save.Unfinished
    ForEachInFlightEdit(d, [&](const PendingFieldEdit& sending, std::size_t i) {
        smatchet::grid::commit::UnfinishedEdit edit;
        edit.Request = BuildGridCommitRequest(app, sending);
        edit.Index = i;
        sendingCells[QueuedCellKey(sending)] = save.Unfinished.size();
        save.Unfinished.push_back(std::move(edit));
    });
    // Requests are built while every edit is still in the queue, so a failure here leaves the queue whole.
    std::vector<char> stays;
    stays.reserve(d.queuedFieldEdits.size());
    save.Edits.reserve(d.queuedFieldEdits.size());
    std::size_t newer = 0;
    for (PendingFieldEdit& edit : d.queuedFieldEdits) {
        BindToFocusedPaneIfUnbound(app, edit);
        const auto sending = sendingCells.find(QueuedCellKey(edit));
        stays.push_back(sending != sendingCells.end() ? 1 : 0);
        if (sending == sendingCells.end()) {
            save.Requests.push_back(BuildGridCommitRequest(app, edit));
            continue;
        }
        smatchet::grid::commit::UnfinishedEdit& first = save.Unfinished[sending->second];
        first.Newer = BuildGridCommitRequest(app, edit); // the queue holds one edit per cell
        first.NewerIndex = newer++;
        first.HasNewer = true;
    }
    if (!save.Unfinished.empty() && !d.inFlightKeptRows) {
        d.inFlightKeptRows = std::make_shared<KeptEditRows>(d.inFlightBatch ? d.inFlightBatch->size() : 1);
    }
    save.SendingRows = d.inFlightKeptRows;
    if (save.SendingRows) {
        save.SendingRows->MarkUsed();
    }
    save.WaitingRows = std::make_shared<KeptEditRows>(newer);
    save.EarlierWaitingRows = std::move(d.waitingKeptRows);
    save.WaitingRows->Replace(save.EarlierWaitingRows);
    d.waitingKeptRows = newer > 0 || save.EarlierWaitingRows ? save.WaitingRows : nullptr;

    std::deque<PendingFieldEdit> staying;
    for (std::size_t i = 0; i < stays.size(); ++i) {
        (stays[i] != 0 ? staying.push_back(std::move(d.queuedFieldEdits[i]))
                       : save.Edits.push_back(std::move(d.queuedFieldEdits[i])));
    }
    d.queuedFieldEdits = std::move(staying);
    save.Results.resize(save.Edits.size());
}

} // namespace

bool SaveUnsentGridFieldEditsBeforeSuspend(AppController& app, UiDrawSession& d, std::chrono::milliseconds budget) {
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + budget;
    if (d.suspendSave) { // an earlier save is still with its worker
        const std::shared_ptr<SuspendSave> earlier = d.suspendSave;
        if (!WaitForSuspendSave(*earlier, deadline)) {
            return false;
        }
        FinishSuspendSave(app, d, earlier);
    }
    // A tick-box dropdown still open holds its ticks: they are queued like any other edit first.
    std::vector<PendingFieldEdit> openLists;
    for (GridPane& pane : d.gridPanes) {
        smatchet::gridlist::FinishNow(pane.gridState, openLists);
    }
    if (!openLists.empty()) {
        EnqueueGridFieldEdits(d, openLists, d.cfg.ReadOnlyMode);
    }
    LOG_INFO("GridFieldEdit: save before suspend: %zu edit(s) waiting, %s being sent", d.queuedFieldEdits.size(),
             d.hasInFlightEdit ? "one" : "none");
    if (d.queuedFieldEdits.empty() && !d.hasInFlightEdit) {
        return true;
    }
    const std::shared_ptr<SuspendSave> save = std::make_shared<SuspendSave>();
    TakeEditsForSuspendSave(app, d, *save);
    const std::size_t staying = d.queuedFieldEdits.size();
    d.suspendSave = save;
    try {
        LaunchSuspendSave(app, d, save);
    } catch (const std::exception& ex) {
        LOG_ERROR("GridFieldEdit: could not start the save before suspend; %zu edit(s) stay to be sent: %s",
                  save->Edits.size(), ex.what());
        d.suspendSave.reset();
        d.waitingKeptRows = save->EarlierWaitingRows;
        // Back in front of the ones that stayed: they are older.
        d.queuedFieldEdits.insert(d.queuedFieldEdits.begin(), std::make_move_iterator(save->Edits.begin()),
                                  std::make_move_iterator(save->Edits.end()));
        return false;
    }
    if (!WaitForSuspendSave(*save, deadline)) {
        LOG_WARN("GridFieldEdit: %zu edit(s) were still being written to the offline queue after %lld ms",
                 save->Edits.size() + save->Unfinished.size(), static_cast<long long>(budget.count()));
        return false;
    }
    FinishSuspendSave(app, d, save);
    LOG_INFO("GridFieldEdit: %zu unsent edit(s) handled before suspend, %zu on their way kept", save->Edits.size(),
             save->Unfinished.size());
    return save->AllKept && d.queuedFieldEdits.size() == staying;
}

bool SaveLayoutAndUnsentEditsBeforeSuspend(AppController& app, UiDrawSession& d, std::chrono::milliseconds budget) {
    const bool haveImGui = ImGui::GetCurrentContext() != nullptr;
    if (haveImGui) {
        // The mobile shell detaches io.IniFilename and writes its own file only from a frame, and frames have stopped.
        ImGuiIO& io = ImGui::GetIO();
        if (d.mobileDockSeeded) {
            ImGui::SaveIniSettingsToDisk(ConfigManager::GetMobileImGuiSettingsPath().c_str());
            io.WantSaveIniSettings = false;
        } else if (io.IniFilename != nullptr) {
            ImGui::SaveIniSettingsToDisk(io.IniFilename);
        }
    }
    // Results posted since the last frame (a commit that finished, a sync) are applied first, so the save sees which
    // edits are still unsent. Each Drain call stops at its frame budget; the passes are capped. Not without an ImGui
    // context (a host that lost its surface and could not rebuild): posted texture uploads need one. Drain
    // logs a task that throws; what else it throws must not cost the edits their save, so it has its own handler.
    try {
        for (int pass = 0; haveImGui && pass < 16 && app.mainThreadDispatcher.QueueLen() > 0; ++pass) {
            app.mainThreadDispatcher.Drain();
        }
    } catch (const std::exception& ex) {
        LOG_ERROR("SmatchetUI: the posted tasks could not be run before suspend: %s", ex.what());
    } catch (...) {
        LOG_ERROR("SmatchetUI: the posted tasks could not be run before suspend (unknown exception)");
    }
    try {
        return SaveUnsentGridFieldEditsBeforeSuspend(app, d, budget);
    } catch (const std::exception& ex) { // the host calls this from a lifecycle callback
        LOG_ERROR("SmatchetUI: the unsent grid edits could not be saved before suspend: %s", ex.what());
    } catch (...) {
        LOG_ERROR("SmatchetUI: the unsent grid edits could not be saved before suspend (unknown exception)");
    }
    return false;
}

void StashUnsentGridFieldEditsForShutdown(AppController& app, UiDrawSession& d) {
    // A tick-box dropdown still open holds its ticks: they are queued like any other edit first.
    std::vector<PendingFieldEdit> openLists;
    for (GridPane& pane : d.gridPanes) {
        smatchet::gridlist::FinishNow(pane.gridState, openLists);
    }
    if (!openLists.empty()) {
        EnqueueGridFieldEdits(d, openLists, d.cfg.ReadOnlyMode);
    }
    UnsentFieldEdits unsent;
    if (d.hasInFlightEdit && d.inFlightCommitStarted) {
        // The in-flight edits were bound and their Connectivity latched at dispatch; the requests are rebuilt from the
        // same pane. They are queued only if their worker never started (QueueUnsentFieldEdits reads the flag after
        // the join).
        unsent.InFlightStarted = d.inFlightCommitStarted;
        if (d.inFlightBatch) {
            for (const PendingFieldEdit& edit : *d.inFlightBatch) {
                unsent.InFlight.push_back(BuildGridCommitRequest(app, edit));
            }
        } else {
            unsent.InFlight.push_back(BuildGridCommitRequest(app, d.inFlightEdit));
        }
    }
    if (d.suspendSave) {
        // A save before suspend whose worker has not taken its rows will not run any more: they are older than
        // everything still waiting. A worker that has taken them writes them itself before it is joined.
        if (!d.suspendSave->Claimed.exchange(true)) {
            unsent.Waiting = std::move(d.suspendSave->Requests);
        }
        d.suspendSave.reset();
    }
    unsent.Waiting.reserve(unsent.Waiting.size() + d.queuedFieldEdits.size());
    std::size_t bulkRows = 0;
    for (PendingFieldEdit& edit : d.queuedFieldEdits) {
        BindToFocusedPaneIfUnbound(app, edit);
        unsent.Waiting.push_back(BuildGridCommitRequest(app, edit));
        if (edit.BulkJobId != 0) {
            ++bulkRows;
        }
    }
    // Rows that a save before suspend wrote for these same edits would be second copies. A commit that did run has
    // settled its own.
    const std::shared_ptr<smatchet::grid::commit::KeptEditRows> sending = std::move(d.inFlightKeptRows);
    const std::shared_ptr<smatchet::grid::commit::KeptEditRows> waiting = std::move(d.waitingKeptRows);
    if ((sending && sending->Used()) || waiting) {
        const std::shared_ptr<const std::atomic<bool>> started = unsent.InFlightStarted;
        unsent.DropKeptRows = [&app, sending, waiting, started]() {
            const auto remove = [&app](std::int64_t ticket) { KeptFieldEditStore(app).Settle(ticket); };
            if (sending && started && !started->load()) {
                sending->SettleAll(remove);
            }
            if (waiting) {
                waiting->SettleAll(remove);
            }
        };
    }
    d.inFlightKeptRows.reset();
    d.waitingKeptRows.reset();
    d.queuedFieldEdits.clear();
    d.inFlightCommitStarted.reset();
    d.inFlightBatch.reset();
    d.inFlightBatchApplied.clear();
    if (!unsent.Waiting.empty()) {
        LOG_INFO("Shutdown: %zu grid edit(s) (%zu bulk-edit rows) were not sent yet; they go to the offline queue",
                 unsent.Waiting.size(), bulkRows);
    }
    app.StashUnsentFieldEdits(std::move(unsent));
}

// Composed enqueue+pump kept for single-shot callers outside the pane-window loop
// (the perf.grid_edit_pump command in BuiltinCommands_Perf.cpp).
void ProcessGridFieldEdits(AppController& app, UiDrawSession& d, const std::vector<PendingFieldEdit>& pendingEdits,
                           bool readOnlyMode) {
    EnqueueGridFieldEdits(d, pendingEdits, readOnlyMode);
    PumpGridFieldEdits(app, d, readOnlyMode);
}

// Bulk field edit (docs/plans/bulk-edit-rows.md). A job fans out into one ordinary PendingFieldEdit per row, so each
// row goes through the same pump, offline queue and audit as a single-cell edit. The pump sends rows that share a value
// together where the tracker can take them so (SmatchetGridBulkCommit.cpp).

namespace {

using smatchet::grid::bulk::BulkFieldEditJob;
using smatchet::grid::bulk::BulkFieldKind;
using smatchet::grid::bulk::BulkMode;
using smatchet::grid::bulk::BulkRow;
using smatchet::grid::bulk::BulkRowState;

// Finished jobs kept for the summary toast's click action and the later Revert.
constexpr std::size_t kMaxKeptBulkJobs = 8;

// The toast names this many skipped rows (as many as the popup's skip list shows); the rest are counted ("+ N more").
constexpr std::size_t kMaxToastSkippedRows = 8;
// The toast names this many issue keys per outcome (saved / queued / failed) before counting the rest.
constexpr std::size_t kMaxToastAffectedKeys = 10;

// The toast title of a bulk job: an undo's or redo's own job says so, from its first toast on.
std::string BulkJobTitle(const std::string& fieldName, bool isUndo, bool isRedo) {
    if (isUndo) {
        return SmatchetLocalization::Format("grid.undo.bulk_done_title", "Undone: %s", fieldName.c_str());
    }
    if (isRedo) {
        return SmatchetLocalization::Format("grid.redo.bulk_done_title", "Redone: %s", fieldName.c_str());
    }
    return SmatchetLocalization::Format("grid.bulk.done_title", "Bulk edit: %s", fieldName.c_str());
}

// One toast per finished job. "Queued" counts only rows the worker really enqueued (a row stays Pending until then).
// A click on it opens the Notification Center, where the entry keeps its full text (and, after a failure, the action
// that selects the failed rows).
void PushBulkSummaryToast(UiDrawSession& d, const BulkFieldEditJob& job) {
    const smatchet::grid::bulk::BulkSummary summary = smatchet::grid::bulk::Summarize(job);
    std::string message = smatchet::grid::bulk::BulkSummaryText(summary);
    // Which issues the counts stand for.
    const std::string affected = smatchet::grid::bulk::BulkAffectedText(job, kMaxToastAffectedKeys);
    if (!affected.empty()) {
        message += "\n" + affected;
    }
    std::set<std::string> failedIds;
    std::string firstError;
    for (const BulkRow& row : job.Rows) {
        if (row.State == BulkRowState::Failed || row.State == BulkRowState::Unconfirmed) {
            failedIds.insert(row.IssueId);
            if (firstError.empty() && !row.Message.empty()) {
                firstError = row.IssueId + ": " + row.Message;
            }
        }
    }
    if (!firstError.empty()) {
        // A byte-level resize could cut a UTF-8 character in half; this backs off to a character boundary.
        message += "\n" + TruncateUtf8WithEllipsis(firstError, 160);
    }
    if (const char* const waits = WaitsForSettingsText(job.HeldForAccount, job.HeldForSite)) {
        message += "\n";
        message += waits;
    }
    // Which rows were skipped and why, so nobody has to open the log to find out.
    const std::string skipped = smatchet::grid::bulk::BulkSkippedText(job, kMaxToastSkippedRows);
    if (!skipped.empty()) {
        message += "\n" + skipped;
    }
    const std::string fieldName = job.Field.Name.empty() ? job.Field.Id : job.Field.Name;
    const std::string title = BulkJobTitle(fieldName, job.IsUndo, job.IsRedo);
    const ToastType type = smatchet::grid::bulk::BulkSummaryToastType(summary);
    const int durationMs = failedIds.empty() ? 6000 : 8000;
    ToastRowAction selectFailed;
    if (!failedIds.empty()) {
        // The Notification Center entry selects the rows that failed or are not confirmed, so the user can inspect or
        // retry them.
        UiDrawSession* session = &d;
        const std::string paneId = job.PaneId;
        selectFailed = [session, paneId, failedIds]() { SelectGridRowsByIssueIds(*session, paneId, failedIds); };
    }
    // A first-time job offers Undo on its toast for the rows that saved or queued; an undo's own job and a job whose
    // entry is gone (every row failed, or it was undone already) do not.
    const std::map<std::uint64_t, GridUndoContext>::const_iterator ctx = d.gridUndoContext.find(job.UndoEntryId);
    if (!job.IsUndo && job.UndoEntryId != 0 && d.gridUndo.Contains(job.UndoEntryId) && ctx != d.gridUndoContext.end() &&
        ctx->second.App != nullptr) {
        PushUndoToast(*ctx->second.App, d, job.UndoEntryId, title, message, /*opensCenter=*/true, type, durationMs,
                      std::move(selectFailed));
        return;
    }
    SmatchetToastManager::Instance().PushOpensCenter(title, message, type, durationMs, std::move(selectFailed));
}

void PruneFinishedBulkJobs(UiDrawSession& d) {
    for (auto it = d.bulkFieldEditJobs.begin();
         d.bulkFieldEditJobs.size() > kMaxKeptBulkJobs && it != d.bulkFieldEditJobs.end();) {
        if (smatchet::grid::bulk::Summarize(it->second).Done) {
            it = d.bulkFieldEditJobs.erase(it);
        } else {
            ++it;
        }
    }
}

} // namespace

namespace {

using smatchet::grid::bulk::BulkRowInput;

// The values that queued edits of `field` will write, per issue, so an Add / Remove on the same rows builds on them
// instead of on what the grid still shows (#2997). The pointers are into the queue: use them before it changes.
std::unordered_map<std::string, const std::vector<std::string>*>
QueuedValuesOf(const UiDrawSession* d, const PendingActionTarget& target, const TrackerField& field) {
    std::unordered_map<std::string, const std::vector<std::string>*> queued;
    if (d == nullptr) {
        return queued;
    }
    for (const PendingFieldEdit& edit : d->queuedFieldEdits) {
        if (edit.Target.BackendKey == target.BackendKey && edit.Field->Id == field.Id) {
            queued[edit.IssueId] = &edit.Values;
        }
    }
    return queued;
}

// The issues whose `field` a worker is saving now.
std::unordered_set<std::string> InFlightIssuesOf(const UiDrawSession* d, const PendingActionTarget& target,
                                                 const TrackerField& field) {
    std::unordered_set<std::string> saving;
    if (d != nullptr) {
        ForEachInFlightEdit(*d, [&](const PendingFieldEdit& edit, std::size_t) {
            if (edit.Target.BackendKey == target.BackendKey && edit.Field->Id == field.Id) {
                saving.insert(edit.IssueId);
            }
        });
    }
    return saving;
}

// The values of one row that is in the pane and may be edited, or why it is skipped. `queued`: the values a waiting
// edit of the same cell will write, null when there is none. `ambiguous`: what the row shows names no single option.
void ResolveRowValues(BulkFieldKind kind, BulkMode mode, const BulkRowInput& input,
                      const std::vector<std::string>* queued, bool ambiguous, BulkRow& row,
                      std::vector<std::string>& newValues) {
    const std::vector<std::string>& base = queued != nullptr ? *queued : row.BeforeValues;
    newValues = smatchet::grid::bulk::NewValuesForRow(kind, mode, base, input.Values);
    if (!ambiguous && smatchet::grid::bulk::IsRowUnchanged(kind, base, newValues)) {
        row.State = BulkRowState::Skipped;
        row.Message = SmatchetLocalization::T("grid.bulk.skip_unchanged", "already has this value");
    }
}

// The one preparation both forms share: one row per distinct input id, each with its own values. `d` names the queue
// an Add / Remove builds on; null for a preview.
BulkFieldEditJob PrepareJobCore(AppController& app, const PendingActionTarget& target, const std::string& paneId,
                                const TrackerField& field, const std::vector<BulkRowInput>& inputs,
                                const std::vector<std::string>& sharedValues, smatchet::grid::bulk::BulkMode mode,
                                std::vector<std::vector<std::string>>* rowValues, const UiDrawSession* d) {
    BulkFieldEditJob job;
    job.PaneId = paneId;
    job.Field = field;
    job.Values = sharedValues;
    job.Mode = mode;
    const BulkFieldKind kind = smatchet::grid::bulk::ClassifyBulkField(field);
    const bool preview = rowValues == nullptr;
    if (rowValues) {
        rowValues->clear();
    }

    // The target pane's own tickets, as they are now. Memory only: no network, no SQLite.
    const std::shared_ptr<const std::vector<CachedTicket>> snapshot = app.TicketsSnapshotForTarget(target);
    std::unordered_map<std::string, const CachedTicket*> byId;
    if (snapshot) {
        byId.reserve(snapshot->size());
        for (const CachedTicket& ticket : *snapshot) {
            byId.emplace(ticket.id, &ticket);
        }
    }

    const bool merges =
        mode != BulkMode::Replace && (kind == BulkFieldKind::MultiChoice || kind == BulkFieldKind::Labels);
    const std::unordered_map<std::string, const std::vector<std::string>*> queuedValues =
        QueuedValuesOf(merges ? d : nullptr, target, field);
    const std::unordered_set<std::string> saving = InFlightIssuesOf(merges ? d : nullptr, target, field);

    std::unordered_set<std::string> seen;
    for (const BulkRowInput& input : inputs) {
        const std::string& issueId = input.IssueId;
        if (issueId.empty() || !seen.insert(issueId).second) {
            continue; // one row per issue
        }
        BulkRow row;
        row.IssueId = issueId;
        std::vector<std::string> newValues;
        const auto it = byId.find(issueId);
        const auto queued = queuedValues.find(issueId);
        if (it == byId.end() && !preview && input.HasConflictBase) {
            // An undo's row carries all it needs, so it is sent although a sync took the row out of the view (#2998).
            row.BeforeValue = input.ConflictBase;
            newValues = input.Values;
        } else if (it == byId.end()) {
            row.State = BulkRowState::Skipped;
            row.Message = SmatchetLocalization::T("grid.bulk.skip_gone", "no longer in this view");
        } else if (queued == queuedValues.end() && saving.count(issueId) != 0) {
            // Neither the old nor the new set is certain until the tracker answers.
            row.State = BulkRowState::Skipped;
            row.Message = SmatchetLocalization::T("grid.bulk.skip_saving", "an earlier change is still being saved");
        } else {
            const CachedTicket& ticket = *it->second;
            row.BeforeValue = ticket.GetFieldValue(field.Id);
            row.BeforeValues = smatchet::grid::bulk::BeforeValuesFor(field, kind, row.BeforeValue);
            // A name two options share does not say which one the row holds: it is neither merged nor "unchanged".
            const bool ambiguous = smatchet::grid::paste::IsAmbiguousChoice(field, row.BeforeValue);
            // Edit permission is a memory read (EditMetaCacheService, under its own mutex). It is looked up under the
            // job's latched backend key, not the focused pane's, the same as the commit side
            // (CanEditFieldForIssueWithType(target.BackendKey, ...)). The row's own issue type is passed so the check
            // does not scan the whole ticket list once per row.
            const std::string issueType = ToLowerAsciiCopy(TrimCopy(ticket.GetFieldValue("issuetype")));
            if (!app.CanEditFieldForIssueWithType(target.BackendKey, issueId, field.Id, &field, issueType)) {
                row.State = BulkRowState::Skipped;
                row.Message = SmatchetLocalization::T("grid.bulk.skip_not_editable", "not editable on this issue");
            } else if (mode != BulkMode::Replace && kind == BulkFieldKind::MultiChoice &&
                       (ambiguous || !smatchet::grid::bulk::AllEntriesResolve(field, row.BeforeValues))) {
                // Add / Remove merges into the current set; an entry outside the option list (an archived version, a
                // component of another project) cannot be written back as an id, so this row is left alone.
                row.State = BulkRowState::Skipped;
                row.Message =
                    SmatchetLocalization::T("grid.bulk.skip_unresolved", "current value is not in this option list");
            } else if (!preview) {
                ResolveRowValues(kind, mode, input, queued != queuedValues.end() ? queued->second : nullptr, ambiguous,
                                 row, newValues);
            }
        }
        job.Rows.push_back(row);
        if (rowValues) {
            rowValues->push_back(std::move(newValues));
        }
    }
    return job;
}

// The shared form: every row gets the same `values`.
std::vector<BulkRowInput> SharedRowInputs(const std::vector<std::string>& issueIds,
                                          const std::vector<std::string>& values) {
    std::vector<BulkRowInput> inputs;
    inputs.reserve(issueIds.size());
    for (const std::string& issueId : issueIds) {
        BulkRowInput input;
        input.IssueId = issueId;
        input.Values = values;
        inputs.push_back(std::move(input));
    }
    return inputs;
}

// One history entry for the whole job: each row that is sent is one change, and every row's edit points at the entry
// so its commit result lands on it. Each row follows the same rules as a single edit (IsRecordableChange).
void RecordBulkUndoEntry(AppController& app, UiDrawSession& d, BulkFieldEditJob& job, const PendingActionTarget& target,
                         const std::vector<std::vector<std::string>>& rowValues, std::vector<PendingFieldEdit>& edits) {
    smatchet::grid::undo::Entry entry;
    entry.PaneId = job.PaneId;
    entry.BulkJobId = job.Id;
    for (std::size_t i = 0; i < job.Rows.size(); ++i) {
        if (job.Rows[i].State != BulkRowState::Pending) {
            continue;
        }
        if (!IsRecordableChange(job.Field, job.Rows[i].BeforeValue, rowValues[i])) {
            continue;
        }
        smatchet::grid::undo::CellChange change;
        change.IssueId = job.Rows[i].IssueId;
        change.FieldId = job.Field.Id;
        change.Before = UndoBeforeValues(job.Field, job.Rows[i].BeforeValue); // an empty text restores as ""
        change.After = rowValues[i];
        change.BeforeDisplay = job.Rows[i].BeforeValue;
        entry.Changes.push_back(std::move(change));
    }
    if (entry.Changes.empty()) {
        return;
    }
    const std::uint64_t entryId = d.gridUndo.Push(std::move(entry));
    GridUndoContext context;
    context.Target = target;
    context.Field = job.Field;
    context.App = &app;
    d.gridUndoContext[entryId] = std::move(context);
    job.UndoEntryId = entryId;
    for (PendingFieldEdit& edit : edits) {
        edit.UndoEntryId = entryId;
    }
    PruneUndoContext(d);
}

// Keeps a whole-row selection by issue id while the job's rows land: the first landed edit bumps the snapshot
// revision, which moves the sort-order row indices (SmatchetActiveProjectGridTable.cpp remaps them from these ids).
// With no rows selected (a cell range, one cell) nothing is added.
void KeepJobSelection(UiDrawSession& d, const std::string& paneId, const std::vector<BulkRowInput>& inputs) {
    GridPane* pane = FindGridPaneById(d.gridPanes, paneId);
    if (pane == nullptr || pane->gridState.RectSel.Rows.empty()) {
        return;
    }
    GridRectSelection& sel = pane->gridState.RectSel;
    sel.KeepIssueIds.clear();
    for (const BulkRowInput& input : inputs) {
        sel.KeepIssueIds.insert(input.IssueId);
    }
    sel.KeepRows = sel.Rows;
}

// A row an inverse job does not send has nothing to settle it: it leaves the job's history entry now, or the entry
// would read "still saving" for ever.
void DropUnsentFromEntry(UiDrawSession& d, const BulkFieldEditJob& job, std::uint64_t entryId) {
    for (const BulkRow& row : job.Rows) {
        if (row.State != BulkRowState::Pending) {
            d.gridUndo.MarkFailed(entryId, row.IssueId, job.Field.Id);
        }
    }
    PruneUndoContext(d);
}

// `sharedSelection`: the shared-value form, whose rows are the selection it was started from.
// `inverse`: non-null for an undo's or redo's own job, which writes where its entry was written instead of latching
// the pane.
std::uint64_t StartJobCore(AppController& app, UiDrawSession& d, const std::string& paneId, const TrackerField& field,
                           const std::vector<BulkRowInput>& inputs, const std::vector<std::string>& sharedValues,
                           smatchet::grid::bulk::BulkMode mode, bool readOnlyMode, const BulkInverseJob* inverse,
                           bool sharedSelection) {
    const std::string fieldName = field.Name.empty() ? field.Id : field.Name;
    const std::string title =
        BulkJobTitle(fieldName, inverse != nullptr && !inverse->Redo, inverse != nullptr && inverse->Redo);
    if (readOnlyMode) {
        SmatchetToastManager::Instance().Push(
            title, SmatchetLocalization::T("grid.bulk.read_only", "Nothing was changed: the grid is read-only."),
            ToastType::Warning);
        return 0;
    }

    // One latch for the whole job: the pre-flight reads the same pane state the rows are sent to.
    const PendingActionTarget target =
        inverse != nullptr ? inverse->Target : app.LatchPendingActionTargetForPane(paneId);
    std::vector<std::vector<std::string>> rowValues;
    BulkFieldEditJob job = PrepareJobCore(app, target, paneId, field, inputs, sharedValues, mode, &rowValues, &d);
    const smatchet::grid::bulk::BulkSummary prepared = smatchet::grid::bulk::Summarize(job);
    const int toSend = prepared.Remaining;
    if (inverse != nullptr) {
        DropUnsentFromEntry(d, job, inverse->EntryId);
        job.IsUndo = !inverse->Redo;
        job.IsRedo = inverse->Redo;
        job.UndoEntryId = inverse->EntryId;
    }
    if (toSend == 0) {
        // Nothing to send: report it now; no job is kept.
        SmatchetToastManager::Instance().Push(title,
                                              SmatchetLocalization::Format("grid.bulk.nothing_to_change",
                                                                           "Nothing to change: %d skipped.",
                                                                           prepared.Skipped),
                                              ToastType::Info);
        return 0;
    }

    job.Id = d.nextBulkJobId++;
    std::unordered_map<std::string, const BulkRowInput*> inputById;
    inputById.reserve(inputs.size());
    for (const BulkRowInput& input : inputs) {
        inputById.emplace(input.IssueId, &input);
    }
    std::vector<PendingFieldEdit> edits;
    edits.reserve(static_cast<std::size_t>(toSend));
    const SharedTrackerField sharedField(field); // one copy for the job, whatever its row count
    for (std::size_t i = 0; i < job.Rows.size(); ++i) {
        const BulkRow& row = job.Rows[i];
        if (row.State != BulkRowState::Pending) {
            continue;
        }
        PendingFieldEdit edit;
        edit.IssueId = row.IssueId;
        edit.Field = sharedField;
        edit.Values = rowValues[i];
        // ADR-0016: the same scalar-base capture QueueEdit does, so a queued bulk row that replays after someone
        // else changed the value raises a conflict instead of overwriting it. A row that brings its own base (an
        // undo: the value we wrote) keeps it, whatever the cell shows now.
        const std::unordered_map<std::string, const BulkRowInput*>::const_iterator input = inputById.find(row.IssueId);
        if (input != inputById.end() && input->second->HasConflictBase) {
            edit.OriginalValue = input->second->ConflictBase;
            edit.HasOriginalValue = true;
        } else {
            smatchet::grid::bulk::CaptureScalarBase(row.BeforeValue, edit);
        }
        edit.Target = target;
        edit.BulkJobId = job.Id;
        edit.IsUndo = job.IsUndo;
        edit.IsRedo = job.IsRedo;
        edit.UndoEntryId = job.UndoEntryId;
        edits.push_back(std::move(edit));
    }

    if (inverse == nullptr) { // an inverse job's entry was recorded before it started
        RecordBulkUndoEntry(app, d, job, target, rowValues, edits);
    }
    if (sharedSelection) {
        KeepJobSelection(d, paneId, inputs);
    }

    const std::uint64_t jobId = job.Id;
    d.bulkFieldEditJobs[jobId] = std::move(job);
    PruneFinishedBulkJobs(d);
    EnqueueGridFieldEdits(d, edits, false);
    SmatchetToastManager::Instance().Push(
        title, SmatchetLocalization::Format("grid.bulk.saving", "Saving %d rows...", toSend), ToastType::Info, 2500);
    LOG_INFO("GridBulkEdit: job %llu field=%s rows=%d skipped=%d", static_cast<unsigned long long>(jobId),
             field.Id.c_str(), toSend, prepared.Skipped);
    return jobId;
}

} // namespace

std::uint64_t StartBulkFieldEdit(AppController& app, UiDrawSession& d, const std::string& paneId,
                                 const TrackerField& field, const std::vector<std::string>& issueIds,
                                 const std::vector<std::string>& values, smatchet::grid::bulk::BulkMode mode,
                                 bool readOnlyMode) {
    return StartJobCore(app, d, paneId, field, SharedRowInputs(issueIds, values), values, mode, readOnlyMode, nullptr,
                        true);
}

std::uint64_t StartBulkFieldEdit(AppController& app, UiDrawSession& d, const std::string& paneId,
                                 const TrackerField& field, const std::vector<smatchet::grid::bulk::BulkRowInput>& rows,
                                 bool readOnlyMode, const BulkInverseJob* inverse) {
    return StartJobCore(app, d, paneId, field, rows, std::vector<std::string>(),
                        smatchet::grid::bulk::BulkMode::Replace, readOnlyMode, inverse, false);
}

smatchet::grid::bulk::BulkFieldEditJob
PrepareBulkFieldEditJob(AppController& app, const std::string& paneId, const TrackerField& field,
                        const std::vector<std::string>& issueIds, const std::vector<std::string>& values,
                        smatchet::grid::bulk::BulkMode mode, std::vector<std::vector<std::string>>* rowValues) {
    return PrepareJobCore(app, app.LatchPendingActionTargetForPane(paneId), paneId, field,
                          SharedRowInputs(issueIds, values), values, mode, rowValues, nullptr);
}

smatchet::grid::bulk::BulkFieldEditJob
PrepareBulkFieldEditJob(AppController& app, const std::string& paneId, const TrackerField& field,
                        const std::vector<smatchet::grid::bulk::BulkRowInput>& rows,
                        std::vector<std::vector<std::string>>* rowValues) {
    return PrepareJobCore(app, app.LatchPendingActionTargetForPane(paneId), paneId, field, rows,
                          std::vector<std::string>(), smatchet::grid::bulk::BulkMode::Replace, rowValues, nullptr);
}

bool QueueSingleCellFieldEdit(AppController& app, UiDrawSession& d, const std::string& paneId,
                              const TrackerField& field, const smatchet::grid::bulk::BulkRowInput& row,
                              bool readOnlyMode) {
    std::vector<std::vector<std::string>> rowValues;
    const BulkFieldEditJob job =
        PrepareBulkFieldEditJob(app, paneId, field, std::vector<BulkRowInput>{row}, &rowValues);
    if (job.Rows.size() != 1 || rowValues.size() != 1 || job.Rows.front().State != BulkRowState::Pending) {
        return false;
    }
    PendingFieldEdit edit;
    edit.IssueId = job.Rows.front().IssueId;
    edit.Field = field;
    edit.Values = rowValues.front();
    smatchet::grid::bulk::CaptureScalarBase(job.Rows.front().BeforeValue, edit);
    edit.Target = app.LatchPendingActionTargetForPane(paneId);
    EnqueueGridFieldEdits(d, std::vector<PendingFieldEdit>{edit}, readOnlyMode);
    return true;
}

void FoldBulkRowResult(UiDrawSession& d, std::uint64_t jobId, const std::string& issueId,
                       smatchet::grid::bulk::BulkRowState state, const std::string& message) {
    const auto it = d.bulkFieldEditJobs.find(jobId);
    if (it == d.bulkFieldEditJobs.end()) {
        LOG_WARN("GridBulkEdit: result for unknown job %llu issue=%s ignored", static_cast<unsigned long long>(jobId),
                 issueId.c_str());
        return;
    }
    BulkFieldEditJob& job = it->second;
    if (!smatchet::grid::bulk::SetRowState(job, issueId, state, message)) {
        LOG_WARN("GridBulkEdit: job %llu has no row for issue=%s", static_cast<unsigned long long>(jobId),
                 issueId.c_str());
        return;
    }
    if (!job.Reported && smatchet::grid::bulk::Summarize(job).Done) {
        job.Reported = true;
        PushBulkSummaryToast(d, job);
    }
}

// Read-only mode writes nothing, an undo or redo included: the entry stays in the history, and the user is told why.
static bool UndoBlockedByReadOnly(const UiDrawSession& d) {
    if (!d.cfg.ReadOnlyMode) {
        return false;
    }
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("grid.undo.readonly_title", "Read-only mode"),
        SmatchetLocalization::T("grid.undo.readonly_message",
                                "Nothing is written in read-only mode, so nothing was changed."),
        ToastType::Info);
    return true;
}

static void PushNothingToUndoToast() {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("grid.undo.empty_title", "Nothing to undo"),
        SmatchetLocalization::T("grid.undo.empty_message", "No grid edit to undo in this pane."), ToastType::Info);
}

static void PushStillSavingToast() {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("grid.undo.saving_title", "Still saving"),
        SmatchetLocalization::T("grid.undo.saving_message", "Try again when the change has landed."), ToastType::Info);
}

// Takes the pane's newest entry (and its group) off `from` and writes its inverse. True when something was taken.
static bool RunNewestEntry(AppController& app, UiDrawSession& d, const std::string& paneId,
                           smatchet::grid::undo::Stack from) {
    if (UndoBlockedByReadOnly(d)) {
        return false;
    }
    ReconcileUndoTargets(app, d, paneId);
    smatchet::grid::undo::Entry entry;
    switch (d.gridUndo.TakeNewest(paneId, entry, from)) {
    case smatchet::grid::undo::History::TakeResult::Taken:
        LOG_DEBUG("GridUndo: %s entry %llu (%zu changes) in pane %s",
                  from == smatchet::grid::undo::Stack::Undo ? "undo" : "redo",
                  static_cast<unsigned long long>(entry.Id), entry.Changes.size(), paneId.c_str());
        RunTaken(app, d, std::move(entry), from);
        return true;
    case smatchet::grid::undo::History::TakeResult::StillSaving:
        PushStillSavingToast();
        return false;
    case smatchet::grid::undo::History::TakeResult::Empty:
        break;
    }
    if (from == smatchet::grid::undo::Stack::Undo) {
        PushNothingToUndoToast();
    } else {
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("grid.redo.empty_title", "Nothing to redo"),
            SmatchetLocalization::T("grid.redo.empty_message", "No undone grid edit to redo in this pane."),
            ToastType::Info);
    }
    return false;
}

void UndoGridEntryById(AppController& app, UiDrawSession& d, std::uint64_t entryId) {
    if (UndoBlockedByReadOnly(d)) {
        return;
    }
    const std::map<std::uint64_t, GridUndoContext>::const_iterator ctx = d.gridUndoContext.find(entryId);
    if (ctx == d.gridUndoContext.end() || !d.gridUndo.Contains(entryId)) {
        return; // already undone, or pushed out of the bounded history
    }
    const std::string paneId = ctx->second.Target.PaneId; // a copy: reconciling may erase the context
    ReconcileUndoTargets(app, d, paneId);
    // The toast belongs to one entry, but its key press may have recorded more: they are undone together.
    if (d.gridUndo.GroupPending(d.gridUndo.GroupOf(entryId)) ||
        d.gridUndo.PanePending(paneId, smatchet::grid::undo::Stack::Redo)) {
        PushStillSavingToast();
        return;
    }
    smatchet::grid::undo::Entry entry;
    if (!d.gridUndo.Take(entryId, entry)) {
        PushNothingToUndoToast(); // dropped just now: the pane switched tracker since the edit
        return;
    }
    RunTaken(app, d, std::move(entry), smatchet::grid::undo::Stack::Undo);
}

bool UndoNewestGridEntry(AppController& app, UiDrawSession& d, const std::string& paneId) {
    return RunNewestEntry(app, d, paneId, smatchet::grid::undo::Stack::Undo);
}

bool RedoNewestGridEntry(AppController& app, UiDrawSession& d, const std::string& paneId) {
    return RunNewestEntry(app, d, paneId, smatchet::grid::undo::Stack::Redo);
}

void SelectGridRowsByIssueIds(UiDrawSession& d, const std::string& paneId, const std::set<std::string>& issueIds) {
    GridPane* pane = FindGridPaneById(d.gridPanes, paneId);
    if (!pane) {
        return; // the pane was closed since
    }
    GridRectSelection& sel = pane->gridState.RectSel;
    sel.KeepIssueIds = issueIds;
    sel.KeepRows = sel.Rows;
    // A sort signature that matches no order makes the pane's next draw clear the selection and rebuild it from
    // KeepIssueIds against its current sort order (SmatchetActiveProjectGridTable.cpp).
    sel.SortSignature = 0;
}
