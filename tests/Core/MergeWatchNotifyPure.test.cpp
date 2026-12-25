#include <doctest/doctest.h>

#include "MergeWatchNotifyPure.h"

#include <string>

using MergeWatchNotifyPure::NotifyPlan;
using MergeWatchNotifyPure::PlanMergeWatchNotify;

// The request body arrives over the localhost POST endpoint — attacker-controlled bytes
// (SECURITY_AUDIT.md flagged this listener). These cases pin the full decision surface:
// bounded parse, shape/type validation, the state allow-list, sanitization/truncation, and
// the exact response bodies the daemon's smatchet-notify.sh scripts match on.

TEST_CASE("valid payloads — 200, toast plan, state → toast-type mapping") {
    const NotifyPlan plan = PlanMergeWatchNotify(R"({"pr":123,"state":"CI_FAIL","message":"3 checks red"})");
    REQUIRE(plan.Ok);
    CHECK(plan.HttpStatus == 200);
    CHECK(plan.ResponseBody == "{\"ok\":true}");
    CHECK(plan.Title == "Smatchet watcher \xC2\xB7 PR #123 \xC2\xB7 CI_FAIL");
    CHECK(plan.Message == "3 checks red");
    CHECK(plan.Type == ToastType::Error);

    CHECK(PlanMergeWatchNotify(R"({"pr":1,"state":"PR_CLOSED_OR_MERGED","message":"m"})").Type == ToastType::Success);
    CHECK(PlanMergeWatchNotify(R"({"pr":1,"state":"GH_API_DOWN","message":"m"})").Type == ToastType::Warning);
    CHECK(PlanMergeWatchNotify(R"({"pr":1,"state":"TIMEOUT","message":"m"})").Type == ToastType::Warning);
    CHECK(PlanMergeWatchNotify(R"({"pr":1,"state":"PAGINATION_OVERFLOW","message":"m"})").Type == ToastType::Error);
    CHECK(PlanMergeWatchNotify(R"({"pr":1,"state":"TRIAGE_BUDGET_EXHAUSTED","message":"m"})").Type == ToastType::Error);
}

TEST_CASE("bad JSON — bounded parse rejects, including the nesting bomb") {
    {
        const NotifyPlan plan = PlanMergeWatchNotify("not json {{{");
        CHECK_FALSE(plan.Ok);
        CHECK(plan.HttpStatus == 400);
        CHECK(plan.ResponseBody.find("{\"error\":\"bad JSON: ") == 0);
    }
    {
        // Depth bomb: a bare recursive parse would exhaust the native stack; ParseBounded
        // must reject it as a clean 400 (the audit class this listener was flagged for).
        std::string bomb;
        for (int i = 0; i < 5000; ++i) {
            bomb += '[';
        }
        bomb += '1';
        for (int i = 0; i < 5000; ++i) {
            bomb += ']';
        }
        const NotifyPlan plan = PlanMergeWatchNotify(bomb);
        CHECK_FALSE(plan.Ok);
        CHECK(plan.HttpStatus == 400);
    }
}

TEST_CASE("shape validation — non-object / missing fields / wrong types") {
    for (const char* body : {"[1,2,3]", "42", R"({"pr":1,"state":"CI_FAIL"})", R"({"state":"CI_FAIL","message":"m"})",
                             R"({"pr":1,"message":"m"})"}) {
        const NotifyPlan plan = PlanMergeWatchNotify(body);
        CHECK_FALSE(plan.Ok);
        CHECK(plan.HttpStatus == 400);
        CHECK(plan.ResponseBody == "{\"error\":\"missing required field (pr / state / message)\"}");
    }
    for (const char* body :
         {R"({"pr":"123","state":"CI_FAIL","message":"m"})", R"({"pr":1.5,"state":"CI_FAIL","message":"m"})",
          R"({"pr":1,"state":7,"message":"m"})", R"({"pr":1,"state":"CI_FAIL","message":[]})"}) {
        const NotifyPlan plan = PlanMergeWatchNotify(body);
        CHECK_FALSE(plan.Ok);
        CHECK(plan.ResponseBody == "{\"error\":\"field type mismatch\"}");
    }
    // Out-of-int-range pr must be rejected, never truncated into the toast title
    // (nlohmann's get<int>() is an unchecked static_cast).
    for (const char* body : {R"({"pr":99999999999,"state":"CI_FAIL","message":"m"})",
                             R"({"pr":-99999999999,"state":"CI_FAIL","message":"m"})"}) {
        const NotifyPlan plan = PlanMergeWatchNotify(body);
        CHECK_FALSE(plan.Ok);
        CHECK(plan.ResponseBody == "{\"error\":\"field type mismatch\"}");
    }
}

TEST_CASE("state allow-list — anything off-list is rejected with the stable error body") {
    const NotifyPlan plan = PlanMergeWatchNotify(R"({"pr":1,"state":"EVIL_STATE","message":"m"})");
    CHECK_FALSE(plan.Ok);
    CHECK(plan.HttpStatus == 400);
    CHECK(plan.ResponseBody.find("unknown state") != std::string::npos);
    // Case-sensitive: the daemon sends exact upper-case states; lower-case is off-list.
    CHECK_FALSE(PlanMergeWatchNotify(R"({"pr":1,"state":"ci_fail","message":"m"})").Ok);
}

TEST_CASE("sanitization — control chars neutralised, whitespace kept, 500-byte cap") {
    {
        const NotifyPlan plan =
            PlanMergeWatchNotify("{\"pr\":1,\"state\":\"TIMEOUT\",\"message\":\"a\\u0007b\\tc\\nd\"}");
        REQUIRE(plan.Ok);
        CHECK(plan.Message == "a?b\tc\nd"); // BEL → '?', tab/newline preserved
    }
    {
        const std::string longMsg(600, 'x');
        const NotifyPlan plan =
            PlanMergeWatchNotify(std::string(R"({"pr":1,"state":"TIMEOUT","message":")") + longMsg + "\"}");
        REQUIRE(plan.Ok);
        CHECK(plan.Message.size() == 503); // 500 + "..."
        CHECK(plan.Message.compare(500, 3, "...") == 0);
    }
    {
        // Exactly at the 500-byte cap: NOT truncated (pins the strict > truncation bound).
        const std::string atCap(500, 'y');
        const NotifyPlan plan =
            PlanMergeWatchNotify(std::string(R"({"pr":1,"state":"TIMEOUT","message":")") + atCap + "\"}");
        REQUIRE(plan.Ok);
        CHECK(plan.Message == atCap);
    }
}

TEST_CASE("the endpoint listens only when the user opts in") {
    using MergeWatchNotifyPure::IsMergeWatchNotifyOptedIn;
    CHECK_FALSE(IsMergeWatchNotifyOptedIn("")); // unset: a normal install opens no port
    CHECK_FALSE(IsMergeWatchNotifyOptedIn("0"));
    CHECK_FALSE(IsMergeWatchNotifyOptedIn("false"));
    CHECK_FALSE(IsMergeWatchNotifyOptedIn("off"));
    CHECK_FALSE(IsMergeWatchNotifyOptedIn("2"));
    CHECK_FALSE(IsMergeWatchNotifyOptedIn("enable"));
    CHECK(IsMergeWatchNotifyOptedIn("1"));
    CHECK(IsMergeWatchNotifyOptedIn("true"));
    CHECK(IsMergeWatchNotifyOptedIn("YES"));
    CHECK(IsMergeWatchNotifyOptedIn(" On\r\n"));
}

TEST_CASE("only a local tool's request is admitted: no Origin, loopback Host" * doctest::test_suite("[high-risk]")) {
    using MergeWatchNotifyPure::IsLocalToolRequest;
    CHECK(IsLocalToolRequest("127.0.0.1:7679", ""));
    CHECK(IsLocalToolRequest("127.0.0.1", ""));
    CHECK(IsLocalToolRequest("LocalHost:7679", ""));
    CHECK(IsLocalToolRequest("[::1]:7679", ""));

    // A web page open in the browser: every cross-origin POST carries an Origin.
    CHECK_FALSE(IsLocalToolRequest("127.0.0.1:7679", "https://evil.example"));
    CHECK_FALSE(IsLocalToolRequest("127.0.0.1:7679", "null"));
    CHECK_FALSE(IsLocalToolRequest("127.0.0.1:7679", "http://127.0.0.1:7679"));
    // DNS rebinding: the page's own hostname now resolves to loopback and arrives in Host.
    CHECK_FALSE(IsLocalToolRequest("evil.example:7679", ""));
    CHECK_FALSE(IsLocalToolRequest("127.0.0.1.evil.example:7679", ""));
    CHECK_FALSE(IsLocalToolRequest("localhost.evil.example", ""));
    CHECK_FALSE(IsLocalToolRequest("127.0.0.1:7679.evil.example", ""));
    CHECK_FALSE(IsLocalToolRequest("127.0.0.1:", ""));
    CHECK_FALSE(IsLocalToolRequest("127.0.0.1:76a9", ""));
    CHECK_FALSE(IsLocalToolRequest("127.0.0.2", ""));
    CHECK_FALSE(IsLocalToolRequest("", ""));
    CHECK(MergeWatchNotifyPure::kMaxNotifyBodyBytes == 16u * 1024u);
}
