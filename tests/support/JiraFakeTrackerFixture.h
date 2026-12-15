#ifndef SMATCHET_TESTS_JIRA_FAKE_TRACKER_FIXTURE_H
#define SMATCHET_TESTS_JIRA_FAKE_TRACKER_FIXTURE_H

// Slice 2 of deterministic-jira-test-backend — Jira fixture
// parser and configurator. Loads a JSON fixture into an immutable script, then
// stamps a fresh FakeTrackerClient("Jira") from it. Two entry points:
//
//   LoadFromFile(path)   — for on-disk fixtures under tests/fixtures/jira_backend/
//   LoadFromString(json) — for inline Bucket A tests
//
// Factory usage:
//   auto fixture = JiraFakeTrackerFixture::LoadFromFile("basic-grid.json");
//   auto client  = fixture.CreateClient();        // fresh per call — no state leak
//
// Fixture JSON schema: see deterministic-jira-test-backend § Slice 2.

#include "CachedTicketTypes.h"
#include "FakeTrackerClient.h"
#include "ITrackerCollaboration.h"
#include "ITrackerConnectivity.h"
#include "Tracker/TrackerFieldSchema.h"

#include <nlohmann/json.hpp>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace smatchet_tests {

/// One scripted response to a FetchIssues call.
struct JiraFixtureFetch {
    bool FullSyncCompleted = true;
    std::string Warning;
    std::string FetchError;
    /// The kind of FetchError ("fetchErrorKind"), with FetchError as its detail; None when the fixture names no kind.
    TrackerError FetchErrorStructured;
    std::vector<CachedTicket> Tickets;
};

/// Immutable parsed fixture. Build via LoadFromFile / LoadFromString.
class JiraFakeTrackerFixture {
  public:
    /// Load fixture JSON from a file path. Throws std::runtime_error on parse failure.
    static JiraFakeTrackerFixture LoadFromFile(const std::string& path);

    /// Load fixture JSON from a string. Throws std::runtime_error on parse failure.
    static JiraFakeTrackerFixture LoadFromString(const std::string& json);

    /// Apply this fixture to an existing client (used by Bucket A direct-configure tests).
    void Configure(FakeTrackerClient& client) const;

    /// Create and configure a fresh FakeTrackerClient("Jira"). Fresh-per-call so factory
    /// invocations during TicketSyncService backend transitions don't share state.
    std::unique_ptr<FakeTrackerClient> CreateClient() const;

    /// Lets every UpdateIssueFields held by a fixture with `"hold": true` on a mutations.updateIssueFields entry
    /// complete. The hold is process-wide, so it also covers a client the app re-creates mid-test; the next
    /// Configure of a holding fixture arms a fresh one.
    static void ReleaseUpdateIssueFieldsHold();

  private:
    static JiraFakeTrackerFixture ParseJson(const nlohmann::json& root);

    TrackerReachabilityProbeKind reachabilityKind_ = TrackerReachabilityProbeKind::AuthenticatedReachable;
    std::string reachabilityDiagnostic_;
    std::string browseUrlBase_; ///< "browseUrlBase": the link a key gets (base + key); "" = the fake gives none
    std::vector<JiraFixtureFetch> fetches_;
    std::vector<CachedTicket> keyedOnlyTickets_; ///< Rows only a keyed fetch returns, never a view's query.
    // Scripted mutation replies (FIFO, same shape as FakeTrackerClient queues).
    std::vector<ScriptedReply> updateIssueFieldsReplies_;
    bool holdUpdateIssueFields_ = false; ///< Some updateIssueFields entry asked for `"hold": true`.
    std::vector<ScriptedReply> createIssueReplies_;
    // Attachment upload / list replies (FIFO; TrackerError::Ok() is a success). An unscripted upload
    // succeeds, and the client records every upload so a harness can assert each happened once.
    std::vector<TrackerError> uploadAttachmentReplies_;
    std::vector<TrackerError> listAttachmentsReplies_;
    // Offline-first harness (Quality Pillar 6): an optional network mode applied to the global
    // switch on Configure, plus the scripted field catalog (fields and user roster), per-project
    // components, the project list, transitions, comments, watchers and the User Info groups.
    bool hasNetworkMode_ = false;
    FakeNetworkMode networkMode_ = FakeNetworkMode::Up;
    std::vector<TrackerField> fields_;
    std::vector<TrackerUser> users_;
    std::unordered_map<std::string, std::vector<TrackerFieldOption>> projectComponentsByKey_;
    std::vector<RemoteProject> projects_;
    std::unordered_map<std::string, std::vector<TrackerFieldOption>> issueTransitionsByIssueId_;
    std::unordered_map<std::string, std::vector<TrackerIssueComment>> issueCommentsByIssueKey_;
    std::unordered_map<std::string, std::vector<TrackerUser>> issueWatchersByIssueKey_;
    std::unordered_map<std::string, std::vector<std::string>> userGroupNamesByAccountId_;
    std::unordered_map<std::string, std::vector<TrackerUser>> groupMembersByGroup_;
};

} // namespace smatchet_tests

#endif // SMATCHET_TESTS_JIRA_FAKE_TRACKER_FIXTURE_H
