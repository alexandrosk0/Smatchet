#pragma once

// The bulk half of the grid commit pipeline (SmatchetGridFieldEditPipeline.cpp): a run of waiting rows of one bulk job
// that get the same value is sent as one batch. Private to the two files.

#include <functional>
#include <string>
#include <vector>

class AppController;
struct FieldEditCommitOutcome;
struct FieldEditCommitResult;
struct FieldEditRowRequest;
struct PendingFieldEdit;
struct UiDrawSession;

namespace smatchet {
namespace grid {
namespace commit {

/// Takes the rows at the front of the queue that can go out together: the same bulk job and values, no undo or redo.
/// They are contiguous, so the order of edits is kept. Empty when the next edit goes alone.
std::vector<PendingFieldEdit> TakeBulkRun(const AppController& app, UiDrawSession& d);

/// Closes the in-flight gate and sends `rows` (from TakeBulkRun) on a worker. Each row's result is applied on the UI
/// thread by itself; one last completion opens the gate again.
void DispatchBulkRun(AppController& app, UiDrawSession& d, std::vector<PendingFieldEdit> rows);

/// The steps of a commit that no input makes fail: starting its worker, sending a batch, applying a row's result, and
/// the worker of a save before suspend running at all (AppController skips a task that a quit overtakes).
enum class CommitStep { None, StartWorker, SendBatch, ApplyRow, RunSuspendSave };

/// Tests only: commits throw at `step` until this is called with None. A single edit has the StartWorker step only.
void FailCommitsAtForTest(CommitStep step);
/// Throws when a test asked for a failure at `step`.
void ThrowIfFailingForTest(CommitStep step);

// Defined in SmatchetGridFieldEditPipeline.cpp, shared by both halves.

/// The issue's own part of the commit request, without the ticket's snapshots.
void FillRowRequest(const PendingFieldEdit& edit, FieldEditRowRequest& row);

FieldEditCommitResult ToCommitResult(FieldEditCommitOutcome&& outcome);

/// Applies one edit's result on the UI thread: local value, cell badge, undo history, toast or bulk job.
void ApplyCommitResultOnUiThread(AppController& app, UiDrawSession& d, const PendingFieldEdit& edit,
                                 FieldEditCommitResult result);

void SetSavingBadge(UiDrawSession& d, const PendingFieldEdit& edit);

/// Closes the in-flight gate and runs `body` on a worker; `body` posts the completion that opens the gate. False when
/// no worker could be started: the gate is open again and the caller reports its edits (ReportCommitNotStarted).
bool LaunchCommitWorker(AppController& app, UiDrawSession& d, std::function<void()> body);

/// No worker could be started for `edit`: it is reported as not saved.
void ReportCommitNotStarted(UiDrawSession& d, const PendingFieldEdit& edit);

/// Applying `edit`'s result threw: its badge, undo change and job row are settled with what the tracker answered.
void ReportApplyThrew(UiDrawSession& d, const PendingFieldEdit& edit, const FieldEditCommitResult& result);

} // namespace commit
} // namespace grid
} // namespace smatchet
