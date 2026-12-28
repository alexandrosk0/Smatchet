// FieldEditPipelineService::CommitBatchOrQueue (docs/plans/bulk-edit-one-request.md): one value for many issues, in one
// request where the tracker has one. Fakes only: no AppController, ImGui, HTTP or SQLite.

#include "../support/FakeEditMetaDeps.h"
#include "../support/FakeFieldEditDeps.h"
#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "BackendAuditTrail.h"
#include "Config/CacheBackendKeyPure.h"
#include "Config/ConfigManager.h"
#include "EditMetaCacheService.h"
#include "FieldEditBulkPure.h"
#include "FieldEditPipelineService.h"
#include "IssueTransitionsCacheService.h"
#include "Tracker/TrackerFieldSchema.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <fstream>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

using smatchet_tests::FakeEditMetaDeps;
using smatchet_tests::FakeFieldEditDeps;
using smatchet_tests::FakeTrackerClient;
using smatchet_tests::OfflineQueueTestEnvGuard;

namespace {

using Kind = FieldEditCommitKind;
using State = TrackerBulkRowState;

std::string Key(std::size_t n) { return "ABC-" + std::to_string(n); }

struct BatchRig {
    OfflineQueueTestEnvGuard Env;
    FakeFieldEditDeps Deps;
    FakeEditMetaDeps EditMetaDeps;
    EditMetaCacheService EditMeta{EditMetaDeps};
    IssueTransitionsCacheService Transitions{EditMetaDeps};
    FieldEditPipelineService Svc{Deps, EditMeta, Transitions};
    FieldEditBatchRequest Batch;
    std::vector<FieldEditCommitOutcome> Out;
    std::vector<int> Reports;

    // `rows` status edits of ABC-1.., on a tracker that takes 2 to `maxRows` in one request.
    explicit BatchRig(std::size_t rows, std::size_t maxRows = 50) {
        EditMetaDeps.BackendImpl = Deps.BackendImpl;
        Deps.Fake()->BulkLimits.MinRows = 2;
        Deps.Fake()->BulkLimits.MaxRows = maxRows;
        Batch.Field.Id = "status";
        Batch.Field.Name = "Status";
        Batch.Field.Family = TrackerFieldFamily::Status;
        TrackerFieldOption option;
        option.Id = "2";
        option.Value = "In Progress";
        Batch.Field.AllowedValueOptions.push_back(option);
        Batch.Values = {"2"};
        Batch.Target = Deps.FocusedTarget();
        for (std::size_t n = 1; n <= rows; ++n) {
            FieldEditRowRequest row;
            row.IssueId = Key(n);
            row.OriginalValue = "To Do";
            row.HasOriginalValue = true;
            Batch.Rows.push_back(row);
        }
    }

    void Run(const std::function<bool()>& shouldStop = nullptr) {
        Out.assign(Batch.Rows.size(), FieldEditCommitOutcome());
        Reports.assign(Batch.Rows.size(), 0);
        Svc.CommitBatchOrQueue(Batch, shouldStop, [this](std::size_t i, FieldEditCommitOutcome&& outcome) {
            ++Reports.at(i);
            Out.at(i) = std::move(outcome);
        });
        for (const int reports : Reports) {
            CHECK(reports == 1);
        }
    }

    std::size_t Count(Kind kind) const {
        std::size_t n = 0;
        for (const FieldEditCommitOutcome& o : Out) {
            n += o.Kind == kind ? 1u : 0u;
        }
        return n;
    }

    // All rows answered with one state and error.
    void Answer(State state, const TrackerError& error) {
        Deps.Fake()->OnBulkUpdate = [state, error](const std::vector<std::string>& ids, const std::function<bool()>&) {
            return MakeTrackerBulkRows(ids, state, error);
        };
    }

    std::size_t BulkCalls() { return Deps.Fake()->BulkUpdateCalls.size(); }
    std::size_t SingleCalls() { return Deps.Fake()->UpdateIssueFieldsCallCount(); }
};

} // namespace

TEST_CASE("CommitBatchOrQueue saves many rows with one request and one audit pair per row") {
    BatchRig rig(5);
    rig.Run();
    CHECK(rig.Count(Kind::SavedOnline) == 5);
    CHECK(rig.Out[3].Apply.Ok);
    CHECK(rig.Out[3].Apply.UpdatedDisplayValues.count("status") == 1);
    CHECK(rig.BulkCalls() == 1);
    CHECK(rig.SingleCalls() == 0);
    CHECK(rig.Deps.DeferredNotifyCalls == 1);

    REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(5)));
    const auto events = BackendAuditTrail::ReadRecentEvents(100);
    REQUIRE(events.has_value());
    std::map<std::string, int> perIssue;
    for (const nlohmann::json& event : events.value()) {
        ++perIssue[event.dump().find("ABC-1\"") != std::string::npos ? "first" : "other"];
    }
    CHECK(events.value().size() == 10);
    CHECK(perIssue["first"] == 2);
}

TEST_CASE("CommitBatchOrQueue splits any number of rows into chunks") {
    BatchRig rig(500);
    rig.Run();
    CHECK(rig.Count(Kind::SavedOnline) == 500);
    CHECK(rig.BulkCalls() == 10);
    CHECK(rig.Deps.Fake()->BulkUpdateCalls.back().size() == 50);
}

TEST_CASE("CommitBatchOrQueue sends rows alone where there is no bulk request or too few rows") {
    SUBCASE("no bulk request") {
        BatchRig rig(3, 0);
        CHECK(rig.Svc.BulkChunkSize(rig.Batch.Target, rig.Batch.Field, rig.Batch.Values) == 0);
        rig.Run();
        CHECK(rig.BulkCalls() == 0);
        CHECK(rig.SingleCalls() == 3);
        CHECK(rig.Count(Kind::SavedOnline) == 3);
    }
    SUBCASE("too few rows, and the last chunk of a longer batch") {
        BatchRig rig(4, 3);
        rig.Run();
        CHECK(rig.BulkCalls() == 1);
        CHECK(rig.SingleCalls() == 1);
        CHECK(rig.Count(Kind::SavedOnline) == 4);
    }
    SUBCASE("a tracker whose write replaces every assignee is read first, row by row") {
        BatchRig rig(3);
        rig.Batch.Field.Id = "assignee";
        CHECK(rig.Svc.BulkChunkSize(rig.Batch.Target, rig.Batch.Field, rig.Batch.Values) == 50);
        rig.Deps.Fake()->SetReplacesAllAssignees(true);
        CHECK(rig.Svc.BulkChunkSize(rig.Batch.Target, rig.Batch.Field, rig.Batch.Values) == 0);
    }
}

TEST_CASE("CommitBatchOrQueue keeps rows that need their own checks out of the request") {
    BatchRig rig(5);
    std::string error;
    PendingFieldEditRecord queued;
    queued.BackendKey = "Jira";
    queued.IssueKey = Key(2);
    queued.FieldId = "status";
    queued.FieldsPayloadJson = "{}";
    REQUIRE(rig.Deps.EnqueueOfflineFieldEdit(queued, error) != 0);
    rig.Batch.Rows[3].QueueBehindPending = true; // an undo
    rig.Batch.Rows[4].IssueId.clear();
    rig.Run();
    REQUIRE(rig.BulkCalls() == 1);
    CHECK(rig.Deps.Fake()->BulkUpdateCalls[0] == std::vector<std::string>{Key(1), Key(3)});
    CHECK(rig.SingleCalls() == 2);
    CHECK(rig.Count(Kind::SavedOnline) == 4);
    CHECK(rig.Out[4].Error == "Issue id is empty.");
}

TEST_CASE("CommitBatchOrQueue offline, read-only and quitting send nothing") {
    SUBCASE("offline: every row is queued") {
        BatchRig rig(4);
        rig.Deps.ConnectivityImpl = TrackerConnectivityState::TransportDown;
        rig.Run();
        CHECK(rig.Count(Kind::QueuedOffline) == 4);
        CHECK(rig.Deps.Enqueued.size() == 4);
        CHECK(rig.BulkCalls() + rig.SingleCalls() == 0);
    }
    SUBCASE("read-only: every row is refused") {
        BatchRig rig(4);
        std::ofstream(ConfigManager::GetUserDataDirectory() + "smatchet_config.json", std::ios::trunc)
            << "{\"read_only_mode\":true}";
        ConfigManager::InvalidateCache();
        rig.Run();
        CHECK(rig.Count(Kind::Failed) == 4);
        CHECK(rig.Out[0].Error.find("Read-only") != std::string::npos);
        CHECK(rig.BulkCalls() + rig.SingleCalls() == 0);
    }
    SUBCASE("quitting: every row is queued") {
        BatchRig rig(4);
        rig.Run([]() { return true; });
        CHECK(rig.Count(Kind::QueuedOffline) == 4);
        CHECK(rig.BulkCalls() + rig.SingleCalls() == 0);
    }
}

TEST_CASE("CommitBatchOrQueue queues each row with its own conflict base") {
    BatchRig rig(3);
    rig.Batch.Rows[0].OriginalValue = "To Do";
    rig.Batch.Rows[1].OriginalValue = "Blocked";
    rig.Batch.Rows[1].OriginalRichValue = "{\"rich\":2}";
    rig.Batch.Rows[2].OriginalValue.clear();
    rig.Batch.Rows[2].HasOriginalValue = false;
    SUBCASE("queued without a request") { rig.Deps.ConnectivityImpl = TrackerConnectivityState::TransportDown; }
    SUBCASE("queued after the bulk request was throttled") {
        rig.Answer(State::NotApplied, TrackerErrorRateLimited("slow down"));
    }
    rig.Run();
    REQUIRE(rig.Deps.Enqueued.size() == 3);
    CHECK(rig.Deps.Enqueued[0].IssueKey == Key(1));
    CHECK(rig.Deps.Enqueued[0].OriginalValue == "To Do");
    CHECK(rig.Deps.Enqueued[0].OriginalRichValue.empty());
    CHECK(rig.Deps.Enqueued[1].IssueKey == Key(2));
    CHECK(rig.Deps.Enqueued[1].OriginalValue == "Blocked");
    CHECK(rig.Deps.Enqueued[1].OriginalRichValue == "{\"rich\":2}");
    CHECK(rig.Deps.Enqueued[1].HasOriginalValue);
    CHECK(rig.Deps.Enqueued[2].OriginalValue.empty());
    CHECK_FALSE(rig.Deps.Enqueued[2].HasOriginalValue);
}

TEST_CASE("CommitBatchOrQueue gives each row the result the tracker gave it") {
    BatchRig rig(4);
    rig.Deps.Fake()->OnBulkUpdate = [](const std::vector<std::string>& ids, const std::function<bool()>&) {
        std::vector<TrackerBulkRowResult> rows = MakeTrackerBulkRows(ids, State::Applied, TrackerError::Ok());
        rows[1].State = State::Rejected;
        rows[1].Error = TrackerErrorInvalidRequest("status is not on the screen");
        rows[2].State = State::NotApplied;
        rows[2].Error = TrackerErrorNotFound("not found");
        rows[3].State = State::Unknown;
        rows[3].Error = TrackerErrorParse("unreadable");
        return rows;
    };
    rig.Run();
    CHECK(rig.Out[0].Kind == Kind::SavedOnline);
    CHECK(rig.Out[1].Kind == Kind::Failed);
    CHECK(rig.Out[1].Error == "status is not on the screen");
    CHECK_FALSE(rig.Out[1].Unconfirmed);
    CHECK(rig.Out[2].Kind == Kind::SavedOnline); // sent alone
    CHECK(rig.Out[3].Kind == Kind::Failed);
    CHECK(rig.Out[3].Unconfirmed);
    REQUIRE(rig.SingleCalls() == 1);
    CHECK(rig.Deps.Fake()->UpdateIssueFieldsCalls()[0].IssueId == Key(3));
    CHECK(rig.Deps.Enqueued.empty());
}

TEST_CASE("CommitBatchOrQueue: when only some of 50 issues are saved, exactly the others are failed or queued") {
    BatchRig rig(50);
    rig.Deps.Fake()->OnBulkUpdate = [](const std::vector<std::string>& ids, const std::function<bool()>&) {
        std::vector<TrackerBulkRowResult> rows = MakeTrackerBulkRows(ids, State::Applied, TrackerError::Ok());
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (i % 5 == 1) {
                rows[i].State = State::Rejected;
                rows[i].Error = TrackerErrorInvalidRequest("refused " + ids[i]);
            } else if (i % 5 == 3) {
                rows[i].State = State::NotApplied;
                rows[i].Error = TrackerErrorRateLimited("slow down");
            }
        }
        return rows;
    };
    rig.Run();
    REQUIRE(rig.Out.size() == 50);
    std::vector<std::string> expectedQueue;
    for (std::size_t i = 0; i < rig.Out.size(); ++i) {
        CAPTURE(i);
        if (i % 5 == 1) {
            CHECK(rig.Out[i].Kind == Kind::Failed);
            CHECK(rig.Out[i].Error == "refused " + Key(i + 1));
        } else if (i % 5 == 3) {
            CHECK(rig.Out[i].Kind == Kind::QueuedOffline);
            expectedQueue.push_back(Key(i + 1));
        } else {
            CHECK(rig.Out[i].Kind == Kind::SavedOnline);
        }
    }
    std::vector<std::string> queue;
    for (const PendingFieldEditRecord& edit : rig.Deps.Enqueued) {
        queue.push_back(edit.IssueKey);
    }
    CHECK(queue == expectedQueue);
    CHECK(rig.BulkCalls() == 1);
    CHECK(rig.SingleCalls() == 0);
}

TEST_CASE("CommitBatchOrQueue sends nothing to another Linear account than the one it began with (#2922)") {
    BatchRig rig(5, 2);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG"; // both workspaces have a team ENG, so the cache key stays the same
    cfg.LinearApiKey = "lin_api_first_workspace";
    ConfigManager::Save(cfg);
    rig.Batch.Target.BackendKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const std::string account = smatchet::cache_keys::QueuedAccountMark(cfg, rig.Batch.Target.BackendKey);
    REQUIRE_FALSE(account.empty());
    const auto signInElsewhere = [&cfg]() {
        cfg.LinearApiKey = "lin_api_second_workspace";
        ConfigManager::Save(cfg);
    };
    std::size_t firstQueued = 0;
    SUBCASE("the key changes while the first request runs: the next chunk and the last single row are queued") {
        firstQueued = 2;
        rig.Deps.Fake()->OnBulkUpdate = [signInElsewhere](const std::vector<std::string>& ids,
                                                          const std::function<bool()>&) {
            signInElsewhere();
            return MakeTrackerBulkRows(ids, State::Applied, TrackerError::Ok());
        };
    }
    SUBCASE("the same, and the first request changed nothing: its rows are not sent alone either") {
        rig.Deps.Fake()->OnBulkUpdate = [signInElsewhere](const std::vector<std::string>& ids,
                                                          const std::function<bool()>&) {
            signInElsewhere();
            return MakeTrackerBulkRows(ids, State::NotApplied, TrackerErrorNotFound("not found"));
        };
    }
    rig.Run();
    CHECK(rig.BulkCalls() == 1);
    CHECK(rig.SingleCalls() == 0);
    CHECK(rig.Count(Kind::SavedOnline) == firstQueued);
    REQUIRE(rig.Deps.Enqueued.size() == 5 - firstQueued);
    for (std::size_t i = 0; i < rig.Deps.Enqueued.size(); ++i) {
        CHECK(rig.Deps.Enqueued[i].IssueKey == Key(firstQueued + i + 1));
        CHECK(rig.Deps.Enqueued[i].QueuedAccount == account); // the replay waits until that account is back
    }
}

TEST_CASE("CommitBatchOrQueue sends nothing to another site than the one it began with") {
    BatchRig rig(5, 2);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_one_workspace";
    ConfigManager::Save(cfg);
    rig.Batch.Target.BackendKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const auto switchTeam = [&cfg]() {
        cfg.LinearTeamKey = "OPS";
        ConfigManager::Save(cfg);
    };
    std::size_t queued = 5;
    SUBCASE("the team changes while the first request runs: the next chunk is not sent") {
        queued = 3;
        rig.Deps.Fake()->OnBulkUpdate = [switchTeam](const std::vector<std::string>& ids,
                                                     const std::function<bool()>&) {
            switchTeam();
            return MakeTrackerBulkRows(ids, State::Applied, TrackerError::Ok());
        };
    }
    SUBCASE("the team changes after a refused sign-in: the rest waits for the first team and does not fail") {
        queued = 4;
        TrackerError refused = TrackerErrorAuth("key revoked");
        refused.RequestNotSent = true;
        rig.Answer(State::NotApplied, refused);
        rig.Deps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorAuth("key revoked"));
        rig.Batch.Refresh = [switchTeam](FieldEditRowRequest& row) {
            if (row.IssueId == Key(2)) {
                switchTeam();
            }
        };
    }
    rig.Run();
    CHECK(rig.BulkCalls() == 1);
    CHECK(rig.SingleCalls() == (queued == 4 ? 1u : 0u));
    CHECK(rig.Count(Kind::QueuedOffline) == queued);
    REQUIRE(rig.Deps.Enqueued.size() == queued);
    for (const PendingFieldEditRecord& edit : rig.Deps.Enqueued) {
        CHECK(edit.BackendKey == rig.Batch.Target.BackendKey);
    }
}

TEST_CASE("CommitBatchOrQueue: the later batches of one bulk edit keep the account it was made with (#2922)") {
    BatchRig rig(2);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "Linear";
    cfg.LinearTeamKey = "ENG";
    cfg.LinearApiKey = "lin_api_first_workspace";
    ConfigManager::Save(cfg);
    rig.Batch.Target.BackendKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    const std::string account = smatchet::cache_keys::QueuedAccountMark(cfg, rig.Batch.Target.BackendKey);
    rig.Batch.Target.QueuedAccount = account; // latched when the user picked the value
    rig.Run();
    CHECK(rig.Count(Kind::SavedOnline) == 2);

    // The grid sends the next rows as a batch of its own, by now with another key in the settings.
    cfg.LinearApiKey = "lin_api_second_workspace";
    ConfigManager::Save(cfg);
    std::size_t reported = 0;
    Kind expected = Kind::QueuedOffline;
    SUBCASE("they are queued") {}
    SUBCASE("a field that cannot be queued fails and says why") {
        rig.Batch.Field = TrackerField();
        rig.Batch.Field.Id = "attachment";
        REQUIRE_FALSE(FieldEditPipelineService::FieldEditSupportsOfflineQueue(rig.Batch.Field));
        expected = Kind::Failed;
    }
    rig.Svc.CommitBatchOrQueue(rig.Batch, nullptr, [&](std::size_t, FieldEditCommitOutcome&& outcome) {
        ++reported;
        CHECK(outcome.Kind == expected);
        CHECK(outcome.HeldForAccount == (expected == Kind::QueuedOffline)); // the summary says why it waits
        CHECK((expected == Kind::QueuedOffline) == (outcome.Error.find("API key") == std::string::npos));
    });
    CHECK(reported == 2);
    CHECK(rig.BulkCalls() == 1);
    CHECK(rig.SingleCalls() == 0);
    CHECK(rig.Deps.Enqueued.size() == (expected == Kind::QueuedOffline ? 2u : 0u));
    for (const PendingFieldEditRecord& edit : rig.Deps.Enqueued) {
        CHECK(edit.QueuedAccount == account);
    }
}

TEST_CASE("CommitBatchOrQueue: every row waits when the settings name another GitHub server (#3444)") {
    BatchRig rig(3);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubBaseUrl = "https://git.example.com/api/v3";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    rig.Batch.Target.BackendKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    cfg.GitHubBaseUrl = "https://api.github.com";
    ConfigManager::Save(cfg);
    for (const std::size_t together : {std::size_t(0), std::size_t(3)}) { // as GitHub does now, and in one request
        CAPTURE(together);
        rig.Deps.Fake()->BulkLimits.MaxRows = together;
        std::size_t held = 0;
        rig.Svc.CommitBatchOrQueue(rig.Batch, nullptr, [&held](std::size_t, FieldEditCommitOutcome&& outcome) {
            held += outcome.Kind == Kind::QueuedOffline && outcome.HeldForSite ? 1u : 0u;
        });
        CHECK(held == 3);
    }
    CHECK(rig.BulkCalls() == 0);
    CHECK(rig.SingleCalls() == 0);
}

TEST_CASE("CommitBatchOrQueue: a server change after a lost connection is the reason the later rows give (#3444)") {
    BatchRig rig(3, 0);
    TrackerConfig cfg = ConfigManager::Load();
    cfg.TrackerType = "GitHub";
    cfg.GitHubBaseUrl = "https://git.example.com/api/v3";
    cfg.GitHubOwner = "octo";
    cfg.GitHubRepo = "one";
    ConfigManager::Save(cfg);
    rig.Batch.Target.BackendKey = smatchet::cache_keys::TrackerCacheBackendKey(cfg);
    rig.Deps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorTransport("timed out"));
    std::vector<bool> held;
    rig.Svc.CommitBatchOrQueue(rig.Batch, nullptr, [&](std::size_t, FieldEditCommitOutcome&& outcome) {
        CHECK(outcome.Kind == Kind::QueuedOffline);
        held.push_back(outcome.HeldForSite);
        cfg.GitHubBaseUrl = "https://api.github.com";
        ConfigManager::Save(cfg);
    });
    CHECK(held == std::vector<bool>{false, true, true});
    CHECK(rig.SingleCalls() == 1);
}

TEST_CASE("CommitBatchOrQueue queues what the tracker cannot take now") {
    BatchRig rig(100);
    SUBCASE("throttled") { rig.Answer(State::NotApplied, TrackerErrorRateLimited("slow down")); }
    SUBCASE("no connection") {
        TrackerError error = TrackerErrorTransport("no route");
        error.RequestNotSent = true;
        rig.Answer(State::NotApplied, error);
    }
    rig.Run();
    CHECK(rig.Count(Kind::QueuedOffline) == 100);
    CHECK(rig.Out[0].QueuedAfterTransportFailure);
    CHECK(rig.Out[0].QueueId != 0);
    CHECK(rig.BulkCalls() == 1); // the second chunk is queued without another try
    CHECK(rig.SingleCalls() == 0);
}

TEST_CASE("CommitBatchOrQueue: a cell that is held back does not stop the other rows") {
    TrackerError busy = TrackerErrorTransport("an earlier bulk edit may still be running");
    busy.RequestNotSent = true;
    busy.WaitsForSetup = true;
    BatchRig rig(4, 2);
    SUBCASE("in the bulk request") {
        rig.Deps.Fake()->OnBulkUpdate = [busy](const std::vector<std::string>& ids, const std::function<bool()>&) {
            std::vector<TrackerBulkRowResult> rows = MakeTrackerBulkRows(ids, State::Applied, TrackerError::Ok());
            if (ids[0] == Key(1)) {
                rows[0].State = State::NotApplied;
                rows[0].Error = busy;
            }
            return rows;
        };
        rig.Run();
        CHECK(rig.BulkCalls() == 2);
    }
    SUBCASE("in a row that is sent alone") {
        rig.Deps.Fake()->BulkLimits.MaxRows = 0;
        rig.Deps.Fake()->EnqueueUpdateIssueFieldsError(busy);
        rig.Run();
        CHECK(rig.SingleCalls() == 4);
    }
    CHECK(rig.Out[0].Kind == Kind::QueuedOffline);
    CHECK_FALSE(rig.Out[0].QueuedAfterTransportFailure); // the tracker was not out of reach
    CHECK(rig.Count(Kind::SavedOnline) == 3);
}

TEST_CASE("CommitBatchOrQueue reads the edit rules of a refused row again") {
    BatchRig rig(3);
    rig.EditMetaDeps.Fake()->SetDefaultIssueEditMetaSuccess({{"status", true}});
    const auto loadRules = [&rig]() {
        for (std::size_t n = 1; n <= 3; ++n) {
            CHECK(rig.EditMeta
                      .EnsureIssueEditMetaLoadedFor(rig.EditMetaDeps.BackendImpl, rig.Batch.Target.BackendKey, Key(n),
                                                    std::string())
                      .has_value());
        }
        return rig.EditMetaDeps.Fake()->FetchIssueEditMetaCallCount();
    };
    const std::size_t before = loadRules();
    CHECK(loadRules() == before); // kept
    rig.Deps.Fake()->OnBulkUpdate = [](const std::vector<std::string>& ids, const std::function<bool()>&) {
        std::vector<TrackerBulkRowResult> rows = MakeTrackerBulkRows(ids, State::Applied, TrackerError::Ok());
        rows[1].State = State::Rejected;
        rows[1].Error = TrackerErrorInvalidRequest("status is not on the screen");
        return rows;
    };
    rig.Run();
    CHECK(loadRules() == before + 1);
}

TEST_CASE("CommitBatchOrQueue refreshes a row right before it is sent alone") {
    BatchRig rig(3, 0); // no bulk request
    rig.Batch.Field = TrackerField();
    rig.Batch.Field.Id = "timeoriginalestimate";
    rig.Batch.Field.Family = TrackerFieldFamily::Text;
    rig.Batch.Values = {"3d"};
    std::string shown = "1d";
    rig.Batch.Refresh = [&shown](FieldEditRowRequest& row) {
        CachedTicket ticket;
        ticket.fieldValues["timeestimate"] = shown;
        FieldEditPipelineService::RefreshSnapshots(ticket, "timeoriginalestimate", row);
    };
    rig.Svc.CommitBatchOrQueue(rig.Batch, nullptr, [&shown](std::size_t i, FieldEditCommitOutcome&& outcome) {
        CHECK(outcome.Kind == Kind::SavedOnline);
        shown = i == 0 ? "2d" : "4h"; // a sync that lands while the job runs
    });
    REQUIRE(rig.SingleCalls() == 3);
    const char* const expected[] = {"1d", "2d", "4h"};
    for (std::size_t i = 0; i < 3; ++i) {
        CHECK(rig.Deps.Fake()->UpdateIssueFieldsCalls()[i].Fields["timetracking"]["remainingEstimate"] == expected[i]);
    }
}

TEST_CASE("RefreshSnapshots: a view that no longer loads the other estimate makes it unknown (#3387)") {
    CachedTicket ticket;
    ticket.fieldValues["timeestimate"] = ""; // loaded, and blank
    FieldEditRowRequest row;
    FieldEditPipelineService::RefreshSnapshots(ticket, "timeoriginalestimate", row);
    CHECK(row.OtherEstimateKnown);
    ticket.fieldValues.erase("timeestimate");
    FieldEditPipelineService::RefreshSnapshots(ticket, "timeoriginalestimate", row);
    CHECK_FALSE(row.OtherEstimateKnown); // so the issue is read before it is written
}

TEST_CASE("CommitBatchOrQueue and a refused sign-in: one row is tried, then the rest fails with its message") {
    BatchRig rig(120); // more than one chunk
    TrackerError refused = TrackerErrorAuth("key revoked");
    refused.RequestNotSent = true;
    rig.Answer(State::NotApplied, refused);
    SUBCASE("the single save is refused too") {
        rig.Deps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorAuth("key revoked"));
        rig.Run();
        CHECK(rig.Count(Kind::Failed) == 120);
        CHECK(rig.Out[0].Error.find("key revoked") != std::string::npos);
        CHECK(rig.Out[119].Error == rig.Out[0].Error);
        CHECK(rig.BulkCalls() == 1);
        CHECK(rig.SingleCalls() == 1);
        CHECK(rig.Deps.Enqueued.empty());
        REQUIRE(BackendAuditTrail::WaitForPendingWrites(std::chrono::seconds(5)));
        const auto events = BackendAuditTrail::ReadRecentEvents(400);
        REQUIRE(events.has_value());
        CHECK(events.value().size() == 240); // a pair per row, also for those that failed without a request
    }
    SUBCASE("the single save fails for a reason of its own: the others are still tried") {
        rig.Deps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorInvalidRequest("not on the screen"));
        rig.Run();
        CHECK(rig.Count(Kind::Failed) == 1);
        CHECK(rig.Count(Kind::SavedOnline) == 119);
    }
    SUBCASE("only the bulk request was refused") {
        rig.Run();
        CHECK(rig.Count(Kind::SavedOnline) == 120);
        CHECK(rig.SingleCalls() == 120);
    }
}

TEST_CASE("CommitBatchOrQueue: one ticket without access does not stop the other rows") {
    BatchRig rig(120);                                                                // more than one chunk
    rig.Answer(State::NotApplied, TrackerErrorAuth("no access to this ticket", 200)); // Linear's FORBIDDEN
    rig.Deps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorAuth("no access to this ticket", 200));
    rig.Run();
    CHECK(rig.Count(Kind::Failed) == 1);
    CHECK(rig.Count(Kind::SavedOnline) == 119);
}

TEST_CASE("CommitBatchOrQueue never queues or resends an unconfirmed row, except when the app quits") {
    BatchRig rig(60);
    rig.Answer(State::Unknown, TrackerErrorTransport("timed out"));
    SUBCASE("running: a warning per row, and the next chunk is not sent into the same trouble") {
        rig.Run();
        CHECK(rig.Count(Kind::Failed) == 50);
        CHECK(rig.Out[49].Unconfirmed);
        CHECK(rig.Out[50].Kind == Kind::QueuedOffline);
        CHECK(rig.BulkCalls() == 1);
        CHECK(rig.SingleCalls() == 0);
    }
    SUBCASE("quitting while the answer was awaited: queued") {
        bool quitting = false;
        rig.Deps.Fake()->OnBulkUpdate = [&quitting](const std::vector<std::string>& ids, const std::function<bool()>&) {
            quitting = true;
            return MakeTrackerBulkRows(ids, State::Unknown, TrackerErrorTransport("timed out"));
        };
        SUBCASE("saved offline") {
            rig.Run([&quitting]() { return quitting; });
            CHECK(rig.Count(Kind::QueuedOffline) == 60);
        }
        SUBCASE("the offline save fails: the rows that were sent stay unconfirmed") {
            rig.Deps.EnqueueFailImpl = "disk full";
            rig.Run([&quitting]() { return quitting; });
            CHECK(rig.Count(Kind::Failed) == 60);
            CHECK(rig.Out[0].Unconfirmed);
            CHECK(rig.Out[0].Error == "disk full");
            CHECK_FALSE(rig.Out[59].Unconfirmed); // of the second chunk, which was never sent
        }
        CHECK(rig.BulkCalls() == 1);
    }
}

TEST_CASE("CommitBatchOrQueue stops sending when the app quits or the tracker drops during the row-by-row part") {
    BatchRig rig(4);
    rig.Answer(State::NotApplied, TrackerErrorInvalidRequest("bad batch"));
    SUBCASE("quit") {
        rig.Run([&rig]() { return rig.SingleCalls() >= 2; });
        CHECK(rig.SingleCalls() == 2);
    }
    SUBCASE("connection lost") {
        rig.Deps.Fake()->EnqueueUpdateIssueFieldsSuccess();
        rig.Deps.Fake()->EnqueueUpdateIssueFieldsError(TrackerErrorTransport("no route"));
        rig.Run();
        CHECK(rig.SingleCalls() == 2);
        CHECK(rig.Count(Kind::SavedOnline) == 1);
        CHECK(rig.Count(Kind::QueuedOffline) == 3);
        return;
    }
    CHECK(rig.Count(Kind::SavedOnline) == 2);
    CHECK(rig.Count(Kind::QueuedOffline) == 2);
}

TEST_CASE("CommitBatchOrQueue reports every row when something throws") {
    BatchRig rig(3);
    SUBCASE("the request: it may have been sent") {
        rig.Deps.Fake()->OnBulkUpdate = [](const std::vector<std::string>&,
                                           const std::function<bool()>&) -> std::vector<TrackerBulkRowResult> {
            throw std::runtime_error("boom");
        };
        rig.Run();
        CHECK(rig.Count(Kind::Failed) == 3);
        CHECK(rig.Out[2].Unconfirmed);
    }
    SUBCASE("the check before it: nothing was sent") {
        int asked = 0;
        rig.Run([&asked]() -> bool {
            if (++asked == 1) {
                throw std::runtime_error("boom");
            }
            return false;
        });
        CHECK(rig.Count(Kind::Failed) == 3);
        CHECK_FALSE(rig.Out[2].Unconfirmed);
        CHECK(rig.BulkCalls() + rig.SingleCalls() == 0);
    }
    SUBCASE("a tracker that answers for fewer rows than it was sent") {
        rig.Deps.Fake()->OnBulkUpdate = [](const std::vector<std::string>& ids, const std::function<bool()>&) {
            return MakeTrackerBulkRows({ids[0]}, State::Applied, TrackerError::Ok());
        };
        rig.Run();
        CHECK(rig.Out[0].Kind == Kind::SavedOnline);
        CHECK(rig.Out[1].Unconfirmed);
        CHECK(rig.Out[2].Unconfirmed);
    }
    SUBCASE("the caller's own handler: the others are still reported") {
        int reported = 0;
        rig.Svc.CommitBatchOrQueue(rig.Batch, nullptr, [&reported](std::size_t, FieldEditCommitOutcome&&) {
            ++reported;
            throw std::runtime_error("boom");
        });
        CHECK(reported == 3);
    }
}

TEST_CASE("RouteBulkRow routes by the kind of the error") {
    using smatchet::fieldedit::BulkRowRoute;
    using smatchet::fieldedit::RouteBulkRow;
    TrackerBulkRowResult row;
    CHECK(RouteBulkRow(row, false) == BulkRowRoute::Unconfirmed); // a row nobody answered for
    CHECK(RouteBulkRow(row, true) == BulkRowRoute::Queue);
    row.State = State::NotApplied;
    row.Error = TrackerErrorCancelled();
    CHECK(RouteBulkRow(row, false) == BulkRowRoute::Queue);
    row.Error = TrackerErrorServer("down");
    CHECK(RouteBulkRow(row, false) == BulkRowRoute::Queue);
    row.Error = TrackerErrorAuth("revoked");
    row.Error.RequestNotSent = true;
    CHECK(RouteBulkRow(row, false) == BulkRowRoute::ProbeSignIn);
    row.Error = TrackerErrorAuth("revoked", 401);
    CHECK(RouteBulkRow(row, false) == BulkRowRoute::ProbeSignIn);
    row.Error = TrackerErrorAuth("no access to this ticket", 403);
    CHECK(RouteBulkRow(row, false) == BulkRowRoute::SendAlone);
    row.Error = TrackerErrorParse("unreadable lookup");
    CHECK(RouteBulkRow(row, false) == BulkRowRoute::SendAlone);
}
