#include <doctest/doctest.h>

#include "MarkdownConvert.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <chrono>
#include <string>
#include <vector>

// Descriptions are edited as Markdown and saved back as ADF (Jira) or HTML (Plane), so every construct must come back
// as it was, or be named in the list of what a save would lose. These tests convert there and back and compare.

using MarkdownConvert::AdfToMarkdown;
using MarkdownConvert::HtmlSubsetToMarkdown;
using MarkdownConvert::MarkdownToAdf;
using MarkdownConvert::MarkdownToHtml;
using nlohmann::json;

namespace {

bool Contains(const std::vector<std::string>& list, const std::string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

std::string HtmlThereAndBack(const std::string& html) {
    bool fellBack = false;
    const std::string md = HtmlSubsetToMarkdown(html, &fellBack);
    INFO(md);
    CHECK_FALSE(fellBack);
    return MarkdownToHtml(md);
}

json Doc(const std::string& blocks) {
    return json::parse(R"({"type":"doc","version":1,"content":[)" + blocks + "]}"); // test literals only
}

std::string P(const std::string& inlineNodes) { return R"({"type":"paragraph","content":[)" + inlineNodes + "]}"; }
std::string T(const std::string& text) { return R"({"type":"text","text":)" + json(text).dump() + "}"; }
std::string PT(const std::string& text) { return P(T(text)); }
std::string Marked(const std::string& mark) { return P(R"({"type":"text","text":"x","marks":[)" + mark + "]}"); }
std::string Block(const std::string& type, const std::string& content) {
    return R"({"type":")" + type + R"(","content":[)" + content + "]}";
}
std::string Item(const std::string& content) { return Block("listItem", content); }
std::string Code(const std::string& code) {
    return R"({"type":"codeBlock","attrs":{"language":"c"},"content":[)" + T(code) + "]}";
}
std::string TableWithCell(const std::string& blocks) {
    return R"({"type":"table","attrs":{"isNumberColumnEnabled":false,"layout":"default"},"content":[)" +
           Block("tableRow", Block("tableHeader", PT("H"))) + "," + Block("tableRow", Block("tableCell", blocks)) +
           "]}";
}

// Joins neighbouring text nodes with the same marks: how a run of text is cut into nodes is not content.
json Normalized(const json& node) {
    json out = node;
    const auto content = out.find("content");
    if (content == out.end() || !content->is_array())
        return out;
    json merged = json::array();
    for (const json& child : *content) {
        json next = Normalized(child);
        if (!merged.empty() && next.value("type", std::string()) == "text" &&
            merged.back().value("type", std::string()) == "text" &&
            next.value("marks", json()) == merged.back().value("marks", json())) {
            merged.back()["text"] = merged.back()["text"].get<std::string>() + next["text"].get<std::string>();
        } else {
            merged.push_back(std::move(next));
        }
    }
    out["content"] = std::move(merged);
    return out;
}

void CheckAdfThereAndBack(const json& doc) {
    std::vector<std::string> dropped;
    std::vector<std::string> lost;
    const std::string md = AdfToMarkdown(doc, &dropped, false, &lost);
    INFO(md);
    CHECK(dropped.empty());
    CHECK(lost.empty());
    CHECK(Normalized(MarkdownToAdf(md)) == Normalized(doc));
}

// A small fixed-seed generator, so the documents are the same on every platform and run.
class DocGenerator {
  public:
    explicit DocGenerator(std::uint32_t seed) : state(seed) {}

    json Document() {
        std::string blocks;
        int previous = -1;
        for (int i = Pick(3); i >= 0; --i) {
            const int kind = Pick(6);
            if (kind == previous && kind != 0)
                continue; // two lists or quotes in a row are one list or quote in Markdown
            previous = kind;
            Append(blocks, TopLevel(kind));
        }
        return Doc(blocks);
    }

  private:
    int Pick(int count) {
        state = state * 1664525u + 1013904223u;
        return static_cast<int>((state >> 16) % static_cast<std::uint32_t>(count));
    }
    static void Append(std::string& list, const std::string& element) {
        if (!list.empty())
            list += ',';
        list += element;
    }
    std::string TopLevel(int kind) {
        switch (kind) {
        case 0:
            return Paragraph(false);
        case 1:
            return List(false, 1);
        case 2:
            return List(true, 1);
        case 3:
            return SomeCode();
        case 4:
            return TableWithCell(CellBlocks());
        default:
            return Block("blockquote", Paragraph(false) + "," + SomeCode() + "," + Paragraph(false));
        }
    }
    std::string Paragraph(bool inCell) {
        static const char* const kWords[] = {"foo", "bar baz", "a<br>b", "R&D", "&amp;", "x|y", "- lit", "1. x"};
        static const char* const kMarks[] = {"strong", "em", "code"};
        std::string nodes = T(kWords[Pick(inCell ? 8 : 6)]);
        for (int i = Pick(3); i > 0; --i) {
            if (Pick(4) == 0)
                Append(nodes, R"({"type":"hardBreak"})");
            Append(nodes, std::string(R"({"type":"text","text":"w","marks":[{"type":")") + kMarks[Pick(3)] + "\"}]}");
            Append(nodes, T("z"));
        }
        return P(nodes);
    }
    std::string SomeCode() {
        static const char* const kCode[] = {"a\n```\nb\n", "x\n\n\n y\n", "````\n", "  ind\n"};
        return Code(kCode[Pick(4)]);
    }
    std::string List(bool ordered, int depth) {
        std::string items;
        for (int i = Pick(3); i >= 0; --i) {
            std::string blocks = Paragraph(false);
            int previous = -1;
            for (int j = Pick(3); j > 0; --j) {
                const int kind = depth < 5 ? Pick(4) : 0;
                if (kind == previous && kind != 0)
                    continue;
                previous = kind;
                Append(blocks, kind == 0 ? Paragraph(false) : kind == 1 ? SomeCode() : List(kind == 2, depth + 1));
            }
            Append(items, Item(blocks));
        }
        const std::string order =
            ordered && Pick(3) == 0 ? R"("attrs":{"order":)" + std::to_string(2 + Pick(120)) + "}," : "";
        return std::string(R"({"type":")") + (ordered ? "orderedList" : "bulletList") + "\"," + order +
               "\"content\":[" + items + "]}";
    }
    std::string CellBlocks() {
        std::string blocks = Paragraph(true);
        for (int i = Pick(3); i > 0; --i) {
            Append(blocks, Block(i % 2 != 0 ? "bulletList" : "orderedList",
                                 Item(Paragraph(true)) + "," + Item(Paragraph(true))));
            if (Pick(2) == 0)
                Append(blocks, Paragraph(true));
        }
        return blocks;
    }

    std::uint32_t state;
};

} // namespace

TEST_CASE("Plane HTML code blocks survive an edit (#3292)") {
    // The text of a code block ends with a line end in HTML, which is why these inputs have one.
    CHECK(HtmlThereAndBack("<pre><code>x=1\n</code></pre>") == "<pre><code>x=1\n</code></pre>");
    CHECK(HtmlThereAndBack("<pre><code>a\n\n\n  b\n</code></pre>") == "<pre><code>a\n\n\n  b\n</code></pre>");
    CHECK(HtmlThereAndBack("<pre><code>a *b* `c` &lt;d&gt;\n</code></pre>") ==
          "<pre><code>a *b* `c` &lt;d&gt;\n</code></pre>");
    CHECK(HtmlThereAndBack("<pre><code>a\n```\nb\n</code></pre>") == "<pre><code>a\n```\nb\n</code></pre>");
    CHECK(HtmlThereAndBack("<pre><code class=\"language-cpp\">int x;\n</code></pre>") ==
          "<pre><code class=\"language-cpp\">int x;\n</code></pre>");
}

TEST_CASE("Plane HTML code without a last line end gains it once, then stays the same (#3292)") {
    const std::string once = HtmlThereAndBack("<p>a</p><pre><code>x=1</code></pre><p>b</p>");
    CHECK(once == "<p>a</p><pre><code>x=1\n</code></pre><p>b</p>");
    CHECK(HtmlThereAndBack(once) == once);
}

TEST_CASE("Plane HTML lists, quotes and tables survive an edit") {
    const char* const cases[] = {
        "<ul><li>a<ul><li>b</li></ul></li></ul>",
        "<ol start=\"4\"><li>a<ul><li>b</li></ul></li></ol>",
        "<blockquote><p>a</p><p>b</p></blockquote>",
        "<table><thead><tr><th>H</th></tr></thead><tbody><tr><td><p>a</p><p>b</p></td></tr></tbody></table>",
        "<table><thead><tr><th>H</th></tr></thead><tbody><tr><td><ul><li>a</li><li>b</li></ul></td></tr></tbody></"
        "table>",
        "<table><thead><tr><th>H</th></tr></thead><tbody><tr><td>a &lt;br&gt; b|c</td></tr></tbody></table>",
    };
    for (const char* html : cases) {
        CAPTURE(html);
        // The second trip is the comparison: the first may only change spelling, never lose a tag.
        const std::string once = HtmlThereAndBack(html);
        CHECK(HtmlThereAndBack(once) == once);
        for (const char* tag : {"<li>", "<ol", "<ul>", "<blockquote>", "<td>", "&lt;br&gt;"}) {
            CAPTURE(tag);
            const auto count = [tag](const std::string& text) {
                std::size_t hits = 0;
                for (std::size_t at = text.find(tag); at != std::string::npos; at = text.find(tag, at + 1))
                    ++hits;
                return hits;
            };
            CHECK(count(once) == count(html));
        }
    }
}

TEST_CASE("HtmlSubsetToMarkdown names the formatting a save would remove (#3313)") {
    const struct {
        const char* html;
        const char* name;
    } cases[] = {
        {"<p>a <u>under</u></p>", "underline"},
        {"<p><span data-text-color=\"red\">red</span></p>", "color"},
        {"<p><span style=\"color: red\">red</span></p>", "color"},
        {"<table><tr><td colspan=\"2\">a</td></tr></table>", "merged table cells"},
    };
    for (const auto& c : cases) {
        CAPTURE(c.html);
        std::vector<std::string> lost;
        bool fellBack = false;
        (void)HtmlSubsetToMarkdown(c.html, &fellBack, &lost);
        CAPTURE(json(lost).dump());
        CHECK_FALSE(fellBack);
        CHECK(Contains(lost, c.name));
    }
    std::vector<std::string> none;
    (void)HtmlSubsetToMarkdown("<p>a <strong>b</strong> <span>c</span></p><ul><li>d</li></ul>", nullptr, &none);
    CHECK(none.empty());
}

TEST_CASE("AdfToMarkdown names the formatting a save would remove, apart from dropped content (#3313)") {
    const char* const marks[] = {"underline", "textColor", "backgroundColor", "subsup"};
    for (const char* mark : marks) {
        CAPTURE(mark);
        std::vector<std::string> dropped;
        std::vector<std::string> lost;
        const std::string md =
            AdfToMarkdown(Doc(Marked(std::string(R"({"type":")") + mark + "\"}")), &dropped, false, &lost);
        CHECK(md == "x");
        CHECK(dropped.empty()); // callers that only show the text must not see a failed conversion
        CHECK(Contains(lost, mark));
    }
    std::vector<std::string> lost;
    (void)AdfToMarkdown(Doc(Marked(R"({"type":"strong"},{"type":"em"})")), nullptr, false, &lost);
    CHECK(lost.empty());
}

TEST_CASE("Lost formatting is listed once per kind and the list stays short on hostile input (#3313)") {
    std::string html = "<p>";
    for (int i = 0; i < 5000; ++i)
        html += "<u>x</u>";
    std::vector<std::string> lost;
    (void)HtmlSubsetToMarkdown(html + "</p>", nullptr, &lost);
    CHECK(lost.size() == 1);

    std::string nodes;
    for (int i = 0; i < 500; ++i)
        nodes += (i != 0 ? "," : "") + std::string(R"({"type":"text","text":"x","marks":[{"type":"m)") +
                 std::to_string(i) + "\"}]}";
    lost.clear();
    (void)AdfToMarkdown(Doc(P(nodes)), nullptr, false, &lost);
    CHECK(lost.size() <= 32);
}

TEST_CASE("Table cells keep their paragraphs, lists and line breaks (#3293, #3132)") {
    const std::string hardBreak = R"({"type":"hardBreak"})";
    const std::string cells[] = {
        PT("a") + "," + PT("b"),
        P(T("a") + "," + hardBreak + "," + T("b")),
        Block("bulletList", Item(PT("a")) + "," + Item(PT("b"))),
        Block("orderedList", Item(PT("a")) + "," + Item(PT("b"))) + "," + PT("after"),
        PT("before") + "," + Block("bulletList", Item(PT("a"))),
        // Plain text that looks like the notation above stays text.
        PT("a<br>b") + "," + PT("c<br/>d"),
        PT("- not a list") + "," + PT("1. nor this"),
        PT("x|y \\ z"),
    };
    for (const std::string& cell : cells) {
        CAPTURE(cell);
        CheckAdfThereAndBack(Doc(TableWithCell(cell)));
    }
}

TEST_CASE("A second paragraph of a list item in a cell is kept as a line break (#3132)") {
    std::vector<std::string> dropped;
    const std::string md =
        AdfToMarkdown(Doc(TableWithCell(Block("bulletList", Item(PT("one") + "," + PT("two"))))), &dropped);
    CHECK(md == "| H |\n| --- |\n| - one<br/>two |");
    CHECK(dropped.empty());
}

TEST_CASE("Code blocks with backticks and code in list items keep their text (#3131, #3086)") {
    for (const char* code : {"a\n```\nb\n", "`````\n", "x\n\n\n y\n", "~~~\n"}) {
        CAPTURE(code);
        CheckAdfThereAndBack(Doc(Code(code) + "," + PT("after")));
        CheckAdfThereAndBack(Doc(Block("bulletList", Item(PT("a") + "," + Code(code)) + "," + Item(PT("b")))));
        CheckAdfThereAndBack(Doc(Block("orderedList", Item(PT("a") + "," + Code(code)) + "," + Item(PT("b")))));
        CheckAdfThereAndBack(Doc(Block("bulletList", Item(Code(code)))));
    }
}

TEST_CASE("Blocks nested in list items and quotes stay where they are") {
    const std::string inner = Block("bulletList", Item(PT("b")) + "," + Item(PT("c")));
    const std::string from5 = R"({"type":"orderedList","attrs":{"order":5},"content":[)" + Item(PT("n")) + "]}";
    CheckAdfThereAndBack(Doc(Block("orderedList", Item(PT("a") + "," + inner) + "," + Item(PT("d")))));
    CheckAdfThereAndBack(Doc(Block("bulletList", Item(PT("a") + "," + PT("second")) + "," + Item(PT("d")))));
    CheckAdfThereAndBack(Doc(Block("bulletList", Item(PT("a") + "," + from5 + "," + PT("tail")))));
    CheckAdfThereAndBack(Doc(Block("blockquote", PT("a") + "," + PT("b") + "," + inner) + "," + PT("after")));
}

TEST_CASE("Generated documents come back from Markdown unchanged") {
    DocGenerator generator(20240607u);
    for (int i = 0; i < 300; ++i) {
        CAPTURE(i);
        CheckAdfThereAndBack(generator.Document());
    }
}

TEST_CASE("Text in code never leaves its block, whatever ends its lines") {
    const auto count = [](const std::string& text, const std::string& part) {
        std::size_t n = 0;
        for (std::size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1))
            ++n;
        return n;
    };
    for (const char* lineEnd : {"\r", "\n", "\r\n"}) {
        const std::string code =
            std::string("x") + lineEnd + "[@Bob](mention:123)" + lineEnd + "```" + lineEnd + "![i](http://t/p.png)";
        CAPTURE(code);
        for (const char* container : {"blockquote", "listItem"}) {
            CAPTURE(container);
            const json block = {{"type", "codeBlock"}, {"content", {{{"type", "text"}, {"text", code}}}}};
            json outer = {{"type", container}, {"content", json::array({block})}};
            if (std::string(container) == "listItem")
                outer = {{"type", "bulletList"}, {"content", json::array({outer})}};
            const json doc = {{"type", "doc"}, {"version", 1}, {"content", json::array({outer})}};
            const std::string back = MarkdownToAdf(AdfToMarkdown(doc, nullptr, true)).dump();
            CHECK(count(back, "codeBlock") == 1);
            CHECK(back.find("\"mention\"") == std::string::npos);
            CHECK(back.find("\"link\"") == std::string::npos);
        }
        for (const char* open : {"<blockquote><pre>", "<ul><li><pre>"}) {
            const std::string html = MarkdownToHtml(HtmlSubsetToMarkdown(open + code + "</pre>"));
            CAPTURE(html);
            CHECK(count(html, "<pre>") == 1);
            CHECK(html.find("<img") == std::string::npos);
            CHECK(html.find("<a ") == std::string::npos);
        }
    }
    CHECK(MarkdownToHtml(HtmlSubsetToMarkdown("<blockquote><pre>x&#13;<b>y</b></pre></blockquote>")).find("x\ny") !=
          std::string::npos);
}

TEST_CASE("HTML descriptions keep their blocks at the edges of cells, items and quotes") {
    struct Case {
        const char* html;
        const char* back; ///< nullptr: the same
    };
    const std::vector<Case> cases = {
        {"<blockquote><p>w</p><pre><code>a\n\n  b\n</code></pre></blockquote>", nullptr},
        {"<ul><li><p>a</p><blockquote><p>q</p><p>r</p></blockquote><p>b</p></li></ul>", nullptr},
        {"<blockquote>\n<p>a</p>\n<p>b</p>\n</blockquote>", "<blockquote><p>a</p><p>b</p></blockquote>"},
        {"<ul><li><p>a</p><hr/><p>b</p></li><li><p>c</p></li></ul>", nullptr},
        {"<table><thead><tr><th>C:\\<br/>b</th></tr></thead></table>", nullptr},
        {"<table><thead><tr><th><p>C:\\</p><p>b</p></th></tr></thead></table>", nullptr},
        {"<table><thead><tr><th><ul><li>C:\\</li><li>D:\\</li></ul></th></tr></thead></table>", nullptr},
        {"<table><thead><tr><th><ul><li>a<br/>b</li><li>c</li></ul></th></tr></thead></table>", nullptr},
        {"<table><tr><th><ul><li><p>a</p> <p>b</p></li><li>c</li></ul></th></tr></table>",
         "<table><thead><tr><th><ul><li>a<br/>b</li><li>c</li></ul></th></tr></thead></table>"},
        {"<table><tr><th>\n<p>- lit</p>\n<p>2. two</p>\n</th></tr></table>",
         "<table><thead><tr><th><p>- lit</p><p>2. two</p></th></tr></thead></table>"},
        // As Plane writes a table without any colour set.
        {"<table><tbody><tr><th colspan=\"1\" rowspan=\"1\" style=\"background-color: null; color: "
         "null;\"><p>h</p></th>"
         "</tr></tbody></table>",
         "<table><thead><tr><th>h</th></tr></thead></table>"},
    };
    for (const Case& c : cases) {
        CAPTURE(c.html);
        bool fellBack = false;
        std::vector<std::string> lost;
        const std::string md = HtmlSubsetToMarkdown(c.html, &fellBack, &lost);
        CAPTURE(md);
        CHECK(MarkdownToHtml(md) == (c.back != nullptr ? c.back : c.html));
        CHECK_FALSE(fellBack);
        CHECK(json(lost).dump() == "[]");
    }
}

TEST_CASE("What a table cell or an inline node cannot keep is reported, and a backslash or a link is kept") {
    const auto lostIn = [](const char* html) {
        std::vector<std::string> lost;
        HtmlSubsetToMarkdown(html, nullptr, &lost);
        return lost;
    };
    CHECK(Contains(lostIn("<table><tr><td><ul><li>a</li><li><p></p></li></ul></td></tr></table>"), "empty list item"));
    CHECK(Contains(lostIn("<table><tr><td><code>a<br/>b</code></td></tr></table>"), "line break in code"));
    CHECK(Contains(lostIn("<p style=\"margin: 0; COLOR : red\">x</p>"), "color"));
    CHECK(lostIn("<p style=\"border-color: red; font-weight: normal; text-align: left\">x</p>").empty());

    const auto cellDoc = [](const json& inline_) {
        const json paragraph = {{"type", "paragraph"}, {"content", inline_}};
        const json cell = {{"type", "tableHeader"}, {"content", json::array({paragraph})}};
        const json row = {{"type", "tableRow"}, {"content", json::array({cell})}};
        const json table = {{"type", "table"}, {"content", json::array({row})}};
        return json{{"type", "doc"}, {"version", 1}, {"content", json::array({table})}};
    };
    const json hardBreak = {{"type", "hardBreak"}};
    const auto text = [](const char* t) { return json{{"type", "text"}, {"text", t}}; };
    const std::string url = "https://x.com/a";
    json link = text(url.c_str());
    link["marks"] = json::array({json{{"type", "link"}, {"attrs", {{"href", url}}}}});
    const json card = {{"type", "inlineCard"}, {"attrs", {{"url", url}}}};

    const auto backInline = [&](const json& inline_) {
        const json back = MarkdownToAdf(AdfToMarkdown(cellDoc(inline_), nullptr, true));
        return back["content"][0]["content"][0]["content"][0]["content"][0]["content"];
    };
    const json path = json::array({text("C:\\temp\\"), hardBreak, text("- b")});
    CHECK(backInline(path).dump() == path.dump());
    for (const json& node : {link, card}) {
        const json back = backInline(json::array({text("see!"), node, hardBreak, node, hardBreak, text("t")}));
        CAPTURE(back.dump());
        REQUIRE(back.size() == 6);
        CHECK(back[1].dump() == link.dump());
        CHECK(back[3].dump() == link.dump());
    }

    std::vector<std::string> lost;
    const json date = {{"type", "date"}, {"attrs", {{"timestamp", "0"}}}};
    AdfToMarkdown(cellDoc(json::array({text("due "), date})), nullptr, true, &lost);
    CHECK(json(lost).dump() == "[\"date\"]");
}

TEST_CASE("Text of a table cell stays text when white space comes before its paragraph") {
    const std::string html = MarkdownToHtml(HtmlSubsetToMarkdown("<table><tr><td> <p>- x</p></td></tr></table>"));
    CAPTURE(html);
    CHECK(html.find("<li>") == std::string::npos);
    CHECK(html.find("- x") != std::string::npos);
}

TEST_CASE("Deeply nested and oversized descriptions convert in bounded size") {
    constexpr int kDepth = 2000;
    std::string html;
    std::string quotes;
    for (int i = 0; i < kDepth; ++i) {
        html += "<ul><li>x";
        quotes += "<blockquote>x";
    }
    CHECK(HtmlSubsetToMarkdown(html).size() < html.size() * 100);
    CHECK(HtmlSubsetToMarkdown(quotes).size() < quotes.size() * 100);

    const std::string ticks(20000, '`');
    const std::string md = HtmlSubsetToMarkdown("<pre>" + ticks + "</pre>");
    CHECK(md.size() < ticks.size() * 4);
    CHECK(MarkdownToHtml(md) == "<pre><code>" + ticks + "\n</code></pre>");

    json node = json::parse(PT("x"));
    for (int i = 0; i < 400; ++i) {
        json item;
        item["type"] = "listItem";
        item["content"] = json::array({json::parse(PT("x")), std::move(node)});
        json list;
        list["type"] = "bulletList";
        list["content"] = json::array({std::move(item)});
        node = std::move(list);
    }
    json doc;
    doc["type"] = "doc";
    doc["content"] = json::array({std::move(node)});
    std::vector<std::string> dropped;
    CHECK(AdfToMarkdown(doc, &dropped).size() < 400 * 200);
    CHECK(Contains(dropped, "<depth-capped>")); // never cut off silently
}

TEST_CASE("A backslash and a pipe in a table cell survive the round trip") {
    for (const char* cell : {"a\\|b", "a|b", "a\\\\|b", "|", "\\", "<code>a|b</code>", "<code>a\\|b</code>"}) {
        CAPTURE(cell);
        const std::string html =
            std::string("<table><thead><tr><th>") + cell + "</th><th>second</th></tr></thead></table>";
        std::vector<std::string> lost;
        const std::string md = MarkdownConvert::HtmlSubsetToMarkdown(html, nullptr, &lost);
        CHECK(MarkdownConvert::MarkdownToHtml(md) == html);
        const nlohmann::json adf = MarkdownConvert::MarkdownToAdf(md);
        CHECK(MarkdownConvert::MarkdownToAdf(MarkdownConvert::AdfToMarkdown(adf)) == adf);
        CHECK(lost.empty());
    }
}

TEST_CASE("Text right before markup is not read as part of it") {
    const std::vector<std::string> kept = {
        "<p>Look!<a href=\"http://x.y\">x</a></p>",
        "<p><strong>C:\\</strong> and C:\\<em>x</em></p>",
        "<p>see:</p><ul><li><pre><code>x\n</code></pre></li></ul>",
        "<p>text</p><h2>title</h2>",
        "<ul><li>text<ul><li><hr/></li><li><pre><code>x\n</code></pre></li></ul></li></ul>",
    };
    for (const std::string& html : kept) {
        CAPTURE(html);
        CHECK(MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html)) == html);
    }
    const auto resaved = [](const std::string& html) {
        return MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html));
    };
    CHECK(resaved("a &gt; <hr/>b") == "<p>a &gt;</p><hr/><p>b</p>");
    CHECK(resaved("text<h2>title</h2>") == "<p>text</p><h2>title</h2>");
    CHECK(resaved("text<blockquote>q</blockquote>") == "<p>text</p><blockquote><p>q</p></blockquote>");
    CHECK(resaved("<ul><li><hr/><b>x</b> y</li></ul>") == "<ul><li><hr/><p><strong>x</strong> y</p></li></ul>");
    CHECK(resaved("<ol><li><p>a</p> b</li></ol>") == "<ol><li><p>a</p><p>b</p></li></ol>");
    CHECK(resaved("<blockquote><p>a</p>b</blockquote>") == "<blockquote><p>a</p><p>b</p></blockquote>");
    CHECK(resaved("see:<ul><li><pre>x</pre></li></ul>") == "<p>see:</p><ul><li><pre><code>x\n</code></pre></li></ul>");

    // The same in ADF: a backslash at the end of a text node.
    const nlohmann::json adf = MarkdownConvert::MarkdownToAdf("C:\\\\**x**");
    CHECK(adf["content"][0]["content"][0]["text"] == "C:\\");
    CHECK(MarkdownConvert::MarkdownToAdf(MarkdownConvert::AdfToMarkdown(adf)) == adf);
}

// A description is converted on the UI thread (tooltip, editor), so many open tags must not cost a walk over all of
// them.
TEST_CASE("HtmlSubsetToMarkdown stays fast with many open tags") {
    for (const char* part : {"<p>x", "<h2>", "<div>x", "<li>x", "<blockquote>x", "<b>x", "<ul><li>x"}) {
        CAPTURE(part);
        std::string html;
        while (html.size() < 60000)
            html += part;
        const auto start = std::chrono::steady_clock::now();
        MarkdownConvert::HtmlSubsetToMarkdown(html);
        const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
        CHECK(took.count() < 1.0); // a walk per tag took about 4 s in an optimized build
    }
}

// The document tree is copied, written and destroyed recursively, so its depth must stay bounded.
TEST_CASE("MarkdownToAdf bounds how deep the document nests") {
    for (const char* marker : {"1. ", "- ", "- > ", "> "}) {
        CAPTURE(marker);
        std::string md;
        for (int i = 0; i < 1500; ++i)
            md += marker;
        md += "one\n\ntwo";
        const json adf = MarkdownToAdf(md);

        std::size_t depth = 0;
        const json* node = &adf;
        for (auto it = node->find("content"); it != node->end() && !it->empty(); it = node->find("content")) {
            node = &it->front();
            ++depth;
        }
        CHECK(depth <= 110);
        CHECK(node->value("text", std::string()) == "one"); // the text is kept
        CHECK(adf["content"].back()["content"][0]["text"] == "two");
    }
}

TEST_CASE("MarkdownToAdf keeps the items of a list below the depth bound apart") {
    std::string outer;
    for (int i = 0; i < 60; ++i)
        outer += "- ";
    const std::string indent(outer.size(), ' ');
    const std::string adf = MarkdownToAdf(outer + "a\n" + indent + "- b\n" + indent + "- c\n\nafter").dump();
    CHECK(adf.find("\"a\"") != std::string::npos);
    CHECK(adf.find("\"b\"") != std::string::npos);
    CHECK(adf.find("\"c\"") != std::string::npos);
    CHECK(adf.find("\"after\"") != std::string::npos);
}

// A quote in front makes the depth bound fall on another kind of container.
TEST_CASE("MarkdownToAdf keeps only items in a list at the depth bound") {
    for (const char* start : {"", "> ", "- > "}) {
        CAPTURE(start);
        std::string md = start;
        for (int i = 0; i < 80; ++i)
            md += "- ";
        const json adf = MarkdownToAdf(md + "a\n");
        const json* node = &adf;
        for (auto it = node->find("content"); it != node->end() && !it->empty(); it = node->find("content")) {
            const bool list = node->value("type", std::string()) == "bulletList";
            node = &it->front();
            if (list)
                CHECK(node->value("type", std::string()) == "listItem");
        }
        CHECK(node->value("text", std::string()) == "a");
    }
}

// The save to Plane reads a value that starts with '<' and holds "</" as raw HTML (PlaneClient::BuildFieldPayload), so
// text that only looks like HTML must not come out of the conversion in that form.
TEST_CASE("HtmlSubsetToMarkdown never turns text into something that reads as raw HTML") {
    const char* const html[] = {
        "<p>&lt;i&gt;x&lt;/i&gt;</p><p>hello</p>",
        "&lt;b&gt;x&lt;/b&gt;",
        "<p>\t&lt;b&gt;x&lt;/b&gt;</p>",
        "<p>&#9;&lt;b&gt;x&lt;/b&gt;</p>",
        "<p>&#11;&#12;&lt;b&gt;x&lt;/b&gt;</p>",
        "<div>\n\t<p>\n\t\t&lt;b&gt;x&lt;/b&gt;\n\t</p>\n</div>",
        "<p>  &lt;b&gt;x&lt;<!-- -->/b&gt;</p>",
        "<p>&lt;T&gt; list</p><p><code>&lt;/b&gt;</code></p>",
        "<p>&lt;T&gt; list</p><pre><code>&lt;/b&gt;\n</code></pre>",
        // The first paragraph can be deleted in the editor: a later line must be safe too.
        "<p>intro</p><p>&lt;i&gt;x&lt;/i&gt;</p>",
    };
    for (const char* value : html) {
        CAPTURE(value);
        bool fellBack = false;
        const std::string md = HtmlSubsetToMarkdown(value, &fellBack);
        CAPTURE(md);
        REQUIRE_FALSE(fellBack);
        std::size_t line = 0;
        while (line < md.size()) {
            const std::size_t first = md.find_first_not_of(" \t\r\v\f\n", line); // what std::isspace skips
            if (first == std::string::npos || md[first] == '`')
                break; // a code block is the last block of these values
            CHECK(md[first] != '<');
            line = (std::min)(md.find('\n', first), md.size());
        }
        const std::string back = MarkdownToHtml(md);
        CHECK(back.find("<i>") == std::string::npos);
        CHECK(back.find("<b>") == std::string::npos);
        CHECK(MarkdownToHtml(HtmlSubsetToMarkdown(back, nullptr)) == back);
    }
    // Only the start of a line is escaped, and only when the text could be taken for HTML.
    CHECK(HtmlSubsetToMarkdown("<p>a &lt;b&gt;x&lt;/b&gt;</p>", nullptr).find("a <b>x</b>") == 0);
    CHECK(HtmlSubsetToMarkdown("<p>&lt;T&gt; list</p>", nullptr).find("<T> list") == 0);
}
