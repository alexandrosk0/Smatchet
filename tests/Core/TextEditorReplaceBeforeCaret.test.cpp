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
