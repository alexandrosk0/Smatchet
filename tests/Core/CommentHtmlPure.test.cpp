#include "MarkdownConvert.h"
#include "Tracker/CommentBlobFormatPure.h"
#include "Tracker/CommentHtmlPure.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

using smatchet::tracker::CommentBodyDisplayMarkdown;
using smatchet::tracker::CommentHtmlToMarkdown;

TEST_CASE("CommentHtmlToMarkdown drops markup and keeps the text (#3168)") {
    struct Case {
        const char* in;
        const char* out;
    };
    const std::vector<Case> cases = {
        {"a <!-- hidden\nlines --> b", "a  b"},
        {"text\n<!-- never closed\nmore", "text\n"},
        {"a <!-- b", "a <!-- b"},
        {"<details>\n<summary>More <b>info</b></summary>\n\nbody\n</details>\nafter", "More info\n\n\nbody\n\nafter"},
        {"<h3 align=\"center\">\n Title</h3>\ntext", "### Title\n\ntext"},
        {"one<br>two<br/>three", "one\ntwo\nthree"},
        {"<ul><li>a</li><li>b</li></ul>", "- a\n- b\n\n"},
        {"<picture><source srcset='x'><img alt=\"a *b*\" src=x></picture>", "a \\*b\\*"},
        {"press <kbd>Ctrl</kbd>+<a href=\"https://x.y/?a>b\">C</a>", "press Ctrl+C"},
        {"|a<br>b|c|", "|a<br>b|c|"},
        {"> [!IMPORTANT]\n> read", "> **Important**\n> read"},
        {"[!IMPORTANT]", "[!IMPORTANT]"},
        {"> [!OTHER]", "> [!OTHER]"},
        // Not markup.
        {"std::vector<int> v; a < b > c", "std::vector<int> v; a < b > c"},
        {"\\<br> `<br>` ``<p>`<p>``", "\\<br> `<br>` ``<p>`<p>``"},
        {"```html\n<p>x</p>\n<!-- c -->\n```\n<p>y", "```html\n<p>x</p>\n<!-- c -->\n```\n\ny"},
        {"~~~\n```\n<p>\n~~~", "~~~\n```\n<p>\n~~~"},
        {"<https://x.y> <me@x.y> <p", "<https://x.y> <me@x.y> <p"},
        // By the CommonMark grammar these are not tags, so GitHub shows them.
        {"DROP TABLE <table_name>; use <source_dir>", "DROP TABLE <table_name>; use <source_dir>"},
        {"#include <header.h> and <table.cpp>", "#include <header.h> and <table.cpp>"},
        {"mail <a@b.com> or <code@x.io>", "mail <a@b.com> or <code@x.io>"},
        {"std::pair<a, b> x; map<a::B>", "std::pair<a, b> x; map<a::B>"},
        {"if (a <b && c> d) x </p x>", "if (a <b && c> d) x </p x>"},
        {"<p/ > <a href=>", "<p/ > <a href=>"},
        // Code in a list, in a quote and by indentation.
        {"- ```html\n  <p>x</p>\n\n  <b>y</b>\n  ```\n\nafter <b>bold</b>",
         "- ```html\n  <p>x</p>\n\n  <b>y</b>\n  ```\n\nafter bold"},
        {"1. a\n\n    ```\n    <p>x</p>\n    ```\n", "1. a\n\n    ```\n    <p>x</p>\n    ```\n"},
        {"> ```\n> <p>x</p>\nout <b>b</b>", "> ```\n> <p>x</p>\nout b"},
        {"- ```\n  <b>\nout <b>b</b>", "- ```\n  <b>\nout b"},
        {"a\n\n    <p>one</p>\n\n    <p>two</p>\nb <b>c</b>", "a\n\n    <p>one</p>\n\n    <p>two</p>\nb c"},
        {"- a\n\n    <b>text</b> of the item", "- a\n\n    text of the item"},
        // Line ends of the GitHub site, and a backtick that has no partner in its paragraph.
        {"stray ` tick\r\n\r\n<p>one</p>\r\n\r\nnext ` tick", "stray ` tick\n\none\n\n\nnext ` tick"},
        {"stray ` tick\n  \n<b>one</b> ` tick", "stray ` tick\n  \none ` tick"},
        // Tables.
        {"| a | <ul><li>timeout</li><li>crash</li></ul> |", "| a |  timeout<br>crash  |"},
        {"a | b\n--|--\nx<br>y | z", "a | b\n--|--\nx<br>y | z"},
        {"x|y<br>z", "x|y\nz"},
        // A block in a quote or a list item stays in it.
        {"> <details><summary>More</summary>text", "> More\n>\n> text"},
        {"> a<br>b", "> a\n> b"},
        {"- <p>x</p>", "- x\n\n"},
        // Removed markup does not turn its neighbours into a link, an image or a mention.
        {"[x]<b></b>(http://e.com)", "[x]\\(http://e.com)"},
        {"[@Bob]<!-- -->(mention:123)", "[@Bob]\\(mention:123)"},
        {"!<b></b>[x](http://e.com)", "!\\[x](http://e.com)"},
        {"[x](<b></b>http://e.com)", "[x]\\(http://e.com)"},
        {"[x](http://e.com <!-- -->\"t\")", "[x]\\(http://e.com \"t\")"},
        {"[@Bob](<b></b>mention:123)", "[@Bob]\\(mention:123)"},
        {"<<b></b>https://e.com>", "\\<https://e.com>"},
        {"[x](http://e.com) <b>y</b>", "[x](http://e.com) y"},
        // The text of a <pre> is code.
        {"log:\n<pre>\ndef __init__(self):\n    return *a &lt; <b>b</b>\n# note\n</pre>\nend",
         "log:\n\n```\ndef __init__(self):\n    return *a < b\n# note\n```\n\nend"},
        {"text\n- <pre>x\ny</pre>\nafter", "text\n- ```\n  x\n  y\n  ```\n\nafter"},
        {"<li><pre>x</pre></li>", "- ```\n  x\n  ```\n\n"},
        {"<li>\n\n  loose\n\n</li>", "- loose\n\n"},
        {"<PRE>x</PRE>", "```\nx\n```\n\n"},
        {"<pre>a <nope> *b*</pre>", "a <nope> *b*\n\n"},
        {"<pre>never *closed*", "never *closed*"},
        // A fence after an item or heading tag stays a fence.
        {"<li>\n\n  ```js\n  code <b>x</b>\n\n  <p>y</p>\n  ```\n\n</li>\n\nafter <b>it</b>",
         "- \n\n  ```js\n  code <b>x</b>\n\n  <p>y</p>\n  ```\n\n\n\nafter it"},
        {"<h2>\n```\n<b>\n```", "## \n```\n<b>\n```"},
        // Marks that change what the text says.
        {"<del>old</del> new 10<sup>6</sup>", "~~old~~ new 10^6"},
        {"<del>a</del><del>b</del> c", "~~ab~~ c"},
        {"<del>a</del><del><li>b", "~~a\n- b"},
        {"|<del>a</del><del><li>b", "|~~a<br>b"},
        {"|<h2>T</h2>y|", "| T y|"},
        // Comments.
        {"<!-->\nhello", "\nhello"},
        {"a <!-- b\n\nc --> d", "a <!-- b\n\nc --> d"},
        {"a<br><!-- x\n\nrest", "a\n<!-- x\n\nrest"},
        {"<b></b><!-- x\n\nrest", "<!-- x\n\nrest"},
        {"a\n    <!-- x\n\nrest", "a\n    <!-- x\n\nrest"},
        // Indented HTML, whose text holds a '>'.
        {"<div>\n        <p>1.0 -> 1.1<br>ok</p>\n</div>", "1.0 -> 1.1\nok\n\n"},
        {"<details>\n  <summary>CI > Build log</summary>\n        <p>x</p>\n</details>", "CI > Build log\n\nx\n\n"},
        {"<pre a=\"</pre>\">hello\nworld</pre>", "```\nhello\nworld\n```\n\n"},
        {"<pre>a</president> b</pre>", "a</president> b\n\n"},
        // Images: one without a description still leaves a trace, one with an empty description is decoration.
        {"<img width=\"500\" src=\"https://x/y.png\">", "\\[image\\]"},
        {"**Risk:** <picture><img alt=\"\"></picture> Moderate", "**Risk:**  Moderate"},
        {"a<wbr>b", "ab"},
        // Removed markup does not make a link definition, which the preview would not show.
        {"<b></b>[admin]: http://e.com\n\nAsk [admin]", "[admin]\\: http://e.com\n\nAsk [admin]"},
        {"[S]:<b></b> http://e.com\n\n[S]", "[S]\\: http://e.com\n\n[S]"},
        {"[S]: http://e.com <b></b>\"t\"", "[S]\\: http://e.com \"t\""},
        {"[S]:\n<b></b>http://e.com", "[S]\\:\nhttp://e.com"},
        {"<br>[NOTE]:deprecated", "\n[NOTE]\\:deprecated"},
        {"[S]: http://e.com\n\n<b>x</b> [S]", "[S]: http://e.com\n\nx [S]"},
        // Nor a block of the text after it.
        {"<b></b>~~~shown\nmore", "\\~~~shown\nmore"},
        {"<b></b>```shown\nmore", "\\```shown\nmore"},
        {"``<b></b>`\nx", "``\\`\nx"},
        {"<b></b>|a|b|\n|-|", "\\|a|b|\n|-|"},
        {"<div># x</div>", "\\# x\n\n"},
        {"<p>1. x</p>", "1\\. x\n\n"},
        {"<p>\n- x</p>", "- x\n\n"},
        {"<b>**x**</b> <b></b>#1", "**x** #1"},
        // A tag or comment does not reach over the end of its paragraph or list item.
        {"hi <b title=\"x\n\nshown\n\n\">ok</b>", "hi <b title=\"x\n\nshown\n\n\">ok"},
        {"- <b title=\"\n- shown\n\">x", "- <b title=\"\n- shown\n\">x"},
        {"- a <!--\n- shown -->", "- a <!--\n- shown -->"},
        {"> <img\n>  alt=\"a\">", "> <img\n>  alt=\"a\">"},
        {"<img\n  alt=\"a\"\n  src=x>", "a"},
        {"<p align=\"center\">\n  <img\n    alt=\"a\"\n  >\n</p>", "  a\n\n"},
        {"<p\n  align=\"center\"\n>a</p>", "a\n\n"},
        // Text that a tag or comment over several lines would hide, though GitHub shows it.
        {"> hi <b title=\"\n>\n> shown\n>\n> \">x", "> hi <b title=\"\n>\n> shown\n>\n> \">x"},
        {"hi <b title=\"\n***\nshown\n\">x", "hi <b title=\"\n***\nshown\n\">x"},
        {"hi <!--\n***\nshown\n-->x", "hi <!--\n***\nshown\n-->x"},
        {"hi <b title=\"\nshown\n---\nshown\n\">x", "hi <b title=\"\nshown\n---\nshown\n\">x"},
        {"hi <b title='\n<div>\nshown\n'>x", "hi <b title='\n\nshown\n'>x"},
        {"# Title <b x=\"\nshown\">y", "# Title <b x=\"\nshown\">y"},
        {"# <!--\nshown\n-->z", "# <!--\nshown\n-->z"},
        {"a <!--\n1. shown -->", "a <!--\n1. shown -->"},
        {"- <div>\ntext <b title=\"\n- shown\n\">x", "- \ntext <b title=\"\n- shown\n\">x"},
        {"<pre>x</pre>\ntext <b title=\"\n- shown\n\">y", "```\nx\n```\n\ntext <b title=\"\n- shown\n\">y"},
        {"a <!--\nhidden\n--> b", "a  b"},
        {"<p>a <!--\n- hidden\n--></p>", "a\n\n"},
        {"[a]: x[b]:<b id=\"q\"></b>\n\n[a]", "[a]\\: x[b]\\:\n\n[a]"},
        {"<s></s>shown\nrest", "shown\nrest"},
        {"<s>~~~shown\nrest", "\\~~~shown\nrest"},
        {"hi <s><b></b></s>x", "hi x"},
        {"<li>~~done~~</li>", "- \\~\\~done\\~\\~"},
        {"a<br>~~old~~ new", "a\n~~old~~ new"},
        {"<b></b> ~~~shown\nrest", " \\~~~shown\nrest"},
        {"<b></b> ```shown\nrest", " \\```shown\nrest"},
        {"<b></b> - item", " \\- item"},
        {"```shown<br>`\nrest", "\\```shown\n`\nrest"},
        // The same for tables, wide list markers and code; and what is one paragraph on GitHub stays one here.
        {"a|b\n-|-\nc <!--|d\nshown|e-->z", "a|b\n-|-\nc <!--|d\nshown|e-->z"},
        {"a|b\n:-|-\nc <b x=\"|d\nshown|e\">z", "a|b\n:-|-\nc <b x=\"|d\nshown|e\">z"},
        {"a <b x=\"|c\n:-|-\nshown|d\">z", "a <b x=\"|c\n:-|-\nshown|d\">z"},
        {"a <!--\n# shown -->", "a <!--\n# shown -->"},
        {"a <!--\n<div>shown\n-->", "a <!--\n\nshown\n-->"},
        {"a ```\n```x\n<!-- shown -->\n```\nend", "a ```\n```x\n<!-- shown -->\n```\nend"},
        {"1. <div>\n  text <b title=\"\n- shown\n\">x", "1. \n  text <b title=\"\n- shown\n\">x"},
        {"-\t<div>\n  text <b title=\"\n- shown\n\">x", "-\t\n  text <b title=\"\n- shown\n\">x"},
        {"a<br>```shown\nb```\nrest", "a\n\\```shown\nb```\nrest"},
        {"Thanks! <!--\n_internal_\n**note**\n#12 <b>q</b>\n<b>q</b>\n--> bye", "Thanks!  bye"},
        {"#12 <a\nhref=\"u\">x</a>", "#12 x"},
        {"> a <!--\n> hidden\n> --> b", "> a  b"},
        // A list marker that is none, code indented by a tab or behind a marker, and markers in a row.
        {"Steps:\n3) <!-- \n\nshown\n\nshown", "Steps:\n3) <!-- \n\nshown\n\nshown"},
        {"-     <!--\n\nshown", "-     <!--\n\nshown"},
        {">     <!--\n\nshown", ">     <!--\n\nshown"},
        {"-\t\t<!--\n\nshown", "-\t\t<!--\n\nshown"},
        {"text\n2. <div> x <b title=\"\n- shown\n\">y", "text\n2.  x <b title=\"\n- shown\n\">y"},
        {"> text\n> 2. <!--\n\nshown", "> text\n> 2. <!--\n\nshown"},
        {"x\n\n\tif (a <b> c) {\n\t<!-- keep -->\n\t}\n", "x\n\n\tif (a <b> c) {\n\t<!-- keep -->\n\t}\n"},
        {"hi <!--\nshown|-->q\n-|-\n", "hi <!--\nshown|-->q\n-|-\n"},
        {"```a`b<div>\nc```", "```a`b<div>\nc```"},
        {"Steps:\n1) <!-- \n\nhidden --> a", "Steps:\n1)  a"},
        {"- a\n3) <!-- hidden\nhidden --> a", "- a\n3)  a"},
        {"- - <b></b>~~~shown\nrest", "- - \\~~~shown\nrest"},
        {"> - 1. <b></b>```shown\nrest", "> - 1. \\```shown\nrest"},
        {"- - <b></b>- shown", "- - \\- shown"},
        // An item with another number is one where no text is open before it.
        {"```\nx\n```\n2. a\n\n    <b>y</b>", "```\nx\n```\n2. a\n\n    y"},
        {"<!-- m -->\n2. a\n\n    <b>y</b>", "\n2. a\n\n    y"},
        {"text\n---\n2. a\n\n    <b>y</b>", "text\n---\n2. a\n\n    y"},
        {"> a\n2. a\n\n    <b>y</b>", "> a\n2. a\n\n    y"},
        {"a|b\n-|-\n2. a\n\n    <b>y</b>", "a|b\n-|-\n2. a\n\n    y"},
        {"<div>\nx\n2. a\n\n    <b>y</b>", "x\n2. a\n\n    y"},
        {"text\n01. a\n\n    <b>y</b>", "text\n01. a\n\n    y"},
        // A number below a line that may be text: its comment hides no more than one within a line.
        {"- a\n  2. <!--\n\nshown", "- a\n  2. <!--\n\nshown"},
        {"1. a\n   3. <!--\n\nshown", "1. a\n   3. <!--\n\nshown"},
        {"- a\n# h\ntext\n2. <!--\n\nshown", "- a\n# h\ntext\n2. <!--\n\nshown"},
        {"> - a\n>\n> text\n> 2. <!--\n\nshown", "> - a\n>\n> text\n> 2. <!--\n\nshown"},
        {"**\n2. <!--\n\nshown", "**\n2. <!--\n\nshown"},
        {"<x@y.z> a\n2. <!--\n\nshown", "<x@y.z> a\n2. <!--\n\nshown"},
        {"```a`b\n2. <!--\n\nshown", "\\```a`b\n2. <!--\n\nshown"},
        {"1. a\n2. <!-- hidden --> b", "1. a\n2.  b"},
        {"1. a\n\n2. <!--\n\nhidden --> b", "1. a\n\n2.  b"},
        {"", ""},
    };
    for (const Case& c : cases) {
        CAPTURE(c.in);
        CHECK(CommentHtmlToMarkdown(c.in) == c.out);
    }
}

TEST_CASE("Text in an HTML block is not Markdown, as on GitHub (#3544)") {
    struct Case {
        const char* in;
        const char* out;
    };
    const std::vector<Case> cases = {
        {"<summary>__tests__/a.js</summary>", "\\_\\_tests\\_\\_/a.js\n\n"},
        {"<table><tr><td>`a`</td><td>*b* ~~c~~</td></tr></table>", " \\`a\\`  \\*b\\* \\~\\~c\\~\\~\n\n"},
        {"<div>\nC:\\_x [a](http://e.com)\n* b", "C:\\\\\\_x \\[a\\](http://e.com)\n\\* b"},
        // Up to the next blank line, also behind the end tag.
        {"<p>_a_</p>\n_b_\n\n_c_", "\\_a\\_\n\n\\_b\\_\n\n_c_"},
        // A blank line ends it in a quote too, whether or not a list came before, and also behind a tag.
        {"> <details>\n> <summary>_x_</summary>\n>\n> **b** [t](https://e.com)",
         "> \n> \\_x\\_\n>\n>\n> **b** [t](https://e.com)"},
        {"> - a\n>\n> <details>\n> _x_\n>\n> _y_", "> - a\n>\n> \n> \\_x\\_\n>\n> _y_"},
        {"<li>\n\n**b**", "- **b**"},
        {"<h2>\n\n**b**", "## **b**"},
        {"<div>_a_\n<!-- x\n\n -->_b_", "\\_a\\_\n_b_"},
        // Not at the '>' of a tag that stands on a line of its own.
        {"<p\n  align=\"center\"\n>\n_x_", "\\_x\\_"},
        // A tag or comment does not reach over that blank line, however deep the quote is.
        {">>>>>>>>> <div>a\n>>>>>>>>> x <b title=\"\n>>>>>>>>>\n>>>>>>>>> SHOWN\n>>>>>>>>> \">y",
         ">>>>>>>>>\n\na\n>>>>>>>>> x <b title=\"\n>>>>>>>>>\n>>>>>>>>> SHOWN\n>>>>>>>>> \">y"},
        {">>>>>>>>> <div>a\n>>>>>>>>> x <!--\n>>>>>>>>>\n>>>>>>>>> SHOWN\n>>>>>>>>> -->y",
         ">>>>>>>>>\n\na\n>>>>>>>>> x <!--\n>>>>>>>>>\n>>>>>>>>> SHOWN\n>>>>>>>>> -->y"},
        {"- > <div> x <b title=\"\n  >\n  > SHOWN\n  > \">y", "- >  x <b title=\"\n  >\n  > SHOWN\n  > \">y"},
        // It ends with its quote or list item.
        {"> > <div>_x_\n> _y_", "> > \\_x\\_\n> _y_"},
        {"> - <div>_x_\n> _y_", "> - \\_x\\_\n> _y_"},
        // Tags keep their meaning in it.
        {"<p><s>_a_</s><br>`b`", "~~\\_a\\_~~\n\\`b\\`"},
        // An address is text too. A '_' within a word, and a ']' behind the address, would only break its link.
        {"<p>https://e.com/a_b/__c__/d", "https://e.com/a_b/\\_\\_c\\_\\_/d"},
        {"<p>[https://e.com] https://e.com)**b**", "\\[https://e.com] https://e.com)\\*\\*b\\*\\*"},
        {"<p>https://e.com/[x](https://f.com)", "https://e.com/\\[x](https://f.com)"},
        // In <...> a backslash would be part of the address.
        {"<p><https://e.com/_x_> <https://e.com _y_", "<https://e.com/_x_> <https://e.com \\_y\\_"},
        // Within a word a '_' marks nothing, and a mail address with a backslash would be another one.
        {"<p>a_b@e.com www.e.com/a_b", "a_b@e.com www.e.com/a_b"},
        // Not an HTML block: the tag stands within a line, or is not a block tag.
        {"see <div>_a_</div>", "see\n\n_a_\n\n"},
        {"<b>x</b> _a_", "x _a_"},
        // A code block in it is still drawn as one, which is what its writer meant.
        {"<details>\n```\na_b\n```\n</details>", "```\na_b\n```\n\n"},
        {"<pre>a_b</pre>", "```\na_b\n```\n\n"},
    };
    for (const Case& c : cases) {
        CAPTURE(c.in);
        CHECK(CommentHtmlToMarkdown(c.in) == c.out);
    }
}

TEST_CASE("Only a body that holds HTML has its tags removed (#3168)") {
    CHECK(CommentBodyDisplayMarkdown("use the <summary> tag", false) == "use the <summary> tag");
    CHECK(CommentBodyDisplayMarkdown("<p>x</p>", true).find('<') == std::string::npos);

    // The flag survives the stored thread, and the tooltip blob uses it.
    TrackerIssueComment comment;
    comment.Author = "bot";
    comment.Body = "<!-- marker -->\nhello <b>you</b>";
    comment.BodyHasHtml = true;
    std::vector<TrackerIssueComment> back;
    REQUIRE(smatchet::tracker::ParseCommentThread(smatchet::tracker::SerializeCommentThread({comment}), back));
    REQUIRE(back.size() == 1);
    CHECK(back[0].BodyHasHtml);
    CHECK(back[0].Body == comment.Body);
    const std::string blob = smatchet::tracker::FormatCommentBlob(back);
    CHECK(blob.find("hello you") != std::string::npos);
    CHECK(blob.find("marker") == std::string::npos);
}

TEST_CASE("The comments tooltip fetches a thread once: when none is stored, or an older version stored HTML (#3168)") {
    using smatchet::tracker::ShouldFetchCommentsForTooltip;
    TrackerIssueComment comment;
    comment.Body = "says \"html\":true";
    const std::string old = smatchet::tracker::SerializeCommentThread({comment});
    comment.BodyHasHtml = true;
    const std::string current = smatchet::tracker::SerializeCommentThread({comment});
    const std::string gitHub = "GitHub@github.com/o/r";
    CHECK(ShouldFetchCommentsForTooltip(true, false, gitHub, "", ""));
    CHECK(ShouldFetchCommentsForTooltip(true, false, "Jira", "", ""));
    CHECK(ShouldFetchCommentsForTooltip(true, false, gitHub, "blob", old));
    CHECK_FALSE(ShouldFetchCommentsForTooltip(true, false, gitHub, "blob", current)); // what the fetch leaves
    CHECK_FALSE(ShouldFetchCommentsForTooltip(true, false, gitHub, "blob", ""));      // too large to store
    CHECK_FALSE(ShouldFetchCommentsForTooltip(true, false, "Jira@x.atlassian.net#1", "blob", old));
    for (const std::string& blob : {std::string(), std::string("blob")}) {
        CHECK_FALSE(ShouldFetchCommentsForTooltip(true, true, gitHub, blob, old));
        CHECK_FALSE(ShouldFetchCommentsForTooltip(false, false, gitHub, blob, old));
    }
}

TEST_CASE("Deep quotes do not multiply a comment (#3168)") {
    std::string body(30, '>');
    body += 'a';
    while (body.size() < 65000)
        body += "<p>a";
    CHECK(CommentHtmlToMarkdown(body).size() <= body.size() * 3);
    CHECK(CommentHtmlToMarkdown(">>>a<br>b") == ">>>a\n>>> b");
}

TEST_CASE("A code block in a list item is closed once, and the text after it keeps its line breaks (#3168)") {
    CHECK(CommentBodyDisplayMarkdown("text\n- <pre>x\ny</pre>\na\nb", true) ==
          "text  \n- ```\n  x\n  y\n  ```\n\na  \nb");
    CHECK(CommentBodyDisplayMarkdown("1. ```\n   x\n   ```\na\nb", false) == "1. ```\n   x\n   ```\na  \nb");
    CHECK(CommentBodyDisplayMarkdown("- ```\n  x", false) == "- ```\n  x\n  ```");
    CHECK(CommentBodyDisplayMarkdown("- ```\n  x\na\nb", false) == "- ```\n  x\na  \nb"); // the item ends the block
    // Only a list that starts at 1 can start right after text, so this body ends in an open block, which is closed.
    CHECK(CommentBodyDisplayMarkdown("Steps:\n2. ```\n   x\n   ```", false) ==
          "Steps:  \n2. ```  \n   x  \n   ```\n   ```");
    CHECK(CommentBodyDisplayMarkdown("Steps:\n1. ```\n   x\n   ```", false) == "Steps:  \n1. ```\n   x\n   ```");
    CHECK(CommentBodyDisplayMarkdown("1. a\n2. ```\n   x\n   ```", false) == "1. a  \n2. ```\n   x\n   ```");
}

TEST_CASE("CommentHtmlToMarkdown does not repeat a wide line start (#3168)") {
    const std::string blanks(2000, ' ');
    for (const std::string& lead : {"-" + blanks, "a\n" + blanks + "- ", "> -" + blanks}) {
        std::string body = lead + "<pre>";
        for (int i = 0; i < 1000; ++i)
            body += "x\n";
        body += "</pre>";
        CHECK(CommentHtmlToMarkdown(body).size() <= body.size() * 2);
    }
}

TEST_CASE("CommentHtmlToMarkdown stays fast on hostile input (#3168)") {
    const std::vector<std::string> parts = {
        "<",           "<!--",   "x<!-- ",      "<p ",       "`",           "` `` ",       "<a b=\"",
        "<br>",        "<p>",    "<li>",        "x <td>",    "[!",          "| <br>",      "\\",
        "<p a='",      "> <p>",  "- <p>",       "`\n \n",    "\n    ```\n", "a|b\n",       "]<b>(",
        "[x](<b></b>", "<pre>",  "<pre></pre>", "<<b>",      "<pre><nope>", "<h2>\n```\n", "<pre a=\"</pre>\">x\n",
        "[a]:<b>",     "<b>1. ", "<b>|",        "<p\n>",     "<b>```",      "x<!--\n",     "> x<!--\n",
        "<s></s>",     "<s>~",   "[a]:",        "- <div>\n", "<!-- ",       "x<!-- <p\n>", "a ``` b\n"};
    // The endings are what a search from each part could run to: in the same block, and behind the start of another
    // one. The long line starts are ones a tag must not read again each time.
    struct Shape {
        const char* Lead;
        char Fill; // follows the lead over half the size, or '\0'
        const char* Ending;
    };
    const char* const kRefused = "</pre>\n- -->\">";
    const Shape shapes[] = {{"a ", '\0', "-->"},  {"a ", '\0', kRefused}, {"# ", '\0', kRefused},
                            {">", '>', kRefused}, {"-", ' ', kRefused},   {"|", ' ', kRefused}};
    for (const std::string& part : parts) {
        CAPTURE(part);
        for (const Shape& shape : shapes) {
            CAPTURE(shape.Lead);
            CAPTURE(shape.Ending);
            const auto seconds = [&part, &shape](std::size_t size) {
                std::string body = shape.Lead;
                if (shape.Fill != '\0')
                    body.append(size / 2, shape.Fill);
                while (body.size() < size)
                    body += part;
                body += shape.Ending;
                const auto start = std::chrono::steady_clock::now();
                const std::string out = CommentHtmlToMarkdown(body);
                const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
                CHECK(out.size() <= body.size() * 8);
                return took.count();
            };
            // Compares two sizes, because a sanitizer build is a hundred times slower than a release build: four times
            // the text takes about four times as long, and sixteen times when the work is quadratic.
            std::size_t size = 5000;
            double once = seconds(size);
            while (once < 0.01 && size < 50000) {
                size *= 2;
                once = seconds(size);
            }
            const double limit = once * 10 + 0.1;
            double fourTimes = seconds(size * 4);
            for (int retry = 0; retry < 9 && fourTimes >= limit; ++retry)
                fourTimes = (std::min)(fourTimes, seconds(size * 4)); // the machine may have been busy
            CHECK(fourTimes < limit);
        }
    }
}

TEST_CASE("A comment never takes the one after it into its code block") {
    const char* const bodies[] = {
        "<td><td><td><td>```",  // removed tags leave blanks in front of the fence
        "<b></b>    ```",       //
        "    ```",              // the preview has no indented code: any indent opens a block
        "hi\n\t```",            //
        "- ```\n```",           // a closing fence outside the item still ends the block
        "-\t```\n\tx",          // a tab after the marker
        "-      ```\n       x", // many blanks after it
        "-      ```\n       x\n       ```\nmore",
        "-\t```\n    x\n    ```\nmore", // a tab goes to the next multiple of four
        "- ```\n```\ntext\n2. ```\n   x\n   ```",
        "- text\n    ```\n    code\n\nplain", // the item ends, and the block that was never closed with it
        "1. Run:\n    ```\n    code\n\nThen it fails.",
        "-   \n  ```\n  x\n\nplain", // a marker alone on its line: its text starts one blank on
        "1. a\n  ```\n  x\n  ```",   // not indented to the item's text, so not in the item
        "Steps:\n2. ```\n   x\n   ```",
    };
    for (const char* body : bodies) {
        CAPTURE(body);
        const std::string md = smatchet::tracker::CloseOpenCodeFence(CommentHtmlToMarkdown(body)) + "\n\nnext";
        CHECK(MarkdownConvert::MarkdownToHtml(md).find("<p>next</p>") != std::string::npos);
    }
}
