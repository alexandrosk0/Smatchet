// dictation_fields.test.cpp: bucket-E tests of dictated text reaching the fields drawn through SmatchetLocalizedImGui
// (DictatedField). A field is known to the router by its item id only, so the text can only land in a buffer that is
// alive, it counts as an edit, and it never goes to a field that is not on screen any more (#3319, #3320, #3321,
// #3322).

#if defined(SMATCHET_BUILD_UI_TESTS) && defined(SMATCHET_WITH_WHISPER) // the router is a no-op stub without Whisper

#include "AppController.h"
#include "Commands/CommandPaletteUi.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "DictationInsertionRouter.h"
#include "DraftStore.h"
#include "SmatchetLocalizedImGui.h"
#include "Ui/SmatchetUiSession.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct FieldProbe {
    std::string local;    // drawn through a buffer that lives for one draw call, like the date picker's
    std::string picky;    // the frame-local buffer of ##Picky is filled from this
    int localEdits = 0;   // the field returned true
    int localCommits = 0; // IsItemDeactivatedAfterEdit
    int enterReturns = 0; // the EnterReturnsTrue field returned true: a submit
    char enterBuf[32] = {};
    char readOnly[32] = "fixed";
    std::vector<char> row; // like the buffers of the new-issue row: freed while its field has the focus
    bool drawRow = false;
};

FieldProbe g_probe;
const char* const kProbeWindow = "SmatchetTest::DictationFields";

void DrawLocalField() {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%s", g_probe.local.c_str());
    if (SmatchetLocalizedImGui::InputText("##Local", buf, sizeof(buf))) {
        ++g_probe.localEdits;
        g_probe.local = buf;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        ++g_probe.localCommits;
    }
}

// Stores only a text of even length, as a date field stores only a date: what is typed so far lives in ImGui.
void DrawPickyField() {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%s", g_probe.picky.c_str());
    if (SmatchetLocalizedImGui::InputText("##Picky", buf, sizeof(buf)) && std::strlen(buf) % 2u == 0u) {
        g_probe.picky = buf;
    }
}

void DrawFieldProbe(ImGuiTestContext* /*ctx*/) {
    ImGui::SetNextWindowSize(ImVec2(420, 240), ImGuiCond_Appearing);
    if (ImGui::Begin(kProbeWindow, nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        DrawLocalField();
        DrawPickyField();
        if (SmatchetLocalizedImGui::InputText("##Enter", g_probe.enterBuf, sizeof(g_probe.enterBuf),
                                              ImGuiInputTextFlags_EnterReturnsTrue)) {
            ++g_probe.enterReturns;
        }
        SmatchetLocalizedImGui::InputText("##ReadOnly", g_probe.readOnly, sizeof(g_probe.readOnly),
                                          ImGuiInputTextFlags_ReadOnly);
        if (g_probe.drawRow) {
            SmatchetLocalizedImGui::InputText("##Row", g_probe.row.data(), g_probe.row.size());
        }
        ImGui::Button("Sink##DictationFields");
    }
    ImGui::End();
}

void BeginProbe(ImGuiTestContext* ctx) {
    g_probe = FieldProbe{};
    ctx->Yield(2);
    ctx->SetRef(kProbeWindow);
    ctx->WindowFocus("");
    ctx->Yield();
}

// What the Whisper plugin does on the UI thread when a transcription is ready.
void Dictate(ImGuiTestContext* ctx, const std::string& text) {
    g_dictationRouter.InsertIntoFocusedInputText(text, ImGui::GetActiveID());
    ctx->Yield(2);
}

void RegisterFrameLocalBuffer(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DictationFields", "FrameLocalBufferTakesTheTextAsAnEdit");
    t->GuiFunc = DrawFieldProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginProbe(ctx);
        ctx->ItemClick("##Local");
        ctx->KeyChars("ab");
        ctx->Yield(2);
        g_probe.localEdits = 0;
        Dictate(ctx, " said");
        IM_CHECK_STR_EQ(g_probe.local.c_str(), "ab said");
        IM_CHECK_EQ(g_probe.localEdits, 1); // callers store the value on this
        ctx->KeyChars("!");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_probe.local.c_str(), "ab said!");
        ctx->ItemClick("Sink##DictationFields");
        ctx->Yield(2);
        IM_CHECK_EQ(g_probe.localCommits, 1);

        // Nothing typed at all: the dictated text alone still commits.
        ctx->ItemClick("##Local");
        ctx->Yield(2);
        Dictate(ctx, " more");
        ctx->ItemClick("Sink##DictationFields");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_probe.local.c_str(), "ab said! more");
        IM_CHECK_EQ(g_probe.localCommits, 2);

        // Focused without the caret, the field is never active: the dictated text is a commit of its own.
        ctx->ItemClick("##Local");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        Dictate(ctx, " end");
        IM_CHECK_STR_EQ(g_probe.local.c_str(), "ab said! more end");
        IM_CHECK_EQ(g_probe.localCommits, 3);
    };
}

void RegisterTypedTextIsKept(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DictationFields", "TypedTextTheCallerHasNotStoredIsKept");
    t->GuiFunc = DrawFieldProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginProbe(ctx);
        ctx->ItemClick("##Picky");
        ctx->KeyChars("ab");
        ctx->Yield(2);
        ctx->KeyChars("c");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_probe.picky.c_str(), "ab");
        Dictate(ctx, "d");
        IM_CHECK_STR_EQ(g_probe.picky.c_str(), "abcd");
    };
}

void RegisterEnterAndReadOnly(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DictationFields", "EnterFieldDoesNotSubmitAndReadOnlyStays");
    t->GuiFunc = DrawFieldProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginProbe(ctx);
        ctx->ItemClick("##Enter");
        ctx->Yield(2);
        Dictate(ctx, "query");
        IM_CHECK_STR_EQ(g_probe.enterBuf, "query");
        IM_CHECK_EQ(g_probe.enterReturns, 0);

        ctx->ItemClick("##ReadOnly");
        ctx->Yield(2);
        Dictate(ctx, "changed");
        IM_CHECK_STR_EQ(g_probe.readOnly, "fixed");
        IM_CHECK_STR_EQ(g_probe.enterBuf, "query");
    };
}

void RegisterClosedField(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DictationFields", "FieldThatIsGoneTakesNoText");
    t->GuiFunc = DrawFieldProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginProbe(ctx);
        g_probe.row.assign(64, '\0');
        g_probe.drawRow = true;
        ctx->Yield(2);
        ctx->ItemClick("##Row");
        ctx->KeyChars("summary");
        ctx->KeyPress(ImGuiKey_Enter); // leaves the caret, keeps the keyboard focus
        ctx->Yield(2);
        Dictate(ctx, " kept"); // focused without the caret still takes text
        IM_CHECK_STR_EQ(g_probe.row.data(), "summary kept");

        g_probe.drawRow = false; // the row closes while its field has the focus
        ctx->Yield(3);
        Dictate(ctx, " late");
        IM_CHECK_STR_EQ(g_probe.row.data(), "summary kept");

        g_probe.drawRow = true;
        ctx->Yield(3);
        IM_CHECK_STR_EQ(g_probe.row.data(), "summary kept"); // nor does it come back with the row
    };
}

struct PaletteProbe {
    smatchet::cmd::CommandPaletteUi palette;
    AppController* app = nullptr;
};
PaletteProbe g_palette;

void RegisterPaletteTakesDictation(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DictationFields", "PaletteSearchBoxTakesTheTextAndFilters");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) {
        if (g_palette.app != nullptr) {
            g_palette.palette.Draw(*g_palette.app);
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* const app = SmatchetActiveUiTestAppController();
        IM_CHECK(app != nullptr);
        g_palette.app = app;
        g_palette.palette.Open();
        ctx->Yield(4);
        const int all = g_palette.palette.FilteredCount();
        Dictate(ctx, "ui_test");
        IM_CHECK_STR_EQ(g_palette.palette.FilterText(), "ui_test");
        const int listed = g_palette.palette.FilteredCount();
        IM_CHECK(all != listed); // the list was built again for the dictated words
        ctx->KeyChars("x");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_palette.palette.FilterText(), "ui_testx");
        g_palette.palette.Close();
        ctx->Yield(2);
        g_palette.app = nullptr;
    };
}

// Quick Create keeps its draft only when the field reports an edit, so a dictated description used to be lost.
void RegisterQuickCreateKeepsDictatedText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DictationFields", "QuickCreateKeepsADictatedDescription");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_ui.quickCreateArgSummary.clear();
        g_ui.quickCreateArgDescription.clear();
        smatchet::drafts::Erase("quickcreate.summary", "popup");
        smatchet::drafts::Erase("quickcreate.description", "popup");
        g_ui.showQuickCreateIssue = true;
        g_ui.quickCreateOpenLatch = true;
        ctx->Yield(6);
        ctx->SetRef("Quick Create Issue");
        ctx->ItemClick("##quickcreate_desc");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyPress(ImGuiKey_Delete); // a prefill from the context, if any
        g_ui.quickCreateDescUserEdited = false;
        Dictate(ctx, "spoken body");
        smatchet::drafts::DraftEntry kept;
        const bool found = smatchet::drafts::Get("quickcreate.description", "popup", kept);
        IM_CHECK_NO_RET(g_ui.quickCreateDescUserEdited);
        IM_CHECK_NO_RET(found);
        IM_CHECK_STR_EQ_NO_RET(kept.Text.c_str(), "spoken body");
        ::ImGui::ClearActiveID();
        g_ui.showQuickCreateIssue = false;
        ctx->Yield(2);
        smatchet::drafts::Erase("quickcreate.description", "popup");
    };
}

} // namespace

extern "C" void SmatchetRegisterDictationFieldTests(ImGuiTestEngine* engine) {
    RegisterFrameLocalBuffer(engine);
    RegisterTypedTextIsKept(engine);
    RegisterEnterAndReadOnly(engine);
    RegisterClosedField(engine);
    RegisterPaletteTakesDictation(engine);
    RegisterQuickCreateKeepsDictatedText(engine);
}

#elif defined(SMATCHET_BUILD_UI_TESTS)

struct ImGuiTestEngine;
extern "C" void SmatchetRegisterDictationFieldTests(ImGuiTestEngine* /*engine*/) {}

#endif
