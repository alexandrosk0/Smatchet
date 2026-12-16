// Pure-logic coverage of the error mapping shared by the AppController collaboration read delegators
// (Source/Core/include/Tracker/CollaborationPreconditionPure.h): the payload passes through, an error
// surfaces its Detail, and an empty Detail still reads as a failure. AppController.cpp is not part of
// the doctest link rig, so the mapping is pinned at this header-only seam. No .cpp to link.

#include "ITrackerCollaboration.h"
#include "Tracker/CollaborationPreconditionPure.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

using smatchet::collab::CollaborationResultToResult;

TEST_CASE("CollaborationResultToResult: an Ok payload passes through by move") {
    // The read-side flip surfaces the backend payload unchanged; the vector must arrive intact.
    Result<std::vector<std::string>> r = CollaborationResultToResult<std::vector<std::string>>(
        Result<std::vector<std::string>, TrackerError>::Ok(std::vector<std::string>{"alice", "bob"}));
    REQUIRE(r.has_value());
    REQUIRE(r.value().size() == 2);
    CHECK(r.value()[0] == "alice");
    CHECK(r.value()[1] == "bob");
}

TEST_CASE("CollaborationResultToResult: an error surfaces its Detail verbatim") {
    // The historical bool+outError read contract handed the caller exactly err.Detail.
    Result<std::vector<std::string>> server = CollaborationResultToResult<std::vector<std::string>>(
        Result<std::vector<std::string>, TrackerError>::Err(TrackerErrorServer("Server error 500", 500)));
    REQUIRE_FALSE(server.has_value());
    CHECK(server.error() == "Server error 500");

    Result<std::vector<std::string>> invalid = CollaborationResultToResult<std::vector<std::string>>(
        Result<std::vector<std::string>, TrackerError>::Err(TrackerErrorInvalidRequest("bad query")));
    REQUIRE_FALSE(invalid.has_value());
    CHECK(invalid.error() == "bad query");
}

TEST_CASE("CollaborationResultToResult: an error with an empty Detail gets a non-empty message") {
    // A payload fetch that fails with no Detail is still a failure — never misread as an empty-Ok
    // list, and never surfaced to a caller that treats an empty message as success.
    Result<int> r = CollaborationResultToResult<int>(Result<int, TrackerError>::Err(TrackerErrorInvalidRequest("")));
    REQUIRE_FALSE(r.has_value());
    CHECK_FALSE(r.error().empty());
    CHECK(r.error() == std::string(smatchet::collab::CollaborationErrorFallbackMessage()));
}

using smatchet::collab::PaneBoundSearchPrecondition;

namespace {
const char* const kSiteA = "Jira@site-a.atlassian.net#1";
const char* const kSiteB = "Jira@site-b.atlassian.net#1";
} // namespace

TEST_CASE("PaneBoundSearchPrecondition: the latched pane's key passes") {
    // The composer latched this pane's key at open and focus never moved: the search may run.
    CHECK(PaneBoundSearchPrecondition(kSiteA, kSiteA, kSiteA).IsOk());
}

TEST_CASE("PaneBoundSearchPrecondition: another site's key is refused as InvalidRequest") {
    // Focus moved to another tracker site between keystroke and send. The refusal must be InvalidRequest (not
    // Transport, so KeyedLookupCache does not read it as an outage) and carry a non-empty message.
    const TrackerError refused = PaneBoundSearchPrecondition(kSiteA, kSiteB, kSiteA);
    REQUIRE_FALSE(refused.IsOk());
    CHECK(refused.Kind == TrackerErrorKind::InvalidRequest);
    CHECK_FALSE(refused.Detail.empty());
}

TEST_CASE("PaneBoundSearchPrecondition: an empty latched key never matches") {
    // Nothing was latched; an empty key must not match a pane whose key is also empty.
    CHECK(PaneBoundSearchPrecondition("", "", kSiteA).Kind == TrackerErrorKind::InvalidRequest);
    CHECK(PaneBoundSearchPrecondition("", kSiteA, kSiteA).Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("PaneBoundSearchPrecondition: the key compare is exact") {
    // Keys are compared byte for byte: case or a trailing byte is another site.
    CHECK_FALSE(PaneBoundSearchPrecondition(kSiteA, "JIRA@site-a.atlassian.net#1", kSiteA).IsOk());
    CHECK_FALSE(PaneBoundSearchPrecondition(kSiteA, "Jira@site-a.atlassian.net#1/", kSiteA).IsOk());
}

TEST_CASE("PaneBoundSearchPrecondition: a config that names another Jira site is refused") {
    // The active site was switched to B while a sync of A runs: the pane keeps key A until that sync ends, but the
    // request would go to B, so a latched == pane match is not enough.
    const TrackerError refused = PaneBoundSearchPrecondition(kSiteA, kSiteA, kSiteB);
    REQUIRE_FALSE(refused.IsOk());
    CHECK(refused.Kind == TrackerErrorKind::InvalidRequest);
    CHECK_FALSE(refused.Detail.empty());
}

TEST_CASE("PaneBoundSearchPrecondition: the Jira site does not matter to another tracker's pane") {
    CHECK(PaneBoundSearchPrecondition("GitHub@github.com/o/r", "GitHub@github.com/o/r", kSiteB).IsOk());
}

TEST_CASE("ITrackerCollaboration::SupportsMentions defaults to false") {
    // An optional backend feature: a backend that does not opt in never gets mention tokens converted, so the
    // composer downgrades them to plain @Name before sending.
    struct NoMentionsBackend final : ITrackerCollaboration {};
    const NoMentionsBackend backend;
    CHECK_FALSE(backend.SupportsMentions());
}
