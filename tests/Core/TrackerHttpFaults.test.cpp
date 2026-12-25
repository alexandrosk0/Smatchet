// Slice D of docs/plans/http-fault-injection.md — integration coverage of the LIVE
// D3 wiring. Drives the real TrackerGet/Post/PutLogged helpers (TrackerHttpUtils.cpp) against
// a scripted in-process httplib loopback (JiraCatalogHttpFixture), then asserts on the
// fixture's per-path request count to prove the safe-tiered retry policy end-to-end over real
// cpr HTTP:
//   * idempotent GET / PUT retry on a forced 5xx/429 (count > 1),
//   * non-idempotent POST is single-shot on a landed 5xx (count == 1) so a mutation that
//     reached the server is never double-fired.
// The pure-unit half (classify table + predicate semantics, no socket) is in
// TrackerHttpRetry.test.cpp.

#include "JiraCatalogHttpFixture.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <string>

namespace {

std::string Url(const JiraCatalogHttpFixture& fx, const std::string& path) { return fx.Config().Domain + path; }

} // namespace

TEST_CASE("Idempotent GET retries to exhaustion on a forced 429") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/probe", 429, "GET");
    const TrackerConfig cfg = fx.Config();

    const cpr::Response resp = TrackerGetLogged("test", Url(fx, "/probe"), BuildTrackerHeaders(cfg));

    CHECK(resp.status_code == 429);
    // Default maxAttempts == 3: original + two retries, all 429.
    CHECK(fx.RequestCount("/probe") == TrackerHttpDefaultMaxAttempts());
}

TEST_CASE("Idempotent PUT retries to exhaustion on a forced 5xx") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/field", 500, "PUT");
    const TrackerConfig cfg = fx.Config();

    const cpr::Response resp = TrackerPutLogged("test", Url(fx, "/field"), BuildTrackerHeaders(cfg, true), "{}");

    CHECK(resp.status_code == 500);
    CHECK(fx.RequestCount("/field") == TrackerHttpDefaultMaxAttempts());
}

TEST_CASE("Non-idempotent POST is single-shot on a landed 5xx") {
    JiraCatalogHttpFixture fx;
    fx.ScriptStatus("/create", 500, "POST");
    const TrackerConfig cfg = fx.Config();

    const cpr::Response resp = TrackerPostLogged("test", Url(fx, "/create"), BuildTrackerHeaders(cfg, true), "{}");

    CHECK(resp.status_code == 500);
    // A POST that reached the server (status 500, not a transport failure) must NOT be resent.
    CHECK(fx.RequestCount("/create") == 1);
}

TEST_CASE("A successful GET makes exactly one request") {
    JiraCatalogHttpFixture fx;
    fx.ScriptJson("/ok", nlohmann::json::object(), "GET");
    const TrackerConfig cfg = fx.Config();

    const cpr::Response resp = TrackerGetLogged("test", Url(fx, "/ok"), BuildTrackerHeaders(cfg));

    CHECK(resp.status_code == 200);
    CHECK(fx.RequestCount("/ok") == 1);
}

TEST_CASE("TrackerGetJson keeps the kind of every failure") {
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = fx.Config();
    const auto fetch = [&](const std::string& url) {
        return TrackerGetJson("test", url, BuildTrackerHeaders(cfg), "thing fetch");
    };

    SUBCASE("a 403 with Retry-After is a throttle, not an auth failure") {
        fx.ScriptRaw("/thing", 403, "{}", "application/json", "GET", {{"Retry-After", "0"}});
        const auto r = fetch(Url(fx, "/thing"));
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::RateLimited);
        CHECK(r.error().IsRetryable());
        CHECK(r.error().HttpStatus == 403);
        CHECK(r.error().Detail.find("thing fetch") == 0);
    }
    SUBCASE("a 403 with no requests left is GitHub's primary limit, not an auth failure (#3008)") {
        fx.ScriptRaw("/thing", 403, "{}", "application/json", "GET", {{"X-RateLimit-Remaining", "0"}});
        const auto r = fetch(Url(fx, "/thing"));
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::RateLimited);
    }
    SUBCASE("a 403 with requests left stays Auth") {
        fx.ScriptRaw("/thing", 403, "{}", "application/json", "GET", {{"X-RateLimit-Remaining", "10"}});
        const auto r = fetch(Url(fx, "/thing"));
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("a plain 403 stays Auth") {
        fx.ScriptStatus("/thing", 403);
        const auto r = fetch(Url(fx, "/thing"));
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Auth);
    }
    SUBCASE("an unreachable host is Transport, says why, and was never sent") {
        const auto r = fetch("http://127.0.0.1:1/thing");
        REQUIRE_FALSE(r.has_value());
        CHECK(r.error().Kind == TrackerErrorKind::Transport);
        CHECK(r.error().HttpStatus == 0);
        CHECK(r.error().RequestNotSent);
        const std::string generic = "thing fetch failed: HTTP 0";
        CHECK(r.error().Detail.find("thing fetch") == 0);
        CHECK(r.error().Detail.size() > generic.size()); // the transport message follows
    }
    SUBCASE("invalid JSON is Parse; a valid body comes back parsed") {
        fx.ScriptRaw("/thing", 200, "<html>", "text/html");
        const auto bad = fetch(Url(fx, "/thing"));
        REQUIRE_FALSE(bad.has_value());
        CHECK(bad.error().Kind == TrackerErrorKind::Parse);
        fx.ScriptRaw("/thing", 200, "{\"n\": 1}", "application/json");
        const auto good = fetch(Url(fx, "/thing"));
        REQUIRE(good.has_value());
        CHECK(good.value().value("n", 0) == 1);
    }
}
