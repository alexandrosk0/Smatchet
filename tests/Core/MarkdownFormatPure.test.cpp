// Ctrl+B / Ctrl+I on a Markdown text box (Ui/MarkdownFormatPure.h). Texts are written with [ ] around the selection and
// | for a caret, before and after.

#include "Ui/MarkdownFormatPure.h"

#include <doctest/doctest.h>

#include <cstddef>
#include <string>

using smatchet::ui::FormatEdit;
using smatchet::ui::InlineFormat;

namespace {

std::string Press(const std::string& marked, InlineFormat format) {
    std::string text;
    std::size_t start = 0;
    std::size_t end = 0;
    for (const char c : marked) {
        if (c == '[' || c == '|') {
            start = text.size();
        }
        if (c == ']' || c == '|') {
            end = text.size();
        }
        if (c != '[' && c != ']' && c != '|') {
            text.push_back(c);
        }
    }
    const FormatEdit edit = smatchet::ui::ToggleInlineFormat(text, start, end, format);
    if (!edit.Changed) {
        return "<unchanged>";
    }
    text.replace(edit.Begin, edit.End - edit.Begin, edit.Text);
    if (edit.SelStart == edit.SelEnd) {
        return text.insert(edit.SelStart, "|");
    }
    text.insert(edit.SelEnd, "]");
    return text.insert(edit.SelStart, "[");
}

std::string Bold(const std::string& marked) { return Press(marked, InlineFormat::Bold); }
std::string Italic(const std::string& marked) { return Press(marked, InlineFormat::Italic); }

} // namespace

TEST_CASE("Markdown format: a selection gains its marks and a second press takes them off") {
    CHECK(Bold("a [word] b") == "a **[word]** b");
    CHECK(Bold("a **[word]** b") == "a [word] b");
    CHECK(Italic("a [word] b") == "a *[word]* b");
    CHECK(Italic("a *[word]* b") == "a [word] b");
    CHECK(Bold("[all of it]") == "**[all of it]**");
}

TEST_CASE("Markdown format: marks inside the selection come off too") {
    CHECK(Bold("[**word**]") == "[word]");
    CHECK(Italic("[*word*]") == "[word]");
    CHECK(Bold("[**one** and **two**]") == "[one and two]");
    CHECK(Bold("[one **two** three]") == "**[one two three]**");
}

TEST_CASE("Markdown format: bold and italic do not mistake each other's marks") {
    CHECK(Italic("**[word]**") == "***[word]***");
    CHECK(Bold("*[word]*") == "***[word]***");
    CHECK(Italic("***[word]***") == "**[word]**");
    CHECK(Bold("***[word]***") == "*[word]*");
    CHECK(Italic("[a **b** c]") == "*[a **b** c]*");
}

TEST_CASE("Markdown format: spaces at the ends stay outside the marks") {
    CHECK(Bold("a[ word ]b") == "a **[word]** b");
    CHECK(Bold("a[   ]b") == "<unchanged>");
    CHECK(Bold("[**]") == "<unchanged>");
}

TEST_CASE("Markdown format: several lines are marked one by one, after their list marker") {
    CHECK(Bold("[one\n\ntwo]") == "**[one**\n\n**two]**");
    CHECK(Bold("**[one**\n\n**two]**") == "[one\n\ntwo]");
    CHECK(Bold("[* one\n* two\n1. three\n## four\n> five]") ==
          "* **[one**\n* **two**\n1. **three**\n## **four**\n> **five]**");
    CHECK(Italic("[* one\n- 2 * 3]") == "* *[one*\n- *2 * 3]*");
    // One line has the marks and one has not: both end up with them.
    CHECK(Bold("[**one**\ntwo]") == "**[one**\n**two]**");
}

TEST_CASE("Markdown format: nested markers, task boxes and code fences stay as they are") {
    CHECK(Bold("[> - item]") == "> - **[item]**");
    CHECK(Bold("  [* one]") == "  * **[one]**");
    CHECK(Bold("[```cpp\nint x;\n```]") == "```cpp\n**[int x;]**\n```");
    CHECK(Bold("[```cpp]") == "<unchanged>");
    // Press() reads [ ] as the selection, so a task line goes in directly.
    const std::string task = "- [ ] task";
    const FormatEdit edit = smatchet::ui::ToggleInlineFormat(task, 0, task.size(), InlineFormat::Bold);
    CHECK(edit.Begin == 6);
    CHECK(edit.Text == "**task**");
}

TEST_CASE("Markdown format: with only a caret, marks go in, come out, or are stepped over") {
    CHECK(Bold("a |") == "a **|**");
    CHECK(Bold("a **|**") == "a |");
    CHECK(Italic("|") == "*|*");
    CHECK(Italic("*|*") == "|");
    CHECK(Italic("**|**") == "***|***");
    CHECK(Bold("**word|** b") == "**word**| b");
    CHECK(Italic("*word|*") == "*word*|");
    CHECK(Bold("a |**word**") == "a **|****word**");
}

TEST_CASE("Markdown format: text beyond ASCII and out-of-range offsets are safe") {
    CHECK(Bold(u8"[été]") == u8"**[été]**");
    const FormatEdit past = smatchet::ui::ToggleInlineFormat("ab", 7, 9, InlineFormat::Bold);
    CHECK(past.Begin == 2);
    CHECK(past.Text == "****");
    const FormatEdit reversed = smatchet::ui::ToggleInlineFormat("ab", 2, 0, InlineFormat::Bold);
    CHECK(reversed.Text == "**ab**");
}
