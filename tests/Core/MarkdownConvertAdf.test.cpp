#include <doctest/doctest.h>

#include "../support/TimeGrowth.h"
#include "MarkdownConvert.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <functional>
#include <iterator>
#include <nlohmann/json.hpp>
#include <numeric>

using nlohmann::json;

namespace {

const json* FindFirst(const json& node, const std::string& type) {
    if (node.is_object()) {
        if (node.value("type", std::string()) == type)
            return &node;
        if (node.contains("content"))
            return FindFirst(node["content"], type);
        return nullptr;
    }
    if (node.is_array()) {
        const json* hit = nullptr;
        (void)std::find_if(node.begin(), node.end(), [&](const json& child) {
            hit = FindFirst(child, type);
            return hit != nullptr;
        });
        return hit;
    }
    return nullptr;
}

int CountByType(const json& node, const std::string& type) {
    if (node.is_object()) {
        const int self = (node.value("type", std::string()) == type) ? 1 : 0;
        const int kids = node.contains("content") ? CountByType(node["content"], type) : 0;
        return self + kids;
    }
    if (node.is_array()) {
        return std::accumulate(node.begin(), node.end(), 0,
                               [&](int acc, const json& child) { return acc + CountByType(child, type); });
    }
    return 0;
}

} // namespace

TEST_CASE("MarkdownToAdf: nested blockquote flattens to a single blockquote") {
    // Jira ADF blockquote content schema disallows blockquote child. Markdown
    // `> >` style nesting must collapse into the outer blockquote so the payload
    // doesn't HTTP-400 with INVALID_INPUT.
    const std::string md = "> Outer line.\n"
                           "> > Inner line.\n"
                           "> > \n"
                           "> > - With a list\n"
                           "> > - inside\n";
    const json adf = MarkdownConvert::MarkdownToAdf(md);

    CHECK(CountByType(adf, "blockquote") == 1);

    const json* bq = FindFirst(adf, "blockquote");
    REQUIRE(bq != nullptr);
    REQUIRE(bq->contains("content"));
    for (const auto& child : (*bq)["content"]) {
        const std::string t = child.value("type", std::string());
        // Only paragraph / bulletList / orderedList are valid blockquote children in Jira ADF.
        CHECK((t == "paragraph" || t == "bulletList" || t == "orderedList"));
    }
}

namespace {
// True when any text node under `node` has empty text (ADF rejects it, failing the whole document).
bool HasEmptyTextNode(const json& node) {
    if (node.is_array()) {
        for (const json& child : node) {
            if (HasEmptyTextNode(child)) {
                return true;
            }
        }
        return false;
    }
    if (!node.is_object()) {
        return false;
    }
    if (node.value("type", std::string()) == "text" && node.value("text", std::string()).empty()) {
        return true;
    }
    return node.contains("content") && HasEmptyTextNode(node["content"]);
}
} // namespace

TEST_CASE("MarkdownToAdf: an image with no source and no alt text emits no empty text node") {
    CHECK_FALSE(HasEmptyTextNode(MarkdownConvert::MarkdownToAdf("before ![]() after")));
    CHECK_FALSE(HasEmptyTextNode(MarkdownConvert::MarkdownToAdf("![![]()]()")));
    const json adf = MarkdownConvert::MarkdownToAdf("![](attachment:)");
    CHECK(CountByType(adf, "mediaInline") == 0);
}

TEST_CASE("MarkdownToAdf: external image becomes a text link, not mediaInline") {
    // Jira ADF mediaInline requires a file-store `id` + type "file" | "link".
    // External URLs are not accepted; the payload HTTP-400s with INVALID_INPUT.
    // Fallback: emit a text node with a link mark so the URL survives validation.
    const std::string md = "![Alt text](https://via.placeholder.com/150)";
    const json adf = MarkdownConvert::MarkdownToAdf(md);

    CHECK(CountByType(adf, "mediaInline") == 0);

    const json* text = FindFirst(adf, "text");
    REQUIRE(text != nullptr);
    CHECK(text->value("text", std::string()) == "Alt text");
    REQUIRE(text->contains("marks"));
    REQUIRE((*text)["marks"].is_array());
    REQUIRE_FALSE((*text)["marks"].empty());
    const auto& mark = (*text)["marks"][0];
    CHECK(mark.value("type", std::string()) == "link");
    CHECK(mark["attrs"].value("href", std::string()) == "https://via.placeholder.com/150");
}

TEST_CASE("MarkdownToAdf: nested list never lands inside paragraph content") {
    // Jira ADF paragraph content is `inline*`. md4c emits a nested bulletList as a sibling
    // block inside the parent listItem; the prior wrap helper merged the whole sibling array
    // into one paragraph, putting bulletList inside paragraph and HTTP-400ing the PUT.
    const std::string md = "- Outer\n"
                           "  - Inner one\n"
                           "  - Inner two\n";
    const json adf = MarkdownConvert::MarkdownToAdf(md);

    const json* outerList = FindFirst(adf, "bulletList");
    REQUIRE(outerList != nullptr);
    REQUIRE((*outerList)["content"].is_array());
    REQUIRE_FALSE((*outerList)["content"].empty());
    const json& outerItem = (*outerList)["content"][0];
    REQUIRE(outerItem.value("type", std::string()) == "listItem");
    REQUIRE(outerItem["content"].is_array());

    // listItem content must be block*; check no paragraph has a block-typed child.
    for (const auto& block : outerItem["content"]) {
        if (block.value("type", std::string()) == "paragraph") {
            REQUIRE(block["content"].is_array());
            for (const auto& inl : block["content"]) {
                const std::string t = inl.value("type", std::string());
                CHECK((t == "text" || t == "hardBreak" || t == "mention" || t == "emoji" || t == "mediaInline" ||
                       t == "inlineCard"));
            }
        }
    }
}

// ---------------------------------------------------------------------------
// AdfToMarkdown per-block / per-inline handler goldens. Each TEST_CASE pins the
// byte-for-byte output of one block-type or inline-mark handler so the
// table-driven dispatch refactor of EmitAdfBlock / EmitInlineText is provably
// behaviour-preserving. AdfToMarkdown trims trailing whitespace/newlines, so the
// goldens have no trailing blank line.
// ---------------------------------------------------------------------------

namespace {

json AdfDoc(json content) {
    json d;
    d["type"] = "doc";
    d["content"] = std::move(content);
    return d;
}

json AdfText(const std::string& text) {
    json n;
    n["type"] = "text";
    n["text"] = text;
    return n;
}

json AdfPara(json content) {
    json p;
    p["type"] = "paragraph";
    p["content"] = std::move(content);
    return p;
}

std::string Adf2Md(const json& doc) { return MarkdownConvert::AdfToMarkdown(doc, nullptr); }

} // namespace

TEST_CASE("AdfToMarkdown: paragraph block") {
    const json doc = AdfDoc(json::array({AdfPara(json::array({AdfText("hello")}))}));
    CHECK(Adf2Md(doc) == "hello");
}

TEST_CASE("AdfToMarkdown: heading block clamps level 1-6") {
    json h;
    h["type"] = "heading";
    h["attrs"]["level"] = 2;
    h["content"] = json::array({AdfText("Title")});
    CHECK(Adf2Md(AdfDoc(json::array({h}))) == "## Title");

    json h9;
    h9["type"] = "heading";
    h9["attrs"]["level"] = 9;
    h9["content"] = json::array({AdfText("Big")});
    CHECK(Adf2Md(AdfDoc(json::array({h9}))) == "###### Big");
}

TEST_CASE("AdfToMarkdown: bulletList / listItem") {
    json li1;
    li1["type"] = "listItem";
    li1["content"] = json::array({AdfPara(json::array({AdfText("a")}))});
    json li2;
    li2["type"] = "listItem";
    li2["content"] = json::array({AdfPara(json::array({AdfText("b")}))});
    json list;
    list["type"] = "bulletList";
    list["content"] = json::array({li1, li2});
    CHECK(Adf2Md(AdfDoc(json::array({list}))) == "- a\n- b");
}

TEST_CASE("AdfToMarkdown: orderedList honours start and numbers items") {
    json li1;
    li1["type"] = "listItem";
    li1["content"] = json::array({AdfPara(json::array({AdfText("x")}))});
    json li2;
    li2["type"] = "listItem";
    li2["content"] = json::array({AdfPara(json::array({AdfText("y")}))});
    json list;
    list["type"] = "orderedList";
    list["attrs"]["order"] = 3;
    list["content"] = json::array({li1, li2});
    CHECK(Adf2Md(AdfDoc(json::array({list}))) == "3. x\n4. y");
}

TEST_CASE("AdfToMarkdown: codeBlock with language fence") {
    json code;
    code["type"] = "codeBlock";
    code["attrs"]["language"] = "cpp";
    code["content"] = json::array({AdfText("int x = 1;")});
    CHECK(Adf2Md(AdfDoc(json::array({code}))) == "```cpp\nint x = 1;\n```");
}

TEST_CASE("AdfToMarkdown: codeBlock multi-node, already newline-terminated adds no extra newline") {
    // Guards the last-char tracking in EmitAdfCodeBlock (the O(1)-per-block replacement for the old
    // whole-buffer copy): multiple text nodes, the final one already ending in '\n' — the closing
    // fence must NOT add a second newline, and the per-node last char must be tracked (not just the
    // first node).
    json code;
    code["type"] = "codeBlock";
    code["attrs"]["language"] = "py";
    code["content"] = json::array({AdfText("a = 1\n"), AdfText("b = 2\n")});
    CHECK(Adf2Md(AdfDoc(json::array({code}))) == "```py\na = 1\nb = 2\n```");
}

TEST_CASE("AdfToMarkdown: blockquote prefixes paragraph") {
    json bq;
    bq["type"] = "blockquote";
    bq["content"] = json::array({AdfPara(json::array({AdfText("quoted")}))});
    CHECK(Adf2Md(AdfDoc(json::array({bq}))) == "> quoted");
}

TEST_CASE("AdfToMarkdown: rule emits ---") {
    json rule;
    rule["type"] = "rule";
    CHECK(Adf2Md(AdfDoc(json::array({rule}))) == "---");
}

TEST_CASE("AdfToMarkdown: unknown block type is dropped") {
    json weird;
    weird["type"] = "panel";
    std::vector<std::string> dropped;
    const std::string md = MarkdownConvert::AdfToMarkdown(AdfDoc(json::array({weird})), &dropped);
    CHECK(md.empty());
    REQUIRE(dropped.size() == 1);
    CHECK(dropped[0] == "panel");
}

TEST_CASE("AdfToMarkdown: inline text marks (strong/em/strike)") {
    json t = AdfText("x");
    t["marks"] = json::array({json{{"type", "strong"}}, json{{"type", "em"}}});
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({t}))}))) == "***x***");

    json s = AdfText("y");
    s["marks"] = json::array({json{{"type", "strike"}}});
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({s}))}))) == "~~y~~");
}

TEST_CASE("AdfToMarkdown: inline code mark wins over emphasis") {
    json t = AdfText("z");
    t["marks"] = json::array({json{{"type", "strong"}}, json{{"type", "code"}}});
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({t}))}))) == "`z`");
}

TEST_CASE("AdfToMarkdown: inline link mark and autolink shortcut") {
    json link = AdfText("label");
    link["marks"] = json::array({json{{"type", "link"}, {"attrs", {{"href", "http://e.com"}}}}});
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({link}))}))) == "[label](http://e.com)");

    json bare = AdfText("http://e.com");
    bare["marks"] = json::array({json{{"type", "link"}, {"attrs", {{"href", "http://e.com"}}}}});
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({bare}))}))) == "http://e.com");
}

TEST_CASE("AdfToMarkdown: hardBreak inline node") {
    json hb;
    hb["type"] = "hardBreak";
    const std::string md = Adf2Md(AdfDoc(json::array({AdfPara(json::array({AdfText("a"), hb, AdfText("b")}))})));
    CHECK(md == "a  \nb");
}

TEST_CASE("AdfToMarkdown: mention falls back to id when text missing") {
    json m;
    m["type"] = "mention";
    m["attrs"]["id"] = "u123";
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({m}))}))) == "@u123");

    json m2;
    m2["type"] = "mention";
    m2["attrs"]["text"] = "@alice";
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({m2}))}))) == "@alice");
}

TEST_CASE("AdfToMarkdown: inlineCard renders bare url") {
    json card;
    card["type"] = "inlineCard";
    card["attrs"]["url"] = "http://card.example";
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({card}))}))) == "http://card.example");
}

TEST_CASE("MarkdownToAdf: attachment image keeps mediaInline with type=file") {
    // Regression guard: the external-URL fallback must not affect attachment refs.
    const std::string md = "![Screenshot](attachment:abc-123)";
    const json adf = MarkdownConvert::MarkdownToAdf(md);

    const json* media = FindFirst(adf, "mediaInline");
    REQUIRE(media != nullptr);
    REQUIRE(media->contains("attrs"));
    CHECK((*media)["attrs"].value("type", std::string()) == "file");
    CHECK((*media)["attrs"].value("id", std::string()) == "abc-123");
    CHECK((*media)["attrs"].value("alt", std::string()) == "Screenshot");
}

TEST_CASE("MarkdownToAdf: an image description folds into one node for the outermost image (#2284)") {
    SUBCASE("external image: one link text, no marks from inside the description") {
        const json adf = MarkdownConvert::MarkdownToAdf("![a *b* [c](/u) ![d](i.png) e](o.png)");
        CHECK(CountByType(adf, "text") == 1);
        const json* text = FindFirst(adf, "text");
        REQUIRE(text != nullptr);
        CHECK(text->value("text", std::string()) == "a b c d e");
        REQUIRE(text->contains("marks"));
        REQUIRE((*text)["marks"].size() == 1);
        CHECK((*text)["marks"][0].value("type", std::string()) == "link");
        CHECK((*text)["marks"][0]["attrs"].value("href", std::string()) == "o.png");
    }
    SUBCASE("attachment image: one mediaInline for the outer attachment") {
        const json adf = MarkdownConvert::MarkdownToAdf("![x ![y](attachment:1) z](attachment:2)");
        CHECK(CountByType(adf, "mediaInline") == 1);
        CHECK(CountByType(adf, "text") == 0);
        const json* media = FindFirst(adf, "mediaInline");
        REQUIRE(media != nullptr);
        CHECK((*media)["attrs"].value("id", std::string()) == "2");
        CHECK((*media)["attrs"].value("alt", std::string()) == "x y z");
    }
}

// BACKLOG B5 — table cells used to emit only first-level paragraphs, running multiple paragraphs
// together and silently dropping lists. They now join blocks with <br> and represent list items.
namespace {
json AdfCell(const std::string& type, json content) {
    json c;
    c["type"] = type; // "tableCell" or "tableHeader"
    c["content"] = std::move(content);
    return c;
}
json AdfRow(json cells) {
    json r;
    r["type"] = "tableRow";
    r["content"] = std::move(cells);
    return r;
}
json AdfTable(json rows) {
    json t;
    t["type"] = "table";
    t["content"] = std::move(rows);
    return t;
}
json AdfListItemPara(const std::string& text) {
    json li;
    li["type"] = "listItem";
    li["content"] = json::array({AdfPara(json::array({AdfText(text)}))});
    return li;
}
} // namespace

TEST_CASE("AdfToMarkdown: table cell with multiple paragraphs joins with <br> (BACKLOG B5)") {
    json cell = AdfCell(
        "tableCell", json::array({AdfPara(json::array({AdfText("line1")})), AdfPara(json::array({AdfText("line2")}))}));
    const json table = AdfTable(json::array({AdfRow(json::array({cell}))}));
    CHECK(Adf2Md(AdfDoc(json::array({table}))) == "| line1<br>line2 |\n| --- |");
}

TEST_CASE("AdfToMarkdown: table cell with a bulletList preserves items instead of dropping (BACKLOG B5)") {
    json list;
    list["type"] = "bulletList";
    list["content"] = json::array({AdfListItemPara("a"), AdfListItemPara("b")});
    json cell = AdfCell("tableCell", json::array({list}));
    const json table = AdfTable(json::array({AdfRow(json::array({cell}))}));
    CHECK(Adf2Md(AdfDoc(json::array({table}))) == "| - a<br>- b |\n| --- |");
}

TEST_CASE("AdfToMarkdown: table header + rich body row (BACKLOG B5)") {
    json h1 = AdfCell("tableHeader", json::array({AdfPara(json::array({AdfText("Name")}))}));
    json h2 = AdfCell("tableHeader", json::array({AdfPara(json::array({AdfText("Detail")}))}));
    json body1 = AdfCell("tableCell",
                         json::array({AdfPara(json::array({AdfText("l1")})), AdfPara(json::array({AdfText("l2")}))}));
    json list;
    list["type"] = "bulletList";
    list["content"] = json::array({AdfListItemPara("x")});
    json body2 = AdfCell("tableCell", json::array({list}));
    const json table = AdfTable(json::array({AdfRow(json::array({h1, h2})), AdfRow(json::array({body1, body2}))}));
    CHECK(Adf2Md(AdfDoc(json::array({table}))) == "| Name | Detail |\n| --- | --- |\n| l1<br>l2 | - x |");
}

TEST_CASE("AdfToMarkdown: a table-cell block a GFM cell cannot hold is reported as dropped (BACKLOG B5)") {
    json code;
    code["type"] = "codeBlock";
    code["content"] = json::array({AdfText("int x = 1;")});
    json cell = AdfCell("tableCell", json::array({AdfPara(json::array({AdfText("see:")})), code}));
    const json table = AdfTable(json::array({AdfRow(json::array({cell}))}));
    std::vector<std::string> dropped;
    const std::string md = MarkdownConvert::AdfToMarkdown(AdfDoc(json::array({table})), &dropped);
    CHECK(md == "| see: |\n| --- |");
    REQUIRE(dropped.size() == 1);
    CHECK(dropped[0] == "codeBlock");
}

TEST_CASE("AdfToMarkdown: a non-paragraph block inside a table-cell list item is reported as dropped") {
    json code;
    code["type"] = "codeBlock";
    code["content"] = json::array({AdfText("x")});
    json li = AdfListItemPara("item");
    li["content"].push_back(code);
    json list;
    list["type"] = "bulletList";
    list["content"] = json::array({li});
    const json table = AdfTable(json::array({AdfRow(json::array({AdfCell("tableCell", json::array({list}))}))}));
    std::vector<std::string> dropped;
    CHECK(MarkdownConvert::AdfToMarkdown(AdfDoc(json::array({table})), &dropped) == "| - item |\n| --- |");
    REQUIRE(dropped.size() == 1);
    CHECK(dropped[0] == "codeBlock");
}

TEST_CASE("AdfToMarkdown: listItem text node without a string 'text' does not throw (DR33)") {
    // A malformed node with type "text" but no string "text" member used to make
    // MatchStoredTaskPrefix call .at("text"), throwing nlohmann::type_error out
    // through AdfToMarkdown and aborting the offline-queue merge. It must be tolerated.
    json missing;
    missing["type"] = "text"; // no "text" member at all
    json li1;
    li1["type"] = "listItem";
    li1["content"] = json::array({AdfPara(json::array({missing}))});
    json list1;
    list1["type"] = "bulletList";
    list1["content"] = json::array({li1});
    CHECK_NOTHROW(Adf2Md(AdfDoc(json::array({list1}))));

    json nonString;
    nonString["type"] = "text";
    nonString["text"] = 42; // present but not a string
    json li2;
    li2["type"] = "listItem";
    li2["content"] = json::array({AdfPara(json::array({nonString}))});
    json list2;
    list2["type"] = "bulletList";
    list2["content"] = json::array({li2});
    CHECK_NOTHROW(Adf2Md(AdfDoc(json::array({list2}))));
}

// #2297: ADF text is plain, so Markdown -> ADF decodes entity references, and ADF -> Markdown escapes an
// '&' that would read as one, so text survives the editor round trip.
namespace {

std::string FirstAdfText(const json& adf) {
    const json* text = FindFirst(adf, "text");
    return text != nullptr ? text->value("text", std::string()) : std::string("<no text node>");
}

std::string MdToAdfText(const std::string& md) { return FirstAdfText(MarkdownConvert::MarkdownToAdf(md)); }

json AdfMarkedText(const std::string& text, const json& mark) {
    json n = AdfText(text);
    n["marks"] = json::array({mark});
    return n;
}

} // namespace

TEST_CASE("MarkdownToAdf: an entity reference becomes the character it names (#2297)") {
    CHECK(MdToAdfText("a &amp; b") == "a & b");
    CHECK(MdToAdfText("&copy; 2026") == "\xC2\xA9 2026");
    CHECK(MdToAdfText("&#65;&#x42;&#X43;") == "ABC");
    CHECK(MdToAdfText("x &#x1F600; y") == "x \xF0\x9F\x98\x80 y");
    // Two code points: U+2242 U+0338.
    CHECK(MdToAdfText("&NotEqualTilde;") == "\xE2\x89\x82\xCC\xB8");
    // No valid character: NUL, a UTF-16 surrogate, past U+10FFFF.
    CHECK(MdToAdfText("a&#0;b") == "a\xEF\xBF\xBD"
                                   "b");
    CHECK(MdToAdfText("&#xD800;") == "\xEF\xBF\xBD");
    CHECK(MdToAdfText("&#1114112;") == "\xEF\xBF\xBD");
    // md4c reports any well-formed name; one HTML does not define is literal text.
    CHECK(MdToAdfText("&nosuchentity; &a;") == "&nosuchentity; &a;");
    // Code is verbatim.
    CHECK(MdToAdfText("`&amp;`") == "&amp;");
    CHECK(MdToAdfText("```\n&amp;\n```\n") == "&amp;\n");
    // Image alt text, both ADF shapes.
    CHECK(MdToAdfText("![a &amp; b](u.png)") == "a & b");
    const json adf = MarkdownConvert::MarkdownToAdf("![a &amp; b](attachment:1)");
    const json* media = FindFirst(adf, "mediaInline");
    REQUIRE(media != nullptr);
    CHECK((*media)["attrs"].value("alt", std::string()) == "a & b");
}

TEST_CASE("AdfToMarkdown: an '&' that Markdown would read as an entity reference is escaped (#2297)") {
    const auto para = [](const json& inlineNode) { return AdfDoc(json::array({AdfPara(json::array({inlineNode}))})); };
    CHECK(Adf2Md(para(AdfText("a &lt; b &#65; &#x41;"))) == "a \\&lt; b \\&#65; \\&#x41;");
    // Not references in md4c's grammar, so nothing to escape.
    CHECK(Adf2Md(para(AdfText("AT&T x & y &a; &#; &#x; &1;"))) == "AT&T x & y &a; &#; &#x; &1;");
    // md4c's length limits: 6 hex / 7 decimal digits and 48-character names are references, one more is not.
    const std::string name48 = "&" + std::string(48, 'a') + ";";
    const std::string name49 = "&" + std::string(49, 'a') + ";";
    CHECK(Adf2Md(para(AdfText("&#x10FFFF; &#1114111; " + name48))) == "\\&#x10FFFF; \\&#1114111; \\" + name48);
    CHECK(Adf2Md(para(AdfText("&#x1234567; &#12345678; " + name49))) == "&#x1234567; &#12345678; " + name49);
    CHECK(MdToAdfText("&#x1234567; &#12345678;") == "&#x1234567; &#12345678;");
    // A literal backslash before an escaped '&' is doubled so it cannot pair with the escape.
    CHECK(Adf2Md(para(AdfText("\\&amp; \\\\&lt;"))) == "\\\\\\&amp; \\\\\\\\\\&lt;");
    // Code is verbatim in Markdown too.
    json code;
    code["type"] = "code";
    CHECK(Adf2Md(para(AdfMarkedText("&amp;", code))) == "`&amp;`");
    // A link whose text would need an escape is not written as a bare autolink.
    json link;
    link["type"] = "link";
    link["attrs"]["href"] = "http://x/?q=&amp;";
    CHECK(Adf2Md(para(AdfMarkedText("http://x/?q=&amp;", link))) == "[http://x/?q=\\&amp;](http://x/?q=&amp;)");
    json media;
    media["type"] = "mediaInline";
    media["attrs"]["id"] = "1";
    media["attrs"]["alt"] = "a &amp; b";
    CHECK(Adf2Md(para(media)) == "![a \\&amp; b](attachment:1)");
}

TEST_CASE("ADF text survives AdfToMarkdown then MarkdownToAdf unchanged (#2297)") {
    const char* texts[] = {"a &lt; b",
                           "&amp;",
                           "&#65; &#x41;",
                           "AT&T and x & y;",
                           "\\&amp;",
                           "\\\\&lt;",
                           "&copy; &unknownname; &#0;",
                           "\xC2\xA9 2026 & more"};
    for (const char* text : texts) {
        CAPTURE(text);
        const json doc = AdfDoc(json::array({AdfPara(json::array({AdfText(text)}))}));
        CHECK(FirstAdfText(MarkdownConvert::MarkdownToAdf(Adf2Md(doc))) == text);
    }
    json media;
    media["type"] = "mediaInline";
    media["attrs"]["id"] = "1";
    media["attrs"]["alt"] = "x &lt; y";
    const json back = MarkdownConvert::MarkdownToAdf(Adf2Md(AdfDoc(json::array({AdfPara(json::array({media}))}))));
    const json* backMedia = FindFirst(back, "mediaInline");
    REQUIRE(backMedia != nullptr);
    CHECK((*backMedia)["attrs"].value("alt", std::string()) == "x &lt; y");
}

TEST_CASE("AdfToMarkdown: a reference split across adjacent text nodes is escaped as one run (#2301)") {
    const auto run = [](const json& nodes) { return AdfDoc(json::array({AdfPara(nodes)})); };
    json underline;
    underline["type"] = "underline";
    json strong;
    strong["type"] = "strong";
    // Underline renders as nothing in Markdown, so the two nodes' text is one run there.
    const json split = run(json::array({AdfText("&co"), AdfMarkedText("py;", underline)}));
    CHECK(Adf2Md(split) == "\\&copy;");
    CHECK(FirstAdfText(MarkdownConvert::MarkdownToAdf(Adf2Md(split))) == "&copy;");
    // A backslash ending one node would pair with an escape that starts the next.
    const json slash = run(json::array({AdfText("a\\"), AdfText("&amp;")}));
    CHECK(Adf2Md(slash) == "a\\\\\\&amp;");
    CHECK(FirstAdfText(MarkdownConvert::MarkdownToAdf(Adf2Md(slash))) == "a\\&amp;");
    // Markup between the nodes ends the run: nothing re-forms across it, so nothing is escaped.
    CHECK(Adf2Md(run(json::array({AdfText("&co"), AdfMarkedText("py;", strong)}))) == "&co**py;**");
    // A mention's text is plain text in the run too.
    json mention;
    mention["type"] = "mention";
    mention["attrs"]["text"] = "@R&amp;D";
    CHECK(Adf2Md(run(json::array({mention}))) == "@R\\&amp;D");
    // A task item stored as "[ ] text": the prefix becomes the list marker and the rest is one run.
    json item;
    item["type"] = "listItem";
    item["content"] =
        json::array({AdfPara(json::array({AdfText("[ ] buy &amp;"), AdfMarkedText("lt; milk", underline)}))});
    json list;
    list["type"] = "bulletList";
    list["content"] = json::array({item});
    CHECK(Adf2Md(AdfDoc(json::array({list}))) == "- [ ] buy \\&amp;lt; milk");
}

TEST_CASE("AdfToMarkdown: mistyped node fields fall back instead of throwing") {
    // `json::value()` throws when the key holds another type, which escaped AdfToMarkdown and
    // aborted the offline-queue merge. Every typed read now falls back to its default.
    json badType;
    badType["type"] = 5;
    badType["text"] = "x";
    json li;
    li["type"] = "listItem";
    li["content"] = json::array({AdfPara(json::array({badType})), 7});
    json list;
    list["type"] = "orderedList";
    list["attrs"]["order"] = "three";
    list["content"] = json::array({li});
    json heading;
    heading["type"] = "heading";
    heading["attrs"]["level"] = "2";
    heading["content"] = json::array({AdfText("Title")});
    json code;
    code["type"] = "codeBlock";
    code["attrs"]["language"] = 12;
    code["content"] = json::array({AdfText("int x;")});
    std::string md;
    CHECK_NOTHROW(md = Adf2Md(AdfDoc(json::array({list, heading, code}))));
    CHECK(md.find("# Title") != std::string::npos);
    CHECK(md.find("int x;") != std::string::npos);

    json huge;
    huge["type"] = "orderedList";
    huge["attrs"]["order"] = 9223372036854775807LL;
    huge["content"] = json::array({li});
    CHECK_NOTHROW(Adf2Md(AdfDoc(json::array({huge}))));

    // Above INT64_MAX the value is unsigned; it clamps to the 9-digit maximum, not to 0.
    json hugeUnsigned = huge;
    hugeUnsigned["attrs"]["order"] = 18446744073709551615ULL;
    CHECK(Adf2Md(AdfDoc(json::array({hugeUnsigned}))).find("999999999.") != std::string::npos);

    // A text node with a mistyped type keeps its words.
    json lost;
    lost["type"] = 5;
    lost["text"] = "lost";
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({AdfText("kept "), lost}))}))).find("lost") !=
          std::string::npos);
}

// ---- Mention token (docs/plans/input-ux-w3-description-templates.md § S1) ----

namespace {
json MentionNode(const std::string& id, const std::string& text) {
    json m;
    m["type"] = "mention";
    m["attrs"]["id"] = id;
    m["attrs"]["text"] = text;
    return m;
}
} // namespace

TEST_CASE("MarkdownToAdf: a mention token becomes one ADF mention node") {
    const json adf = MarkdownConvert::MarkdownToAdf("hi [@Jo Doe](mention:557058:abc-1) there");
    const json* m = FindFirst(adf, "mention");
    REQUIRE(m != nullptr);
    CHECK((*m)["attrs"]["id"] == "557058:abc-1");
    CHECK((*m)["attrs"]["text"] == "@Jo Doe");
    CHECK(adf.dump().find("mention:") == std::string::npos);
    CHECK(CountByType(adf, "mention") == 1);
}

TEST_CASE("MarkdownToAdf: an escaped display name reaches the node unescaped") {
    const json adf = MarkdownConvert::MarkdownToAdf("[@a\\]b\\*c](mention:x)");
    const json* m = FindFirst(adf, "mention");
    REQUIRE(m != nullptr);
    CHECK((*m)["attrs"]["text"] == "@a]b*c");
}

TEST_CASE("MarkdownToAdf: an invalid mention id leaves plain text, never a mention: link") {
    const json adf = MarkdownConvert::MarkdownToAdf("x [@Jo](mention:a%b) y");
    CHECK(CountByType(adf, "mention") == 0);
    CHECK(adf.dump().find("mention:") == std::string::npos);
    CHECK(adf.dump().find("@Jo") != std::string::npos);
}

TEST_CASE("MarkdownToAdf: marks nested inside a token are dropped") {
    const json adf = MarkdownConvert::MarkdownToAdf("[@**Jo** _D_](mention:abc)");
    const json* m = FindFirst(adf, "mention");
    REQUIRE(m != nullptr);
    CHECK((*m)["attrs"]["text"] == "@Jo D");
    CHECK(adf.dump().find("\"strong\"") == std::string::npos);
    CHECK(adf.dump().find("\"em\"") == std::string::npos);
}

TEST_CASE("MarkdownToAdf: a token inside a code span or fence is untouched") {
    const json span = MarkdownConvert::MarkdownToAdf("`[@Jo](mention:abc)`");
    CHECK(CountByType(span, "mention") == 0);
    CHECK(span.dump().find("[@Jo](mention:abc)") != std::string::npos);
    const json fence = MarkdownConvert::MarkdownToAdf("```\n[@Jo](mention:abc)\n```");
    CHECK(CountByType(fence, "mention") == 0);
}

TEST_CASE("MarkdownToAdf: an ordinary link after a token keeps its link mark") {
    const json adf = MarkdownConvert::MarkdownToAdf("[@Jo](mention:abc) [site](https://example.com)");
    CHECK(CountByType(adf, "mention") == 1);
    CHECK(adf.dump().find("https://example.com") != std::string::npos);
}

TEST_CASE("MarkdownToAdf: a link nested in a token is plain text inside the one mention") {
    // md4c nests an autolink inside link text as a second MD_SPAN_A.
    const json a = MarkdownConvert::MarkdownToAdf("[@a <mention:zz> b](mention:abc)");
    REQUIRE(CountByType(a, "mention") == 1);
    CHECK((*FindFirst(a, "mention"))["attrs"]["id"] == "abc");
    CHECK((*FindFirst(a, "mention"))["attrs"]["text"] == "@a mention:zz b");
    const json b = MarkdownConvert::MarkdownToAdf("[@a <http://x.y> b](mention:abc)");
    REQUIRE(CountByType(b, "mention") == 1);
    CHECK((*FindFirst(b, "mention"))["attrs"]["text"] == "@a http://x.y b");
    CHECK(b.dump().find("\"link\"") == std::string::npos);
}

TEST_CASE("MarkdownToAdf: a mention: href inside a link or as an autolink is not converted") {
    const json inLink = MarkdownConvert::MarkdownToAdf("[see <mention:abc>](http://y)");
    CHECK(CountByType(inLink, "mention") == 0);
    CHECK(inLink.dump().find("\"href\":\"mention:") == std::string::npos);
    CHECK(inLink.dump().find("http://y") != std::string::npos);
    const json bare = MarkdownConvert::MarkdownToAdf("ping <mention:abc>");
    CHECK(CountByType(bare, "mention") == 0);
    CHECK(bare.dump().find("\"href\":\"mention:") == std::string::npos);
}

TEST_CASE("AdfToMarkdown: a ! right before an opt-in token is escaped so it stays a mention") {
    const json doc = AdfDoc(json::array({AdfPara(json::array({AdfText("Hey!"), MentionNode("abc", "@Bob")}))}));
    const std::string md = MarkdownConvert::AdfToMarkdown(doc, nullptr, true);
    CHECK(md == "Hey\\![@Bob](mention:abc)");
    CHECK(CountByType(MarkdownConvert::MarkdownToAdf(md), "mention") == 1);
}

TEST_CASE("AdfToMarkdown: default output for a mention is unchanged plain text") {
    const json doc = AdfDoc(json::array({AdfPara(json::array({MentionNode("abc", "@Jo Doe")}))}));
    CHECK(Adf2Md(doc) == "@Jo Doe");
    CHECK(MarkdownConvert::AdfToMarkdown(doc, nullptr, false) == "@Jo Doe");
}

TEST_CASE("AdfToMarkdown: opt-in output is a mention token") {
    const json doc = AdfDoc(json::array({AdfPara(json::array({AdfText("hi "), MentionNode("557058:abc", "@Jo]D")}))}));
    CHECK(MarkdownConvert::AdfToMarkdown(doc, nullptr, true) == "hi [@Jo\\]D](mention:557058:abc)");
    // The per-call switch does not leak into the next default call on this thread.
    CHECK(MarkdownConvert::AdfToMarkdown(doc, nullptr) == "hi @Jo]D");
}

TEST_CASE("AdfToMarkdown: opt-in output for a node with an invalid id is plain @Name") {
    const json doc = AdfDoc(json::array({AdfPara(json::array({MentionNode("bad id", "@Jo")}))}));
    CHECK(MarkdownConvert::AdfToMarkdown(doc, nullptr, true) == "@Jo");
}

TEST_CASE("Mention token -> ADF -> token round trip is stable") {
    const std::string md = "Ping [@Jo Doe](mention:557058:f58131cb-b67d) and [@A\\_B](mention:x.y)";
    const json adf = MarkdownConvert::MarkdownToAdf(md);
    CHECK(CountByType(adf, "mention") == 2);
    const std::string back = MarkdownConvert::AdfToMarkdown(adf, nullptr, true);
    CHECK(back == md);
    CHECK(MarkdownConvert::AdfToMarkdown(MarkdownConvert::MarkdownToAdf(back), nullptr, true) == md);
}

namespace {
json AdfBlock(const char* type, json content) {
    json node;
    node["type"] = type;
    node["content"] = std::move(content);
    return node;
}
json TextPara(const std::string& text) { return AdfPara(json::array({AdfText(text)})); }
json Item(json blocks) { return AdfBlock("listItem", std::move(blocks)); }
json Code(const std::string& text) { return AdfBlock("codeBlock", json::array({AdfText(text)})); }
json OrderedFrom(int start, json items) {
    json list = AdfBlock("orderedList", std::move(items));
    list["attrs"]["order"] = start;
    return list;
}
json HardBreak() {
    json node;
    node["type"] = "hardBreak";
    return node;
}

// The blocks Jira would store after the description is opened and saved, with nothing reported as lost.
json SavedAdf(const json& blocks) {
    std::vector<std::string> dropped;
    const std::string md = MarkdownConvert::AdfToMarkdown(AdfDoc(blocks), &dropped);
    CAPTURE(md);
    CHECK(dropped.empty());
    return MarkdownConvert::MarkdownToAdf(md)["content"];
}

// The same for the blocks of one table cell.
json SavedCell(const json& blocks) {
    const json table = AdfTable(json::array({AdfRow(json::array({AdfCell("tableHeader", blocks)}))}));
    const json saved = SavedAdf(json::array({table}));
    REQUIRE(saved.size() == 1);
    REQUIRE(CountByType(saved, "tableHeader") == 1);
    return (*FindFirst(saved, "tableHeader"))["content"];
}
} // namespace

TEST_CASE("ADF round trip: a code block that contains backtick fences (#3131)") {
    const json blocks = json::array({Code("a\n```\nb `````\n"), TextPara("after")});
    CHECK(SavedAdf(blocks) == blocks);
    CHECK(Adf2Md(AdfDoc(json::array({Code("a ``` b")}))) == "````\na ``` b\n````");
}

TEST_CASE("AdfToMarkdown: a code language that would break the fence is left out") {
    json code = Code("x");
    code["attrs"]["language"] = "a`b";
    CHECK(Adf2Md(AdfDoc(json::array({code}))) == "```\nx\n```");
    code["attrs"]["language"] = "a\n# b";
    CHECK(Adf2Md(AdfDoc(json::array({code}))) == "```\nx\n```");
}

TEST_CASE("ADF round trip: the blocks of a list item stay in the item (#3086)") {
    for (const char* type : {"bulletList", "orderedList"}) {
        CAPTURE(type);
        const json nested = AdfBlock("bulletList", json::array({Item(json::array({TextPara("n")}))}));
        const auto roundTrips = [&](const json& itemBlocks) {
            const json list = json::array({AdfBlock(type, json::array({Item(itemBlocks), AdfListItemPara("next")}))});
            CHECK(SavedAdf(list) == list);
        };
        roundTrips(json::array({TextPara("step"), Code("int a;\n\n  int b;\n")}));
        roundTrips(json::array({TextPara("a"), TextPara("b"), TextPara("c")}));
        roundTrips(json::array({TextPara("a"), nested, TextPara("b")}));
        roundTrips(json::array({TextPara("a"), Code("x\n"), TextPara("b")}));
        roundTrips(json::array({Code("x\n")})); // no paragraph first
        const json deep = AdfBlock("orderedList", json::array({Item(json::array({TextPara("m"), nested}))}));
        roundTrips(json::array({TextPara("a"), deep}));
        roundTrips(json::array({TextPara("a"), OrderedFrom(9, json::array({AdfListItemPara("m")}))}));
        const json blankFirst =
            AdfBlock(type, json::array({Item(json::array({TextPara(" "), TextPara("b")})), AdfListItemPara("next")}));
        CHECK(SavedAdf(json::array({blankFirst})) ==
              json::array({AdfBlock(type, json::array({AdfListItemPara("b"), AdfListItemPara("next")}))}));
        // An empty first paragraph is not kept, but what follows it stays in the item.
        const json emptyFirst = AdfBlock(
            type, json::array({Item(json::array({AdfPara(json::array()), TextPara("b")})), AdfListItemPara("next")}));
        CHECK(SavedAdf(json::array({emptyFirst})) ==
              json::array({AdfBlock(type, json::array({AdfListItemPara("b"), AdfListItemPara("next")}))}));
    }
    // The marker gets wider at 10.
    const json wide = json::array({OrderedFrom(9, json::array({Item(json::array({TextPara("a"), Code("x\n")})),
                                                               Item(json::array({TextPara("b"), Code("y\n")}))}))});
    CHECK(SavedAdf(wide) == wide);
}

TEST_CASE("ADF round trip: paragraphs and lists in a table cell (#3293)") {
    const json bullets = AdfBlock("bulletList", json::array({AdfListItemPara("a"), AdfListItemPara("b")}));
    const json numbers = AdfBlock("orderedList", json::array({AdfListItemPara("c"), AdfListItemPara("d")}));
    const json later = OrderedFrom(7, json::array({AdfListItemPara("e")}));
    json bold = AdfText("bold");
    bold["marks"] = json::array({{{"type", "strong"}}});
    json boldItem = AdfBlock("bulletList", json::array({Item(json::array({AdfPara(json::array({bold}))}))}));
    for (const json& cell : {
             json::array({TextPara("one"), TextPara("two")}),
             json::array({bullets}),
             json::array({TextPara("one"), bullets, TextPara("two"), numbers, later}),
             json::array({AdfPara(json::array({AdfText("x"), HardBreak(), AdfText("y")})), TextPara("two")}),
             json::array({AdfPara(json::array({bold})), boldItem}),
             // Text that only looks like the markup written for these.
             json::array({TextPara("a<br>b\\<br/>c <BR />"), TextPara("- d"), TextPara("12. e")}),
             json::array({TextPara("a\\"), TextPara("-"), TextPara("-1. x"), TextPara("1234567890. y")}),
             json::array({AdfBlock("bulletList", json::array({AdfListItemPara("- a"), AdfListItemPara("1. b")}))}),
         }) {
        CAPTURE(cell.dump());
        CHECK(SavedCell(cell) == cell);
    }
}

TEST_CASE("ADF round trip: links in a table cell stay links next to a break") {
    const std::string url = "https://ex.com/a";
    json link = AdfText(url);
    link["marks"] = json::array({{{"type", "link"}, {"attrs", {{"href", url}}}}});
    const json linkPara = AdfPara(json::array({link}));
    const json links = json::array({AdfPara(json::array({link, HardBreak(), AdfText("tail")})), linkPara, linkPara});
    CHECK(SavedCell(links) == links);
    json card;
    card["type"] = "inlineCard";
    card["attrs"]["url"] = url;
    const json cards = json::array({AdfPara(json::array({card})), AdfPara(json::array({card}))});
    CHECK(SavedCell(cards) == json::array({linkPara, linkPara})); // a card is saved as its link, as outside a table
}

TEST_CASE("ADF round trip: an exclamation mark before a link stays, and an odd address stays whole in a cell") {
    const auto linkTo = [](const std::string& url) {
        json link = AdfText(url);
        link["marks"] = json::array({{{"type", "link"}, {"attrs", {{"href", url}}}}});
        return link;
    };
    const json bang = json::array({AdfPara(json::array({AdfText("wow!"), linkTo("https://ex.com/a")}))});
    CHECK(SavedCell(bang) == bang);
    json named = linkTo("https://ex.com/a");
    named["text"] = "here";
    const json bangNamed = json::array({AdfPara(json::array({AdfText("wow!"), named}))});
    CHECK(SavedAdf(bangNamed) == bangNamed);

    const json linkPara = AdfPara(json::array({linkTo("https://ex.com/w/A_(b)")}));
    CHECK(SavedCell(json::array({linkPara, linkPara})) == json::array({linkPara, linkPara}));

    const std::string odd = "https://ex.com/a b)";
    const json oddPara = json::array({AdfPara(json::array({linkTo(odd)}))});
    CHECK(SavedAdf(oddPara) == oddPara);
    json card;
    card["type"] = "inlineCard";
    card["attrs"]["url"] = odd;
    CHECK(SavedCell(json::array({AdfPara(json::array({card}))})).dump().find("](") == std::string::npos);
}

TEST_CASE("AdfToMarkdown: a smart link in a table cell becomes a link only for a web address") {
    for (const char* url : {"mention:someone", "javascript:alert(1)"}) {
        json card;
        card["type"] = "inlineCard";
        card["attrs"]["url"] = url;
        CHECK(SavedCell(json::array({AdfPara(json::array({card}))})) == json::array({TextPara(url)}));
    }
}

TEST_CASE("MarkdownToAdf: text that starts with blanks and a list marker is no list item in a cell") {
    CHECK(SavedCell(json::array({TextPara(" - d")})) == json::array({TextPara("- d")}));
}

TEST_CASE("AdfToMarkdown: the paragraphs of a list item in a table cell stay apart (#3132)") {
    const json list = AdfBlock("bulletList", json::array({Item(json::array({TextPara("foo"), TextPara("bar")}))}));
    const json saved = SavedCell(json::array({list}));
    const json line = AdfPara(json::array({AdfText("foo"), HardBreak(), AdfText("bar")}));
    CHECK(saved == json::array({AdfBlock("bulletList", json::array({Item(json::array({line}))}))}));
}

TEST_CASE("MarkdownToAdf: a break in a table cell is read in every spelling, and only there") {
    const json cells = MarkdownConvert::MarkdownToAdf("| a<BR>**b<br />c** | `<br>` |\n| --- | --- |");
    CHECK(CountByType(cells, "paragraph") == 3);
    CHECK(CountByType(cells, "hardBreak") == 1);
    const json* code = FindFirst((*FindFirst(cells, "tableRow"))["content"][1], "text");
    REQUIRE(code != nullptr);
    CHECK((*code)["text"] == "<br>");
    const json para = MarkdownConvert::MarkdownToAdf("a<br>b\n\n- <br>");
    CHECK(CountByType(para, "paragraph") == 2);
    CHECK(CountByType(para, "hardBreak") == 0);
    // An empty cell stays empty.
    CHECK((*FindFirst(MarkdownConvert::MarkdownToAdf("|  | b |\n| --- | --- |"), "tableHeader"))["content"].empty());
}

TEST_CASE("AdfToMarkdown: a | in a table cell comes back as it was, save after save") {
    const json code = {{"type", "code"}};
    const json strong = {{"type", "strong"}};
    const json cells = json::array({
        AdfPara(json::array({AdfMarkedText("a|b", code)})),
        AdfPara(json::array({AdfMarkedText("a\\|b||", code)})),
        TextPara("c\\|d"),
        TextPara("|\\|"),
        AdfPara(json::array({AdfMarkedText("p|q", code), AdfText(" \\| "), AdfMarkedText("r|", strong)})),
    });
    for (const json& cell : cells) {
        CAPTURE(cell.dump());
        json content = json::array({cell});
        for (int save = 0; save < 3; ++save) {
            content = SavedCell(content);
            CHECK(content == json::array({cell}));
        }
    }
}

TEST_CASE("AdfToMarkdown: linked inline code keeps its link") {
    json node = AdfText("f()");
    node["marks"] = json::array({json{{"type", "link"}, {"attrs", {{"href", "http://h/"}}}}, json{{"type", "code"}}});
    const json blocks = json::array({AdfPara(json::array({AdfText("see!"), node}))});
    CHECK(Adf2Md(AdfDoc(blocks)) == "see\\![`f()`](http://h/)");
    const json saved = SavedAdf(blocks);
    REQUIRE(saved[0]["content"].size() == 2);
    CHECK(saved[0]["content"][0]["text"] == "see!");
    CHECK(saved[0]["content"][1]["text"] == "f()");
    CHECK(saved[0]["content"][1]["marks"].size() == 2);

    // An odd address stays whole.
    for (const char* href : {"http://h/My Page", "http://h/(a", "http://h/) [x](http://evil/"}) {
        CAPTURE(href);
        node["marks"][0]["attrs"]["href"] = href;
        const json odd = SavedAdf(json::array({AdfPara(json::array({node}))}));
        REQUIRE(odd[0]["content"].size() == 1);
        CHECK(odd[0]["content"][0]["text"] == "f()");
        CHECK(FindFirst(odd, "text")->dump().find(json(href).dump()) != std::string::npos);
    }
    // One that is no web address: the code stays code, and the lost link is reported.
    for (const char* href : {"mention:abc123", "javascript:x"}) {
        CAPTURE(href);
        node["marks"][0]["attrs"]["href"] = href;
        std::vector<std::string> lost;
        CHECK(MarkdownConvert::AdfToMarkdown(AdfDoc(json::array({AdfPara(json::array({node}))})), nullptr, true,
                                             &lost) == "`f()`");
        CHECK(lost == std::vector<std::string>{"link"});
    }
}

TEST_CASE("AdfToMarkdown reports the formatting it leaves out, apart from dropped nodes (#3313)") {
    using Names = std::vector<std::string>;
    const auto lost = [](const json& doc) {
        Names dropped;
        Names names = {"stale"};
        (void)MarkdownConvert::AdfToMarkdown(doc, &dropped, false, &names);
        CHECK(dropped.empty()); // the comment mapper would show the plain text instead
        return names;
    };
    const auto marked = [](const char* type) { return AdfMarkedText("x", json{{"type", type}}); };
    CHECK(lost(AdfDoc(json::array({AdfPara(
              json::array({marked("underline"), marked("textColor"), marked("underline"), marked("subsup")}))}))) ==
          Names{"underline", "textColor", "subsup"});
    CHECK(lost(AdfDoc(json::array({AdfPara(
                   json::array({marked("strong"), marked("em"), marked("strike"), marked("code"), marked("link")}))})))
              .empty());

    json centered = TextPara("x");
    centered["marks"] = json::array({json{{"type", "alignment"}, {"attrs", {{"align", "center"}}}}});
    CHECK(lost(AdfDoc(json::array({AdfBlock("bulletList", json::array({Item(json::array({centered}))}))}))) ==
          Names{"alignment"});

    json wide = AdfCell("tableCell", json::array({TextPara("x")}));
    wide["attrs"] = {{"colspan", 2}, {"rowspan", 1}, {"background", "#ff0000"}};
    json plain = AdfCell("tableCell", json::array({TextPara("x")}));
    plain["attrs"] = {{"colspan", 1}, {"background", nullptr}};
    CHECK(lost(AdfDoc(json::array({AdfTable(json::array({AdfRow(json::array({plain, wide}))}))}))) ==
          Names{"mergedCells", "backgroundColor"});
    CHECK(lost(AdfDoc(json::array({AdfTable(json::array({AdfRow(json::array({plain}))}))}))).empty());

    const json header = AdfCell("tableHeader", json::array({TextPara("x")}));
    CHECK(lost(AdfDoc(json::array({AdfTable(json::array(
              {AdfRow(json::array({header})), AdfRow(json::array({header, plain}))}))}))) == Names{"headerCells"});

    // Odd content from a server is skipped, and a long list of names is cut.
    json odd = AdfText("x");
    odd["marks"] = json::array({5, nullptr, json{{"type", 7}}, json::object()});
    CHECK(lost(AdfDoc(json::array({AdfPara(json::array({odd}))}))).empty());
    json many = AdfText("x");
    for (int i = 0; i < 1000; ++i) {
        many["marks"].push_back(json{{"type", "m" + std::to_string(i)}});
    }
    CHECK(lost(AdfDoc(json::array({AdfPara(json::array({many}))}))).size() == 32);
}

TEST_CASE("AdfToMarkdown: a link with an odd address stays that link, in text and in a table cell") {
    const auto linked = [](const std::string& text, const std::string& href) {
        return AdfMarkedText(text, json{{"type", "link"}, {"attrs", {{"href", href}}}});
    };
    for (const char* href :
         {"http://h/My Page", "http://h/(a", "http://h/a)b", "http://h/) [x](http://evil/", "http://h/<b>",
          "http://h/a|b", "http://h/a\\b", "http://h/a\\", "http://h/[a", "http://h/a]", "http://h/a&copy;b",
          "http://h/<br>", "attachment:my file (1).txt", "http://h/a_b*c*~~d~~", "http://h/_a_/b", "http://h/~a~/b",
          "http://h/a__b__c", "http://h/a*b", "http://h/ (x) \"title\""}) {
        CAPTURE(href);
        for (const char* text : {"see", ""}) { // "": the address is its own text
            const std::string shown = *text != '\0' ? text : href;
            if (shown.compare(0, 11, "attachment:") == 0)
                continue; // only a web address links itself
            CAPTURE(shown);
            const json content = json::array({AdfText("a! "), linked(shown, href), AdfText(" b")});
            const json saved = SavedAdf(json::array({AdfPara(content)}));
            REQUIRE(saved.size() == 1);
            CHECK(saved[0]["content"] == content);
            if (shown != href || std::string(href).find('&') == std::string::npos)
                CHECK(SavedCell(json::array({AdfPara(content)})) == json::array({AdfPara(content)}));
        }
    }
    // One that Markdown links by itself stays bare; the others are written in full, or the save would lose the link.
    for (const char* href : {"https://ex.com", "https://ex.com/", "http://a-b.ex.com/w/A_b/c.d-e/",
                             "https://ex.com/a?b=c&d=e+f#g_h", "https://ex.com#top"}) {
        CAPTURE(href);
        const json content = json::array({AdfText("a "), linked(href, href), AdfText(" b")});
        CHECK(Adf2Md(AdfDoc(json::array({AdfPara(content)}))) == "a " + std::string(href) + " b");
        CHECK(SavedAdf(json::array({AdfPara(content)}))[0]["content"] == content);
    }
    for (const char* href : {"http://host/a", "http://ex.com:8080/a", "https://ex.com/a%20b", "https://ex.com//a",
                             "https://ex.com/a//", "https://ex.com/a?", "https://ex.com/a?/b", "https://ex.com/a.",
                             "https://u@ex.com/a", "https://ex.com/a?b=", "https://ex.com/w/A_(b)",
                             "https://ex.com/\xC3\xA9", "https://ex.com?a#", "https://ex.com/a,b"}) {
        CAPTURE(href);
        const json content = json::array({AdfText("a "), linked(href, href), AdfText(" b")});
        CHECK(SavedAdf(json::array({AdfPara(content)}))[0]["content"] == content);
    }
    const json touching = json::array({AdfText("see:"), linked("https://ex.com/a", "https://ex.com/a")});
    CHECK(SavedAdf(json::array({AdfPara(touching)}))[0]["content"] == touching);
    // Line breaks are no part of an address, and a backtick could end code outside the link.
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({linked("x", "http://h/\n`a`\x01")}))}))) ==
          "[x](http://h/%60a%60%01)");
}

TEST_CASE("AdfToMarkdown: a link to a mention address keeps its text and is reported") {
    for (const char* href : {"mention:abc123", "men\ntion:abc123", "mention:a b"}) {
        CAPTURE(href);
        const json node = AdfMarkedText("@Ann", json{{"type", "link"}, {"attrs", {{"href", href}}}});
        std::vector<std::string> lost;
        CHECK(MarkdownConvert::AdfToMarkdown(AdfDoc(json::array({AdfPara(json::array({node}))})), nullptr, true,
                                             &lost) == "@Ann");
        CHECK(lost == std::vector<std::string>{"link"});
    }
}

TEST_CASE("AdfToMarkdown: backticks in the cells of one row do not join the cells") {
    const json code = {{"type", "code"}};
    const json contents = json::array({
        json::array({AdfText("a ` b")}),
        json::array({AdfText("``")}),
        json::array({AdfText("`` c `")}),
        json::array({AdfText("x "), AdfMarkedText("a`b", code)}),
        json::array({AdfMarkedText("`", code)}),
        json::array({AdfMarkedText("``a", code)}),
        json::array({AdfText("`"), AdfMarkedText("m", json{{"type", "strong"}}), AdfText("`")}),
    });
    json row = json::array();
    for (const json& content : contents) {
        row.push_back(AdfCell("tableHeader", json::array({AdfPara(content)})));
    }
    const json table = AdfTable(json::array({AdfRow(row)}));
    json blocks = json::array({table});
    for (int save = 0; save < 3; ++save) {
        blocks = SavedAdf(blocks);
        REQUIRE(blocks.size() == 1);
        const json& cells = blocks[0]["content"][0]["content"];
        REQUIRE(cells.size() == contents.size());
        for (std::size_t i = 0; i < contents.size(); ++i) {
            CAPTURE(i);
            CHECK(cells[i]["content"][0]["content"] == contents[i]);
        }
    }
}

TEST_CASE("HtmlSubsetToMarkdown: odd link addresses and backticks come back as they were") {
    const auto toMd = [](const std::string& html, std::vector<std::string>* lost = nullptr) {
        bool fellBack = false;
        const std::string md = MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack, lost);
        CHECK_FALSE(fellBack);
        return md;
    };
    for (const char* html : {
             "<p>a <a href=\"http://h/My Page\">x</a> b</p>",
             "<p>a!<a href=\"http://h/) [x](http://evil/\">x</a></p>",
             "<p><a href=\"http://h/(a\">x</a></p>",
             "<p><code>a`b</code> <code>`</code></p>",
             "<table><thead><tr><th>a ` b</th><th><code>c`d</code></th><th>`</th></tr></thead></table>",
         }) {
        CAPTURE(html);
        const std::string md = toMd(html);
        CAPTURE(md);
        const std::string saved = MarkdownConvert::MarkdownToHtml(md);
        std::string flat;
        std::copy_if(saved.begin(), saved.end(), std::back_inserter(flat), [](char ch) { return ch != '\n'; });
        CHECK(flat == html);
    }
    std::vector<std::string> lost;
    CHECK(toMd("<p><a href=\"mention:abc123\">Ann</a></p>", &lost).find("Ann") == 0);
    CHECK(lost == std::vector<std::string>{"link"});
    CHECK(toMd("<p>a<code></code>b</p>").find("ab") == 0);
    CHECK(toMd("<p>a</a>b</p>").find("ab") == 0);
}

TEST_CASE("AdfToMarkdown: text from the tracker does not come back as a mention or another link") {
    const auto linked = [](const std::string& text) {
        return AdfMarkedText(text, json{{"type", "link"}, {"attrs", {{"href", "https://ok.example/"}}}});
    };
    json emoji;
    emoji["type"] = "emoji";
    emoji["attrs"]["shortName"] = "[@x](mention:abc)";
    json card;
    card["type"] = "inlineCard";
    card["attrs"]["url"] = "x [@y](mention:q)";
    const std::string allFences = [] {
        std::string s;
        for (std::size_t i = 1; i <= 32; ++i)
            s += std::string(i, '`') + ' ';
        return s;
    }();
    const json code = {{"type", "code"}};
    for (const json& node : {
             AdfText("[@Boss](mention:abc)"),
             AdfText("[@Boss]( <mention\\:abc>)"),
             AdfText("[@B] [@B]: mention:abc"),
             linked("a](mention:abc) [b"),
             linked("a](https://evil/) [b"),
             linked("[x](https://evil/)"),
             linked("[ABC-1] title"),
             AdfMarkedText(std::string(32, '`') + " [@x](mention:abc) ", code),
             AdfMarkedText(allFences + "[@x](mention:abc)", code),
             AdfMarkedText("a\n\n[@x](mention:abc)", code),
             emoji,
             card,
         }) {
        CAPTURE(node.dump());
        const std::vector<json> savedBoth = {SavedAdf(json::array({AdfPara(json::array({node}))})),
                                             SavedCell(json::array({AdfPara(json::array({node}))}))};
        for (const json& saved : savedBoth) {
            CAPTURE(saved.dump());
            CHECK(CountByType(saved, "mention") == 0);
            CHECK(saved.dump().find("\"href\":\"https://evil") == std::string::npos);
            const bool cell = &saved != &savedBoth[0]; // code that holds a token is changed there
            if (node["type"] == "text" && !(cell && node.dump().find("\"code\"") != std::string::npos) &&
                node["text"].get<std::string>().find('\n') == std::string::npos &&
                node["text"].get<std::string>().compare(0, 3, "` `") != 0 &&
                node["text"].get<std::string>().find("\\:") == std::string::npos) {
                REQUIRE(saved[0]["content"].size() == 1);
                CHECK(saved[0]["content"][0]["text"] == node["text"]);
            }
        }
    }
    CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({linked("[ABC-1] title")}))}))) ==
          "[[ABC-1] title](https://ok.example/)");
}

TEST_CASE("AdfToMarkdown: a bare address does not take in what follows it") {
    const std::string url = "https://bank.com";
    const json link = AdfMarkedText(url, json{{"type", "link"}, {"attrs", {{"href", url}}}});
    const json strong = {{"type", "strong"}};
    for (const json& content : {
             json::array({link, AdfText(".evil.com/x")}),
             json::array({link, AdfText("/x")}),
             json::array({link, AdfText(".")}),
             json::array({AdfMarkedText("a", strong), link, AdfMarkedText("b", strong)}),
             json::array({AdfText("("), link, AdfText(") b")}),
         }) {
        CAPTURE(content.dump());
        CHECK(SavedAdf(json::array({AdfPara(content)}))[0]["content"] == content);
    }
}

TEST_CASE("HtmlSubsetToMarkdown: a link right after an exclamation mark stays a link") {
    for (const char* html : {"wow!<p><a href='https://a.b/'>x</a></p>", "wow!<code></code><a href='https://a.b/'>x</a>",
                             "<ul><li>wow!<span></span><a href='https://a.b/'>x</a></li></ul>"}) {
        CAPTURE(html);
        bool fellBack = false;
        const std::string saved =
            MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack));
        CHECK(saved.find("<img") == std::string::npos);
        CHECK(saved.find("<a href=\"https://a.b/\">x</a>") != std::string::npos);
    }
    bool fellBack = false;
    const std::string saved = MarkdownConvert::MarkdownToHtml(
        MarkdownConvert::HtmlSubsetToMarkdown("<a href='https://o/'>a](https://evil) [b</a>", &fellBack));
    CHECK(saved.find("href=\"https://evil") == std::string::npos);
}

TEST_CASE("AdfToMarkdown: marks and backslashes next to a link, code or emphasis come back as they were") {
    const json strong = {{"type", "strong"}};
    const std::string url = "https://ex.com/a";
    const json link = AdfMarkedText(url, json{{"type", "link"}, {"attrs", {{"href", url}}}});
    json boldLink = link;
    boldLink["marks"].insert(boldLink["marks"].begin(), strong);
    const json code = AdfMarkedText("x", json{{"type", "code"}});
    const json contents = json::array({
        json::array({AdfText("\xE3\x81\xAF"), boldLink, AdfText("\xE3\x82\x92 b")}),
        json::array({AdfText("C:\\dir\\"), link}),
        json::array({AdfText("C:\\dir\\"), code}),
        json::array({AdfText("C:\\dir\\"), AdfMarkedText("b\\", strong)}),
        json::array({AdfText("wow\\!"), link}),
    });
    json row = json::array();
    for (std::size_t i = 0; i < contents.size(); ++i) {
        CAPTURE(i);
        json blocks = json::array({AdfPara(contents[i])});
        for (int save = 0; save < 3; ++save) {
            blocks = SavedAdf(blocks);
            CHECK(blocks == json::array({AdfPara(contents[i])}));
        }
        if (i != 0) // emphasis does not open between a letter and a bracket
            row.push_back(AdfCell("tableHeader", json::array({AdfPara(contents[i])})));
    }
    const json saved = SavedAdf(json::array({AdfTable(json::array({AdfRow(row)}))}));
    const json& cells = saved[0]["content"][0]["content"];
    REQUIRE(cells.size() == row.size());
    for (std::size_t i = 0; i < row.size(); ++i) {
        CAPTURE(i);
        CHECK(cells[i]["content"] == row[i]["content"]);
    }
}

TEST_CASE("Markdown converters: an image keeps an odd address and description") {
    json media;
    media["type"] = "media";
    media["attrs"] = {{"url", "http://h/a b("}, {"alt", "x`y"}};
    const std::string md = Adf2Md(AdfDoc(json::array({AdfPara(json::array({media}))})));
    CHECK(md == "![x\\`y](<http://h/a b(>)");
    bool fellBack = false;
    for (const char* html :
         {"<p><img src=\"http://h/a b(\" alt=\"x`y\"/></p>",
          "<table><thead><tr><th><img src=\"http://h/)\" alt=\"x`y\"/></th><th>`</th></tr></thead></table>",
          "<table><thead><tr><th>C:\\dir\\<code>x</code></th><th><code>b</code></th></tr></thead></table>",
          "<p>x\\!<a href=\"http://h/\">y</a></p>", "<p>a\\<strong>b\\</strong></p>"}) {
        CAPTURE(html);
        std::string saved = MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack));
        saved.erase(std::remove(saved.begin(), saved.end(), '\n'), saved.end());
        CHECK(saved == html);
    }
}

TEST_CASE("AdfToMarkdown: an emoji name with a backtick does not join two cells") {
    json emoji;
    emoji["type"] = "emoji";
    emoji["attrs"]["shortName"] = ":a`b:";
    const json cell = AdfCell("tableHeader", json::array({AdfPara(json::array({emoji}))}));
    const json saved = SavedAdf(json::array({AdfTable(json::array({AdfRow(json::array({cell, cell}))}))}));
    REQUIRE(saved[0]["content"][0]["content"].size() == 2);
    CHECK(saved[0]["content"][0]["content"][1]["content"][0]["content"][0]["text"] == ":a`b:");
}

TEST_CASE("HtmlSubsetToMarkdown: code left open around other elements does not disturb what follows") {
    for (const char* html : {"<code><table><tr><td>a`b</td></tr></table>c`d</code>", "<code>ab<p>c</p>`</code>",
                             "<table><tr><td><code>a</td><td>b`</code></td></tr></table>", "<code><td></li>`</code>"}) {
        CAPTURE(html);
        bool fellBack = false;
        const std::string md = MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack);
        for (const char letter : {'a', 'b', 'c', 'd'}) {
            if (std::strchr(html, letter) != nullptr &&
                std::string(html).find(std::string(">") + letter) != std::string::npos)
                CHECK(md.find(letter) != std::string::npos);
        }
    }
}

TEST_CASE("AdfToMarkdown: no order of text, code, emoji and cards comes back as a mention") {
    json emoji;
    emoji["type"] = "emoji";
    const auto named = [&emoji](const char* name) {
        json node = emoji;
        node["attrs"]["shortName"] = name;
        return node;
    };
    json card;
    card["type"] = "inlineCard";
    card["attrs"]["url"] = "(mention:abc)";
    const json code = {{"type", "code"}};
    const json strong = {{"type", "strong"}};
    const std::vector<json> pieces = {
        AdfText("[@x](men"),
        AdfText("tion:abc)"),
        AdfText("[@x]"),
        AdfText("[@x]("),
        AdfText("(mention:abc)"),
        AdfText("mention:abc)"),
        AdfText("[@x](\x0b mention\\:abc)"),
        AdfText("> [@x](\n> mention:abc)"),
        AdfText("[x]:"),
        AdfText("\n\n[x]"),
        AdfText("it`s"),
        AdfText("[@x https://](mention:abc)"),
        AdfText("https://"),
        AdfText("<ab:"),
        AdfMarkedText("> [@x](mention:abc)", code),
        AdfMarkedText("[@x](mention:abc) ` z", code),
        AdfText("\\"),
        json{{"type", "hardBreak"}},
        card,
        AdfMarkedText("", code),
        AdfMarkedText("a`b", code),
        AdfMarkedText("[@x](mention:abc)", code),
        AdfMarkedText("[@x]", strong),
        named("\\"),
        named("mention:abc)"),
        named("`"),
        AdfMarkedText("[@x](mention:abc)", json{{"type", "link"}, {"attrs", {{"href", "https://ok.example/"}}}}),
    };
    // Each document once, with the places for the content, because building them takes longer than converting them.
    const json para = AdfPara(json::array());
    const json cell = AdfCell("tableHeader", json::array({para, para}));
    std::vector<json> docs = {AdfDoc(json::array({para})),
                              AdfDoc(json::array({AdfBlock("blockquote", json::array({para}))})),
                              AdfDoc(json::array({AdfTable(json::array({AdfRow(json::array({cell, cell}))}))}))};
    std::vector<json*> places;
    const std::function<void(json&)> findPlaces = [&](json& node) {
        if (node["type"] == "paragraph") {
            places.push_back(&node["content"]);
            return;
        }
        for (json& child : node["content"])
            findPlaces(child);
    };
    for (json& doc : docs)
        findPlaces(doc);
    REQUIRE(places.size() == 6);
    std::size_t forged = 0;
    const auto check = [&](const json& content) {
        for (json* const place : places)
            *place = content;
        for (const json& doc : docs) {
            std::vector<std::string> dropped;
            const std::string md = MarkdownConvert::AdfToMarkdown(doc, &dropped);
            if (!dropped.empty() || CountByType(MarkdownConvert::MarkdownToAdf(md), "mention") != 0) {
                ++forged;
                MESSAGE(content.dump());
            }
        }
    };
    for (const json& a : pieces) {
        for (const json& b : pieces) {
            check(json::array({a, b}));
            for (const json& c : pieces)
                check(json::array({a, b, c}));
        }
    }
    CHECK(forged == 0);

    // Code and prose that only name the word stay as they are, and so does a real mention.
    json mention;
    mention["type"] = "mention";
    mention["attrs"] = {{"id", "abc"}, {"text", "@Ann"}};
    const json content = json::array({AdfMarkedText("[@x](mention:abc)", code), AdfText(" I mention: this "), mention});
    const std::string md =
        MarkdownConvert::AdfToMarkdown(AdfDoc(json::array({AdfPara(content)})), nullptr, true, nullptr);
    CHECK(md == "`[@x](mention:abc)` I mention: this [@Ann](mention:abc)");
    const json saved = MarkdownConvert::MarkdownToAdf(md);
    CHECK(CountByType(saved, "mention") == 1);
}

TEST_CASE("AdfToMarkdown: a bare address in a task item does not take in what follows it") {
    const std::string url = "https://bank.com";
    const json link = AdfMarkedText(url, json{{"type", "link"}, {"attrs", {{"href", url}}}});
    const json item = Item(json::array({AdfPara(json::array({AdfText("[ ] "), link, AdfText(".evil.com/x")}))}));
    const json saved = SavedAdf(json::array({AdfBlock("bulletList", json::array({item}))}));
    CHECK(saved.dump().find("\"href\":\"https://bank.com\"") != std::string::npos);
    CHECK(saved.dump().find("\"href\":\"https://bank.com.evil") == std::string::npos);
}

TEST_CASE("HtmlSubsetToMarkdown: empty code in a link does not let its text make another link") {
    bool fellBack = false;
    const std::string saved = MarkdownConvert::MarkdownToHtml(
        MarkdownConvert::HtmlSubsetToMarkdown("<a href='https://o/'>[x]<code></code>(https://evil) y</a>", &fellBack));
    CHECK(saved.find("href=\"https://evil") == std::string::npos);
}

TEST_CASE("Markdown converters: a line that looks like a link definition stays in the text") {
    for (const char* text :
         {"[note]: something", "[note]: https://ex.com/", "[@B]: mention:abc", "[a\\b]: c", "[ABC-1] title: x"}) {
        CAPTURE(text);
        const json blocks = json::array({TextPara(text), TextPara("hi [note] [@B]")});
        const json saved = SavedAdf(blocks);
        if (std::string(text).find("http") == std::string::npos) // an address becomes a link
            CHECK(saved == blocks);
        else
            CHECK(saved[0].dump().find("[note]: ") != std::string::npos);
        const std::string html = "<p>" + std::string(text) + "</p>";
        bool fellBack = false;
        std::string back = MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack));
        back.erase(std::remove(back.begin(), back.end(), '\n'), back.end());
        if (std::string(text).find("http") == std::string::npos)
            CHECK(back == html);
        else
            CHECK(back.find("[note]: ") != std::string::npos);
    }
    // Two lines of one paragraph, in one text and with a hard break between them.
    const json inOne = SavedAdf(json::array({TextPara("[@B]: mention:abc\nhi [@B] there")}));
    CHECK(CountByType(inOne, "mention") == 0);
    CHECK(inOne.dump().find("[@B]: mention:abc") != std::string::npos);
    const json broken =
        json::array({AdfPara(json::array({AdfText("x"), json{{"type", "hardBreak"}}, AdfText("[@B]: mention:abc"),
                                          json{{"type", "hardBreak"}}, AdfText("y")}))});
    CHECK(SavedAdf(broken) == broken);
    CHECK(Adf2Md(AdfDoc(json::array({TextPara("[ABC-1] title: x")}))) == "[ABC-1] title: x");
}

TEST_CASE("Markdown converters: a name that ends in ! and code with line breaks") {
    json emoji;
    emoji["type"] = "emoji";
    emoji["attrs"]["shortName"] = "hi!";
    const json link = AdfMarkedText("x", json{{"type", "link"}, {"attrs", {{"href", "https://ex.com/"}}}});
    const json saved = SavedAdf(json::array({AdfPara(json::array({emoji, link}))}));
    REQUIRE(saved[0]["content"].size() == 2);
    CHECK(saved[0]["content"][0]["text"] == "hi!");
    CHECK(saved[0]["content"][1] == link);
    bool fellBack = false;
    const std::string html = MarkdownConvert::MarkdownToHtml(
        MarkdownConvert::HtmlSubsetToMarkdown("<p>a <code>b\n\nc</code></p>", &fellBack));
    CHECK(html.find("<code>b  c</code>") != std::string::npos);
}

TEST_CASE("MarkdownToAdf: text around an image is not part of its link") {
    const json saved = MarkdownConvert::MarkdownToAdf("See ![shot](https://i.ex.com/a.png) for the steps.");
    const json& content = saved["content"][0]["content"];
    REQUIRE(content.size() == 3);
    CHECK(content[1]["text"] == "shot");
    CHECK(content[2] == AdfText(" for the steps."));
}

TEST_CASE("AdfToMarkdown: a link to an address that only starts like a mention stays") {
    for (const char* href : {"mentions/page", " mention:abc", "mention"}) {
        CAPTURE(href);
        const json content = json::array(
            {AdfText("a "), AdfMarkedText("x", json{{"type", "link"}, {"attrs", {{"href", href}}}}), AdfText(" b")});
        CHECK(SavedAdf(json::array({AdfPara(content)}))[0]["content"] == content);
    }
}

TEST_CASE("AdfToMarkdown: a web prefix before a bracket in link text does not end the link") {
    const json link = AdfMarkedText("a https://](https://evil.com) [b",
                                    json{{"type", "link"}, {"attrs", {{"href", "https://ok.example/"}}}});
    const std::string md = Adf2Md(AdfDoc(json::array({AdfPara(json::array({link}))})));
    CAPTURE(md);
    CHECK(MarkdownConvert::MarkdownToAdf(md).dump().find("\"href\":\"https://evil") == std::string::npos);
    bool fellBack = false;
    const std::string saved = MarkdownConvert::MarkdownToHtml(
        MarkdownConvert::HtmlSubsetToMarkdown("<a href='https://o/'>a https://](https://evil.com) [b</a>", &fellBack));
    CHECK(saved.find("href=\"https://evil") == std::string::npos);
}

TEST_CASE("Markdown converters: a definition in a list item, a quote or with a long label stays in the text") {
    const auto save = [](const std::string& html) {
        bool fellBack = false;
        return MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack));
    };
    CHECK(save("<ul><li>[note]: something</li></ul>").find("[note]: something") != std::string::npos);
    CHECK(save("<ol><li>[note]: something</li></ol>").find("[note]: something") != std::string::npos);
    CHECK(save("<blockquote>[note]: something</blockquote>").find("[note]: something") != std::string::npos);
    CHECK(save("<p>a</p><p>[note]: something</p>").find("[note]: something") != std::string::npos);
    CHECK(save("<p>[<b>n</b>]: something</p>").find("[<strong>n</strong>]: something") != std::string::npos);
    CHECK(save("<ul><li>[a <i>b</i> c]: d</li></ul>").find("[a <em>b</em> c]: d") != std::string::npos);
    CHECK(save("<p>x [<b>n</b>]: d</p>") == "<p>x [<strong>n</strong>]: d</p>");
    std::string label;
    for (int i = 0; i < 900; ++i)
        label += "\xC3\xA9";
    const json blocks = json::array({TextPara("[" + label + "]: c")});
    CHECK(SavedAdf(blocks) == blocks);
}

TEST_CASE("Markdown converters: a backslash at the end of a name, and brackets that are a link's whole text") {
    json emoji;
    emoji["type"] = "emoji";
    emoji["attrs"]["shortName"] = "a\\";
    const json bold = AdfMarkedText("b", json{{"type", "strong"}});
    const json saved = SavedAdf(json::array({AdfPara(json::array({emoji, bold}))}));
    REQUIRE(saved[0]["content"].size() == 2);
    CHECK(saved[0]["content"][0]["text"] == "a\\");
    CHECK(saved[0]["content"][1] == bold);
    bool fellBack = false;
    CHECK(MarkdownConvert::HtmlSubsetToMarkdown("<p><a href='https://o/'>[ABC-1]</a></p>", &fellBack)
              .find("[[ABC-1]](https://o/)") == 0);
}

TEST_CASE("AdfToMarkdown: a long line with a token in each of many code spans does not take quadratic time") {
    const auto line = [](std::size_t spans) {
        json content = json::array();
        for (std::size_t i = 0; i < spans; ++i) {
            content.push_back(AdfMarkedText("[@x](mention:abc)", json{{"type", "code"}}));
            content.push_back(AdfText(" x "));
        }
        return AdfDoc(json::array({AdfPara(content)}));
    };
    const std::size_t spans = 250;
    const json small = line(spans);
    const json large = line(spans * 4);
    const double limit = 7; // reading the line again for each token, character by character, gives over 10
    const double growth = smatchet_tests::TimeGrowth(
        [&](std::size_t count) {
            const std::string md = Adf2Md(count == spans ? small : large);
            CHECK(md.size() ==
                  count * std::strlen("`[@x](mention:abc)` x ") - 1); // still code, and no blank at the end
        },
        spans, limit);
    CHECK(growth < limit);
}

TEST_CASE("AdfToMarkdown: backslashes before :// in link text are kept, and converting them ends") {
    for (std::size_t count = 0; count < 9; ++count) {
        const std::string text = "a" + std::string(count, '\\') + "://[b] c://]";
        CAPTURE(text);
        const json content =
            json::array({AdfMarkedText(text, json{{"type", "link"}, {"attrs", {{"href", "https://ok.example/"}}}})});
        CHECK(SavedAdf(json::array({AdfPara(content)}))[0]["content"] == content);
        bool fellBack = false;
        const std::string saved = MarkdownConvert::MarkdownToHtml(
            MarkdownConvert::HtmlSubsetToMarkdown("<a href=\"https://ok/\">" + text + "</a>", &fellBack));
        CHECK(saved.find("<a href=\"https://ok/\">" + text + "</a>") != std::string::npos);
    }
}

TEST_CASE("Markdown converters: backslashes in a path or a pattern are kept on save") {
    const char* const texts[] = {
        "\\\\server\\share",   "see \\\\server\\_dev\\*.log now", "C:\\_build\\.git", "\\\\\\\\server\\\\share",
        "\\d+\\.\\d*x",        "a\\*b\\*c \\~d\\~ \\_e\\_",       "\\- no list",      "a \\\\ b",
        "<\\\\server\\share>", "\\(a\\) \\#1 50\\% \\$5"};
    for (const char* const text : texts) {
        CAPTURE(text);
        const json blocks = json::array({TextPara(text)});
        CHECK(SavedAdf(blocks) == blocks);
        CHECK(SavedCell(blocks) == blocks);
        const json link = AdfMarkedText(text, json{{"type", "link"}, {"attrs", {{"href", "https://ok.example/"}}}});
        CHECK(SavedAdf(json::array({AdfPara(json::array({link}))}))[0]["content"] == json::array({link}));
        const json bold = AdfMarkedText(text, json{{"type", "strong"}});
        CHECK(SavedAdf(json::array({AdfPara(json::array({bold}))}))[0]["content"] == json::array({bold}));
    }
    const json address = json::array({TextPara("https://\\\\x")});
    CHECK(SavedAdf(address) == address);
    bool fellBack = false;
    const std::string saved = MarkdownConvert::MarkdownToHtml(
        MarkdownConvert::HtmlSubsetToMarkdown("<p>\\\\server\\share\\_dev</p>", &fellBack));
    CHECK(saved.find("\\\\server\\share\\_dev") != std::string::npos);
}

TEST_CASE("AdfToMarkdown: typed Markdown and plain paths get no more backslashes") {
    const auto md = [](const char* text) { return Adf2Md(AdfDoc(json::array({TextPara(text)}))); };
    CHECK(md("C:\\dir\\file") == "C:\\dir\\file");
    CHECK(md("`a\\\\b`") == "`a\\\\b`");
    CHECK(md("[x](C:\\\\d)") == "[x](C:\\\\d)");
    CHECK(md("<http://x/\\\\b>") == "<http://x/\\\\b>");
    CHECK(md("**a** and _b_") == "**a** and _b_");
}

TEST_CASE("Markdown converters: a backtick, a tag or an address elsewhere does not cost a path its backslashes") {
    const char* const texts[] = {"it`s \\\\server\\_dev",      "a<br>b \\\\server\\_dev", "\\` \\\\server\\_dev",
                                 "a <b> c@d \\\\server\\_dev", "<ab \\\\server\\_dev",    "\\\\server\\_dev it`s"};
    for (const char* const text : texts) {
        CAPTURE(text);
        const json blocks = json::array({TextPara(text)});
        const json saved = SavedAdf(blocks);
        const std::string out = FirstAdfText(MarkdownConvert::MarkdownToAdf(Adf2Md(AdfDoc(saved))));
        CHECK(out.find("\\\\server\\_dev") != std::string::npos);
    }
    // The first backslash after `://` is text for md4c, also when the text comes in two pieces.
    const json split = json::array({AdfText("https://"), AdfText("\\\\b $server")});
    CHECK(FirstAdfText(MarkdownConvert::MarkdownToAdf(Adf2Md(AdfDoc(json::array({AdfPara(split)}))))) ==
          "https://\\\\b $server");
}

TEST_CASE("AdfToMarkdown: long text with many backslashes, tags and backticks converts in linear time") {
    for (const char* const piece : {"\\\\a", "\\_", "<ab>\\\\a", "<ab\\\\a", "`\\\\a", "<a:b>\\\\`", "://\\\\"}) {
        CAPTURE(piece);
        std::string text;
        while (text.size() < 1000000)
            text += piece;
        const auto start = std::chrono::steady_clock::now();
        CHECK(Adf2Md(AdfDoc(json::array({AdfPara(json::array({AdfText(text)}))}))).size() >= text.size());
        const auto took = std::chrono::steady_clock::now() - start;
        CHECK(took < std::chrono::seconds(10));
    }
}

TEST_CASE("Markdown converters: backslashes before brackets are kept on save") {
    for (const char* const text : {"\\[a-z\\]+", "\\\\[x\\\\]", "a \\[b\\]: c", "\\[a\\]\\(b\\)", "[a\\]"}) {
        CAPTURE(text);
        const json blocks = json::array({TextPara(text)});
        CHECK(SavedAdf(blocks) == blocks);
        CHECK(SavedCell(blocks) == blocks);
        const json link = AdfMarkedText(text, json{{"type", "link"}, {"attrs", {{"href", "https://ok.example/"}}}});
        CHECK(SavedAdf(json::array({AdfPara(json::array({link}))}))[0]["content"] == json::array({link}));
    }
}

TEST_CASE("HtmlSubsetToMarkdown: a long text with many definition-like lines converts in linear time") {
    for (const char* const piece : {"]:<b>x</b>", "[<b>x</b>]:<br>", "[a]:<i>b</i> ", "[<b>x</b>"}) {
        CAPTURE(piece);
        std::string html = "<p>";
        while (html.size() < 500000)
            html += piece;
        bool fellBack = false;
        const auto start = std::chrono::steady_clock::now();
        CHECK(MarkdownConvert::HtmlSubsetToMarkdown(html + "</p>", &fellBack).size() > 100000);
        const auto took = std::chrono::steady_clock::now() - start;
        CHECK(took < std::chrono::seconds(20)); // half a second; a debug build with ASan takes about 7
    }
}

TEST_CASE("Markdown converters: a line in brackets before a definition does not take text with it on save") {
    const auto save = [](const std::string& html) {
        bool fellBack = false;
        return MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack));
    };
    for (const char* const html :
         {"<p>[<br/>[<b>key</b>]: value<br/>]</p>", "<p>[a<br/>[<b>n</b>]: d<br/>value</p>", "<p>[<br/>[n]: value</p>",
          "<ul><li>[<br/>[<b>n</b>]: value</li></ul>", "<p>[a<br/>b]: value</p>", "<p>[\\]<br/>b]: value</p>",
          "<p>[<br/>\\[x]: value</p>", "<p>[<br/>[<br/>[<br/><i>x</i>]: value</p>"}) {
        CAPTURE(html);
        const std::string once = save(html);
        CAPTURE(once);
        CHECK(once.find("value") != std::string::npos);
        CHECK(once.find("[") != std::string::npos);
        CHECK(save(once) == once);
    }
    json breakNode;
    breakNode["type"] = "hardBreak";
    const json lines = json::array({AdfText("["), breakNode, AdfText("[n]: d")});
    CHECK(SavedAdf(json::array({AdfPara(lines)}))[0]["content"] == lines);
    // A label of the longest length that has markup near its end.
    const std::string label(990, 'x');
    CHECK(save("<p>[" + label + "<b>n</b>]: value</p>").find("]: value") != std::string::npos);
    const std::string wide = []() {
        std::string text;
        for (int i = 0; i < 900; ++i)
            text += "\xE2\x82\xAC";
        return text;
    }();
    CHECK(save("<p>[" + wide + "<b>n</b>]: value</p>").find("]: value") != std::string::npos);
    // Wrongly nested tags: the text of the open code stays where it is.
    CHECK(save("<p>[<span><code>x</span>]: y</code> z</p>") == "<p>[<code>x]: y</code> z</p>");
    // A link before the definition keeps its own bracket.
    CHECK(save("<p><a href=\"https://ok/\">t</a><br/>[<b>n</b>]: value</p>").find("<a href=\"https://ok/\">t</a>") !=
          std::string::npos);
}

TEST_CASE("Markdown converters: kept backslashes before brackets make no link and do not grow") {
    const json split = json::array({AdfText("\\[a\\]"), AdfText("(evil)")});
    CHECK(SavedAdf(json::array({AdfPara(split)})) == json::array({TextPara("\\[a\\](evil)")}));
    bool fellBack = false;
    const std::string link = "<a href=\"https://ok/\">\\[a\\]</a>";
    CHECK(MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(link, &fellBack)).find(link) !=
          std::string::npos);
}

TEST_CASE("Markdown converters: a quote keeps all its paragraphs, lists and code on save") {
    const json two = json::array({TextPara("a"), TextPara("b")});
    json code = AdfBlock("codeBlock", json::array({AdfText("l1\n\n> l2\n")}));
    const json item = AdfBlock("listItem", json::array({TextPara("x"), code}));
    const json list = AdfBlock("bulletList", json::array({item, AdfBlock("listItem", json::array({TextPara("y")}))}));
    for (const json& content :
         {two, json::array({TextPara("a"), code, TextPara("b")}), json::array({TextPara("a"), list, TextPara("b")}),
          json::array({list}), json::array({code}), json::array({TextPara("a"), AdfBlock("rule", json::array())})}) {
        json blocks = json::array({AdfBlock("blockquote", content), TextPara("after")});
        if (content.back().value("type", "") == "rule")
            blocks[0]["content"].back().erase("content");
        CAPTURE(blocks.dump());
        CHECK(SavedAdf(blocks) == blocks);
    }
    // Two quotes stay two.
    const json quotes = json::array({AdfBlock("blockquote", two), AdfBlock("blockquote", two)});
    CHECK(SavedAdf(quotes) == quotes);
}

TEST_CASE("HtmlSubsetToMarkdown: a quote keeps all its blocks on save") {
    const auto save = [](const std::string& html) {
        bool fellBack = false;
        return MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack));
    };
    for (const char* const html : {"<blockquote><p>a</p><p>b</p></blockquote><p>z</p>",
                                   "<p>t</p><blockquote><p>a</p><ul><li>x</li><li>y</li></ul></blockquote><p>z</p>",
                                   "<blockquote><ol start=\"3\"><li>x</li></ol></blockquote>",
                                   "<blockquote><pre><code>l1\n\nl2\n</code></pre><p>b</p></blockquote>",
                                   "<blockquote><h2>h</h2><p>b</p></blockquote>",
                                   "<blockquote><blockquote><p>a</p><p>b</p></blockquote><p>c</p></blockquote><p>z</p>",
                                   "<ul><li><p>t</p><blockquote><p>a</p><p>b</p></blockquote><p>u</p></li></ul>",
                                   "<blockquote><table><thead><tr><th>a</th></tr></thead><tbody><tr><td>b</td></tr></"
                                   "tbody></table></blockquote>",
                                   "<blockquote><p>a</p></blockquote><blockquote><p>b</p></blockquote>"}) {
        CAPTURE(html);
        CHECK(save(html) == html);
    }
    CHECK(save("<ul><li><blockquote><p>a</p><p>b</p></blockquote></li><li>n</li></ul>")
              .find("<blockquote><p>a</p><p>b</p></blockquote>") != std::string::npos);
    CHECK(save("x<blockquote>b</blockquote>y") == "<p>x</p><blockquote><p>b</p></blockquote><p>y</p>");
    CHECK(save("<blockquote>\n    <p>a</p>\n</blockquote>") == "<blockquote><p>a</p></blockquote>");
    CHECK(save("<blockquote>[n]: d</blockquote>").find("[n]: d") != std::string::npos);
    // A quote that is not closed ends with the item around it, and one inside a link or a cell is left as it was.
    CHECK(save("<ul><li><blockquote>a</li><li>b</li></ul><p>z</p>").find("</ul><p>z</p>") != std::string::npos);
    CHECK(save("<a href=\"https://ok/\"><blockquote>t</blockquote></a>").find("t") != std::string::npos);
    // Bytes that no UTF-8 text has are no part of a quote.
    CHECK(save("<p>a\xFE\xFF</p>") == "<p>a\xFE\xFF</p>");
    CHECK(save("<blockquote><p>a\xFF</p></blockquote>") == "<blockquote><p>a\xFF</p></blockquote>");
}

TEST_CASE("HtmlSubsetToMarkdown: quotes in quotes and long quotes convert in linear time") {
    const std::size_t size = 25000; // far more open elements than are kept, so their limits hold for both sizes
    const double limit = 7;         // quadratic versions give over 11
    for (const std::string piece : {"<blockquote>", "<blockquote></blockquote>", "<blockquote>a</blockquote>",
                                    "<ul><li><blockquote>a", "<blockquote><p>a</p><br/>"}) {
        CAPTURE(piece);
        std::string small;
        while (small.size() < size)
            small += piece;
        const std::string large = small + small + small + small;
        const double growth = smatchet_tests::TimeGrowth(
            [&](std::size_t count) {
                const std::string& html = count == size ? small : large;
                bool fellBack = false;
                CHECK(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack).size() < 40 * html.size());
            },
            size, limit);
        CHECK(growth < limit);
    }
    std::string deep(200000, '\n');
    std::string open;
    std::string close;
    for (int i = 0; i < 200; ++i) {
        open += "<blockquote>";
        close += "</blockquote>";
    }
    bool fellBack = false;
    CHECK(MarkdownConvert::HtmlSubsetToMarkdown(open + "<pre>a" + deep + "b</pre>" + close, &fellBack).size() <
          20 * deep.size());
}

TEST_CASE("AdfToMarkdown: quotes in list items and quotes in quotes keep their place") {
    const json quote = AdfBlock("blockquote", json::array({TextPara("a"), TextPara("b")}));
    const json item = AdfBlock("listItem", json::array({TextPara("t"), quote, TextPara("u")}));
    const json list = json::array({AdfBlock("bulletList", json::array({item}))});
    CHECK(SavedAdf(list) == list);
    // A nested item that starts with a quote or with code leaves the text above it alone.
    for (const json& first : {quote, AdfBlock("codeBlock", json::array({AdfText("c\n")}))}) {
        const json inner = AdfBlock("bulletList", json::array({AdfBlock("listItem", json::array({first}))}));
        const json outer = AdfBlock("listItem", json::array({TextPara("t"), inner}));
        const json lists = json::array({AdfBlock("bulletList", json::array({outer}))});
        CAPTURE(lists.dump());
        CHECK(SavedAdf(lists) == lists);
    }
    // Jira has no quote in a quote: the inner one joins the outer.
    const json nested = json::array({AdfBlock("blockquote", json::array({TextPara("x"), quote}))});
    CHECK(SavedAdf(nested) ==
          json::array({AdfBlock("blockquote", json::array({TextPara("x"), TextPara("a"), TextPara("b")}))}));
}

TEST_CASE("HtmlSubsetToMarkdown: quotes in list items keep their place") {
    const auto save = [](const std::string& html) {
        bool fellBack = false;
        return MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack));
    };
    const std::string kept = "<ul><li><p>t</p><blockquote><p>a</p><ul><li><p>x</p><p>y</p><ul><li>z</li></ul></li></ul>"
                             "<p>b</p></blockquote><p>u</p></li></ul>";
    CHECK(save(kept) == kept);
    CHECK(save("<ol><li><p>t</p><div><blockquote><p>a</p></blockquote></div><p>u</p></li></ol>") ==
          "<ol><li><p>t</p><blockquote><p>a</p></blockquote><p>u</p></li></ol>");
    const std::string plain = "<ul><li><p>t</p><blockquote><p>a</p></blockquote><p>u</p></li></ul>";
    CHECK(save("<ul>\n  <li><p>t</p>\n    <blockquote><p>a</p></blockquote>\n    <p>u</p></li>\n</ul>") == plain);
    CHECK(save("<ul><li><p>t</p> <blockquote><p>a</p></blockquote><p>u</p></li></ul>") == plain);
    // A quote that comes first in an item leaves the text above the item alone.
    for (const char* const html : {"<ul><li>t<ul><li><blockquote><p>a</p></blockquote></li></ul></li></ul>",
                                   "<ul><li><p>t</p><ul><li><blockquote><p>a</p></blockquote></li></ul></li></ul>",
                                   "<ul><li>t<ol><li><blockquote><p>a</p></blockquote></li></ol></li></ul>"}) {
        CAPTURE(html);
        CHECK(save(html).find("<h") == std::string::npos);
        CHECK(save(html).find("<li><blockquote><p>a</p></blockquote></li>") != std::string::npos);
    }
    CHECK(save("text<ul><li><blockquote><p>a</p></blockquote></li></ul>") ==
          "<p>text</p><ul><li><blockquote><p>a</p></blockquote></li></ul>");
    CHECK(save("<div>\n    <blockquote><p>a</p></blockquote>\n</div>") == "<blockquote><p>a</p></blockquote>");
    CHECK(save("<blockquote><p>a") == "<blockquote><p>a</p></blockquote>");
    CHECK(save("<blockquote>text<hr/></blockquote>") == "<blockquote><p>text</p><hr/></blockquote>");
}

TEST_CASE("Markdown converters: a quote too long to indent stays whole") {
    // Its lines are written without the indent of the list. All of them: with the first line left in the list, code
    // would end there and its text would be read as Markdown.
    const std::string code = "[@x](mention:abc)\n[y](https://evil.example/)\n" + std::string(40000, '\n') + "z\n";
    json block = AdfBlock("blockquote", json::array({AdfBlock("codeBlock", json::array({AdfText(code)}))}));
    std::string html = "<blockquote><pre>" + code + "</pre></blockquote>";
    std::string markerHtml = html;
    for (int i = 0; i < 40; ++i) {
        block = AdfBlock("bulletList", json::array({AdfBlock("listItem", json::array({TextPara("t"), block}))}));
        html = "<ul><li><p>t</p>" + html + "</li></ul>";
        markerHtml = "<ul><li>" + markerHtml + "</li></ul>";
    }
    const std::string saved = SavedAdf(json::array({block})).dump();
    CHECK(saved.find("\"mention\"") == std::string::npos);
    CHECK(saved.find("\"href\"") == std::string::npos);
    for (const std::string& source : {html, markerHtml}) {
        bool fellBack = false;
        const std::string savedHtml =
            MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(source, &fellBack));
        CHECK(savedHtml.find("href") == std::string::npos);
        CHECK(savedHtml.find("[y](https://evil.example/)") != std::string::npos);
    }
}

TEST_CASE("Markdown converters: a line of backticks or tildes takes no other block into code on save") {
    const json code = AdfBlock("codeBlock", json::array({AdfText("[@x](mention:abc)\n")}));
    for (const char* const line : {"```", "```` x", "~~~", "a\n```\nb", "- ```", "> ~~~~"}) {
        CAPTURE(line);
        const std::string text = line;
        const bool oneLine = text.find('\n') == std::string::npos;
        const json content = json::array({TextPara(text), code, TextPara("after")});
        for (const json& blocks :
             {content, json::array({AdfBlock("blockquote", content)}),
              json::array({AdfBlock("bulletList", json::array({AdfBlock("listItem", content)}))})}) {
            const json saved = SavedAdf(blocks);
            CAPTURE(saved.dump());
            CHECK(saved.dump().find("\"mention\"") == std::string::npos);
            CHECK(saved.dump().find("\"after\"") != std::string::npos);
            if (oneLine && (text[0] == '`' || text[0] == '~'))
                CHECK(saved == blocks);
        }
    }
    // Code that seems to end in its paragraph, but does not for Markdown.
    for (const char* const text : {"```\nc\n```\t", "```\nc\n     ```\nx\n```", "```\nc\n\t```\nx\n```",
                                   "- a\n  ```\nc\n```", "```\nc\n``` z"}) {
        CAPTURE(text);
        const std::string saved = SavedAdf(json::array({TextPara(text), code, TextPara("after")})).dump();
        CHECK(saved.find("\"mention\"") == std::string::npos);
        CHECK(saved.find("\"after\"") != std::string::npos);
    }
    const json whole = AdfBlock("listItem", json::array({TextPara("```\nc\n```"), code, TextPara("after")}));
    CHECK(SavedAdf(json::array({AdfBlock("bulletList", json::array({whole}))})).dump().find("\"mention\"") ==
          std::string::npos);
    json heading = AdfBlock("heading", json::array({AdfText("h"), json{{"type", "hardBreak"}}, AdfText("```")}));
    heading["attrs"]["level"] = 2;
    CHECK(SavedAdf(json::array({heading, code})).dump().find("\"mention\"") == std::string::npos);
    // A line that could be the one under a table's header.
    for (const char* const text : {"a\n|-", "a\n|:-:| ", "|a|b|\n|-|-|", "a\n|-\nr", "a\n|-\r"}) {
        CAPTURE(text);
        const json item = AdfBlock("listItem", json::array({TextPara(text), code}));
        const json list = AdfBlock("bulletList", json::array({item}));
        CHECK(SavedAdf(json::array({list})).dump().find("\"mention\"") == std::string::npos);
        CHECK(SavedAdf(json::array({AdfBlock("blockquote", json::array({list}))})).dump().find("\"mention\"") ==
              std::string::npos);
    }
    // After an inner item typed in the text, md4c takes the indented rows for a table as well.
    const json item = AdfBlock("listItem", json::array({TextPara("- _\n  \n~\n|-"), code}));
    const json quote = AdfBlock("blockquote", json::array({AdfBlock("bulletList", json::array({item}))}));
    CHECK(SavedAdf(json::array({quote})).dump().find("\"mention\"") == std::string::npos);
    // Typed Markdown that is whole in its paragraph is still code.
    CHECK(SavedAdf(json::array({TextPara("```\ncode\n```"), TextPara("after")}))[0]["type"] == "codeBlock");
    CHECK(SavedAdf(json::array({TextPara("```code```")})).dump().find("\"code\"") != std::string::npos);
    bool fellBack = false;
    const std::string html = "<blockquote><p>```</p><pre><code>[y](https://evil.example/)\n</code></pre><p>~~~ z</p>"
                             "<p>after</p></blockquote>";
    CHECK(MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack)) == html);
}

TEST_CASE("HtmlSubsetToMarkdown: marks around backticks and tildes open no code in a quote") {
    const auto save = [](const std::string& html) {
        bool fellBack = false;
        return MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack));
    };
    const std::string rest = "<p>b <strong>x</strong></p><pre><code>[y](https://evil.example/)\n</code></pre>";
    for (const char* const text : {"<em> ```</em>", "<em>```</em> z", "<s>~5 days</s> left", "~<s>5 days</s>",
                                   "<s>a</s>~ b", "<s>a</s><s>~~</s>", "a<br/>~<s>~|</s>"}) {
        CAPTURE(text);
        const std::string saved = save("<blockquote><p>" + std::string(text) + "</p>" + rest + "</blockquote>");
        CAPTURE(saved);
        CHECK(saved.find(rest) != std::string::npos);
        CHECK(saved.find("href") == std::string::npos);
    }
    // The same outside a quote. Lines of backticks in a description are its text, and stay so.
    const std::string typed = "<p>```<br/>a<br/>```</p>" + rest;
    CHECK(save(typed) == typed);
    CHECK(save("<p><s>~5 days</s> left</p>" + rest).find(rest) != std::string::npos);
    // A quote that starts with code, after the marker of an item.
    const std::string code = "<pre>[y](https://evil.example/)\n</pre>";
    // Only an item numbered 1 can end the paragraph above it, so md4c reads `2. > ```` as text of that paragraph.
    for (const char* const quote : {"<blockquote>", "<blockquote><blockquote>"}) {
        CAPTURE(quote);
        CHECK(save("<ol><li><p>a</p>b</li><li>" + std::string(quote) + code).find("href") == std::string::npos);
    }
    // The text right above the item stays text.
    CHECK(save("<ul><li>t<ul><li><blockquote>" + code + "</blockquote></li></ul></li></ul>").find("<h") ==
          std::string::npos);
    // At the most indent the lines of a quote stand left of the text after the marker, and are still one quote.
    std::string deep;
    for (int i = 0; i < 34; ++i)
        deep += "<ul><li>";
    CHECK(save(deep + "<blockquote><p>a</p><p>b</p></blockquote>").find("<blockquote><p>a</p><p>b</p></blockquote>") !=
          std::string::npos);
    // After an empty item, md4c ends the code of a quote that starts right after the next marker.
    for (const char* const above : {" ", "- - ", "x<br/>- 1. ", "&gt; -"}) {
        CAPTURE(above);
        const std::string item = "<ul><li><p>" + std::string(above) + "</p><ul><li><blockquote>" + code;
        CHECK(save(item + "</blockquote></li></ul></li></ul>").find("href") == std::string::npos);
    }
    CHECK(save("<blockquote><p><s>~5 days</s> left</p></blockquote>").find("~5 days</") != std::string::npos);
    CHECK(save("<ul><li>x<br/>|- <pre>[y](https://evil.example/)\n|</pre></li></ul>").find("href") ==
          std::string::npos);
    CHECK(save("<blockquote>x<br/>|-<br/>r<pre>[y](https://evil.example/)\n</pre></blockquote>").find("href") ==
          std::string::npos);
    CHECK(save("<p>x<br/>|-&#13;<pre>[y](https://evil.example/)\n</pre></p>").find("href") == std::string::npos);
    CHECK(save("<blockquote>x<br/>|- <pre>[y](https://evil.example/)\n|</pre></blockquote>").find("href") ==
          std::string::npos);
}

TEST_CASE("Markdown converters: code in a quote stays code at every list depth") {
    for (const int depth : {1, 2, 31, 32, 33, 34, 50}) {
        for (const std::string& before : {std::string(), std::string("<p>t</p>")}) {
            CAPTURE(depth);
            CAPTURE(before);
            std::string html = "<blockquote><pre>k\n[y](https://evil.example/)\n</pre></blockquote>";
            for (int i = 0; i < depth; ++i)
                html = "<ul><li>" + before + html + "</li></ul>";
            bool fellBack = false;
            const std::string saved =
                MarkdownConvert::MarkdownToHtml(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack));
            CHECK(saved.find("href") == std::string::npos);
            CHECK(saved.find("<pre><code>k\n[y](https://evil.example/)\n</code></pre>") != std::string::npos);
        }
    }
}

TEST_CASE("Markdown converters: lists in quotes start at the margin of the quote") {
    const json inner = AdfBlock("bulletList", json::array({AdfBlock("listItem", json::array({TextPara("x")}))}));
    const json quote = AdfBlock("blockquote", json::array({inner, TextPara("b")}));
    const json item = AdfBlock("listItem", json::array({TextPara("t"), quote, TextPara("u")}));
    json doc;
    doc["type"] = "doc";
    doc["content"] = json::array({AdfBlock("bulletList", json::array({item}))});
    CHECK(MarkdownConvert::AdfToMarkdown(doc).find("\n  > - x\n") != std::string::npos);
    doc["content"] = json::array({AdfBlock("blockquote", json::array({quote}))});
    CHECK(MarkdownConvert::AdfToMarkdown(doc).find("> >") == std::string::npos);
    bool fellBack = false;
    const std::string html = "<ul><li><p>t</p><blockquote><ul><li>x</li></ul></blockquote></li></ul>";
    CHECK(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack).find("\n  > - x") != std::string::npos);
}

TEST_CASE("Markdown converters: the indents of all quotes together have a limit") {
    // Each quote alone is below the limit.
    const std::string code(15000, '\n');
    json quotes = json::array();
    std::string html;
    for (int i = 0; i < 20; ++i) {
        quotes.push_back(AdfBlock("blockquote", json::array({AdfBlock("codeBlock", json::array({AdfText(code)}))})));
        html += "<blockquote><pre>" + code + "</pre></blockquote>";
    }
    json block = AdfBlock("bulletList", json::array({AdfBlock("listItem", quotes)}));
    html = "<ul><li>" + html + "</li></ul>";
    for (int i = 0; i < 31; ++i) {
        block = AdfBlock("bulletList", json::array({AdfBlock("listItem", json::array({block}))}));
        html = "<ul><li>" + html + "</li></ul>";
    }
    json doc;
    doc["type"] = "doc";
    doc["content"] = json::array({block});
    CHECK(MarkdownConvert::AdfToMarkdown(doc).size() < 3 * 1024 * 1024);
    bool fellBack = false;
    CHECK(MarkdownConvert::HtmlSubsetToMarkdown(html, &fellBack).size() < 3 * 1024 * 1024);
}
