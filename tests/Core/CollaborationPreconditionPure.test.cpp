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

TEST_CASE("PaneBoundSearchPrecondition: the latched pane's key passes") {
    // The composer latched this pane's key at open and focus never moved: the search may run.
    CHECK(PaneBoundSearchPrecondition("jira:site-a", "jira:site-a").IsOk());
}

TEST_CASE("PaneBoundSearchPrecondition: another site's key is refused as InvalidRequest") {
    // Focus moved to another tracker site between keystroke and send. The refusal must be InvalidRequest (not
    // Transport, so KeyedLookupCache does not read it as an outage) and carry a non-empty message.
    const TrackerError refused = PaneBoundSearchPrecondition("jira:site-a", "jira:site-b");
    REQUIRE_FALSE(refused.IsOk());
    CHECK(refused.Kind == TrackerErrorKind::InvalidRequest);
    CHECK_FALSE(refused.Detail.empty());
}

TEST_CASE("PaneBoundSearchPrecondition: an empty latched key never matches") {
    // Nothing was latched; an empty key must not match a pane whose key is also empty.
    CHECK(PaneBoundSearchPrecondition("", "").Kind == TrackerErrorKind::InvalidRequest);
    CHECK(PaneBoundSearchPrecondition("", "jira:site-a").Kind == TrackerErrorKind::InvalidRequest);
}

TEST_CASE("PaneBoundSearchPrecondition: the key compare is exact") {
    // Keys are compared byte for byte: case or a trailing byte is another site.
    CHECK_FALSE(PaneBoundSearchPrecondition("jira:site-a", "JIRA:site-a").IsOk());
    CHECK_FALSE(PaneBoundSearchPrecondition("jira:site-a", "jira:site-a/").IsOk());
}

TEST_CASE("ITrackerCollaboration::SupportsMentions defaults to false") {
    // An optional backend feature: a backend that does not opt in never gets mention tokens converted, so the
    // composer downgrades them to plain @Name before sending.
    struct NoMentionsBackend final : ITrackerCollaboration {};
    const NoMentionsBackend backend;
    CHECK_FALSE(backend.SupportsMentions());
}
