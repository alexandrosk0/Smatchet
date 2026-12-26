// The tracker's own label list, read page by page (TrackerLabelListPure): untrusted response bodies, paging and caps.

#include "Tracker/TrackerLabelListPure.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <string>
#include <vector>

using namespace smatchet::labels;
using Names = std::vector<std::string>;
using nlohmann::json;

TEST_SUITE("TrackerLabelListPure") {
    TEST_CASE("Jira page: names are appended, and isLast or an empty page ends the list") {
        Names names{"first"};
        bool last = true;
        REQUIRE(ReadJiraLabelPage(json::parse(R"({"values":["ui"," perf ",7,"","a,b"],"isLast":false})"), names, last)
                    .IsOk());
        // Trimmed; not a string, empty, and a name that a comma-separated value cannot hold are skipped.
        CHECK(names == Names{"first", "ui", "perf"});
        CHECK_FALSE(last);
        REQUIRE(ReadJiraLabelPage(json::parse(R"({"values":["x"],"isLast":true})"), names, last).IsOk());
        CHECK(last);
        REQUIRE(ReadJiraLabelPage(json::parse(R"({"values":[],"isLast":false})"), names, last).IsOk());
        CHECK(last);
        // No isLast at all: the next (empty) page ends it.
        REQUIRE(ReadJiraLabelPage(json::parse(R"({"values":["y"]})"), names, last).IsOk());
        CHECK_FALSE(last);
    }

    TEST_CASE("GitHub page: a short page is the last one, rows without a name are skipped") {
        Names names;
        bool last = true;
        REQUIRE(ReadGitHubLabelPage(json::parse(R"([{"name":"bug","color":"f00"},{"name":"good first issue"}])"), 2,
                                    names, last)
                    .IsOk());
        CHECK(names == Names{"bug", "good first issue"});
        CHECK_FALSE(last);
        REQUIRE(ReadGitHubLabelPage(json::parse(R"([{"id":1},"x",{"name":null}])"), 100, names, last).IsOk());
        CHECK(names.size() == 2);
        CHECK(last);
    }

    TEST_CASE("a body of another shape is an error, not an empty list") {
        Names names;
        bool last = false;
        for (const char* body : {"[]", "{}", R"({"values":"x"})", "null", "7"}) {
            CAPTURE(body);
            CHECK(ReadJiraLabelPage(json::parse(body), names, last).Kind == TrackerErrorKind::Parse);
        }
        for (const char* body : {"{}", R"({"message":"Not Found"})", "null", "7"}) {
            CAPTURE(body);
            CHECK(ReadGitHubLabelPage(json::parse(body), 100, names, last).Kind == TrackerErrorKind::Parse);
        }
        CHECK(names.empty());
    }

    TEST_CASE("an over-long name is skipped") {
        Names names;
        bool last = false;
        const std::string body = "[{\"name\":\"" + std::string(kMaxLabelBytes + 1, 'a') + "\"},{\"name\":\"ok\"}]";
        REQUIRE(ReadGitHubLabelPage(json::parse(body), 100, names, last).IsOk());
        CHECK(names == Names{"ok"});
    }

    TEST_CASE("paging stops at the last page, the page cap and the label cap") {
        using Page = Result<int, TrackerError>;
        std::vector<int> asked;
        const auto get = [&asked](int page) {
            asked.push_back(page);
            return Page::Ok(page);
        };
        const auto readUntil = [](int lastPage) {
            return [lastPage](int page, Names& out, bool& last) {
                out.push_back("p" + std::to_string(page) + "a");
                out.push_back("p" + std::to_string(page) + "b");
                last = page == lastPage;
                return TrackerError();
            };
        };
        const auto whole = CollectLabelPages(10, get, readUntil(1));
        REQUIRE(whole.has_value());
        CHECK(whole.value() == Names{"p0a", "p0b", "p1a", "p1b"});
        CHECK(asked == std::vector<int>{0, 1});

        const auto pageCap = CollectLabelPages(2, get, readUntil(99));
        REQUIRE(pageCap.has_value());
        CHECK(pageCap.value().size() == 4);

        asked.clear();
        const auto labelCap = CollectLabelPages(10, get, readUntil(99), 3);
        REQUIRE(labelCap.has_value());
        CHECK(labelCap.value() == Names{"p0a", "p0b", "p1a"});
        CHECK(asked.size() == 2);
    }

    TEST_CASE("a failed page fails the list and keeps the kind of the error") {
        using Page = Result<int, TrackerError>;
        const auto read = [](int page, Names& out, bool&) {
            out.push_back("x");
            return page == 2 ? TrackerErrorParse("shape") : TrackerError();
        };
        const auto offline = CollectLabelPages(
            10, [](int page) { return page == 1 ? Page::Err(TrackerErrorTransport("offline")) : Page::Ok(page); },
            read);
        REQUIRE_FALSE(offline.has_value());
        CHECK(offline.error().Kind == TrackerErrorKind::Transport);

        const auto malformed = CollectLabelPages(10, [](int page) { return Page::Ok(page); }, read);
        REQUIRE_FALSE(malformed.has_value());
        CHECK(malformed.error().Kind == TrackerErrorKind::Parse);
    }
}
