// Bucket-A doctest for TextEditor::ReplaceTextBeforeCaret (Smatchet addition for the Lua console
// autocomplete, audit #105): the replacement must be ONE undo step, so Ctrl+Z after accepting a completion
// restores the typed prefix instead of undoing an earlier keystroke over the completed word.
// Anchors: Source/Core/ThirdParty/ImGuiColorTextEdit/TextEditor.cpp (ReplaceTextBeforeCaret).
// Only the render cases at the end need an ImGui context.

#include "TextEditor.h"

#include "imgui.h"

#include <doctest/doctest.h>

#include <algorithm>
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

TEST_CASE("A selection made on a longer text stays inside a shorter one that replaces it") {
    for (const bool byLines : {false, true}) {
        CAPTURE(byLines);
        TextEditor ed;
        ed.SetText("one\ntwo\nthree\nfour");
        ed.SelectAll();
        if (byLines) {
            ed.SetTextLines({"ab"});
        } else {
            ed.SetText("ab");
        }
        CHECK(ed.GetSelectedText() == "ab");
        ed.Delete();
        CHECK(ed.GetText() == "\n");
    }
}

TEST_CASE("A line that ends inside a UTF-8 sequence is edited within its own bytes") {
    TextEditor ed;
    ed.SetText("ab\xF0");
    ed.SetCursorPosition(TextEditor::Coordinates(0, 3)); // after the incomplete character
    CHECK(ed.GetTextBeforeCaretInLine() == "ab\xF0");
    ed.InsertText("c");
    CHECK(FirstLine(ed) == "ab\xF0"
                           "c");

    ed.SetText("ab\xE2\x82\nnext");
    ed.SetSelection(TextEditor::Coordinates(0, 1), TextEditor::Coordinates(0, 3));
    CHECK(ed.GetSelectedText() == "b\xE2\x82");
    ed.Delete();
    CHECK(ed.GetText() == "a\nnext\n");
}

namespace {
// Draws the editor for a few frames, with the window around it scrolled down by `hostScrollY`, and returns the vertex
// count of the last one.
int DrawFrames(TextEditor& ed, unsigned int typed = 0, float hostHeight = 500.0f, float hostScrollY = 0.0f) {
    ImGuiContext* const previous = ImGui::GetCurrentContext();
    ImGuiContext* const context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.MousePos = ImVec2(120.0f, 60.0f); // over the text: the tooltip lookup walks the line too

    for (int frame = 0; frame < 3; ++frame) {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(700.0f, hostHeight));
        ImGui::Begin("editor host");
        ImGui::SetScrollY(hostScrollY);
        if (typed != 0) {
            ImGui::SetNextWindowFocus();
            if (frame == 1) {
                io.AddInputCharacter(typed);
            }
        }
        ed.Render("editor", ImVec2(600.0f, 400.0f), false);
        ImGui::End();
        ImGui::Render();
    }
    const int vertices = ImGui::GetDrawData()->TotalVtxCount;

    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
    return vertices;
}

// Most useful under a sanitizer; without one it pins that the text itself is drawn.
void CheckDraws(const std::string& text) {
    TextEditor ed;
    ed.SetReadOnly(true);
    ed.SetLanguageDefinition(TextEditor::LanguageDefinition::Lua());
    // Empty lines draw the same window, background and line numbers, so only the text can add vertices.
    ed.SetText(std::string(static_cast<size_t>(std::count(text.begin(), text.end(), '\n')), '\n'));
    const int withoutText = DrawFrames(ed);
    ed.SetText(text);
    CHECK(DrawFrames(ed) > withoutText);
    CHECK(ed.GetText() == text + "\n");
}
} // namespace

TEST_CASE("A line that ends inside a UTF-8 sequence is drawn within its own bytes") {
    CheckDraws("ab\xF0\nab\xE2\x82\n\xC3");
}

TEST_CASE("A string that ends its line in a backslash is drawn within its own bytes") {
    CheckDraws("s = \"abc\\\ndef\"\nt = \"\\");
}

TEST_CASE("A long quoted string in a Lua script is drawn") {
    std::string escapes;
    for (int i = 0; i < 5000; ++i) {
        escapes += "\\xE9";
    }
    CheckDraws("s = \"" + escapes + "\"\nt = \"" + std::string(5000, 'a')); // closed, then never closed
    CheckDraws("L\"" + escapes + "\"");                                     // a call without parentheses
    CheckDraws("s = '" + escapes + "'\nt = '" + std::string(100000, 'a') + "'\nu = 'it\\'s");
}

TEST_CASE("A long name or number in a Lua script is drawn") {
    CheckDraws(std::string(100000, 'a') + " = " + std::string(100000, '1'));
}

TEST_CASE("Text counts as visible only when some of it is inside the visible area") {
    TextEditor ed;
    const auto visible = [&ed](const std::string& text, float hostScrollY) {
        ed.SetText(text);
        DrawFrames(ed, 0, 300.0f, hostScrollY); // the editor is 400 high
        return ed.WasTextVisibleAtLastRender();
    };
    const std::string blankLines(100, '\n');
    CHECK(visible("one\ntwo", 0.0f));
    CHECK_FALSE(visible("one\ntwo", 100.0f)); // only the empty rest of the editor is in view
    CHECK(visible("one" + blankLines + "two", 0.0f));
    CHECK_FALSE(visible(blankLines + "one", 0.0f));
    CHECK_FALSE(visible(" \t" + blankLines + "one", 0.0f));
    CHECK_FALSE(visible(std::string(500, ' ') + "one", 0.0f)); // past the right edge
    CHECK(visible("    one", 0.0f));
    CHECK(visible("", 0.0f)); // nothing to see: all of it is in view
    CHECK(visible(blankLines, 0.0f));
    CHECK_FALSE(visible("", 100.0f));
}

TEST_CASE("Spaces and tabs in view do not count as visible text") {
    const auto visibleAtColumn = [](const std::string& text, int column) {
        TextEditor ed; // a new one each time: a caret that does not move does not scroll
        ed.SetText(text);
        ed.SetCursorPosition(TextEditor::Coordinates(0, column)); // scrolls there
        DrawFrames(ed);
        return ed.WasTextVisibleAtLastRender();
    };
    const std::string spaces(500, ' ');
    CHECK_FALSE(visibleAtColumn("one" + spaces, 503));
    CHECK_FALSE(visibleAtColumn("one" + std::string(125, '\t'), 500));
    CHECK_FALSE(visibleAtColumn("one" + spaces + "two", 250));
    CHECK(visibleAtColumn("one" + spaces + "two", 506));
    CHECK(visibleAtColumn("one" + spaces, 0));
}

TEST_CASE("A typed character past U+FFFF is stored as valid UTF-8") {
    TextEditor ed;
    ed.SetText("");
    DrawFrames(ed, 0x1F600);
    CHECK(ed.GetText() == "\xF0\x9F\x98\x80\n");
}
