// Bucket-A doctest for MarkdownPreviewRender's BuildPlan + HashContent API.
//
// Verifies the parse-side seam introduced by the perf Opt 1 + Opt B
// refactor: BuildPlan must be pure (no ImGui calls), idempotent for the
// same input, produce a non-empty plan for non-empty markdown, and
// HashContent must be deterministic + non-trivial (zero hash on non-empty
// input would defeat the cache key).
//
// Render-side coverage (the per-word draw via ImDrawList::AddText, the
// SelectableText overlay, the link hit-test) is bucket E because all of
// it requires an ImGui context. This test stays pure-logic.

#include "MarkdownPreviewRender.h"
#include "SmatchetImGuiFonts.h"
#include "Tracker/CommentBlobFormatPure.h"
#include "GitHubCommentMappingPure.h"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <cstdarg>
#include <cstdint>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

// Test-only stubs — MarkdownPreviewRender.cpp's RenderPlan path references
// these production symbols, but the pure-logic tests never invoke RenderPlan
// (no ImGui context). Provide trivial stubs so the test exe links without
// pulling SmatchetImGuiFonts.cpp + CppSyntaxHighlight.cpp + their full
// transitive ImGui font-atlas / preview-font dependency stack.
const SmatchetPreviewFonts& SmatchetGetPreviewFonts() {
    static SmatchetPreviewFonts s_stub;
    return s_stub;
}

void DrawColoredCppText(const char*) {
    // No-op — only called from RenderPlan which we don't exercise here.
}

namespace SmatchetLocalizedImGui {
void SetWrappedTooltipV(const char*, va_list) {} // SmatchetPhoneText.cpp reads the UI session; only RenderPlan calls it
} // namespace SmatchetLocalizedImGui

namespace ExternalUrlOpen {
// Link clicks happen only inside RenderPlan, which these tests never reach; refuse everything.
bool Open(const std::string&, const char*) { return false; }
} // namespace ExternalUrlOpen

namespace {

using namespace MarkdownPreviewRender;

} // namespace

TEST_CASE("HashContent — empty input yields the FNV-1a offset basis") {
    // FNV-1a 64-bit offset basis (0xcbf29ce484222325). Stable across runs;
    // any caller relying on the empty-string hash will see this constant.
    CHECK(HashContent("", 0) == 0xcbf29ce484222325ULL);
    CHECK(HashContent(std::string()) == 0xcbf29ce484222325ULL);
}

TEST_CASE("HashContent — non-empty input is non-trivial") {
    const std::uint64_t h1 = HashContent("hello");
    const std::uint64_t h2 = HashContent("world");
    CHECK(h1 != 0);
    CHECK(h2 != 0);
    CHECK(h1 != h2);
    // The empty-string hash is the FNV offset basis; non-empty input must
    // diverge from it.
    CHECK(h1 != 0xcbf29ce484222325ULL);
}

TEST_CASE("HashContent — same bytes produce same hash (cache-key contract)") {
    const std::string s1 = "# Hello\n\nA paragraph.";
    const std::string s2 = s1;
    CHECK(HashContent(s1) == HashContent(s2));
    // Mutating a single byte must change the hash (FNV-1a avalanche).
    std::string s3 = s1;
    s3[0] = 'x';
    CHECK(HashContent(s3) != HashContent(s1));
}

TEST_CASE("BuildPlan — empty markdown yields an empty plan") {
    PreviewPlanPtr planPtr = MakePlan();
    REQUIRE(planPtr != nullptr);
    BuildPlan("", *planPtr);
    CHECK(planPtr->blocks.empty());
}

TEST_CASE("BuildPlan — single paragraph emits one kPara block") {
    PreviewPlanPtr planPtr = MakePlan();
    BuildPlan("Hello world.", *planPtr);
    REQUIRE_FALSE(planPtr->blocks.empty());
    // First (and only) block must be kPara — single-paragraph markdown has
    // no headings / lists / code / tables.
    CHECK(planPtr->blocks[0].kind == PreviewPlan::Block::kPara);
    CHECK_FALSE(planPtr->blocks[0].runs.empty());
}

TEST_CASE("BuildPlan — heading emits kHeading with the correct level") {
    PreviewPlanPtr planPtr = MakePlan();
    BuildPlan("## A subsection", *planPtr);
    REQUIRE_FALSE(planPtr->blocks.empty());
    CHECK(planPtr->blocks[0].kind == PreviewPlan::Block::kHeading);
    CHECK(planPtr->blocks[0].headingLevel == 2);
}

TEST_CASE("BuildPlan — fenced code block captured as kCode with lang tag") {
    const std::string md = "```cpp\nint x = 42;\n```";
    PreviewPlanPtr planPtr = MakePlan();
    BuildPlan(md, *planPtr);
    // Expect exactly one kCode block somewhere in the plan.
    int codeCount = 0;
    PreviewPlan::Block::Kind firstCodeKind = PreviewPlan::Block::kPara;
    for (std::size_t i = 0; i < planPtr->blocks.size(); ++i) {
        if (planPtr->blocks[i].kind == PreviewPlan::Block::kCode) {
            ++codeCount;
            if (codeCount == 1) {
                firstCodeKind = planPtr->blocks[i].kind;
                CHECK(planPtr->blocks[i].codeLang == "cpp");
                CHECK(planPtr->blocks[i].codeBuffer.find("int x = 42;") != std::string::npos);
            }
        }
    }
    CHECK(codeCount == 1);
    CHECK(firstCodeKind == PreviewPlan::Block::kCode);
}

TEST_CASE("BuildPlan — a break in a table cell shows as a new line, not as its tag (#3293)") {
    PreviewPlanPtr planPtr = MakePlan();
    BuildPlan("| a<br>b<br/>c | \\<br> `<br>` |\n| --- | --- |\n\nout<br>side", *planPtr);
    REQUIRE(planPtr->blocks.size() == 2);
    const PreviewPlan::Block& table = planPtr->blocks[0];
    REQUIRE(table.tableRows.size() == 1);
    REQUIRE(table.tableRows[0].cells.size() == 2);
    const auto textOf = [](const std::vector<StyledRun>& runs) {
        return std::accumulate(runs.begin(), runs.end(), std::string(),
                               [](std::string text, const StyledRun& run) { return std::move(text) + run.text; });
    };
    CHECK(textOf(table.tableRows[0].cells[0].runs) == "a\nb\nc");
    CHECK(textOf(table.tableRows[0].cells[1].runs) == "<br> <br>");
    CHECK(textOf(planPtr->blocks[1].runs) == "out<br>side");
}

TEST_CASE("BuildPlan — an escaped | in a table cell shows without its backslash, in code too") {
    PreviewPlanPtr planPtr = MakePlan();
    BuildPlan("| `a\\|b` | c\\|d |\n| --- | --- |\n\n`a\\|b`", *planPtr);
    REQUIRE(planPtr->blocks.size() == 2);
    REQUIRE(planPtr->blocks[0].tableRows.size() == 1);
    const auto& cells = planPtr->blocks[0].tableRows[0].cells;
    REQUIRE(cells.size() == 2);
    REQUIRE(cells[0].runs.size() == 1);
    CHECK(cells[0].runs[0].text == "a|b");
    REQUIRE_FALSE(cells[1].runs.empty());
    CHECK(cells[1].runs[0].text.find('\\') == std::string::npos);
    REQUIRE(planPtr->blocks[1].runs.size() == 1);
    CHECK(planPtr->blocks[1].runs[0].text == "a\\|b"); // outside a table it is part of the code
}

TEST_CASE("BuildPlan — idempotent on repeat calls (cache-rebuild contract)") {
    const std::string md = "# Heading\n\nBody.\n";
    PreviewPlanPtr p1 = MakePlan();
    PreviewPlanPtr p2 = MakePlan();
    BuildPlan(md, *p1);
    BuildPlan(md, *p2);
    REQUIRE(p1->blocks.size() == p2->blocks.size());
    for (std::size_t i = 0; i < p1->blocks.size(); ++i) {
        CHECK(p1->blocks[i].kind == p2->blocks[i].kind);
        CHECK(p1->blocks[i].headingLevel == p2->blocks[i].headingLevel);
        CHECK(p1->blocks[i].runs.size() == p2->blocks[i].runs.size());
    }
}

TEST_CASE("BuildPlan — re-using a plan clears prior state") {
    PreviewPlanPtr planPtr = MakePlan();
    BuildPlan("# First", *planPtr);
    const std::size_t firstCount = planPtr->blocks.size();
    BuildPlan("A paragraph.", *planPtr);
    // After the second BuildPlan, the plan must reflect ONLY the new content
    // — the first heading block must NOT survive.
    CHECK(planPtr->blocks.size() >= 1);
    bool sawHeading = false;
    for (std::size_t i = 0; i < planPtr->blocks.size(); ++i) {
        if (planPtr->blocks[i].kind == PreviewPlan::Block::kHeading) {
            sawHeading = true;
        }
    }
    CHECK_FALSE(sawHeading);
    (void)firstCount;
}

TEST_CASE("BuildPlan — horizontal rule emits kHr") {
    PreviewPlanPtr planPtr = MakePlan();
    BuildPlan("Above.\n\n---\n\nBelow.\n", *planPtr);
    int hrCount = 0;
    for (std::size_t i = 0; i < planPtr->blocks.size(); ++i) {
        if (planPtr->blocks[i].kind == PreviewPlan::Block::kHr) {
            ++hrCount;
        }
    }
    CHECK(hrCount == 1);
}

// Mention token (docs/plans/input-ux-w3-description-templates.md § S1): the run keeps its href and is flagged
// non-opening, so RenderPlan never hands it to the link-open path.
TEST_CASE("BuildPlan — a mention run keeps its href and is non-opening") {
    PreviewPlanPtr planPtr = MakePlan();
    BuildPlan("hi [@Jo Doe](mention:abc) and [x](https://e.com)", *planPtr);
    REQUIRE_FALSE(planPtr->blocks.empty());
    bool sawMention = false;
    bool sawUrl = false;
    for (const auto& run : planPtr->blocks[0].runs) {
        if (run.href == "mention:abc") {
            sawMention = true;
            CHECK((run.marks & kMarkLink) != 0);
            CHECK(run.text.find("@Jo") != std::string::npos);
            CHECK(IsNonOpeningHref(run.href));
        }
        if (run.href == "https://e.com") {
            sawUrl = true;
            CHECK_FALSE(IsNonOpeningHref(run.href));
        }
    }
    CHECK(sawMention);
    CHECK(sawUrl);
}

// The whole way of a GitHub comment to the screen: mapped from the reply, made into Markdown, parsed by the preview.
TEST_CASE("BuildPlan — a GitHub comment that holds HTML shows its text, not its markup (#3168)") {
    nlohmann::json node = nlohmann::json::object();
    node["id"] = 1;
    node["body"] = "<!-- bot marker -->\r\n"
                   "> [!IMPORTANT]\r\n> Read <b>this</b>\r\n\r\n"
                   "<h3>Walkthrough</h3>\r\n"
                   "<picture><source srcset=\"d.svg\"><img alt=\"logo\" src=\"l.svg\"></picture>\r\n"
                   "<details>\r\n<summary>More</summary>\r\n\r\nfirst<br>second\r\n\r\n"
                   "```html\r\n<p>kept</p>\r\n```\r\n</details>\r\n"
                   "std::vector<int> stays, <script>inert()</script> too";
    nlohmann::json reply = nlohmann::json::array();
    reply.push_back(node);
    const std::vector<TrackerIssueComment> comments = smatchet::github::MapGitHubIssueComments(reply);
    REQUIRE(comments.size() == 1);

    // The comments window shows the body, the tooltip the blob with its author line.
    const std::string shown[] = {smatchet::tracker::CommentBodyDisplayMarkdown(comments[0]),
                                 smatchet::tracker::FormatCommentBlob(comments)};
    for (const std::string& markdown : shown) {
        CAPTURE(markdown);
        PreviewPlanPtr planPtr = MakePlan();
        BuildPlan(markdown, *planPtr);
        std::string prose;
        std::string code;
        std::string headings;
        bool boldAlert = false;
        for (const PreviewPlan::Block& block : planPtr->blocks) {
            code += block.codeBuffer;
            for (const StyledRun& run : block.runs) {
                (block.kind == PreviewPlan::Block::kHeading ? headings : prose) += run.text;
                boldAlert = boldAlert || (run.text == "Important" && (run.marks & kMarkBold) != 0);
                CHECK(run.href.empty());
            }
            prose += '\n';
        }
        CAPTURE(prose);
        CHECK(headings == "Walkthrough");
        CHECK(boldAlert);
        for (const char* const text :
             {"Read this", "logo", "More", "first\nsecond", "std::vector<int> stays", "<script>inert()</script>"}) {
            CAPTURE(text);
            CHECK(prose.find(text) != std::string::npos);
        }
        for (const char* const markup :
             {"bot marker", "<!--", "[!", "<b>", "<h3>", "<br>", "picture", "details", "summary"}) {
            CAPTURE(markup);
            CHECK(prose.find(markup) == std::string::npos);
        }
        CHECK(code.find("<p>kept</p>") != std::string::npos);
    }
}
