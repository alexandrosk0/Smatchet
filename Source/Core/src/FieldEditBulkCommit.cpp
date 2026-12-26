#include "FieldEditPipelineService.h"

#include "FieldEditBulkPure.h"
#include "IFieldEditDeps.h"
#include "ITrackerBackend.h"
#include "ITrackerIssueMutations.h"

#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "Logger.h"
#include "OfflineFirstPure.h" // RouteWrite
#include "SmatchetLocalization.h"

#include <algorithm>
#include <exception>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <nlohmann/json.hpp>

// One value for many issues (docs/plans/bulk-edit-one-request.md). Rows that qualify go out in one request; every
// other row, and every row the request provably did not change, is sent alone by the same code as a single edit.

using smatchet::fieldedit::BulkRowRoute;

class FieldEditPipelineService::BatchRun {
  public:
    BatchRun(FieldEditPipelineService& svc, const FieldEditBatchRequest& batch, const std::function<bool()>& shouldStop,
             const std::function<void(std::size_t, FieldEditCommitOutcome&&)>& onRow)
        : svc_(svc), batch_(batch), shouldStop_(shouldStop), onRow_(onRow), target_(svc.BindTarget(batch.Target)),
          queueable_(FieldEditSupportsOfflineQueue(batch.Field)), requests_(batch.Rows), rows_(batch.Rows.size()) {
        req_.Field = batch.Field;
        req_.Values = batch.Values;
        // Before req_ takes the target: a row queued later must name the account the batch began with.
        target_.QueuedAccount = smatchet::cache_keys::QueuedAccountMark(ConfigManager::Load(), target_.BackendKey);
        req_.Target = target_;
        limits_ = svc.BulkLimits(target_, batch.Field, batch.Values);
    }

    void Run() {
        const std::size_t total = batch_.Rows.size();
        const std::size_t chunk = limits_.MaxRows == 0 ? total : limits_.MaxRows;
        for (std::size_t first = 0; first < total; first += chunk) {
            const std::size_t end = (std::min)(total, first + chunk);
            try {
                RunChunk(first, end);
            } catch (const std::exception& ex) {
                LOG_ERROR("FieldEditPipelineService: a bulk edit threw field=%s: %s", req_.Field.Id.c_str(), ex.what());
            } catch (...) {
                LOG_ERROR("FieldEditPipelineService: a bulk edit threw a non-std exception field=%s",
                          req_.Field.Id.c_str());
            }
            FillGaps(first, end);
        }
    }

  private:
    struct RowState {
        std::string AuditOp;
        bool Reported = false;
        bool MayHaveLanded = false; ///< part of a bulk request whose result is not known yet
        bool SignInRefused = false;
    };

    bool Stopping() const { return shouldStop_ && shouldStop_(); }

    void Load(std::size_t i) { static_cast<FieldEditRowRequest&>(req_) = requests_[i]; }

    // The tracker may have dropped since the batch began, and an old "online" would make every remaining row wait out
    // the HTTP retries before it is queued.
    void RefreshConnectivity() { target_.Connectivity = svc_.deps_.LatchFocusedPaneTarget().Connectivity; }

    // Why no more rows may be sent: the settings name another account than the one the batch began with, whose issues
    // can have the same keys. Empty while it is still the same one.
    std::string OtherAccountReason() const {
        const TrackerConfig cfg = ConfigManager::Load();
        if (smatchet::cache_keys::QueuedAccountMark(cfg, target_.BackendKey) == target_.QueuedAccount) {
            return std::string();
        }
        return smatchet::cache_keys::QueuedWriteHoldReason(cfg, target_.BackendKey, target_.QueuedAccount);
    }

    void OpenAudit(std::size_t i) {
        if (rows_[i].AuditOp.empty()) {
            rows_[i].AuditOp = AuditBegin(req_, target_.BackendKey);
        }
    }

    // Closes the row's audit pair and reports it. Neither may stop the other rows.
    void Finish(std::size_t i, FieldEditCommitOutcome&& outcome) {
        if (rows_[i].Reported) {
            return;
        }
        rows_[i].Reported = true;
        try {
            if (!rows_[i].AuditOp.empty()) {
                Load(i);
                AuditEnd(req_, rows_[i].AuditOp, outcome);
            }
        } catch (const std::exception& ex) {
            LOG_ERROR("FieldEditPipelineService: could not write the audit record of a bulk row: %s", ex.what());
        }
        try {
            onRow_(i, std::move(outcome));
        } catch (const std::exception& ex) {
            LOG_ERROR("FieldEditPipelineService: reporting a bulk row threw: %s", ex.what());
        } catch (...) {
            LOG_ERROR("FieldEditPipelineService: reporting a bulk row threw a non-std exception");
        }
    }

    static FieldEditCommitOutcome FailedWith(const std::string& error) {
        FieldEditCommitOutcome out;
        out.Error = error;
        return out;
    }

    static FieldEditCommitOutcome UnconfirmedOutcome() {
        FieldEditCommitOutcome out = FailedWith(SmatchetLocalization::T(
            "fieldedit.unconfirmed",
            "Not confirmed. The tracker may still apply this change. Check the issue after the next sync."));
        out.Unconfirmed = true;
        return out;
    }

    void FillGaps(std::size_t first, std::size_t end) {
        for (std::size_t i = first; i < end; ++i) {
            if (!rows_[i].Reported) {
                Finish(i, rows_[i].MayHaveLanded ? UnconfirmedOutcome() : FailedWith(kFieldEditThrewMessage));
            }
        }
    }

    void RunChunk(std::size_t first, std::size_t end) {
        std::vector<std::size_t> together;
        std::vector<std::size_t> alone;
        nlohmann::json payload;
        std::unordered_map<std::string, std::string> displays;
        RefreshConnectivity();
        if (MaySendTogether()) {
            SplitRows(first, end, together, alone, payload, displays);
        }
        if (together.empty() || together.size() < limits_.MinRows) {
            together.clear();
            alone.clear();
            for (std::size_t i = first; i < end; ++i) {
                alone.push_back(i);
            }
        }
        if (!together.empty()) {
            SendTogether(together, payload, displays, alone);
        }
        for (const std::size_t i : alone) {
            SendAlone(i);
        }
    }

    bool MaySendTogether() const {
        return limits_.MaxRows != 0 && !Stopping() && !trackerUnavailable_ && signInError_.empty() &&
               OtherAccountReason().empty() &&
               smatchet::offline::RouteWrite(target_.Connectivity, queueable_, ConfigManager::Load().ReadOnlyMode) ==
                   smatchet::offline::WriteRoute::NetworkFirst;
    }

    // A row goes alone when an edit of its cell is still queued (the replay order matters), when it takes an earlier
    // write back, or when it does not pass the checks that need no request: the single path then says why.
    void SplitRows(std::size_t first, std::size_t end, std::vector<std::size_t>& together,
                   std::vector<std::size_t>& alone, nlohmann::json& payload,
                   std::unordered_map<std::string, std::string>& displays) {
        const std::unordered_set<std::string> queued =
            svc_.deps_.IssuesWithQueuedFieldEdit(target_.BackendKey, req_.Field.Id);
        for (std::size_t i = first; i < end; ++i) {
            Load(i);
            nlohmann::json rowPayload;
            std::unordered_map<std::string, std::string> rowDisplays;
            std::string error;
            if (req_.QueueBehindPending || queued.count(req_.IssueId) != 0 ||
                !svc_.TryBuildFieldEditPayloadForNetwork(req_, target_, rowPayload, rowDisplays, error)) {
                alone.push_back(i);
                continue;
            }
            // The payload depends on the field and the values only, so it is the same for every row.
            payload = std::move(rowPayload);
            displays = std::move(rowDisplays);
            together.push_back(i);
        }
    }

    void SendTogether(const std::vector<std::size_t>& together, const nlohmann::json& payload,
                      const std::unordered_map<std::string, std::string>& displays, std::vector<std::size_t>& alone) {
        std::vector<std::string> ids;
        for (const std::size_t i : together) {
            Load(i);
            OpenAudit(i);
            ids.push_back(req_.IssueId);
        }
        for (const std::size_t i : together) {
            rows_[i].MayHaveLanded = true;
        }
        const std::vector<TrackerBulkRowResult> results =
            target_.Backend->Mutations()->BulkUpdateField(req_.Field, req_.Values, payload, ids, shouldStop_);
        std::size_t saved = 0;
        for (std::size_t k = 0; k < together.size(); ++k) {
            const bool answered = k < results.size() && results[k].IssueId == ids[k];
            const TrackerBulkRowResult row = answered ? results[k] : TrackerBulkRowResult(); // Unknown
            saved += row.State == TrackerBulkRowState::Applied ? 1u : 0u;
            try {
                SettleRow(together[k], row, displays, alone);
            } catch (const std::exception& ex) { // FillGaps reports this row; the others are still settled
                LOG_ERROR("FieldEditPipelineService: settling a bulk row threw issue=%s: %s", ids[k].c_str(),
                          ex.what());
            }
        }
        if (saved != 0) {
            svc_.deps_.RequestDeferredLiveTrackerBackendSuccessNotify();
        }
        LOG_INFO("FieldEditPipelineService: bulk edit field=%s rows=%zu saved=%zu", req_.Field.Id.c_str(),
                 together.size(), saved);
    }

    void SettleRow(std::size_t i, const TrackerBulkRowResult& row,
                   const std::unordered_map<std::string, std::string>& displays, std::vector<std::size_t>& alone) {
        rows_[i].MayHaveLanded = row.State == TrackerBulkRowState::Unknown;
        trackerUnavailable_ = trackerUnavailable_ || row.Error.IsRetryable();
        switch (smatchet::fieldedit::RouteBulkRow(row, Stopping())) {
        case BulkRowRoute::Saved: {
            FieldEditCommitOutcome out;
            out.Kind = FieldEditCommitKind::SavedOnline;
            out.Apply.Ok = true;
            out.Apply.UpdatedDisplayValues = displays;
            Finish(i, std::move(out));
            return;
        }
        case BulkRowRoute::Failed:
            Finish(i, FailedWith(row.Error.Detail));
            return;
        case BulkRowRoute::Unconfirmed:
            LOG_WARN("FieldEditPipelineService: bulk edit of issue=%s field=%s is not confirmed: %s",
                     row.IssueId.c_str(), req_.Field.Id.c_str(), row.Error.Detail.c_str());
            Finish(i, UnconfirmedOutcome());
            return;
        case BulkRowRoute::Queue:
            QueueRow(i, row);
            return;
        case BulkRowRoute::ProbeSignIn:
            rows_[i].SignInRefused = true;
            alone.push_back(i);
            return;
        case BulkRowRoute::SendAlone:
            alone.push_back(i);
            return;
        }
    }

    void QueueRow(std::size_t i, const TrackerBulkRowResult& row) {
        Load(i);
        FieldEditCommitOutcome out =
            queueable_ ? svc_.QueuePreparedEdit(req_, target_, row.Error.IsRetryable()) : FailedWith(row.Error.Detail);
        if (out.Kind == FieldEditCommitKind::Failed) {
            out.Unconfirmed = row.State == TrackerBulkRowState::Unknown; // not saved offline, but it may have landed
            if (out.Error.empty()) {
                out.Error = row.Error.Detail;
            }
        }
        Finish(i, std::move(out));
    }

    void SendAlone(std::size_t i) {
        FieldEditCommitOutcome out;
        try {
            if (batch_.Refresh) {
                batch_.Refresh(requests_[i]);
            }
            Load(i);
            OpenAudit(i);
            const std::string otherAccount = OtherAccountReason();
            if (!otherAccount.empty() && !queueable_) {
                out = FailedWith(otherAccount);
            } else if (!signInError_.empty() && otherAccount.empty()) {
                out = FailedWith(signInError_);
            } else if (!otherAccount.empty() || Stopping() || (trackerUnavailable_ && queueable_)) {
                out = svc_.QueueBound(req_, target_);
            } else {
                RefreshConnectivity();
                out = svc_.CommitOrQueueBound(req_, target_);
            }
        } catch (const std::exception& ex) {
            LOG_ERROR("FieldEditPipelineService: a row of a bulk edit threw issue=%s field=%s: %s",
                      requests_[i].IssueId.c_str(), req_.Field.Id.c_str(), ex.what());
            out = FailedWith(kFieldEditThrewMessage);
        }
        trackerUnavailable_ = trackerUnavailable_ || out.QueuedAfterTransportFailure;
        if (rows_[i].SignInRefused && out.Kind == FieldEditCommitKind::Failed && out.Apply.ErrorAuth) {
            signInError_ = out.Error;
        }
        Finish(i, std::move(out));
    }

    FieldEditPipelineService& svc_;
    const FieldEditBatchRequest& batch_;
    const std::function<bool()>& shouldStop_;
    const std::function<void(std::size_t, FieldEditCommitOutcome&&)>& onRow_;
    PendingActionTarget target_;
    const bool queueable_;
    TrackerBulkLimits limits_;
    std::vector<FieldEditRowRequest> requests_;
    std::vector<RowState> rows_;
    /// The row being worked on. Its field, values and target are set once; Load fills in the rest.
    FieldEditCommitRequest req_;
    /// A request just failed because the tracker is out of reach or throttled: the rest is queued without trying.
    bool trackerUnavailable_ = false;
    /// The bulk request and then one single save were refused with this message: no further row is tried.
    std::string signInError_;
};

TrackerBulkLimits FieldEditPipelineService::BulkLimits(const PendingActionTarget& target, const TrackerField& field,
                                                       const std::vector<std::string>& values) const {
    const ITrackerIssueMutations* const mutations = target.Backend ? target.Backend->Mutations() : nullptr;
    // Where a write replaces every assignee, each issue is read again before it is written.
    if (mutations == nullptr || (field.Id == "assignee" && mutations->ReplacesAllAssignees())) {
        return TrackerBulkLimits();
    }
    return mutations->BulkFieldEditLimits(field, values);
}

std::size_t FieldEditPipelineService::BulkChunkSize(const PendingActionTarget& target, const TrackerField& field,
                                                    const std::vector<std::string>& values) const {
    return BulkLimits(target, field, values).MaxRows;
}

void FieldEditPipelineService::CommitBatchOrQueue(
    const FieldEditBatchRequest& batch, const std::function<bool()>& shouldStop,
    const std::function<void(std::size_t, FieldEditCommitOutcome&&)>& onRow) {
    BatchRun(*this, batch, shouldStop, onRow).Run();
}
