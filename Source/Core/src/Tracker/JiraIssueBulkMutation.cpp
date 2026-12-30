#include "JiraIssueBulkMutation.h"

#include "ConfigManager.h"
#include "JiraBulkTaskMemory.h"
#include "JiraClient.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "SmatchetResult.h"
#include "StringUtil.h"
#include "Tracker/JiraBulkEditPure.h"
#include "Tracker/JiraErrorMessagePure.h"
#include "Tracker/JiraLinkGesturePure.h"
#include "Tracker/TrackerBulkEditWait.h"
#include "TrackerFieldPayload.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <utility>

// One value for many issues on Jira Cloud (docs/plans/bulk-edit-one-request.md): one read of the issue ids, one bulk
// edit, then status requests until Jira's background task ends. The task's answer names the issues it changed and the
// ones it did not; an issue in neither list is read back.

namespace smatchet {
namespace jira {

namespace {

constexpr const char* kClient = "JiraClient";
/// Begins the name of a bulk edit in JiraBulkTaskMemory until Jira has named its task.
constexpr const char* kBeingSent = "being sent ";

TrackerError RejectedResponse(const std::string& what, const cpr::Response& response) {
    const std::string why =
        response.status_code > 0
            ? what + " failed: " + ExtractJiraErrorMessage(static_cast<int>(response.status_code), response.text)
            : DescribeRejectedResponse(what, response);
    return ClassifyRejectedTrackerResponse(response, why);
}

Result<nlohmann::json, TrackerError> ReadBody(const std::string& what, const cpr::Response& response) {
    std::string parseError;
    nlohmann::json body = json_safe::ParseBounded(response.text, parseError);
    if (!parseError.empty()) {
        return Result<nlohmann::json, TrackerError>::Err(TrackerErrorParse(what + ": Jira's answer is unreadable"));
    }
    return Result<nlohmann::json, TrackerError>::Ok(std::move(body));
}

// One field of up to kBulkFetchMaxIssues issues. A POST that only reads.
Result<nlohmann::json, TrackerError> FetchIssues(const JiraBulkSite& site, const std::vector<std::string>& idsOrKeys,
                                                 const std::string& fieldId, const std::function<bool()>& cancelled) {
    const std::string what = "Reading the issues of a bulk edit";
    const cpr::Response response =
        TrackerPostQueryLogged(kClient, site.Base + "/rest/api/3/issue/bulkfetch", site.Headers,
                               BuildBulkFetchBody(idsOrKeys, fieldId).dump(), cancelled);
    if (response.status_code != 200) {
        return Result<nlohmann::json, TrackerError>::Err(RejectedResponse(what, response));
    }
    return ReadBody(what, response);
}

Result<BulkTaskProgress, TrackerError> FetchTask(const JiraBulkSite& site, const std::string& taskId,
                                                 const std::function<bool()>& cancelled) {
    const Result<nlohmann::json, TrackerError> answer =
        TrackerGetJson(kClient, site.Base + "/rest/api/3/bulk/queue/" + UrlEncode(taskId), site.Headers,
                       "Reading the status of a bulk edit", cpr::Parameters(), cancelled);
    if (!answer) {
        return Result<BulkTaskProgress, TrackerError>::Err(answer.error());
    }
    return Result<BulkTaskProgress, TrackerError>::Ok(ParseBulkTaskProgress(answer.value()));
}

TrackerError BulkEditStillRunning() {
    TrackerError error =
        TrackerErrorTransport("An earlier bulk edit of this field may still be running in Jira; nothing was sent yet.");
    error.RequestNotSent = true;
    error.WaitsForSetup = true; // the queue keeps the edit and spends no attempt
    return error;
}

// Ok once the task has ended, which also forgets it.
TrackerError CheckTaskEnded(const JiraBulkSite& site, const std::string& taskId, const std::function<bool()>& cancelled,
                            JiraBulkTaskMemory::Clock::time_point now) {
    JiraBulkTaskMemory& memory = JiraBulkTaskMemory::Instance();
    if (taskId.compare(0, std::strlen(kBeingSent), kBeingSent) == 0 || // there is no task to ask about yet
        memory.WasJustRunning(site.TaskKey, taskId, now)) {
        return BulkEditStillRunning();
    }
    const Result<BulkTaskProgress, TrackerError> progress = FetchTask(site, taskId, cancelled);
    if (progress && progress.value().Ended) {
        memory.Forget(site.TaskKey, taskId);
        return TrackerError::Ok();
    }
    if (!progress && progress.error().Kind == TrackerErrorKind::Auth && progress.error().HttpStatus == 401) {
        return progress.error(); // the edit would be refused too, with this same message
    }
    if (cancelled && cancelled()) {
        return BulkEditStillRunning();
    }
    if (!progress && progress.error().IsTransport()) {
        // Not WaitsForSetup: the site cannot be reached, so the callers must not try their other rows either.
        TrackerError unreachable = TrackerErrorTransport(progress.error().Detail);
        unreachable.RequestNotSent = true; // the edit itself
        return unreachable;
    }
    // From the answer on: the retries of a slow one can take longer than the note lasts.
    memory.NoteStillRunning(site.TaskKey, taskId, (std::max)(now, JiraBulkTaskMemory::Clock::now()));
    LOG_INFO("JiraClient: an edit waits for bulk edit task=%s", taskId.c_str());
    return BulkEditStillRunning();
}

class BulkEditRun {
  public:
    BulkEditRun(const JiraBulkSite& site, const std::string& fieldId, const nlohmann::json& payload,
                const std::vector<std::string>& issueIds, const std::function<bool()>& shouldStop,
                const JiraBulkTiming& timing)
        : site_(site), fieldId_(fieldId), payload_(payload), shouldStop_(shouldStop), timing_(timing),
          ids_(issueIds.size()) {
        TrackerError notFound = TrackerErrorNotFound("Jira did not return this issue", 0);
        notFound.RequestNotSent = true;
        out_.Rows = MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied, notFound);
    }

    JiraBulkOutcome Run(const nlohmann::json& fieldInput) {
        ResolveIds();
        if (SentIds().empty()) {
            return std::move(out_);
        }
        // Remembered before the check for earlier bulk edits: of two that start together, the later one sees the other.
        Hold hold(site_.TaskKey);
        JiraBulkTaskMemory::Instance().Remember(site_.TaskKey, hold.Name, fieldId_, SentIssues());
        LeaveOutBusyRows(hold.Name);
        const std::vector<std::string> sent = SentIds();
        if (sent.empty()) {
            return std::move(out_);
        }
        if (Stopped()) { // checked here because a cancel inside the POST could not be told from a lost answer
            SetSentRows(TrackerBulkRowState::NotApplied, TrackerErrorCancelled());
            return std::move(out_);
        }
        // Built before the entry is kept: text that is not UTF-8 throws here, and then nothing was sent.
        const std::string body = BuildBulkEditBody(fieldId_, fieldInput, sent).dump();
        // Other writers of these cells must know of the write from the moment it is sent: Jira may reach a cell after a
        // newer value was saved there.
        hold.Keep = true;
        const std::string taskId = Submit(body, sent.size());
        const bool answerLost = taskId.empty() && HasOpenRow(); // otherwise Jira refused the write
        if (!taskId.empty()) {
            JiraBulkTaskMemory::Instance().Replace(site_.TaskKey, hold.Name, taskId, SentIssues(),
                                                   Clock::now() + JiraBulkTaskMemory::MaxAge());
            hold.Name = taskId;
            FollowTask(taskId);
        }
        ReadBackOpenRows(taskId);
        if (answerLost) { // a row that shows our value may have held it before: Jira may still be about to write it
            JiraBulkTaskMemory::Instance().Replace(site_.TaskKey, hold.Name, hold.Name, SentIssues(),
                                                   Clock::now() + std::chrono::milliseconds(timing_.LostAnswerHoldMs));
        } else if (ended_ || taskId.empty()) {
            hold.Keep = false;
        }
        const auto applied = std::count_if(out_.Rows.begin(), out_.Rows.end(), [](const TrackerBulkRowResult& row) {
            return row.State == TrackerBulkRowState::Applied;
        });
        LOG_INFO("JiraClient::BulkUpdateField: field=%s issues=%zu confirmed=%zu task=%s ended=%d", fieldId_.c_str(),
                 sent.size(), static_cast<std::size_t>(applied), taskId.c_str(), ended_ ? 1 : 0);
        return std::move(out_);
    }

  private:
    typedef JiraBulkTaskMemory::Clock Clock;

    // This bulk edit's entry in JiraBulkTaskMemory. It goes with the run, unless Jira may write later.
    struct Hold {
        explicit Hold(const std::string& siteKey) : SiteKey(siteKey) {
            static std::atomic<unsigned long long> requests{0};
            Name = kBeingSent + std::to_string(++requests);
        }
        ~Hold() {
            if (!Keep) {
                JiraBulkTaskMemory::Instance().Forget(SiteKey, Name);
            }
        }
        Hold(const Hold&) = delete;
        Hold& operator=(const Hold&) = delete;
        const std::string& SiteKey;
        std::string Name;
        bool Keep = false;
    };

    bool Stopped() const { return shouldStop_ && shouldStop_(); }

    static void SetRow(TrackerBulkRowResult& row, TrackerBulkRowState state, const TrackerError& error) {
        row.State = state;
        row.Error = error;
    }

    void SetSentRows(TrackerBulkRowState state, const TrackerError& error) {
        for (std::size_t i = 0; i < ids_.size(); ++i) {
            if (!ids_[i].empty()) {
                SetRow(out_.Rows[i], state, error);
            }
        }
    }

    std::vector<std::string> SentIds() const {
        std::vector<std::string> unique;
        std::unordered_set<std::string> seen;
        for (const std::string& id : ids_) {
            if (!id.empty() && seen.insert(id).second) {
                unique.push_back(id);
            }
        }
        return unique;
    }

    // A key that Jira does not return (moved, deleted, no permission) stays NotApplied: a single save says why.
    void ResolveIds() {
        for (std::size_t first = 0; first < ids_.size(); first += kBulkFetchMaxIssues) {
            const std::size_t end = (std::min)(ids_.size(), first + kBulkFetchMaxIssues);
            std::vector<std::string> keys;
            for (std::size_t i = first; i < end; ++i) {
                keys.push_back(out_.Rows[i].IssueId);
            }
            const Result<nlohmann::json, TrackerError> answer = FetchIssues(site_, keys, fieldId_, shouldStop_);
            if (!answer) {
                TrackerError error = answer.error();
                error.RequestNotSent = true; // the write was not sent; the kind says whether waiting can help
                LOG_ERROR("JiraClient::BulkUpdateField: %s", error.Detail.c_str());
                for (std::size_t i = 0; i < ids_.size(); ++i) {
                    ids_[i].clear();
                    out_.Rows[i].Error = error;
                }
                return;
            }
            const std::unordered_map<std::string, std::string> ids = MapIssueKeysToIds(answer.value());
            for (std::size_t i = first; i < end; ++i) {
                const auto found = ids.find(out_.Rows[i].IssueId);
                if (found != ids.end()) {
                    ids_[i] = found->second;
                }
            }
        }
    }

    // An earlier bulk edit that still runs could write its value after this one. Each such task is asked once.
    void LeaveOutBusyRows(const std::string& ownName) {
        std::unordered_map<std::string, TrackerError> asked;
        for (std::size_t i = 0; i < ids_.size(); ++i) {
            if (ids_[i].empty()) {
                continue;
            }
            for (const std::string& taskId :
                 JiraBulkTaskMemory::Instance().TasksBefore(site_.TaskKey, fieldId_, ids_[i], ownName)) {
                auto answer = asked.find(taskId);
                if (answer == asked.end()) {
                    answer = asked.emplace(taskId, CheckTaskEnded(site_, taskId, shouldStop_, Clock::now())).first;
                }
                if (!answer->second.IsOk()) {
                    SetRow(out_.Rows[i], TrackerBulkRowState::NotApplied, answer->second);
                    ids_[i].clear();
                    break;
                }
            }
        }
    }

    // Sends the write once. Returns the id of Jira's task; without one, every sent row says what is known.
    std::string Submit(const std::string& requestBody, std::size_t issueCount) {
        const cpr::Response response =
            TrackerPostLogged(kClient, site_.Base + "/rest/api/3/bulk/issues/fields", site_.Headers, requestBody);
        if (response.status_code != 201 && response.status_code != 200) {
            const TrackerError error = RejectedResponse("Bulk edit", response);
            LOG_WARN("JiraClient::BulkUpdateField: field=%s issues=%zu: %s", fieldId_.c_str(), issueCount,
                     error.Detail.c_str());
            out_.BulkRefused = (error.Kind == TrackerErrorKind::Auth && error.HttpStatus == 403) ||
                               error.Kind == TrackerErrorKind::NotFound;
            SetSentRows(error.ProvablyNotApplied() ? TrackerBulkRowState::NotApplied : TrackerBulkRowState::Unknown,
                        error);
            return std::string();
        }
        const Result<nlohmann::json, TrackerError> body = ReadBody("Bulk edit", response);
        const std::string taskId = body ? ParseBulkTaskId(body.value()) : std::string();
        SetSentRows(TrackerBulkRowState::Unknown,
                    taskId.empty() ? TrackerErrorParse("Jira started a bulk edit without naming its task")
                                   : TrackerErrorUnknown("Jira has not finished this bulk edit yet"));
        return taskId;
    }

    // Leaves the rows alone that were already read back with our value.
    void SettleFrom(const BulkTaskProgress& progress) {
        ended_ = true;
        for (std::size_t i = 0; i < ids_.size(); ++i) {
            if (out_.Rows[i].State != TrackerBulkRowState::Unknown) {
                continue;
            }
            const auto failed = progress.FailedReasons.find(ids_[i]);
            if (progress.ProcessedIds.count(ids_[i]) != 0) {
                SetRow(out_.Rows[i], TrackerBulkRowState::Applied, TrackerError::Ok());
            } else if (failed != progress.FailedReasons.end()) {
                const std::string why = failed->second.empty() ? std::string(".") : ": " + failed->second;
                SetRow(out_.Rows[i], TrackerBulkRowState::Rejected,
                       TrackerErrorInvalidRequest("Jira did not change this issue" + why));
            } else {
                SetRow(out_.Rows[i], TrackerBulkRowState::Unknown,
                       TrackerErrorUnknown("Jira's answer does not list this issue"));
            }
        }
    }

    // Asks for the task's status until it has ended and its answer has settled every row, or until following it is
    // given up. The limits also end a request that is under way, so retries cannot stretch them.
    void FollowTask(const std::string& taskId) {
        const Clock::time_point started = Clock::now();
        Clock::time_point lastProgress = started;
        const std::function<bool()> giveUp = [&]() {
            const Clock::time_point now = Clock::now();
            return Stopped() || now - lastProgress >= std::chrono::milliseconds(timing_.StallLimitMs) ||
                   now - started >= std::chrono::milliseconds(timing_.FollowLimitMs);
        };
        std::string seen;
        for (std::size_t round = 0;; ++round) {
            const long delayMs = timing_.PollDelaysMs[(std::min)(round, timing_.PollDelaysMs.size() - 1)];
            if (!tracker::WaitUnlessStopped(delayMs, giveUp)) {
                LOG_WARN("JiraClient::BulkUpdateField: task=%s is still running (%s); not waiting any longer",
                         taskId.c_str(), seen.c_str());
                return;
            }
            const Result<BulkTaskProgress, TrackerError> progress = FetchTask(site_, taskId, giveUp);
            if (progress && progress.value().Ended) {
                SettleFrom(progress.value());
                return;
            }
            if (!progress && !progress.error().IsRetryable() && !giveUp()) {
                LOG_WARN("JiraClient::BulkUpdateField: task=%s: %s", taskId.c_str(), progress.error().Detail.c_str());
                return;
            }
            const std::string state =
                progress ? progress.value().Status + std::to_string(progress.value().Percent) : seen;
            if (state != seen) {
                seen = state;
                lastProgress = Clock::now();
            }
        }
    }

    // The ids and keys of the rows of this write.
    std::unordered_set<std::string> SentIssues() const {
        std::unordered_set<std::string> issues;
        for (std::size_t i = 0; i < ids_.size(); ++i) {
            if (!ids_[i].empty()) {
                issues.insert(ids_[i]);
                issues.insert(out_.Rows[i].IssueId);
            }
        }
        return issues;
    }

    bool HasOpenRow() const {
        return std::any_of(out_.Rows.begin(), out_.Rows.end(),
                           [](const TrackerBulkRowResult& row) { return row.State == TrackerBulkRowState::Unknown; });
    }

    // A row whose result is missing counts as saved when Jira shows our value. Another value means "not changed" only
    // after the task has ended; before that, Jira may still write it.
    void ReadBackOpenRows(const std::string& taskId) {
        const bool endedBefore = ended_;
        const Clock::time_point started = Clock::now();
        const std::function<bool()> giveUp = [&]() {
            return Stopped() || Clock::now() - started >= std::chrono::milliseconds(timing_.ReadBackLimitMs);
        };
        for (std::size_t round = 0; round < timing_.RereadDelaysMs.size() && HasOpenRow(); ++round) {
            const long delayMs = round == 0 && endedBefore ? 0 : timing_.RereadDelaysMs[round];
            if (!tracker::WaitUnlessStopped(delayMs, giveUp)) {
                return;
            }
            if (!ended_ && !taskId.empty()) {
                const Result<BulkTaskProgress, TrackerError> progress = FetchTask(site_, taskId, giveUp);
                if (progress && progress.value().Ended) {
                    SettleFrom(progress.value());
                }
            }
            ReadBackOnce(giveUp);
        }
    }

    void ReadBackOnce(const std::function<bool()>& giveUp) {
        std::vector<std::string> open;
        for (std::size_t i = 0; i < ids_.size(); ++i) {
            if (out_.Rows[i].State == TrackerBulkRowState::Unknown) {
                open.push_back(ids_[i]);
            }
        }
        for (std::size_t first = 0; first < open.size(); first += kBulkFetchMaxIssues) {
            const std::size_t end = (std::min)(open.size(), first + kBulkFetchMaxIssues);
            const std::vector<std::string> some(open.begin() + static_cast<std::ptrdiff_t>(first),
                                                open.begin() + static_cast<std::ptrdiff_t>(end));
            const Result<nlohmann::json, TrackerError> answer = FetchIssues(site_, some, fieldId_, giveUp);
            if (!answer) {
                LOG_WARN("JiraClient::BulkUpdateField: %s", answer.error().Detail.c_str());
                return;
            }
            if (!answer.value().is_object() || !answer.value().contains("issues") ||
                !answer.value()["issues"].is_array()) {
                return;
            }
            for (const nlohmann::json& issue : answer.value()["issues"]) {
                SettleFromIssue(issue);
            }
        }
    }

    void SettleFromIssue(const nlohmann::json& issue) {
        const std::string id = ReadIssueId(issue);
        const BulkValueMatch match = CompareIssueValue(issue, fieldId_, payload_);
        for (std::size_t i = 0; i < ids_.size(); ++i) {
            if (out_.Rows[i].State != TrackerBulkRowState::Unknown || ids_[i] != id) {
                continue;
            }
            if (match == BulkValueMatch::Holds) {
                SetRow(out_.Rows[i], TrackerBulkRowState::Applied, TrackerError::Ok());
            } else if (match == BulkValueMatch::Differs && ended_) {
                SetRow(out_.Rows[i], TrackerBulkRowState::Rejected,
                       TrackerErrorInvalidRequest("Jira could not open or edit this issue."));
            }
        }
    }

    const JiraBulkSite& site_;
    const std::string fieldId_;
    const nlohmann::json& payload_;
    const std::function<bool()>& shouldStop_;
    const JiraBulkTiming& timing_;
    JiraBulkOutcome out_;
    std::vector<std::string> ids_; ///< Jira's id per row; empty when the row is not part of the write
    bool ended_ = false;           ///< Jira writes nothing more for this bulk edit
};

} // namespace

JiraBulkSite MakeJiraBulkSite(const TrackerConfig& cfg) {
    JiraBulkSite site;
    site.Base = NormalizeBaseUrl(cfg.Domain);
    site.Headers = BuildTrackerHeaders(cfg, true);
    site.TaskKey = ToLowerAsciiCopy(site.Base);
    site.Key = site.TaskKey + '\n' + ToLowerAsciiCopy(cfg.Email);
    return site;
}

JiraBulkOutcome RunJiraBulkEdit(const JiraBulkSite& site, const TrackerField& field, const nlohmann::json& payload,
                                const std::vector<std::string>& issueIds, const std::function<bool()>& shouldStop,
                                const JiraBulkTiming& timing) {
    JiraBulkOutcome nothingSent;
    if (shouldStop && shouldStop()) {
        nothingSent.Rows = MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied, TrackerErrorCancelled());
        return nothingSent;
    }
    const nlohmann::json fieldInput = BuildBulkFieldInput(field, payload);
    if (issueIds.empty() || issueIds.size() > kBulkEditMaxRows || fieldInput.is_null() || timing.PollDelaysMs.empty()) {
        nothingSent.Rows =
            MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied,
                                TrackerErrorInvalidRequest("Jira cannot take this value for many issues at once"));
        return nothingSent;
    }
    return BulkEditRun(site, field.Id, payload, issueIds, shouldStop, timing).Run(fieldInput);
}

TrackerError CheckNoBulkEditRunning(const JiraBulkSite& site, const std::vector<std::string>& fieldIds,
                                    const std::string& issueIdOrKey, const std::function<bool()>& cancelled,
                                    std::chrono::steady_clock::time_point now) {
    for (const std::string& fieldId : fieldIds) {
        for (const std::string& taskId :
             JiraBulkTaskMemory::Instance().TasksFor(site.TaskKey, fieldId, issueIdOrKey, now)) {
            const TrackerError running = CheckTaskEnded(site, taskId, cancelled, now);
            if (!running.IsOk()) {
                return running;
            }
        }
    }
    return TrackerError::Ok();
}

} // namespace jira
} // namespace smatchet

bool JiraClient::IsBulkEditRefused(const std::string& siteKey) const {
    std::lock_guard<std::mutex> lock(bulkEditRefusedMutex_);
    return bulkEditRefusedFor_ == siteKey;
}

TrackerBulkLimits JiraClient::BulkFieldEditLimits(const TrackerField& field,
                                                  const std::vector<std::string>& values) const {
    TrackerBulkLimits limits;
    nlohmann::json value;
    std::string error;
    if (!TrackerFieldPayload::BuildValue(field, values, value, error)) {
        return limits;
    }
    const TrackerConfig loaded = ConfigManager::Load();
    TrackerConfig siteCfg;
    TrackerError siteError;
    const TrackerConfig& cfg = SiteConfig(loaded, siteCfg, siteError);
    // Jira Server and Data Center have no bulk edit. A Cloud site under a domain of its own cannot be told from them.
    if (!siteError.IsOk() ||
        !smatchet::jira_links::IsAtlassianCloudAuthority(smatchet::jira_links::ConfiguredSiteAuthority(cfg.Domain)) ||
        IsBulkEditRefused(smatchet::jira::MakeJiraBulkSite(cfg).Key)) {
        return limits;
    }
    nlohmann::json payload = nlohmann::json::object();
    payload[field.Id] = std::move(value);
    if (!smatchet::jira::BuildBulkFieldInput(field, payload).is_null()) {
        limits.MinRows = smatchet::jira::kBulkEditMinRows;
        limits.MaxRows = smatchet::jira::kBulkEditMaxRows;
    }
    return limits;
}

std::vector<TrackerBulkRowResult> JiraClient::BulkUpdateField(const TrackerField& field,
                                                              const std::vector<std::string>& /*values*/,
                                                              const nlohmann::json& payload,
                                                              const std::vector<std::string>& issueIds,
                                                              const std::function<bool()>& shouldStop) {
    // One load for the whole bulk edit: the same site and account for the lookup, the write and the read-back.
    const TrackerConfig loaded = ConfigManager::Load();
    TrackerConfig siteCfg;
    TrackerError siteError;
    const TrackerConfig& cfg = AuthedSiteConfig(loaded, siteCfg, siteError);
    if (!siteError.IsOk()) {
        return MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied, siteError);
    }
    const smatchet::jira::JiraBulkSite site = smatchet::jira::MakeJiraBulkSite(cfg);
    if (IsBulkEditRefused(site.Key)) { // refused for an earlier part of the same job
        return MakeTrackerBulkRows(issueIds, TrackerBulkRowState::NotApplied,
                                   TrackerErrorInvalidRequest("Jira refused bulk edits for this account"));
    }
    smatchet::jira::JiraBulkOutcome outcome =
        smatchet::jira::RunJiraBulkEdit(site, field, payload, issueIds, shouldStop, smatchet::jira::JiraBulkTiming());
    if (outcome.BulkRefused) {
        LOG_WARN("JiraClient: this account cannot use bulk edits on %s; sending the issues one by one from now on",
                 cfg.Domain.c_str());
        std::lock_guard<std::mutex> lock(bulkEditRefusedMutex_);
        bulkEditRefusedFor_ = site.Key;
    }
    return std::move(outcome.Rows);
}
