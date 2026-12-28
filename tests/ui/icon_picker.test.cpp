// icon_picker.test.cpp — the REAL SmatchetIconPickerUi, the toolbar editor's icon picker (group "IconPicker"), driven
// through the shared text field (Ui/SmatchetInput.h, docs/audits/INPUT_UX_AUDIT.md § 3 picker row and § 4.2) under the
// dialog contract (Ui/SmatchetDialogScope.h): the caret is in the filter when the picker opens, typing filters, Enter
// picks the icon only when exactly one matches, and Esc closes without a pick; a long pasted query is kept whole.
// Not a replica: the picker is a public class that needs no AppController.
// scripts/dev/test-ui-toolbar-append-cache-cue.sh runs it.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "Ui/SmatchetIconPickerUi.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiContext::ActiveIdWindow, ImGui::GetInputTextState
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstring>
#include <string>
#include <vector>

namespace {

struct IconPickerProbe {
    SmatchetIconPickerUi picker;
    int picks = 0;
    std::string pickedName;
    std::string pickedGlyph;
};

IconPickerProbe g_iconPicker;

// The picker is a modal popup drawn from inside its owner's window, every frame.
void DrawIconPickerHost() {
    ImGui::SetNextWindowSize(ImVec2(420, 360), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::IconPickerHost", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        std::string name;
        std::string glyph;
        if (g_iconPicker.picker.Draw(name, glyph)) {
            ++g_iconPicker.picks;
            g_iconPicker.pickedName = name;
            g_iconPicker.pickedGlyph = glyph;
        }
    }
    ImGui::End();
}

// True while the picker's modal popup is up.
bool IconPickerIsOpen() { return ImGui::GetCurrentContext()->OpenPopupStack.Size > 0; }

// True when the keyboard is in a text field inside the picker's popup (the search box).
bool KeyboardIsInPickerFilter() {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    return g.ActiveId != 0 && g.ActiveIdWindow != nullptr && (g.ActiveIdWindow->Flags & ImGuiWindowFlags_Popup) != 0 &&
           ImGui::GetInputTextState(g.ActiveId) != nullptr;
}

// Opens a fresh picker and waits for its popup; never clicks, so a caret in the filter is the
// picker's own doing.
bool OpenIconPicker(ImGuiTestContext* ctx) {
    g_iconPicker = IconPickerProbe{};
    ctx->SetRef("SmatchetTest::IconPickerHost");
    ctx->Yield(2);
    ImGui::ClearActiveID();
    g_iconPicker.picker.Open();
    for (int i = 0; i < 30 && !IconPickerIsOpen(); ++i) {
        ctx->Yield();
    }
    ctx->Yield(2);
    return IconPickerIsOpen();
}

// How many catalog entries match `query` the way the picker matches (a slug substring).
int CountCatalogMatches(const char* query) {
    int n = 0;
    for (const SmatchetToolbarIconEntry& e : SmatchetToolbarIconCatalog()) {
        n += std::strstr(e.Name, query) != nullptr ? 1 : 0;
    }
    return n;
}

// An entry whose full slug matches no other entry, so typing it leaves exactly one icon.
const SmatchetToolbarIconEntry* FindUniquelyMatchedEntry() {
    for (const SmatchetToolbarIconEntry& e : SmatchetToolbarIconCatalog()) {
        if (CountCatalogMatches(e.Name) == 1) {
            return &e;
        }
    }
    return nullptr;
}

void RegisterIconPickerOpensWithCaret(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "IconPicker", "OpensWithCaretInFilterAndEnterPicksTheOnlyMatch");
    t->GuiFunc = [](ImGuiTestContext*) { DrawIconPickerHost(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(OpenIconPicker(ctx));
        // No click: the picker put the caret in its filter, so the first keys already filter.
        IM_CHECK(KeyboardIsInPickerFilter());

        const SmatchetToolbarIconEntry* only = FindUniquelyMatchedEntry();
        IM_CHECK(only != nullptr);
        if (only == nullptr) {
            return;
        }
        ctx->KeyChars(only->Name);
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_iconPicker.picks, 1);
        IM_CHECK_STR_EQ(g_iconPicker.pickedName.c_str(), only->Name);
        IM_CHECK_STR_EQ(g_iconPicker.pickedGlyph.c_str(), only->Glyph);
        IM_CHECK(!IconPickerIsOpen()); // a pick closes the picker
    };
}

// The arrows highlight a cell while the caret stays in the filter, and Enter picks it.
void RegisterIconPickerArrowsSelect(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "IconPicker", "ArrowsHighlightACellAndEnterPicksIt");
    t->GuiFunc = [](ImGuiTestContext*) { DrawIconPickerHost(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(OpenIconPicker(ctx));
        const std::vector<SmatchetToolbarIconEntry>& catalog = SmatchetToolbarIconCatalog();
        // Nothing typed: the grid is the catalog in order, so two steps right is its second icon.
        ctx->KeyPress(ImGuiKey_RightArrow, 2);
        ctx->Yield();
        IM_CHECK(KeyboardIsInPickerFilter());
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_iconPicker.picks, 1);
        IM_CHECK_STR_EQ(g_iconPicker.pickedName.c_str(), catalog[1].Name);

        // With a query of several matches, Down reaches the grid and Up lets go of it again.
        IM_CHECK(OpenIconPicker(ctx));
        ctx->KeyChars("arrow-up");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyPress(ImGuiKey_UpArrow);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_iconPicker.picks, 0);
        IM_CHECK(IconPickerIsOpen());
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);

        // With a cell highlighted Left moves the highlight and leaves the caret at the end of the query.
        IM_CHECK(OpenIconPicker(ctx));
        ctx->KeyChars("arrow");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyPress(ImGuiKey_RightArrow);
        ctx->KeyPress(ImGuiKey_LeftArrow, 3);
        ctx->KeyChars("s");
        ctx->Yield(2);
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        const ImGuiInputTextState* field = ImGui::GetInputTextState(g.ActiveId);
        IM_CHECK(field != nullptr);
        if (field != nullptr) {
            IM_CHECK_STR_EQ(field->TextA.Data, "arrows");
        }
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);

        IM_CHECK(OpenIconPicker(ctx));
        ctx->KeyChars("arrow-up");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_iconPicker.picks, 1);
        IM_CHECK(std::strstr(g_iconPicker.pickedName.c_str(), "arrow-up") != nullptr);
    };
}

// Several matches: Enter does not guess which icon was meant.
void RegisterIconPickerEnterOnSeveralMatches(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "IconPicker", "EnterOnSeveralMatchesPicksNothing");
    t->GuiFunc = [](ImGuiTestContext*) { DrawIconPickerHost(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(OpenIconPicker(ctx));
        IM_CHECK(KeyboardIsInPickerFilter());
        IM_CHECK(CountCatalogMatches("arrow-up") > 1);
        ctx->KeyChars("arrow-up");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_iconPicker.picks, 0);
        IM_CHECK(IconPickerIsOpen());

        ctx->KeyPress(ImGuiKey_Escape); // close it so the next test starts from no popup
        ctx->Yield(2);
    };
}

void RegisterIconPickerEnterOnEmptyList(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "IconPicker", "EnterOnEmptyListPicksNothing");
    t->GuiFunc = [](ImGuiTestContext*) { DrawIconPickerHost(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(OpenIconPicker(ctx));
        IM_CHECK(KeyboardIsInPickerFilter());
        IM_CHECK_EQ(CountCatalogMatches("zzzqqq-no-such-icon"), 0);
        ctx->KeyChars("zzzqqq-no-such-icon");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_iconPicker.picks, 0);
        IM_CHECK(IconPickerIsOpen()); // still open: nothing was picked

        // Clean up: Esc closes it so the next test starts from no popup.
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
    };
}

void RegisterIconPickerEscClosesWithoutPick(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "IconPicker", "EscInFilterClosesWithoutPicking");
    t->GuiFunc = [](ImGuiTestContext*) { DrawIconPickerHost(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(OpenIconPicker(ctx));
        IM_CHECK(KeyboardIsInPickerFilter());
        ctx->KeyChars("arrow");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_EQ(g_iconPicker.picks, 0);
        IM_CHECK(!IconPickerIsOpen());
    };
}

// The filter is a std::string: a pasted query longer than the old 64-byte buffer is kept whole. (No
// icon name is that long, so the match list cannot tell a clipped query from a whole one; the live
// text length of the field can.)
void RegisterIconPickerLongQueryIsKeptWhole(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "IconPicker", "LongQueryIsKeptWholeNotClipped");
    t->GuiFunc = [](ImGuiTestContext*) { DrawIconPickerHost(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        IM_CHECK(OpenIconPicker(ctx));
        IM_CHECK(KeyboardIsInPickerFilter());
        const std::string query(200, 'a');
        ImGui::SetClipboardText(query.c_str());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(2);
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        const ImGuiInputTextState* field = ImGui::GetInputTextState(g.ActiveId);
        IM_CHECK(field != nullptr);
        if (field != nullptr) {
            IM_CHECK_EQ(field->TextLen, 200); // the old 64-byte buffer stopped at 63
        }
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
    };
}

} // namespace

extern "C" void SmatchetRegisterIconPickerTests(ImGuiTestEngine* engine) {
    RegisterIconPickerOpensWithCaret(engine);
    RegisterIconPickerArrowsSelect(engine);
    RegisterIconPickerEnterOnSeveralMatches(engine);
    RegisterIconPickerEnterOnEmptyList(engine);
    RegisterIconPickerEscClosesWithoutPick(engine);
    RegisterIconPickerLongQueryIsKeptWhole(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
