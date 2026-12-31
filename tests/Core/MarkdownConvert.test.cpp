#include <doctest/doctest.h>

#include "MarkdownConvert.h"
#include "../support/GrowthCheck.h"

#include <algorithm>
#include <cstddef>
#include <string>

using MarkdownConvert::HtmlSubsetToMarkdown;
using MarkdownConvert::MarkdownToHtml;

namespace {

// Convenience: convert and ignore the fell-back flag.
std::string Md(const std::string& html) { return HtmlSubsetToMarkdown(html, nullptr); }

// Convert and capture the fell-back flag.
std::string Md(const std::string& html, bool& fell) { return HtmlSubsetToMarkdown(html, &fell); }

// Convenience: Markdown -> HTML-subset (the Plane `description_html` producer).
std::string Html(const std::string& md) { return MarkdownToHtml(md); }

} // namespace

// Each TEST_CASE pins the byte-for-byte output of one tag handler (or a closely
// related family of tags) so the table-driven refactor of HtmlToMarkdown is
// provably behaviour-preserving. Golden strings were captured from the
// pre-refactor if-else implementation (block tags emit a trailing blank line;
// the final newline-collapse pass caps runs at two).

TEST_CASE("HtmlToMarkdown: plain text and entity decoding") {
    CHECK(Md("hello world") == "hello world");
    CHECK(Md("a &amp; b") == "a & b");
    CHECK(Md("&lt;tag&gt;") == "<tag>");
    CHECK(Md("&quot;q&quot; &apos;a&apos;") == "\"q\" 'a'");
    CHECK(Md("nbsp&nbsp;here") == "nbsp here");
    CHECK(Md("dec&#65;") == "decA");
    CHECK(Md("hex&#x41;") == "hexA");
}

TEST_CASE("HtmlToMarkdown: every character reference is decoded (#2301)") {
    CHECK(Md("caf&eacute; &#8212; &#x2014; &copy;") == "caf\xC3\xA9 \xE2\x80\x94 \xE2\x80\x94 \xC2\xA9");
    CHECK(Md("a&#0;b") == "a\xEF\xBF\xBD"
                          "b");
    // A legacy reference without its ';' stays literal; md4c does not read it as a reference either.
    CHECK(Md("AT&amp T") == "AT&amp T");
    // An unknown name is literal text, as a browser shows it, so Markdown must keep it literal too.
    CHECK(Md("&nosuchname;") == "\\&nosuchname;");
    CHECK(Md("<a href=\"http://e.com/caf&eacute;\">l</a>") == "[l](http://e.com/caf\xC3\xA9)");
}

TEST_CASE("HtmlToMarkdown: text that Markdown would read as an entity reference is escaped (#2301)") {
    CHECK(Md("a &amp;amp; b") == "a \\&amp; b");
    CHECK(Md("x &amp;lt;y&amp;gt;") == "x \\&lt;y\\&gt;");
    CHECK(Md("<img src=\"u.png\" alt=\"a &amp;copy; b\">") == "![a \\&copy; b](u.png)");
    CHECK(Md("R&amp;D &amp; Q&amp;A") == "R&D & Q&A");
    // A literal backslash before an escaped '&' is doubled so it cannot pair with the escape.
    CHECK(Md("a\\&amp;amp;") == "a\\\\\\&amp;");
    // Tags that emit no Markdown leave the text one run, so a reference split by them is still seen.
    CHECK(Md("&amp;co<u>py</u>;") == "\\&copy;");
    CHECK(Md("&amp;<span>amp;</span>") == "\\&amp;");
    CHECK(Md("a\\<span>&amp;amp;</span>") == "a\\\\\\&amp;");
    // Markup ends a run: nothing re-forms across it, so nothing is escaped.
    CHECK(Md("&amp;co<b>py;</b>") == "&co**py;**");
    // md4c reads no reference in code, so code stays verbatim.
    CHECK(Md("<code>&amp;amp;</code>") == "`&amp;`");
    CHECK(Md("<pre>&amp;copy;</pre>") == "\n```\n&copy;\n```\n\n");
    CHECK(Md("<table><tr><td>&amp;amp;</td></tr></table>") == "\n\n| \\&amp; |\n| --- |\n\n");
    // Text held for the next markup still lands in its own sink, in order.
    CHECK(Md("<table>\n<tr>\n<td>a</td>\n</tr>\n</table>") == "\n\n| a |\n| --- |\n\n");
    CHECK(Md("<table><tr><td>x<b>y</b>z") == "\n\n|\n|\n\nx**y**z");
}

TEST_CASE("Plane HTML survives HtmlToMarkdown then MarkdownToHtml (#2301)") {
    CHECK(Html(Md("<p>a &amp;amp; b</p>")) == "<p>a &amp;amp; b</p>");
    CHECK(Html(Md("<p>x &amp;lt;y&amp;gt;</p>")) == "<p>x &amp;lt;y&amp;gt;</p>");
    CHECK(Html(Md("<p><img src=\"u.png\" alt=\"a &amp;copy; b\"/></p>")) ==
          "<p><img src=\"u.png\" alt=\"a &amp;copy; b\"/></p>");
    CHECK(Html(Md("<p>a\\&amp;amp; <code>&amp;amp;</code></p>")) == "<p>a\\&amp;amp; <code>&amp;amp;</code></p>");
    // A named reference arrives as its character, which HTML needs no reference for.
    CHECK(Html(Md("<p>caf&eacute; &amp; more</p>")) == "<p>caf\xC3\xA9 &amp; more</p>");
}

TEST_CASE("HtmlToMarkdown: <p> paragraph") {
    CHECK(Md("<p>hello</p>") == "hello\n\n");
    CHECK(Md("<p>one</p><p>two</p>") == "one\n\ntwo\n\n");
}

TEST_CASE("HtmlToMarkdown: <div> block") {
    CHECK(Md("<div>hello</div>") == "hello\n\n");
    CHECK(Md("<div>a</div><div>b</div>") == "a\n\nb\n\n");
}

TEST_CASE("HtmlToMarkdown: headings h1-h6") {
    CHECK(Md("<h1>Title</h1>") == "# Title\n\n");
    CHECK(Md("<h2>Title</h2>") == "## Title\n\n");
    CHECK(Md("<h3>Title</h3>") == "### Title\n\n");
    CHECK(Md("<h4>Title</h4>") == "#### Title\n\n");
    CHECK(Md("<h5>Title</h5>") == "##### Title\n\n");
    CHECK(Md("<h6>Title</h6>") == "###### Title\n\n");
}

TEST_CASE("HtmlToMarkdown: inline emphasis marks") {
    CHECK(Md("<strong>x</strong>") == "**x**");
    CHECK(Md("<b>x</b>") == "**x**");
    CHECK(Md("<em>x</em>") == "*x*");
    CHECK(Md("<i>x</i>") == "*x*");
    CHECK(Md("<s>x</s>") == "~~x~~");
    CHECK(Md("<del>x</del>") == "~~x~~");
    CHECK(Md("<code>x</code>") == "`x`");
    CHECK(Md("<u>x</u>") == "x");
}

TEST_CASE("HtmlToMarkdown: <a> link") {
    CHECK(Md("<a href=\"http://e.com\">link</a>") == "[link](http://e.com)");
    CHECK(Md("<a href=\"\">empty</a>") == "[empty]()");
}

TEST_CASE("HtmlToMarkdown: <img>") {
    CHECK(Md("<img src=\"u.png\" alt=\"alt\">") == "![alt](u.png)");
    CHECK(Md("<img src=\"u.png\">") == "![](u.png)");
    CHECK(Md("<img src=\"u.png\" alt=\"a]b\">") == "![a\\]b](u.png)");
}

TEST_CASE("HtmlToMarkdown: <br>") { CHECK(Md("a<br>b") == "a  \nb"); }

TEST_CASE("HtmlToMarkdown: <hr>") { CHECK(Md("a<hr>b") == "a\n---\n\nb"); }

TEST_CASE("HtmlToMarkdown: <ul> unordered list") { CHECK(Md("<ul><li>a</li><li>b</li></ul>") == "\n- a\n- b\n\n"); }

TEST_CASE("HtmlToMarkdown: <ol> ordered list") { CHECK(Md("<ol><li>a</li><li>b</li></ol>") == "\n1. a\n2. b\n\n"); }

TEST_CASE("HtmlToMarkdown: nested lists") { CHECK(Md("<ul><li>a<ul><li>b</li></ul></li></ul>") == "\n- a\n  - b\n\n"); }

TEST_CASE("HtmlToMarkdown: <blockquote>") { CHECK(Md("<blockquote>q</blockquote>") == "> q\n\n"); }

TEST_CASE("HtmlToMarkdown: <pre> code fence") { CHECK(Md("<pre>code</pre>") == "\n```\ncode\n```\n\n"); }

TEST_CASE("HtmlToMarkdown: <pre><code> code block") {
    CHECK(Md("<pre><code>x=1</code></pre>") == "\n```\nx=1\n```\n\n");
}

TEST_CASE("HtmlToMarkdown: <span> passthrough") { CHECK(Md("<span>text</span>") == "text"); }

TEST_CASE("HtmlToMarkdown: table") {
    CHECK(Md("<table><tr><th>A</th><th>B</th></tr><tr><td>1</td><td>2</td></tr></table>") ==
          "\n\n| A | B |\n| --- | --- |\n| 1 | 2 |\n\n");
}

TEST_CASE("HtmlToMarkdown: table with pipe escaping") {
    CHECK(Md("<table><tr><td>a|b</td></tr></table>") == "\n\n| a\\|b |\n| --- |\n\n");
}

TEST_CASE("HtmlToMarkdown: unknown tag trips fallback") {
    bool fell = false;
    CHECK(Md("<marquee>hi</marquee>", fell) == "hi");
    CHECK(fell == true);
}

TEST_CASE("HtmlToMarkdown: known tags do not trip fallback") {
    bool fell = true;
    Md("<p>hi</p>", fell);
    CHECK(fell == false);
}

TEST_CASE("HtmlToMarkdown: nested table trips fallback") {
    bool fell = false;
    Md("<table><tr><td><table><tr><td>x</td></tr></table></td></tr></table>", fell);
    CHECK(fell == true);
}

TEST_CASE("HtmlToMarkdown: comment is ignored") { CHECK(Md("a<!-- comment -->b") == "ab"); }

TEST_CASE("HtmlToMarkdown: collapses 3+ newlines") { CHECK(Md("<p>a</p><p>b</p><p>c</p>") == "a\n\nb\n\nc\n\n"); }

TEST_CASE("HtmlToMarkdown: mixed inline within paragraph") {
    CHECK(Md("<p>Hello <strong>bold</strong> and <em>italic</em></p>") == "Hello **bold** and *italic*\n\n");
}

// ---------------------------------------------------------------------------
// ParseHtmlTag attribute / token-shape goldens, exercised through the public
// HtmlSubsetToMarkdown surface. These pin the attribute-loop helper extraction
// (ConsumeHtmlTagName / ParseOneHtmlAttribute / ApplyHtmlAttribute /
// ParseHtmlBangOrPi) — output is byte-for-byte identical to the inline parser.
// ---------------------------------------------------------------------------

TEST_CASE("ParseHtmlTag: single-quoted href value") {
    CHECK(Md("<a href='http://e.com'>link</a>") == "[link](http://e.com)");
}

TEST_CASE("ParseHtmlTag: unquoted href value stops at first '/'") {
    // Unquoted attribute values terminate at '/' (the void-tag self-close marker),
    // so a bare URL is truncated at the first slash. Pinned as-is to preserve the
    // pre-refactor parser's byte-for-byte behaviour.
    CHECK(Md("<a href=http://e.com>link</a>") == "[link](http:)");
}

TEST_CASE("ParseHtmlTag: href entity-decoded") {
    CHECK(Md("<a href=\"http://e.com/a&amp;b\">link</a>") == "[link](http://e.com/a&b)");
}

TEST_CASE("ParseHtmlTag: extra ignored attribute before href") {
    CHECK(Md("<a class=\"btn\" href=\"http://e.com\">link</a>") == "[link](http://e.com)");
}

TEST_CASE("ParseHtmlTag: img src and alt attributes") { CHECK(Md("<img alt=\"a\" src=\"u.png\">") == "![a](u.png)"); }

TEST_CASE("ParseHtmlTag: self-closed void img") { CHECK(Md("<img src=\"u.png\" alt=\"a\"/>") == "![a](u.png)"); }

TEST_CASE("ParseHtmlTag: uppercase tag name lowercased") { CHECK(Md("<STRONG>x</STRONG>") == "**x**"); }

TEST_CASE("ParseHtmlTag: bang declaration ignored") { CHECK(Md("<!DOCTYPE html>text") == "text"); }

TEST_CASE("ParseHtmlTag: processing instruction ignored") { CHECK(Md("<?xml version=\"1.0\"?>text") == "text"); }

TEST_CASE("ParseHtmlTag: lone '<' is literal when no tag follows") { CHECK(Md("a < b") == "a < b"); }

// ---------------------------------------------------------------------------
// MarkdownToHtml — the Plane `description_html` producer (md4c HTML renderer
// via Md4cParserFlags()). Each case pins the byte-for-byte output for one
// construct so a future md4c bump or flag change surfaces as a golden diff.
// Goldens were captured from the live MarkdownConvert::MarkdownToHtml over the
// vendored md4c release-0.5.2. Sibling coverage: HtmlSubsetToMarkdown above
// (the inverse) and MarkdownConvertAdf.test.cpp (the ADF pair).
// ---------------------------------------------------------------------------

TEST_CASE("MarkdownToHtml: paragraph") {
    CHECK(Html("Hello world.") == "<p>Hello world.</p>");
    CHECK(Html("one\n\ntwo\n\nthree") == "<p>one</p><p>two</p><p>three</p>");
    CHECK(Html("") == "");
}

TEST_CASE("MarkdownToHtml: inline emphasis") {
    CHECK(Html("**bold** and *italic*") == "<p><strong>bold</strong> and <em>italic</em></p>");
    CHECK(Html("***both***") == "<p><em><strong>both</strong></em></p>");
    CHECK(Html("*a **b** c*") == "<p><em>a <strong>b</strong> c</em></p>");
    CHECK(Html("~~gone~~") == "<p><s>gone</s></p>");
}

TEST_CASE("MarkdownToHtml: images take their alt text from the description") {
    CHECK(Html("![alt](u.png)") == "<p><img src=\"u.png\" alt=\"alt\"/></p>");
    CHECK(Html("![](u.png)") == "<p><img src=\"u.png\" alt=\"\"/></p>");
    CHECK(Html("![a](u.png \"title\")") == "<p><img src=\"u.png\" alt=\"a\"/></p>");
    CHECK(Html("![shot](attachment:abc-123)") == "<p><img src=\"attachment:abc-123\" alt=\"shot\"/></p>");
    // A line break inside the description becomes one space in the alt text.
    CHECK(Html("![x\ny](u.png)") == "<p><img src=\"u.png\" alt=\"x y\"/></p>");
    CHECK(Html("![x  \ny](u.png)") == "<p><img src=\"u.png\" alt=\"x y\"/></p>");
    // Both attributes are escaped.
    CHECK(Html("![a\"<b>](u.png?x=1&y=\"2\")") ==
          "<p><img src=\"u.png?x=1&amp;y=&quot;2&quot;\" alt=\"a&quot;&lt;b&gt;\"/></p>");
    CHECK(Html("[link ![img](i.png)](http://x)") ==
          "<p><a href=\"http://x\">link <img src=\"i.png\" alt=\"img\"/></a></p>");
    CHECK(Html("![a](u.png) ![b](v.png)") == "<p><img src=\"u.png\" alt=\"a\"/> <img src=\"v.png\" alt=\"b\"/></p>");
    // Image syntax inside a fenced code block is code, not an image.
    CHECK(Html("```\n![a](b)\n```\n") == "<pre><code>![a](b)\n</code></pre>");
}

TEST_CASE("MarkdownToHtml: an image description is plain alt text (#2284)") {
    // Span markup inside the description is alt text, not tags around the image.
    CHECK(Html("![a *b* c](u.png)") == "<p><img src=\"u.png\" alt=\"a b c\"/></p>");
    CHECK(Html("![a **b** `c` ~~d~~](u.png)") == "<p><img src=\"u.png\" alt=\"a b c d\"/></p>");
    CHECK(Html("![foo [bar](/url)](/url2)") == "<p><img src=\"/url2\" alt=\"foo bar\"/></p>");
    // An entity reference md4c validated stays one reference; literal text is escaped once.
    CHECK(Html("![`code` &amp; text](u.png)") == "<p><img src=\"u.png\" alt=\"code &amp; text\"/></p>");
    CHECK(Html("![a &copy; b](u.png)") == "<p><img src=\"u.png\" alt=\"a &copy; b\"/></p>");
    CHECK(Html("![a & b \"q\" <t>](u.png)") == "<p><img src=\"u.png\" alt=\"a &amp; b &quot;q&quot; &lt;t&gt;\"/></p>");
    // A nested image adds its description to the outer alt text; only the outer image is emitted.
    CHECK(Html("![outer ![inner](i.png) tail](o.png)") == "<p><img src=\"o.png\" alt=\"outer inner tail\"/></p>");
    CHECK(Html("![a **b** ![c *d*](x.png) e](y.png)") == "<p><img src=\"y.png\" alt=\"a b c d e\"/></p>");
    CHECK(Html("![![](i.png)](o.png)") == "<p><img src=\"o.png\" alt=\"\"/></p>");
    // Markup around the image is unchanged.
    CHECK(Html("*![em](u.png)*") == "<p><em><img src=\"u.png\" alt=\"em\"/></em></p>");
}

TEST_CASE("MarkdownToHtml: headings h1-h6") {
    CHECK(Html("# Title\n\nBody text.") == "<h1>Title</h1><p>Body text.</p>");
    CHECK(Html("###### Deep") == "<h6>Deep</h6>");
}

TEST_CASE("MarkdownToHtml: unordered list") {
    CHECK(Html("- one\n- two\n- three") == "<ul><li>one</li><li>two</li><li>three</li></ul>");
}

TEST_CASE("MarkdownToHtml: nested unordered list") {
    CHECK(Html("- a\n    - a1\n    - a2\n- b") == "<ul><li>a<ul><li>a1</li><li>a2</li></ul></li><li>b</li></ul>");
}

TEST_CASE("MarkdownToHtml: ordered list") {
    CHECK(Html("1. first\n2. second") == "<ol><li>first</li><li>second</li></ol>");
    // A non-1 starting index carries through as the `start` attribute.
    CHECK(Html("3. three\n4. four") == "<ol start=\"3\"><li>three</li><li>four</li></ol>");
}

TEST_CASE("MarkdownToHtml: inline code and fenced block") {
    CHECK(Html("Use `printf` here.") == "<p>Use <code>printf</code> here.</p>");
    CHECK(Html("```\nint x = 1;\n```") == "<pre><code>int x = 1;\n</code></pre>");
    // Angle brackets inside code are HTML-escaped, not treated as tags.
    CHECK(Html("`a<b>c`") == "<p><code>a&lt;b&gt;c</code></p>");
}

TEST_CASE("MarkdownToHtml: links and autolinks") {
    CHECK(Html("See [Jira](https://jira.example.com).") == "<p>See <a href=\"https://jira.example.com\">Jira</a>.</p>");
    CHECK(Html("<https://ex.com>") == "<p><a href=\"https://ex.com\">https://ex.com</a></p>");
}

TEST_CASE("MarkdownToHtml: blockquote") {
    CHECK(Html("> quoted line") == "<blockquote><p>quoted line</p></blockquote>");
}

TEST_CASE("MarkdownToHtml: thematic break") { CHECK(Html("text\n\n---\n\nmore") == "<p>text</p><hr/><p>more</p>"); }

TEST_CASE("MarkdownToHtml: line breaks collapse to <br/>") {
    // Both hard (trailing-two-space) and soft breaks render as <br/> under the
    // pipeline's parser flags — see Md4cParserFlags().
    CHECK(Html("line1  \nline2") == "<p>line1<br/>line2</p>");
    CHECK(Html("line1\nline2") == "<p>line1<br/>line2</p>");
}

TEST_CASE("MarkdownToHtml: table") {
    CHECK(Html("| A | B |\n|---|---|\n| 1 | 2 |") == "<table><thead><tr><th>A</th><th>B</th></tr></thead>"
                                                     "<tbody><tr><td>1</td><td>2</td></tr></tbody></table>");
}

TEST_CASE("MarkdownToHtml: special characters are HTML-escaped") {
    CHECK(Html("5 < 6 & 7 > 4") == "<p>5 &lt; 6 &amp; 7 &gt; 4</p>");
    CHECK(Html("Tom & Jerry") == "<p>Tom &amp; Jerry</p>");
}

// Mention token (docs/plans/input-ux-w3-description-templates.md § S1): Plane gets plain `@Name`, never a link to
// the `mention:` pseudo-scheme.
TEST_CASE("MarkdownToHtml: a mention token is written as escaped plain @Name") {
    const std::string html = Html("hi [@Jo <D>](mention:abc) and [x](https://e.com)");
    CHECK(html.find("@Jo &lt;D&gt;") != std::string::npos);
    CHECK(html.find("mention:") == std::string::npos);
    CHECK(html.find("href=\"https://e.com\"") != std::string::npos);
    CHECK(Html("[@**Jo**](mention:a%b)").find("<strong>") == std::string::npos);
    CHECK(Html("[@**Jo**](mention:a%b)").find("@Jo") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Remote ticket content must not make the converter's output grow without limit.
// ---------------------------------------------------------------------------

TEST_CASE("HtmlSubsetToMarkdown: deeply nested lists do not multiply the output" * doctest::test_suite("[high-risk]")) {
    // Each level used to add two spaces of indent to every item below it: 20,000 levels in 160 KB
    // of HTML became hundreds of megabytes of spaces.
    const std::size_t depth = 20000;
    std::string html;
    html.reserve(depth * 12);
    for (std::size_t i = 0; i < depth; ++i) {
        html += "<ul><li>x";
    }
    bool fellBack = false;
    const std::string md = HtmlSubsetToMarkdown(html, &fellBack);
    CHECK(fellBack); // nesting past the limit is reported, so the editor shows the raw value
    CHECK(md.size() < html.size() * 16);
}

TEST_CASE("HtmlSubsetToMarkdown: one wide row does not pad every other row to its width" *
          doctest::test_suite("[high-risk]")) {
    // 3,000 one-cell rows and one 3,000-cell row: padding every row to the widest wrote 9 million cells.
    std::string html = "<table><tr>";
    for (int i = 0; i < 3000; ++i) {
        html += "<td>a</td>";
    }
    html += "</tr>";
    for (int i = 0; i < 3000; ++i) {
        html += "<tr><td>b</td></tr>";
    }
    html += "</table>";
    const std::string md = HtmlSubsetToMarkdown(html, nullptr);
    CHECK(md.size() < html.size() * 4);
    // No cell is lost: every 'a' and every 'b' is still there.
    CHECK(std::count(md.begin(), md.end(), 'a') == 3000);
    CHECK(std::count(md.begin(), md.end(), 'b') == 3000);
}

TEST_CASE("HtmlSubsetToMarkdown: an ordinary table is still padded and pipes are escaped") {
    const std::string md =
        HtmlSubsetToMarkdown("<table><tr><th>h1</th><th>h2</th></tr><tr><td>a|b</td></tr></table>", nullptr);
    CHECK(md.find("| h1 | h2 |") != std::string::npos);
    CHECK(md.find("| --- | --- |") != std::string::npos);
    CHECK(md.find("| a\\|b |  |") != std::string::npos); // short row padded to two columns
}

TEST_CASE("HtmlSubsetToMarkdown: a cell made of pipes is escaped in one pass") {
    const std::string cell(200000, '|');
    const std::string md = HtmlSubsetToMarkdown("<table><tr><td>" + cell + "</td></tr></table>", nullptr);
    CHECK(md.size() >= cell.size() * 2);
    CHECK(md.size() < cell.size() * 2 + 64);
}

namespace {
// What Plane would store after the description is opened and saved.
std::string SavedHtml(const std::string& html) {
    bool fellBack = false;
    const std::string md = HtmlSubsetToMarkdown(html, &fellBack);
    CHECK_FALSE(fellBack);
    return MarkdownConvert::MarkdownToHtml(md);
}

// Markdown wraps the text of a list item in <p> or not depending on the blank lines around it.
std::string WithoutParagraphTags(std::string html) {
    for (const char* tag : {"<p>", "</p>"}) {
        const std::string text = tag;
        for (std::size_t pos = html.find(text); pos != std::string::npos; pos = html.find(text, pos)) {
            html.erase(pos, text.size());
        }
    }
    return html;
}

bool FallsBack(const std::string& html) {
    bool fellBack = false;
    HtmlSubsetToMarkdown(html, &fellBack);
    return fellBack;
}
} // namespace

TEST_CASE("HTML round trip: a code block is saved as it was, however often (#3292)") {
    const std::string code = "<pre><code class=\"language-cpp\">int a;\n\n\n\n  int b; // `x` &amp;amp;\n</code></pre>";
    CHECK(SavedHtml(code) == code);
    CHECK(SavedHtml(SavedHtml(code)) == code);
    // The last line gets its newline once.
    CHECK(SavedHtml("<pre><code>x</code></pre>") == "<pre><code>x\n</code></pre>");
    CHECK(SavedHtml("<pre><code>x\n</code></pre>") == "<pre><code>x\n</code></pre>");
    CHECK(SavedHtml("<pre><code></code></pre>") == "<pre><code></code></pre>");
    // Code that holds a fence of its own, and text after the block, whose blank lines still collapse.
    CHECK(SavedHtml("<pre><code>```\n````\n\n\n\n```\n</code></pre><p>a</p><p></p><p></p><p>b</p>") ==
          "<pre><code>```\n````\n\n\n\n```\n</code></pre><p>a</p><p>b</p>");
}

TEST_CASE("HtmlToMarkdown: marks inside a code block add no characters to the code") {
    CHECK(Md("<pre><code>a<b>b</b><span>c</span><br>d</code></pre>") == "\n```\nabc\nd\n```\n\n");
    CHECK(Md("<pre class=\"x language-py\">a</pre>") == "\n```py\na\n```\n\n");
    // A language that would break the fence is left out.
    CHECK(Md("<pre><code class=\"language-a`b\">a</code></pre>") == "\n```\na\n```\n\n");
    CHECK(FallsBack("<pre><code>a<img src=\"u\"></code></pre>"));
    CHECK(FallsBack("<pre>never closed"));
    CHECK(Md("a</pre>b").find("ab") != std::string::npos);
}

TEST_CASE("HTML round trip: the blocks of a list item stay in the item") {
    CHECK(SavedHtml("<ol><li><p>a</p><pre><code>x\n\ny\n</code></pre></li><li><p>b</p></li></ol>") ==
          "<ol><li><p>a</p><pre><code>x\n\ny\n</code></pre></li><li><p>b</p></li></ol>");
    CHECK(SavedHtml("<ul><li><p>a</p><p>b</p></li><li><p>c</p></li></ul>") ==
          "<ul><li><p>a</p><p>b</p></li><li><p>c</p></li></ul>");
    const std::string nested = "<ol><li><p>a</p><ul><li><p>b</p><ol><li><p>c</p></li></ol></li></ul></li>"
                               "<li><p>d</p></li></ol>";
    CHECK(WithoutParagraphTags(SavedHtml(nested)) == WithoutParagraphTags(nested));
    // The marker gets wider at 10.
    const std::string wide = "<ol start=\"9\"><li><p>a</p><ul><li><p>b</p></li></ul></li>"
                             "<li><p>c</p><ul><li><p>d</p></li></ul></li></ol>";
    CHECK(WithoutParagraphTags(SavedHtml(wide)) == WithoutParagraphTags(wide));
    // The number of a list right after text.
    CHECK(WithoutParagraphTags(SavedHtml("<ul><li>a<ol start=\"9\"><li>b</li></ol></li></ul>")) ==
          "<ul><li>a<ol start=\"9\"><li>b</li></ol></li></ul>");
    for (const std::string item : {"<li>", "<li> ", "<li>5"}) {
        const std::string html = "<ul>" + item + "<ol start=\"9\"><li>b</li></ol></li><li>c</li></ul>";
        const std::string kept = item == "<li> " ? "<li>" : item;
        CHECK(WithoutParagraphTags(SavedHtml(html)) ==
              "<ul>" + kept + "<ol start=\"9\"><li>b</li></ol></li><li>c</li></ul>");
    }
    CHECK(WithoutParagraphTags(SavedHtml("<div>intro<ol start=\"4\"><li>b</li></ol></div>")) ==
          "intro<ol start=\"4\"><li>b</li></ol>");
    // Text after a list is not an item's marker, however long it is.
    for (const std::string text : {"abc", "abcd"}) {
        CHECK(WithoutParagraphTags(SavedHtml("<ul><li>q</li></ul>" + text + "<ol start=\"4\"><li>b</li></ol>")) ==
              "<ul><li>q</li></ul>" + text + "<ol start=\"4\"><li>b</li></ol>");
    }
    // A list right inside another list, which browsers show inside the item before it.
    CHECK(WithoutParagraphTags(SavedHtml("<ul><li>a</li><ul><li>b</li></ul></ul>")) ==
          "<ul><li>a<ul><li>b</li></ul></li></ul>");
    CHECK(WithoutParagraphTags(SavedHtml("<ol start=\"10\"><li>a</li><ol><li>b</li></ol></ol>")) ==
          "<ol start=\"10\"><li>a<ol><li>b</li></ol></li></ol>");
    // Not a number Markdown can write.
    CHECK(Md("<ol start=\"-3\"><li>a</li></ol>") == "\n1. a\n\n");
    CHECK(Md("<ol start=\"99999999999\"><li>a</li></ol>") == "\n1. a\n\n");
}

TEST_CASE("HTML round trip: a table whose cells hold paragraphs stays a table") {
    // Plane wraps the text of every cell in <p>.
    CHECK(SavedHtml("<table><tbody><tr><th><p>A</p></th><th><p>B</p></th></tr>"
                    "<tr><td>\n<p>1</p>\n</td><td><p>2</p>\n<p>3<br>4</p></td></tr></tbody></table>") ==
          "<table><thead><tr><th>A</th><th>B</th></tr></thead>"
          "<tbody><tr><td>1</td><td>2<br/>3<br/>4</td></tr></tbody></table>");
    CHECK(Md("<table><tr><td><p>a</p><p></p>b</td></tr></table>") == "\n\n| a<br>b |\n| --- |\n\n");
    // Text that looks like a break stays text, also after a backslash.
    const std::string literal = "<table><thead><tr><th>a&lt;br&gt;b\\&lt;br/&gt;c</th></tr></thead></table>";
    CHECK(SavedHtml(literal) == literal);
    CHECK(SavedHtml("<table><tr><th><p>a\\</p><p>b</p></th></tr></table>") ==
          "<table><thead><tr><th>a\\<br/>b</th></tr></thead></table>");
}

TEST_CASE("HtmlToMarkdown: a table cell with a block that needs its own lines falls back to the HTML") {
    for (const char* block : {"<ul><li>a</li></ul>", "<ol><li>a</li></ol>", "<pre>a</pre>", "<h2>a</h2>",
                              "<blockquote>a</blockquote>", "a<hr>"}) {
        CAPTURE(block);
        CHECK(FallsBack(std::string("<table><tr><td>") + block + "</td></tr></table>"));
    }
    CHECK_FALSE(FallsBack("<table><tr><td>a</td></tr></table><ul><li>a</li></ul>"));
}

TEST_CASE("HtmlToMarkdown: closing tags after many backslashes in a cell take linear time") {
    const auto cell = [](std::size_t count) {
        std::string html = "<table><tr><td>" + std::string(count, '\\');
        for (std::size_t i = 0; i < count; ++i)
            html += "</p>";
        html += "</td></tr></table>";
        return html;
    };
    const std::size_t count = 25000;
    const std::size_t largeCount = count * smatchet_test::kGrowthInputFactor;
    const std::string small = cell(count);
    const std::string large = cell(largeCount);
    std::string markdown;
    const double smallSeconds = smatchet_test::FastestSeconds([&] { markdown = Md(small); }, 3);
    const double largeSeconds = smatchet_test::FastestSeconds([&] { markdown = Md(large); }, 1);
    CHECK(markdown.size() < 5 * largeCount);
    // Printed on a pass too: the sharded rig's log then shows the growth each build measured.
    MESSAGE("growth at 8x input: " << largeSeconds / smallSeconds << "x (" << smallSeconds << " s, " << largeSeconds
                                   << " s)");
    // Reading the backslashes again at every tag is quadratic.
    CHECK(largeSeconds < smatchet_test::GrowthLimitSeconds(smallSeconds));
}

TEST_CASE("HtmlToMarkdown: a huge code block in a deep list is written without the list indent") {
    std::string html;
    for (int i = 0; i < 40; ++i)
        html += "<ul><li>";
    const std::size_t lines = 100000;
    html += "<pre>";
    for (std::size_t i = 0; i < lines; ++i)
        html += "a\n";
    html += "</pre>";
    CHECK(Md(html).size() < 4 * lines);
}

TEST_CASE("A | in a table cell comes back as it was, save after save") {
    const auto table = [](const std::string& first, const std::string& body) {
        return "<table><thead><tr><th>" + first + "</th><th>last</th></tr></thead><tbody><tr><td>" + body +
               "</td><td>end</td></tr></tbody></table>";
    };
    for (const char* cell : {"<code>a|b</code>", "<code>a\\|b</code>", "<code>a\\\\|b|</code>", "c\\|d", "a|b||c",
                             "\\|", "<strong>x\\|</strong>|y", "<code>p|q</code> \\| <code>|</code>",
                             "<a href=\"http://h/x|y\">l|m</a>", "one ` tick | pipe"}) {
        CAPTURE(cell);
        const std::string html = table(cell, cell);
        std::string saved = html;
        for (int save = 0; save < 3; ++save) {
            saved = SavedHtml(saved);
            CHECK(saved == html);
        }
    }
    // GitHub's reading of a typed cell.
    CHECK(MarkdownConvert::MarkdownToHtml("| `a\\|b` | c\\|d |\n| --- | --- |") ==
          "<table><thead><tr><th><code>a|b</code></th><th>c|d</th></tr></thead></table>");
    // Outside a table the backslash is part of the code.
    CHECK(MarkdownConvert::MarkdownToHtml("`a\\|b`") == "<p><code>a\\|b</code></p>");
}

TEST_CASE("HtmlSubsetToMarkdown reports the formatting it leaves out (#3313)") {
    using Names = std::vector<std::string>;
    const auto lost = [](const std::string& html) {
        Names names = {"stale"};
        bool fellBack = false;
        (void)HtmlSubsetToMarkdown(html, &fellBack, &names);
        CHECK_FALSE(fellBack);
        return names;
    };
    CHECK(lost("<p><u>a</u> <u>b</u></p>") == Names{"underline"});
    CHECK(lost("<p><span style=\"COLOR: red; background-color:#fff\">a</span></p>") ==
          Names{"textColor", "backgroundColor"});
    CHECK(lost("<p><span data-text-color=\"peach\" data-background-color='green'>a</span></p>") ==
          Names{"textColor", "backgroundColor"});
    CHECK(lost("<p style=\"text-align: center\">a</p>") == Names{"alignment"});
    CHECK(lost("<h2 align=right>a</h2>") == Names{"alignment"});
    CHECK(lost("<p><span style='text-decoration: underline'>a</span></p>") == Names{"underline"});
    CHECK(lost("<p><span style='text-decoration: line-through; font-size: 20px'>a</span></p>") ==
          Names{"strike", "font"});
    CHECK(lost("<table><tr><td colspan=\"2\">a</td></tr><tr><td>b</td><td>c</td></tr></table>") ==
          Names{"mergedCells"});

    CHECK(lost("<table><tr><th>a</th></tr><tr><th>b</th></tr></table>") == Names{"headerCells"});

    // What the tag does by itself.
    CHECK(lost("<p><strong style='font-weight: bold'>a</strong><s style='text-decoration:line-through'>b</s>"
               "<em style='font-style:italic; color: inherit !important'>c</em></p>")
              .empty());
    // What Plane writes everywhere, and values that change nothing.
    CHECK(
        lost(
            "<p class=\"editor-paragraph-block\" style=\"text-align: left\"><span style=\"color: inherit; "
            "background-color: transparent; font-weight: normal; width: 5px\">a</span> <strong>b</strong> "
            "<a target=\"_blank\" rel=\"noopener\" href=\"http://h/\">c</a></p><table><tr><td colspan=\"1\" "
            "rowspan=\"x\">d</td></tr></table><p><span style=\"junk;:;color\" data-text-color=\"default\">e</span></p>")
            .empty());
}
