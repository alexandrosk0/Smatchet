// Pure-helper tests for the agents.md cache-validity decision extracted from
// `AiAssistantController::BuildChatPayload`. The helper lives in the
// `smatchet::ai::pure` namespace and is header-defined (`inline`) so this rig
// links it without the controller TU's AppController / cpr / Ui-session
// dependencies.
//
// Regression coverage for the #1xxx CodeRabbit finding: the cache key omitted
// cfg.AgentsMdAutoDiscoverProject, so toggling auto-discovery while both paths
// were unchanged served a stale cached blob. The cache must now invalidate on
// any AgentsMdAutoDiscoverProject toggle and stay valid only when nothing
// changed (and it was already populated).
//
// The whole TU self-gates on SMATCHET_WITH_AI to match the controller header,
// which collapses to nothing when AI is disabled.

#if defined(SMATCHET_WITH_AI)

#include "AiAssistantController.h"

#include <doctest/doctest.h>

#include <string>

using smatchet::ai::pure::AgentsMdCacheStillValid;

TEST_CASE("AgentsMdCacheStillValid: identical inputs with valid cache stay valid") {
    CHECK(AgentsMdCacheStillValid(true, "/g", "/p", true, "/g", "/p", true, "s", "s"));
    CHECK(AgentsMdCacheStillValid(true, "/g", "/p", false, "/g", "/p", false, "s", "s"));
}

TEST_CASE("AgentsMdCacheStillValid: an uninitialised cache is never valid") {
    CHECK_FALSE(AgentsMdCacheStillValid(false, "/g", "/p", true, "/g", "/p", true, "s", "s"));
    // Even with everything else matching, cacheValid=false short-circuits.
    CHECK_FALSE(AgentsMdCacheStillValid(false, "", "", false, "", "", false, "s", "s"));
}

TEST_CASE("AgentsMdCacheStillValid: toggling auto-discover invalidates with paths unchanged") {
    // This is the #1xxx bug: same paths, only the flag flips.
    CHECK_FALSE(AgentsMdCacheStillValid(true, "/g", "/p", true, "/g", "/p", false, "s", "s"));
    CHECK_FALSE(AgentsMdCacheStillValid(true, "/g", "/p", false, "/g", "/p", true, "s", "s"));
}

TEST_CASE("AgentsMdCacheStillValid: changing either path invalidates") {
    CHECK_FALSE(AgentsMdCacheStillValid(true, "/g", "/p", true, "/g2", "/p", true, "s", "s"));
    CHECK_FALSE(AgentsMdCacheStillValid(true, "/g", "/p", true, "/g", "/p2", true, "s", "s"));
}

TEST_CASE("AgentsMdCacheStillValid: changing path and flag together invalidates") {
    CHECK_FALSE(AgentsMdCacheStillValid(true, "/g", "/p", true, "/g2", "/p2", false, "s", "s"));
}

TEST_CASE("AgentsMdCacheStillValid: a changed file stamp invalidates (#3130)") {
    CHECK_FALSE(AgentsMdCacheStillValid(true, "/g", "/p", true, "/g", "/p", true, "old", "new"));
}

TEST_CASE("ReplyCutOffNotice names why a reply is incomplete (#3133)") {
    using smatchet::ai::pure::ReplyCutOffNotice;
    for (const char* complete : {"stop", "end_turn", "stop_sequence", "tool_use", ""}) {
        CAPTURE(complete);
        CHECK(ReplyCutOffNotice(complete).empty());
    }
    for (const char* cut : {"length", "max_tokens", "content_filter", "refusal", "eof"}) {
        CAPTURE(cut);
        CHECK_FALSE(ReplyCutOffNotice(cut).empty());
    }
}

#endif // SMATCHET_WITH_AI
