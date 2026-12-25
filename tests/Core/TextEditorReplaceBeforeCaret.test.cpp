// Bucket-A doctest for TextEditor::ReplaceTextBeforeCaret (Smatchet addition for the Lua console
// autocomplete, audit #105): the replacement must be ONE undo step, so Ctrl+Z after accepting a completion
// restores the typed prefix instead of undoing an earlier keystroke over the completed word.
// Anchors: Source/Core/ThirdParty/ImGuiColorTextEdit/TextEditor.cpp (ReplaceTextBeforeCaret).
// No ImGui context is needed: nothing here calls Render().

#include "TextEditor.h"

#include <doctest/doctest.h>

#include <string>

namespace {

// TextEditor::GetText appends a trailing '\n' per line; compare on the first line only.
std::string FirstLine(const TextEditor& ed) {
    const std::string all = ed.GetText();
    return all.substr(0, all.find('\n'));
}

} // namespace

TEST_CASE("ReplaceTextBeforeCaret replaces the prefix and leaves the caret after the inserted text") {
    TextEditor ed;
    ed.SetText("x = to");
    ed.SetCursorPosition(TextEditor::Coordinates(0, 6));
    ed.ReplaceTextBeforeCaret(2, "tostring");
    CHECK(FirstLine(ed) == "x = tostring");
    CHECK(ed.GetCursorPosition().mColumn == 12);
    CHECK(ed.GetTextBeforeCaretInLine() == "x = tostring");
}

TEST_CASE("ReplaceTextBeforeCaret is one undo step: Undo restores the prefix, Redo re-applies") {
    TextEditor ed;
    ed.SetText("x = to");
    ed.SetCursorPosition(TextEditor::Coordinates(0, 6));
    REQUIRE_FALSE(ed.CanUndo()); // SetText clears the undo buffer
    ed.ReplaceTextBeforeCaret(2, "tostring");
    REQUIRE(ed.CanUndo());
    ed.Undo();
    CHECK(FirstLine(ed) == "x = to");
    CHECK(ed.GetCursorPosition().mColumn == 6);
    CHECK_FALSE(ed.CanUndo()); // exactly one record was added
    ed.Redo();
    CHECK(FirstLine(ed) == "x = tostring");
}

TEST_CASE("ReplaceTextBeforeCaret clamps the count to the line start and handles an empty prefix") {
    TextEditor ed;
    ed.SetText("ab");
    ed.SetCursorPosition(TextEditor::Coordinates(0, 2));
    ed.ReplaceTextBeforeCaret(10, "pairs");
    CHECK(FirstLine(ed) == "pairs");

    ed.SetText("x.");
    ed.SetCursorPosition(TextEditor::Coordinates(0, 2));
    ed.ReplaceTextBeforeCaret(0, "len");
    CHECK(FirstLine(ed) == "x.len");
    ed.Undo();
    CHECK(FirstLine(ed) == "x.");
}

TEST_CASE("ReplaceTextBeforeCaret does nothing in read-only mode") {
    TextEditor ed;
    ed.SetText("to");
    ed.SetCursorPosition(TextEditor::Coordinates(0, 2));
    ed.SetReadOnly(true);
    ed.ReplaceTextBeforeCaret(2, "tostring");
    CHECK(FirstLine(ed) == "to");
}

// ReplaceBytes / GetSelectionBytes: Ctrl+B and Ctrl+I in the long-text editor.

TEST_CASE("ReplaceBytes replaces across lines, selects by byte offset, and is one undo step") {
    TextEditor ed;
    ed.SetText(u8"\u00e9t\u00e9\nsecond\tline\nthird");
    // "\u00e9t\u00e9" is five bytes and three columns; "second" starts at byte 6.
    ed.SetSelection(TextEditor::Coordinates(0, 1), TextEditor::Coordinates(1, 6));
    ed.SetCursorPosition(TextEditor::Coordinates(1, 6));
    size_t start = 0;
    size_t end = 0;
    ed.GetSelectionBytes(start, end);
    CHECK(start == 2);
    CHECK(end == 12);

    ed.ReplaceBytes(2, 12, "**x\ny**", 4, 7);
    CHECK(ed.GetText().find(u8"\u00e9**x\ny**\tline\nthird") == 0);
    CHECK(ed.GetSelectedText() == "x\ny");
    ed.GetSelectionBytes(start, end);
    CHECK(start == 4);
    CHECK(end == 7);

    ed.Undo();
    CHECK(ed.GetText().find(u8"\u00e9t\u00e9\nsecond\tline\nthird") == 0);
    CHECK_FALSE(ed.CanUndo());
    ed.Redo();
    CHECK(ed.GetSelectedText() == "x\ny");
}

TEST_CASE("ReplaceBytes with nothing selected inserts at the caret; a caret move alone records no undo step") {
    TextEditor ed;
    ed.SetText("ab");
    ed.SetCursorPosition(TextEditor::Coordinates(0, 1));
    size_t start = 0;
    size_t end = 0;
    ed.GetSelectionBytes(start, end);
    CHECK(start == 1);
    CHECK(end == 1);
    ed.ReplaceBytes(1, 1, "", 2, 2);
    CHECK_FALSE(ed.CanUndo());
    CHECK(ed.GetCursorPosition().mColumn == 2);
    ed.ReplaceBytes(1, 1, "****", 3, 3);
    CHECK(FirstLine(ed) == "a****b");
    CHECK(ed.GetCursorPosition().mColumn == 3);
    CHECK_FALSE(ed.HasSelection());

    ed.SetReadOnly(true);
    ed.ReplaceBytes(0, 2, "zz", 0, 0);
    CHECK(FirstLine(ed) == "a****b");
}

TEST_CASE("ReplaceBytes: undo restores a line whose replaced text holds a tab") {
    for (const char* text : {"ab\tc", "name\tvalue", "\tcode", "a\tb", "x\ty\nab\tc"}) {
        CAPTURE(text);
        TextEditor ed;
        ed.SetText(text);
        const std::string before = ed.GetText();
        const std::string plain(text);
        ed.ReplaceBytes(0, plain.size(), "**" + plain + "**", 2, 2 + plain.size());
        CHECK(ed.GetSelectedText() == plain);
        ed.Undo();
        CHECK(ed.GetText() == before);
        ed.Redo();
        CHECK(ed.GetSelectedText() == plain);
    }
}
