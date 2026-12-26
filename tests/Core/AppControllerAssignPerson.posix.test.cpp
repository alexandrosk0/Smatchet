// AppController::AssignPersonOrQueue, Annotate's assign: where a tracker writes the whole list of assignees, the people
// already assigned stay. The merge itself is covered in FieldEditPipelineService.test.cpp; these cases pin that the
// controller asks for it. Linked into SmatchetCommandsTests: it needs the real (headless) AppController, which only the
// posix-core-check archive provides.

#include <doctest/doctest.h>

#include "../support/FakeTrackerClient.h"
#include "../support/OfflineQueueTestEnv.h"

#include "AppController.h"
#include "GridLiveContext.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

TEST_CASE("AppController::AssignPersonOrQueue keeps the people already assigned" * doctest::test_suite("[high-risk]")) {
    smatchet_tests::OfflineQueueTestEnvGuard env;
    const auto backend = std::make_shared<smatchet_tests::FakeTrackerClient>();
    backend->SetDefaultIssueEditMetaSuccess({{"assignee", true}});
    CachedTicket row;
    row.id = "ABC-1";
    row.fieldValues["assignee"] = "alice, bob";
    backend->SetFetchIssuesForKeysResult(true, {row});
    std::vector<std::string> sent;
    SUBCASE("a tracker that writes the whole list") {
        backend->SetReplacesAllAssignees(true);
        sent = {"alice", "bob", "carol"};
    }
    SUBCASE("a tracker with one assignee, as Jira") { sent = {"carol"}; }

    AppController app;
    app.Initialize(":memory:", "Jira"); // creates the field-edit service
    REQUIRE(app.WaitForLocalCacheOpen(std::chrono::seconds(30)));
    GridLiveContext* const pane = app.EnsurePaneContextLive("p", "Plane");
    REQUIRE(pane != nullptr);
    std::atomic_store(&pane->Backend, std::shared_ptr<ITrackerBackend>(backend));
    {
        std::lock_guard<std::mutex> lock(pane->activeTicketsMutex_);
        pane->ActiveTickets.push_back(row);
        pane->activeTicketsPublished_ = std::make_shared<const std::vector<CachedTicket>>(pane->ActiveTickets);
    }
    app.SetFocusedPane("p");
    PendingActionTarget target = app.LatchPendingActionTarget();
    target.Connectivity = TrackerConnectivityState::AuthenticatedReachable;
    TrackerField assignee;
    assignee.Id = "assignee";
    assignee.Name = "Assignee";
    assignee.Family = TrackerFieldFamily::UserMulti;

    const PendingActionSubmitResult result = app.AssignPersonOrQueue(target, "ABC-1", assignee, "carol");

    CHECK(result.K == PendingActionSubmitResult::Kind::Sent);
    CHECK(result.Error.empty());
    REQUIRE(backend->UpdateIssueFieldsCallCount() == 1u);
    CHECK(backend->UpdateIssueFieldsCalls()[0].Fields["values"].get<std::vector<std::string>>() == sent);
}
