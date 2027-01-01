#include "SmatchetGridBulkCommit.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=split off SmatchetGridFieldEditPipeline.cpp, which includes it for the same calls, to keep that file from growing, until AppController.h is narrowed per ADR-0020; owner=grid; revisit=2027-07-20)
#include "AppController.h"
#include "FieldEditPipelineService.h"
#include "Logger.h"
#include "MainThreadDispatcher.h"
#include "SmatchetUiSession.h"
#include "Ui/KeptEditRows.h"

#include <atomic>
#include <cstddef>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

namespace smatchet {
namespace grid {
namespace commit {

namespace {

std::atomic<CommitStep> g_failingStep{CommitStep::None};

// The rows of one batch, shared by the worker and every completion so that no row's field is copied.
using BatchRows = std::shared_ptr<const std::vector<PendingFieldEdit>>;
using KeptRows = std::shared_ptr<KeptEditRows>;

bool CanLeadBulkRun(const PendingFieldEdit& edit) {
    return edit.BulkJobId != 0 && !edit.IsUndo && !edit.IsRedo && !edit.Target.PaneId.empty();
}

// One look at the pane's tickets for the whole batch: a scan per row would cost rows times tickets in one frame.
FieldEditBatchRequest BuildBatchRequest(AppController& app, const std::vector<PendingFieldEdit>& rows) {
    FieldEditBatchRequest batch;
    batch.Field = *rows.front().Field;
    batch.Values = rows.front().Values;
    batch.Target = rows.front().Target;
    std::unordered_map<std::string, const CachedTicket*> wanted;
    for (const PendingFieldEdit& row : rows) {
        wanted.emplace(row.IssueId, nullptr);
    }
    const std::shared_ptr<const std::vector<CachedTicket>> tickets = app.TicketsSnapshotForTarget(batch.Target);
    if (tickets) {
        for (const CachedTicket& ticket : *tickets) {
            const std::unordered_map<std::string, const CachedTicket*>::iterator it = wanted.find(ticket.id);
            if (it != wanted.end() && it->second == nullptr) {
                it->second = &ticket;
            }
        }
    }
    batch.Rows.reserve(rows.size());
    for (const PendingFieldEdit& edit : rows) {
        FieldEditCommitRequest row;
        FillRowRequest(edit, row);
        const CachedTicket* const ticket = wanted[edit.IssueId];
        if (ticket != nullptr) {
            FieldEditPipelineService::CaptureTicketSnapshots(*ticket, false, row);
        }
        batch.Rows.push_back(static_cast<const FieldEditRowRequest&>(row));
    }
    return batch;
}

void PostRowResult(AppController& app, UiDrawSession& d, const BatchRows& rows, const KeptRows& kept, std::size_t i,
                   FieldEditCommitOutcome&& outcome) {
    const FieldEditCommitResult result = ToCommitResult(std::move(outcome));
    SettleCommitted(app, *kept, i, result);
    app.mainThreadDispatcher.PostCompletionToMainThread([&app, &d, rows, kept, i, result]() {
        SettleShownFailure(app, kept, i, result);
        const PendingFieldEdit& row = (*rows)[i];
        if (d.inFlightBatch == rows) {
            d.inFlightBatchApplied.at(i) = 1;
        }
        try { // a completion that throws would take the rest of this frame's completions with it
            ThrowIfFailingForTest(CommitStep::ApplyRow);
            ApplyCommitResultOnUiThread(app, d, row, result);
        } catch (const std::exception& ex) {
            LOG_ERROR("GridBulkEdit: applying a row's result threw issue=%s: %s", row.IssueId.c_str(), ex.what());
            ReportApplyThrew(d, row, result);
        } catch (...) {
            LOG_ERROR("GridBulkEdit: applying a row's result threw a non-std exception issue=%s", row.IssueId.c_str());
            ReportApplyThrew(d, row, result);
        }
    });
}

void RunBulkWorker(AppController& app, UiDrawSession& d, const BatchRows& rows, const KeptRows& kept,
                   const FieldEditBatchRequest& batch) {
    std::vector<char> posted(rows->size(), 0);
    try {
        ThrowIfFailingForTest(CommitStep::SendBatch);
        app.CommitFieldEditBatchOrQueue(batch, [&](std::size_t i, FieldEditCommitOutcome&& outcome) {
            PostRowResult(app, d, rows, kept, i, std::move(outcome));
            posted[i] = 1;
        });
    } catch (const std::exception& ex) {
        LOG_ERROR("GridBulkEdit: the batch worker threw: %s", ex.what());
    } catch (...) {
        LOG_ERROR("GridBulkEdit: the batch worker threw a non-std exception");
    }
    for (std::size_t i = 0; i < posted.size(); ++i) {
        if (posted[i] == 0) { // the job would wait for this row for ever
            FieldEditCommitOutcome lost;
            lost.Error = kFieldEditThrewMessage;
            PostRowResult(app, d, rows, kept, i, std::move(lost));
        }
    }
    // Completions run in the order they were posted: by now every row has been applied.
    app.mainThreadDispatcher.PostCompletionToMainThread([&d]() {
        d.hasInFlightEdit = false;
        d.inFlightBatch.reset();
        d.inFlightBatchApplied.clear();
    });
}

} // namespace

void FailCommitsAtForTest(CommitStep step) { g_failingStep.store(step); }

void ThrowIfFailingForTest(CommitStep step) {
    if (g_failingStep.load() == step) {
        throw std::runtime_error("a test made this step fail");
    }
}

std::vector<PendingFieldEdit> TakeBulkRun(const AppController& app, UiDrawSession& d) {
    std::vector<PendingFieldEdit> run;
    if (d.queuedFieldEdits.size() < 2 || !CanLeadBulkRun(d.queuedFieldEdits.front())) {
        return run;
    }
    const PendingFieldEdit& front = d.queuedFieldEdits.front();
    const std::size_t limit = app.FieldEditBulkChunkSize(front.Target, *front.Field, front.Values);
    std::size_t count = 0;
    while (count < limit && count < d.queuedFieldEdits.size() &&
           d.queuedFieldEdits[count].BulkJobId == front.BulkJobId && d.queuedFieldEdits[count].Values == front.Values) {
        ++count;
    }
    if (count < 2) {
        return run;
    }
    run.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        run.push_back(std::move(d.queuedFieldEdits.front()));
        d.queuedFieldEdits.pop_front();
    }
    return run;
}

void DispatchBulkRun(AppController& app, UiDrawSession& d, std::vector<PendingFieldEdit> rows) {
    const TrackerConnectivityState connectivity = app.GetLastTrackerConnectivityState();
    for (PendingFieldEdit& row : rows) {
        row.Target.Connectivity = connectivity; // read now, as for a single edit
    }
    const BatchRows shared = std::make_shared<const std::vector<PendingFieldEdit>>(std::move(rows));
    const std::shared_ptr<const FieldEditBatchRequest> batch =
        std::make_shared<const FieldEditBatchRequest>(BuildBatchRequest(app, *shared));

    const KeptRows kept = std::make_shared<KeptEditRows>(shared->size());

    d.inFlightBatch = shared;
    d.inFlightKeptRows = kept;
    d.inFlightBatchApplied.assign(shared->size(), 0);
    d.inFlightEdit = PendingFieldEdit();
    for (const PendingFieldEdit& row : *shared) {
        SetSavingBadge(d, row);
    }
    LOG_INFO("GridBulkEdit: sending %zu rows of job %llu together", shared->size(),
             static_cast<unsigned long long>(shared->front().BulkJobId));

    if (!LaunchCommitWorker(app, d,
                            [&app, &d, shared, kept, batch]() { RunBulkWorker(app, d, shared, kept, *batch); })) {
        d.inFlightBatch.reset();
        d.inFlightBatchApplied.clear();
        for (const PendingFieldEdit& row : *shared) {
            ReportCommitNotStarted(d, row);
        }
    }
}

} // namespace commit
} // namespace grid
} // namespace smatchet
