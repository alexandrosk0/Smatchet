// Bucket-A doctest for the mention token helpers (Ui/MarkdownMentionPure.h): token format and name escaping, id
// validation, href parse, and the downgrade every composer send applies on a backend without mentions.
// Plan: docs/plans/input-ux-w3-description-templates.md § S1.

#include <doctest/doctest.h>

#include "Ui/MarkdownMentionPure.h"

#include <chrono>
#include <random>
#include <string>
#include <vector>

using smatchet::ui::mention::DowngradeMentionTokens;
using smatchet::ui::mention::FormatMentionToken;
using smatchet::ui::mention::IsValidMentionId;
using smatchet::ui::mention::ParseMentionHref;

TEST_CASE("IsValidMentionId: accepts Jira Cloud and dotted ids, refuses link-breaking bytes") {
    CHECK(IsValidMentionId("557058:f58131cb-b67d"));
    CHECK(IsValidMentionId("user.name_1~x"));
    CHECK(IsValidMentionId(std::string(128, 'a')));
    CHECK_FALSE(IsValidMentionId(""));
    CHECK_FALSE(IsValidMentionId(std::string(129, 'a')));
    CHECK_FALSE(IsValidMentionId("a b"));
    CHECK_FALSE(IsValidMentionId("abc)"));
    CHECK_FALSE(IsValidMentionId("abc("));
    CHECK_FALSE(IsValidMentionId("a]b"));
    CHECK_FALSE(IsValidMentionId("a\nb"));
    CHECK_FALSE(IsValidMentionId("\xC3\xA9"));
}

TEST_CASE("FormatMentionToken: escapes the name so it cannot close the link text or pick up emphasis") {
    CHECK(FormatMentionToken("Jo Doe", "abc") == "[@Jo Doe](mention:abc)");
    CHECK(FormatMentionToken("@Jo", "abc") == "[@Jo](mention:abc)");
    CHECK(FormatMentionToken("a]b", "x") == "[@a\\]b](mention:x)");
    CHECK(FormatMentionToken("a\\b", "x") == "[@a\\\\b](mention:x)");
    CHECK(FormatMentionToken("*_`[&", "x") == "[@\\*\\_\\`\\[\\&](mention:x)");
    CHECK(FormatMentionToken("two\nlines", "x") == "[@two lines](mention:x)");
    CHECK(FormatMentionToken("~Bob~ <a:b>", "x") == "[@\\~Bob\\~ \\<a:b>](mention:x)");
    SUBCASE("an invalid id builds no token") {
        CHECK(FormatMentionToken("Jo", "").empty());
        CHECK(FormatMentionToken("Jo", "a b").empty());
    }
}

TEST_CASE("ParseMentionHref: scheme plus a valid id") {
    std::string id = "untouched";
    CHECK(ParseMentionHref("mention:557058:abc", id));
    CHECK(id == "557058:abc");
    id = "untouched";
    CHECK_FALSE(ParseMentionHref("mention:", id));
    CHECK_FALSE(ParseMentionHref("mention:a b", id));
    CHECK_FALSE(ParseMentionHref("https://x", id));
    CHECK_FALSE(ParseMentionHref("Mention:abc", id));
    CHECK(id == "untouched");
}

TEST_CASE("DowngradeMentionTokens: every token becomes @Name") {
    SUBCASE("one") { CHECK(DowngradeMentionTokens("hi [@Jo Doe](mention:abc)!") == "hi @Jo Doe!"); }
    SUBCASE("several") { CHECK(DowngradeMentionTokens("[@A](mention:1) and [@B](mention:2)") == "@A and @B"); }
    SUBCASE("the name keeps its escapes, so it stays the same Markdown text") {
        CHECK(DowngradeMentionTokens(FormatMentionToken("a]b*c", "x")) == "@a\\]b\\*c");
        CHECK(DowngradeMentionTokens(FormatMentionToken("*Ops*", "x")) == "@\\*Ops\\*");
    }
    SUBCASE("a one-line ```code``` is not a fence opener") {
        CHECK(DowngradeMentionTokens("```js```\n[@B](mention:2)") == "```js```\n@B");
    }
    SUBCASE("a stray backtick does not pair across a blank line") {
        CHECK(DowngradeMentionTokens("a ` b\n\n[@B](mention:2) `") == "a ` b\n\n@B `");
    }
    SUBCASE("a fence closes only on a bare run") {
        CHECK(DowngradeMentionTokens("```\n``` x\n[@A](mention:1)\n```\n[@B](mention:2)") ==
              "```\n``` x\n[@A](mention:1)\n```\n@B");
    }
    SUBCASE("a malformed id is downgraded too") { CHECK(DowngradeMentionTokens("[@Jo](mention:a%b)") == "@Jo"); }
    SUBCASE("unterminated or foreign tokens stay") {
        CHECK(DowngradeMentionTokens("[@Jo](mention:abc") == "[@Jo](mention:abc");
        CHECK(DowngradeMentionTokens("[@Jo](https://x) [x](mention:y)") == "[@Jo](https://x) [x](mention:y)");
        CHECK(DowngradeMentionTokens("[@Jo\n](mention:abc)") == "[@Jo\n](mention:abc)");
    }
    SUBCASE("code spans and fences are left alone") {
        CHECK(DowngradeMentionTokens("`[@A](mention:1)` [@B](mention:2)") == "`[@A](mention:1)` @B");
        CHECK(DowngradeMentionTokens("```\n[@A](mention:1)\n```\n[@B](mention:2)") == "```\n[@A](mention:1)\n```\n@B");
    }
    SUBCASE("a run that closes nothing hides no later token") {
        CHECK(DowngradeMentionTokens("`` a ` b ``` [@A](mention:1) ` c [@B](mention:2)") ==
              "`` a ` b ``` [@A](mention:1) ` c @B");
        CHECK(DowngradeMentionTokens("\\`` x ` [@A](mention:1)") == "\\`` x ` @A");
        CHECK(DowngradeMentionTokens("`` a\n \t\n` [@A](mention:1) ` ``") == "`` a\n \t\n` [@A](mention:1) ` ``");
    }
    SUBCASE("text with no token is returned as is") { CHECK(DowngradeMentionTokens("plain @Jo") == "plain @Jo"); }
}

TEST_CASE("CodeSpanFinder: answers as CodeSpanClose does") {
    using namespace smatchet::ui::mention::detail;
    const std::vector<std::string> pieces = {"`", "``", "```", "\n", "\n \n", "x", " "};
    std::mt19937 random(7);
    for (int round = 0; round < 20000; ++round) {
        std::string text;
        for (int left = 14; left > 0; --left) {
            text += pieces[random() % pieces.size()];
        }
        CodeSpanFinder finder(text);
        for (std::size_t i = text.find('`'); i != std::string::npos; i = text.find('`', i + 1)) {
            const std::size_t n = RunLength(text, i, '`');
            REQUIRE_MESSAGE(finder.Close(i, n) == CodeSpanClose(text, i, n), text);
        }
    }
}

TEST_CASE("DowngradeMentionTokens: unmatched backtick runs do not multiply the time") {
    const std::string token = "[@A](mention:1)";
    std::string text = token;
    SUBCASE("ever longer runs") {
        for (std::size_t n = 1; text.size() < 8U * 1024U * 1024U; ++n) {
            text += std::string(n, '`') + ' ';
        }
    }
    SUBCASE("many lengths, then many short runs") {
        for (std::size_t n = 2; text.size() < 4U * 1024U * 1024U; ++n) {
            text += std::string(n, '`') + ' ';
        }
        while (text.size() < 8U * 1024U * 1024U) {
            text += "` ";
        }
    }
    const auto start = std::chrono::steady_clock::now();
    CHECK(DowngradeMentionTokens(text).size() == text.size() - token.size() + 2);
    const auto took = std::chrono::steady_clock::now() - start;
    // Well under 0.5 s; a scan to the end for every run takes over 10 s. An instrumented build is many times slower.
#if defined(__SANITIZE_ADDRESS__) || defined(SMATCHET_ASAN) || defined(SMATCHET_COVERAGE)
    CHECK(took < std::chrono::seconds(50));
#else
    CHECK(took < std::chrono::seconds(5));
#endif
}

// Include guard check: this TU includes only doctest and the header under test, so any of these macros being defined
// means the header pulled in a dependency it must not have.
TEST_CASE("MarkdownMentionPure.h includes no ImGui, md4c or json header") {
#if defined(IMGUI_VERSION) || defined(MD4C_H) || defined(NLOHMANN_JSON_VERSION_MAJOR) ||                               \
    defined(INCLUDE_NLOHMANN_JSON_FWD_HPP_)
    FAIL("MarkdownMentionPure.h must stay free of ImGui, md4c and json");
#else
    CHECK(true);
#endif
}
