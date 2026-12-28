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

#include "CappedHttpRequest.h"
#include "JiraCatalogHttpFixture.h"
#include "TrackerHttpClient.h"
#include "TrackerHttpUtils.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <future>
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

TEST_CASE("A reply cut off inside its body is a connection error, never a success (#2929)") {
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = fx.Config();

    SUBCASE("GET: retried, and the caller sees no status and no half body") {
        fx.ScriptCutOff("/doc", 200, "{\"n\": 1");
        const cpr::Response resp = TrackerGetLogged("test", Url(fx, "/doc"), BuildTrackerHeaders(cfg));
        CHECK(resp.status_code == 0);
        CHECK(resp.text.empty());
        CHECK(fx.RequestCount("/doc") == TrackerHttpDefaultMaxAttempts());

        const auto json = TrackerGetJson("test", Url(fx, "/doc"), BuildTrackerHeaders(cfg), "thing fetch");
        REQUIRE_FALSE(json.has_value());
        CHECK(json.error().Kind == TrackerErrorKind::Transport);
        CHECK_FALSE(json.error().RequestNotSent);
    }
    SUBCASE("a POST that only reads: retried like a GET when it can be cancelled, else sent once") {
        std::function<bool()> cancelled;
        int expected = 1;
        SUBCASE("no way to cancel") {}
        SUBCASE("can be cancelled") {
            cancelled = []() { return false; };
            expected = TrackerHttpDefaultMaxAttempts();
        }
        fx.ScriptCutOff("/query", 200, "{\"data\": ", "POST");
        const cpr::Response resp =
            TrackerPostQueryLogged("test", Url(fx, "/query"), BuildTrackerHeaders(cfg, true), "{}", cancelled);
        CHECK(resp.status_code == 0);
        CHECK(resp.text.empty());
        CHECK(fx.RequestCount("/query") == expected);
    }
    SUBCASE("a download is not Ok") {
        fx.ScriptCutOff("/file", 200, "half a file");
        const TrackerDownloadResult download =
            TrackerDownloadLogged("test", Url(fx, "/file"), BuildTrackerHeaders(cfg), 1024 * 1024, 10000);
        CHECK_FALSE(download.Http.IsOk());
        CHECK(download.Http.Error.Kind == TrackerErrorKind::Transport);
        CHECK_FALSE(download.SizeExceeded);
    }
    SUBCASE("a write landed, so it is not sent again") {
        fx.ScriptCutOff("/item", 200, "{", "PUT");
        CHECK(TrackerPutLogged("test", Url(fx, "/item"), BuildTrackerHeaders(cfg, true), "{}").status_code == 200);
        CHECK(fx.RequestCount("/item") == 1);
        fx.ScriptCutOff("/edit", 200, "{", "PATCH");
        CHECK(TrackerPatchLogged("test", Url(fx, "/edit"), BuildTrackerHeaders(cfg, true), "{}").status_code == 200);
        CHECK(fx.RequestCount("/edit") == 1);
        fx.ScriptCutOff("/gone", 200, "{", "DELETE");
        CHECK(TrackerDeleteLogged("test", Url(fx, "/gone"), BuildTrackerHeaders(cfg)).status_code == 200);
        CHECK(fx.RequestCount("/gone") == 1);
        fx.ScriptCutOff("/create", 201, "{", "POST");
        CHECK(TrackerPostLogged("test", Url(fx, "/create"), BuildTrackerHeaders(cfg, true), "{}").status_code == 201);
        CHECK(fx.RequestCount("/create") == 1);
    }
    SUBCASE("a connectivity probe reports the connection as down") {
        cpr::Response reply;
        reply.status_code = 200;
        reply.error.code = cpr::ErrorCode::NETWORK_RECEIVE_ERROR;
        CHECK(ClassifyReachabilityProbe(reply).Kind == TrackerReachabilityProbeKind::TransportDown);
    }
    SUBCASE("only an interim answer arrived: no answer, so an idempotent write may be sent again") {
        cpr::Response reply;
        reply.status_code = 100;
        reply.error.code = cpr::ErrorCode::NETWORK_SEND_FAILURE;
        const TrackerHttpResult result = ClassifyTrackerResponse(reply);
        CHECK(result.Error.Kind == TrackerErrorKind::Transport);
        CHECK(result.Response.status_code == 0);
        CHECK(TrackerShouldRetryIdempotentWrite(result.Error));
    }
    SUBCASE("a refusal keeps its own kind") {
        fx.ScriptCutOff("/secret", 401, "{");
        CHECK(TrackerGetLogged("test", Url(fx, "/secret"), BuildTrackerHeaders(cfg)).status_code == 401);
        CHECK(fx.RequestCount("/secret") == 1);
    }
}

TEST_CASE("A cancel ends a read that is still waiting for its answer, and never a write (#2919)") {
    std::atomic<bool> arrived{false};
    std::promise<void> release;
    const std::shared_future<void> released = release.get_future().share();
    std::chrono::milliseconds serverWait(20000);
    // After what its handler uses: a cancelled read returns while the handler still waits, and ~fx joins it.
    JiraCatalogHttpFixture fx;
    const TrackerConfig cfg = fx.Config();
    const auto cancelled = [&arrived]() { return arrived.load(); };
    const auto slow = [&](const httplib::Request&) {
        arrived = true;
        released.wait_for(serverWait);
        return nlohmann::json{{"done", true}};
    };
    const auto start = std::chrono::steady_clock::now();
    cpr::Response resp;
    SUBCASE("GET") {
        fx.ScriptHandler("/slow", slow);
        resp = TrackerGetLogged("test", Url(fx, "/slow"), BuildTrackerHeaders(cfg), cancelled);
        CHECK(resp.status_code == 0);
    }
    SUBCASE("a POST that only reads") {
        fx.ScriptHandler("/slow", slow, "POST");
        resp = TrackerPostQueryLogged("test", Url(fx, "/slow"), BuildTrackerHeaders(cfg, true), "{}", cancelled);
        CHECK(resp.status_code == 0);
    }
    SUBCASE("a write is not cut short: its answer says whether it landed") {
        serverWait = std::chrono::milliseconds(1500); // longer than curl waits between two looks at the callback
        fx.ScriptHandler("/slow", slow, "POST");
        resp = TrackerPostLogged("test", Url(fx, "/slow"), BuildTrackerHeaders(cfg, true), "{}", cancelled);
        CHECK(resp.status_code == 200);
    }
    release.set_value();
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(10));
    CHECK(fx.RequestCount("/slow") == 1);
}

TEST_CASE("An answer over the limit is dropped and keeps its status") {
    JiraCatalogHttpFixture fx;
    fx.ScriptRaw("/big", 200, std::string(200u * 1024u, 'x'), "text/plain", "GET");
    const std::string url = Url(fx, "/big");
    const auto send = [&url](const cpr::WriteCallback& writeCb) { return cpr::Get(cpr::Url{url}, writeCb); };

    const cpr::Response over = SendWithAnswerLimit(send, 100u * 1024u);
    CHECK(over.status_code == 200);
    CHECK(over.text.empty());
    CHECK(over.error.code != cpr::ErrorCode::OK);
    CHECK(over.error.message.find("larger than") != std::string::npos);

    const cpr::Response fits = SendWithAnswerLimit(send, 200u * 1024u);
    CHECK(AnswerExceededLimit(over));
    CHECK(fits.error.code == cpr::ErrorCode::OK);
    CHECK(fits.text.size() == 200u * 1024u);
}

TEST_CASE("A tracker answer over the limit is a parse failure and is requested once") {
    JiraCatalogHttpFixture fx;
    fx.ScriptRaw("/big", 200, std::string(kMaxHttpAnswerBytes + 1, ' '), "application/json", "GET");
    fx.ScriptRaw("/big", 201, std::string(kMaxHttpAnswerBytes + 1, ' '), "application/json", "POST");
    const TrackerConfig cfg = fx.Config();

    const auto got = TrackerGetJson("test", Url(fx, "/big"), BuildTrackerHeaders(cfg), "Reading");
    REQUIRE_FALSE(static_cast<bool>(got));
    CHECK(got.error().Kind == TrackerErrorKind::Parse);
    CHECK(fx.RequestCount("/big") == 1);

    // The create was accepted: it keeps its status and is not sent again.
    const cpr::Response created = TrackerPostLogged("test", Url(fx, "/big"), BuildTrackerHeaders(cfg, true), "{}");
    CHECK(created.status_code == 201);
    CHECK(created.text.empty());
    CHECK(fx.RequestCount("/big") == 2);

    // Neither is a POST that only reads, although a cut-off reply to one would be sent again.
    const cpr::Response read =
        TrackerPostQueryLogged("test", Url(fx, "/big"), BuildTrackerHeaders(cfg, true), "{}", []() { return false; });
    CHECK(read.status_code == 201);
    CHECK(read.text.empty());
    CHECK(fx.RequestCount("/big") == 3);
}
