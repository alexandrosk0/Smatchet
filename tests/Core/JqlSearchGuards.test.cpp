// Issue-search result guards (Quality Pillar 3: a pathological query must not exhaust memory). The
// Jira / Plane / GitHub page loops read their ceilings from Tracker/SearchFetchGuards.h (backed by
// the user-tunable Config/TunableLimits.h), so these checks are on the values the loops actually use, not
// on copies of them.

#include "Json/BoundedJsonParse.h"
#include "TunableLimits.h"
#include "Tracker/SearchFetchGuards.h"

#include <doctest/doctest.h>

#include <cstddef>

namespace guards = smatchet::search_guards;

TEST_SUITE("Issue search result guards") {

    TEST_CASE("each backend's result-count cap admits at least one full page") {
        // The count cap is a user-tunable result ceiling: it may be hit before the page cap,
        // in which case the loop stops with a truncation warning. It must still admit one full page, or
        // every search would be cut off on its first page.
        const std::size_t page = static_cast<std::size_t>(guards::kPageSize);
        CHECK(guards::JiraMaxResultCount() >= page);
        CHECK(guards::PlaneMaxResultCount() >= page);
        CHECK(guards::GitHubMaxResultCount() >= page);
    }

    TEST_CASE("the defaults let a view load as many issues as v0.7.0 did") {
        // v0.7.0 bounded a walk by its pages alone: 50 of 100 rows on Jira and Plane, 10 of 100 on GitHub (the
        // search API's own ceiling), 20 of 50 on Linear.
        const smatchet::limits::LimitsConfig defaults;
        CHECK(defaults.JiraSearchMaxResults == 5000);
        CHECK(defaults.PlaneSearchMaxResults == 5000);
        CHECK(defaults.GitHubSearchMaxResults == 1000);
        CHECK(defaults.LinearMaxPages == 20);
    }

    TEST_CASE("neither the byte nor the time guard ends a walk the page guard lets through") {
        const smatchet::limits::LimitsConfig defaults;
        struct Guard {
            int pages;
            int fetchMiB;
        };
        for (const Guard& guard : {Guard{defaults.JiraSearchMaxPages, defaults.JiraSearchMaxFetchMiB},
                                   Guard{defaults.PlaneSearchMaxPages, defaults.PlaneSearchMaxFetchMiB},
                                   Guard{defaults.GitHubSearchMaxPages, defaults.GitHubSearchMaxFetchMiB}}) {
            CAPTURE(guard.pages);
            // A larger page is refused by the parser, so this is the most the pages can hold.
            CHECK(smatchet::limits::MiB(guard.fetchMiB) >=
                  static_cast<std::size_t>(guard.pages) * smatchet::json_safe::kDefaultMaxBytes);
            // Every page answered within the request timeout.
            CHECK(defaults.SearchMaxTotalSeconds >= guard.pages * (defaults.TrackerOverallTimeoutMs / 1000));
        }
    }

    TEST_CASE("the page cap does not bind before the result-count cap") {
        // The result-count cap is the intended soft bound; a page cap that bit first would silently
        // shrink it. Holds at the defaults and is what the page-rounded truncation logic assumes.
        const std::size_t page = static_cast<std::size_t>(guards::kPageSize);
        CHECK(static_cast<std::size_t>(guards::JiraMaxPages()) * page >= guards::JiraMaxResultCount());
        CHECK(static_cast<std::size_t>(guards::PlaneMaxPages()) * page >= guards::PlaneMaxResultCount());
        CHECK(static_cast<std::size_t>(guards::GitHubMaxPages()) * page >= guards::GitHubMaxResultCount());
    }

    TEST_CASE("membership probes reach at least as far as the interactive search, in less time") {
        // Keys-only reconcile and changed-since must see a whole view; a probe that stopped earlier than the view
        // did would always report a partial walk and never prune stale rows.
        const guards::LoopCaps probe = guards::ProbeCaps();
        CHECK(probe.maxResultCount >= guards::JiraCaps().maxResultCount);
        CHECK(probe.maxResultCount >= guards::PlaneCaps().maxResultCount);
        CHECK(probe.maxPages >= guards::JiraCaps().maxPages);
        CHECK(probe.maxTotalFetchBytes >= guards::JiraCaps().maxTotalFetchBytes);
        CHECK(probe.maxTotalFetchBytes >= guards::PlaneCaps().maxTotalFetchBytes);
        // Nobody can cancel a probe and the next one starts after the poll interval (120 s by default).
        CHECK(probe.maxTotalSeconds == 120);
        CHECK(guards::JiraCaps().maxTotalSeconds > probe.maxTotalSeconds);
        CHECK(guards::PlaneCaps().maxTotalSeconds > probe.maxTotalSeconds);
        // ...and its page cap can actually reach its own result cap.
        CHECK(static_cast<std::size_t>(probe.maxPages) * static_cast<std::size_t>(guards::kPageSize) >=
              probe.maxResultCount);
    }

    TEST_CASE("the wall-clock deadline expires and is not already expired by default") {
        CHECK(guards::Deadline(0).Expired());
        CHECK_FALSE(guards::Deadline(3600).Expired());
        CHECK_FALSE(guards::StartSearchDeadline().Expired());
        CHECK_FALSE(guards::StartProbeDeadline().Expired());
    }

    TEST_CASE("each cumulative size cap admits several full pages") {
        // A per-page response is bounded by ParseBounded; the cumulative cap must allow more than one
        // maximal page, or a single large page would end every sync.
        const std::size_t perPage = smatchet::json_safe::kDefaultMaxBytes;
        CHECK(guards::JiraMaxTotalFetchBytes() > 4 * perPage);
        CHECK(guards::PlaneMaxTotalFetchBytes() > 4 * perPage);
        CHECK(guards::GitHubMaxTotalFetchBytes() > 4 * perPage);
    }

    TEST_CASE("the caps are finite") {
        CHECK(guards::JiraMaxPages() > 0);
        CHECK(guards::PlaneMaxPages() > 0);
        CHECK(guards::GitHubMaxPages() > 0);
        CHECK(guards::JiraMaxTotalFetchBytes() <= 1024u * 1024u * 1024u);
        CHECK(guards::PlaneMaxTotalFetchBytes() <= 1024u * 1024u * 1024u);
        CHECK(guards::GitHubMaxTotalFetchBytes() <= 1024u * 1024u * 1024u);
    }

} // TEST_SUITE
