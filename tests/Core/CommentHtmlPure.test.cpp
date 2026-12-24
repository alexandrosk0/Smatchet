#include "MarkdownConvert.h"
#include "Tracker/CommentBlobFormatPure.h"
#include "Tracker/CommentHtmlPure.h"

#include <doctest/doctest.h>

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
        {"<picture><source srcset='x'><img alt=\"a *b*\" src=x></picture>", "a \\*b\\*\n\n"},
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
        {"", ""},
    };
    for (const Case& c : cases) {
        CAPTURE(c.in);
        CHECK(CommentHtmlToMarkdown(c.in) == c.out);
    }
}

TEST_CASE("Only a body that holds HTML has its tags removed (#3168)") {
    CHECK(CommentBodyDisplayMarkdown("use the <summary> tag") == "use the <summary> tag");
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

TEST_CASE("A code block in a list item is closed once, and the text after it keeps its line breaks (#3168)") {
    CHECK(CommentBodyDisplayMarkdown("text\n- <pre>x\ny</pre>\na\nb", true) ==
          "text  \n- ```\n  x\n  y\n  ```\n\na  \nb");
    CHECK(CommentBodyDisplayMarkdown("1. ```\n   x\n   ```\na\nb") == "1. ```\n   x\n   ```\na  \nb");
    CHECK(CommentBodyDisplayMarkdown("- ```\n  x") == "- ```\n  x\n  ```");
    CHECK(CommentBodyDisplayMarkdown("- ```\n  x\na\nb") == "- ```\n  x\na  \nb"); // the item ends the block
    // Only a list that starts at 1 can start right after text, so this body ends in an open block, which is closed.
    CHECK(CommentBodyDisplayMarkdown("Steps:\n2. ```\n   x\n   ```") == "Steps:  \n2. ```  \n   x  \n   ```\n   ```");
    CHECK(CommentBodyDisplayMarkdown("Steps:\n1. ```\n   x\n   ```") == "Steps:  \n1. ```\n   x\n   ```");
    CHECK(CommentBodyDisplayMarkdown("1. a\n2. ```\n   x\n   ```") == "1. a  \n2. ```\n   x\n   ```");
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
        "<",           "<!--",  "x<!-- ",      "<p ",    "`",           "` `` ",      "<a b=\"",
        "<br>",        "<p>",   "<li>",        "x <td>", "[!",          "| <br>",     "\\",
        "<p a='",      "> <p>", "- <p>",       "`\n \n", "\n    ```\n", "a|b\n",      "]<b>(",
        "[x](<b></b>", "<pre>", "<pre></pre>", "<<b>",   "<pre><nope>", "<h2>\n```\n"};
    for (const std::string& part : parts) {
        CAPTURE(part);
        // Also after a long line start, which a tag must not read again each time.
        for (const std::string& lead : {std::string("a "), std::string(100000, '>'), "-" + std::string(100000, ' '),
                                        "|" + std::string(100000, ' ')}) {
            std::string body = lead;
            while (body.size() < 200000)
                body += part;
            body += "</pre>";
            const auto start = std::chrono::steady_clock::now();
            const std::string out = CommentHtmlToMarkdown(body);
            const std::chrono::duration<double> took = std::chrono::steady_clock::now() - start;
            CHECK(out.size() <= body.size() * 8);
            CHECK(took.count() < 2.0); // quadratic time over 200 KB takes far longer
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
