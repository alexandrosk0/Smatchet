// Text in a problem report must not be read as markup by GitHub.

#include "Diagnostics/ReportTextSafety.h"

#include <doctest/doctest.h>

#include <string>

using smatchet::diagnostics::ClosingLine;
using smatchet::diagnostics::FencedBlock;
using smatchet::diagnostics::WithoutFences;

TEST_CASE("FencedBlock: nothing in the text can end the block") {
    CHECK(FencedBlock("a @someone <img src=x> #12 [l](http://x)") ==
          "```text\na @someone <img src=x> #12 [l](http://x)\n```\n");
    CHECK(FencedBlock("line\n") == "```text\nline\n```\n");
    CHECK(FencedBlock("").substr(0, 8) == "```text\n");
    CHECK(FencedBlock("```\n@someone") == "````text\n```\n@someone\n````\n");
    CHECK(FencedBlock("x `````y` z") == "``````text\nx `````y` z\n``````\n");
}

TEST_CASE("ClosingLine: nothing to add to complete text") {
    for (const char* text : {"", "it broke", "```\ncode\n```", "~~~\ncode\n~~~~  ", "<!-- note -->", "a <b> c",
                             "```inline``` text", "``\nnot a fence", "    ```\nindented code", "<prefix>", "<!-->",
                             "<pre>x</pre>", "text <!-- in a paragraph"}) {
        CAPTURE(text);
        CHECK(ClosingLine(text).empty());
    }
}

TEST_CASE("ClosingLine: what is left open is closed the way it was opened") {
    CHECK(ClosingLine("see\n```cpp\nint a;") == "```");
    CHECK(ClosingLine("~~~~\n~~~\nx") == "~~~~");
    CHECK(ClosingLine("  ```\nx") == "  ```"); // in a list item the same indent closes it there
    CHECK(ClosingLine("```\na\n```\n```\nb") == "```");
    CHECK(ClosingLine("```\n``` not a closing line") == "```");
    CHECK(ClosingLine("```\r\ncode\r\n").size() == 3);
    CHECK(ClosingLine("<!-- a\n\n```\nb\n```") == "-->"); // a fence in a comment is no fence
    CHECK(ClosingLine("```\n<!-- a\n```").empty());       // and a comment in a fence no comment
    CHECK(ClosingLine("<PRE class=x>\n\nb") == "</pre>");
    CHECK(ClosingLine("<![CDATA[ a") == "]]>");
    CHECK(ClosingLine("<?php") == "?>");
}

TEST_CASE("ClosingLine: a fence inside an HTML block is no fence") {
    CHECK(ClosingLine("<details>\n```\nlog\n\nmore\n```") == "```"); // the blank line ended the HTML: this one opens
    CHECK(ClosingLine("<details>\n\n```\nlog\n```\n</details>").empty());
    CHECK(ClosingLine("</details>\n```").empty());
    CHECK(ClosingLine("<b>\n```\n\n").empty());
    CHECK(ClosingLine("text\n<b>\n```") == "```"); // a lone tag cannot interrupt a paragraph
    CHECK(ClosingLine("<b class=x>\n```\n\n").empty());
    for (const char* noTag : {"<http://example.com>", "<step 1>", "<a@b.co>", "<1>", "<>"}) {
        CAPTURE(noTag);
        CHECK(ClosingLine(std::string(noTag) + "\n```") == "```");
    }
    CHECK(ClosingLine("<pre>\n</script>\n```\ncode") == "```"); // any of the four end tags ends it
}

TEST_CASE("WithoutFences: no line can open or close a block") {
    CHECK(WithoutFences("``` a ~~~~~ `` ~b") == "`` ` a ~~ ~~ ~ `` ~b");
    CHECK(WithoutFences(std::string(300, '`')).find("```") == std::string::npos);
    CHECK(WithoutFences("plain").size() == 5);
}
