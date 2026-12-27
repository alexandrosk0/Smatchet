// text_field.test.cpp — the shared text field (Ui/SmatchetInput.h, docs/audits/INPUT_UX_AUDIT.md § 4.2, plan
// docs/plans/shipped/input-ux-w2-text-field.md). Group "TextField": self-contained probe windows draw the REAL
// SmatchetInput::Text / TextBuf / Multiline / BoundedInt with the option set the Preferences credential rows use, and
// pin the behaviours the audit asks for: a click selects the value (#9), a long paste is kept whole (#2, #132), Esc
// reverts and Enter / Tab / a click away commit and trim (§ 3), the caret stays for the next entry after Enter (#4),
// a field that appears takes the caret (#5), the multiline keys (Enter newline, Ctrl+Enter submit, first Esc leaves
// the field), and a number box commits only when the edit ends (#84).
//
// The Preferences Email row, the same field in a real window, is in tracker_first_run_setup.test.cpp: it needs that
// file's Preferences setup. scripts/dev/test-ui-tracker-first-run-setup.sh runs both.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "DictationInsertionRouter.h"
#include "Ui/SmatchetAiComposerUi.h"
#include "Ui/SmatchetDialogScope.h" // the dialog contract (piece 4.1) the field must work inside
#include "Ui/SmatchetInput.h"       // the shared text field under test
#include "Ui/SmatchetUiSession.h"
#include "SmatchetLocalizedImGui.h" // the routed InputText

#include "../../Source/Core/src/Ui/SmatchetPreferencesUi_detail.h" // DrawCommentTemplateBodyField

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Group "TextField" — the shared text field in a self-contained probe window.
//
// The probe draws the production widgets (SmatchetInput::Text / TextBuf / Multiline) with the
// same option sets the Preferences rows use, so a regression in the widget fails here without
// needing a live Preferences body (whose lower rows clip out of the engine's item table).
// ---------------------------------------------------------------------------
namespace {

struct TextFieldProbe {
    std::string str;      // Text: replace-the-value field (selectAllOnFocus + trimOnCommit)
    char buf[16] = {};    // TextBuf: the fixed-buffer variant the Preferences rows use
    std::string add;      // Text: add-another field (refocusAfterEnter)
    std::string focusVal; // Text: focusOnAppear field, drawn only while showFocusField
    std::string composer; // Multiline
    bool showFocusField = false;
    int strCommits = 0;
    int strEnters = 0;
    int strReverts = 0;
    int bufCommits = 0;
    int mlSubmits = 0;
    int mlLeft = 0;
    int addEdits = 0;
    int mlEdits = 0;
    std::vector<std::string> addLog; // each value Enter added
};

TextFieldProbe g_textProbe;

void DrawTextFieldProbe() {
    TextFieldProbe& p = g_textProbe;
    ImGui::SetNextWindowSize(ImVec2(520, 320), ImGuiCond_Appearing);
    if (!ImGui::Begin("SmatchetTest::TextField", nullptr,
                      ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::End();
        return;
    }
    // The Preferences credential rows' option set (CredentialInputText).
    SmatchetInput::TextOptions replaceOpts;
    replaceOpts.hint = "e.g. value";
    replaceOpts.selectAllOnFocus = true;
    replaceOpts.trimOnCommit = true;

    const SmatchetInput::TextResult str = SmatchetInput::Text("##StrField", p.str, replaceOpts);
    p.strCommits += str.committed ? 1 : 0;
    p.strEnters += str.enterCommitted ? 1 : 0;
    p.strReverts += str.reverted ? 1 : 0;

    const SmatchetInput::TextResult buf = SmatchetInput::TextBuf("##BufField", p.buf, sizeof(p.buf), replaceOpts);
    p.bufCommits += buf.committed ? 1 : 0;

    SmatchetInput::TextOptions addOpts;
    addOpts.refocusAfterEnter = true;
    const SmatchetInput::TextResult add = SmatchetInput::Text("##AddField", p.add, addOpts);
    p.addEdits += add.edited ? 1 : 0;
    if (add.enterCommitted) {
        p.addLog.push_back(p.add);
        p.add.clear();
    }

    if (p.showFocusField) {
        SmatchetInput::TextOptions focusOpts;
        focusOpts.focusOnAppear = true;
        SmatchetInput::Text("##FocusField", p.focusVal, focusOpts);
    }

    SmatchetInput::MultilineOptions mlOpts;
    mlOpts.hint = "Ctrl+Enter to send";
    const SmatchetInput::MultilineResult ml =
        SmatchetInput::Multiline("##Composer", p.composer, ImVec2(300, 60), mlOpts);
    p.mlSubmits += ml.submitted ? 1 : 0;
    p.mlLeft += ml.leftField ? 1 : 0;
    p.mlEdits += ml.edited ? 1 : 0;

    ImGui::Button("Sink##TextField"); // click target that takes the keyboard away from a field
    ImGui::End();
}

// Opens the probe window and focuses it (the focus-on-appear rule only takes the caret in the
// focused window).
void BeginTextFieldProbe(ImGuiTestContext* ctx) {
    g_textProbe = TextFieldProbe{};
    ctx->SetRef("SmatchetTest::TextField");
    ctx->Yield(2);
    // By window id: a name passed to WindowFocus is resolved relative to the ref set above and would
    // not find this window.
    const ImGuiWindow* probe = ImGui::FindWindowByName("SmatchetTest::TextField");
    IM_CHECK_NO_RET(probe != nullptr);
    if (probe != nullptr) {
        ctx->WindowFocus(probe->ID);
    }
    ctx->Yield();
}

} // namespace

// A click into a field that holds a value selects it, so the first thing typed replaces it (#9).
static void RegisterTextFieldClickSelectsAndReplaces(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "ClickSelectsValueSoTypingReplacesIt");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        g_textProbe.str = "old value";
        std::snprintf(g_textProbe.buf, sizeof(g_textProbe.buf), "%s", "seed");
        ctx->Yield();

        ctx->ItemClick("##StrField");
        ctx->KeyChars("new");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "new"); // replaced, not "old valuenew"

        ctx->ItemClick("##BufField"); // the fixed-buffer variant selects too
        ctx->KeyChars("ab");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.buf, "ab");
    };
}

// A paste far past any old fixed buffer is kept whole in a std::string field (#2, #132), and a
// fixed-buffer field stays bounded and NUL-terminated rather than overflowing.
static void RegisterTextFieldLongPasteIsKept(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "LongPasteIsKeptInStringFieldAndBoundedInBuffer");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        const std::string longText(600, 'A'); // past the old 512 B grid / 260 B path buffers
        ImGui::SetClipboardText(longText.c_str());

        ctx->ItemClick("##StrField");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(2);
        IM_CHECK_EQ(static_cast<int>(g_textProbe.str.size()), 600); // nothing clipped
        IM_CHECK(g_textProbe.str == longText);

        ctx->ItemClick("##BufField");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(2);
        const std::size_t bufLen = std::strlen(g_textProbe.buf);
        IM_CHECK(bufLen <= sizeof(g_textProbe.buf) - 1u); // ImGui bounds it; still NUL-terminated
        IM_CHECK_EQ(g_textProbe.buf[sizeof(g_textProbe.buf) - 1], '\0');
        IM_CHECK_EQ(static_cast<int>(bufLen), static_cast<int>(sizeof(g_textProbe.buf) - 1u));
    };
}

// How an edit ends (§ 3 single-line row): Esc reverts; Enter, Ctrl+Enter, Tab and a click away
// commit; only a bare Enter is the field's Enter; a commit trims.
static void RegisterTextFieldEnterEscCommit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "EscRevertsAndEnterTabClickAwayCommitAndTrim");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        g_textProbe.str = "keep";
        ctx->Yield();

        // Esc: back to the value the field had when it was activated; nothing committed.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("X");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "X");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "keep");
        IM_CHECK_EQ(g_textProbe.strReverts, 1);
        IM_CHECK_EQ(g_textProbe.strCommits, 0);

        // Bare Enter: committed, the field's Enter, and the edge whitespace is dropped.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("  Y  ");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "Y");
        IM_CHECK_EQ(g_textProbe.strCommits, 1);
        IM_CHECK_EQ(g_textProbe.strEnters, 1);

        // A click elsewhere commits too, but it is not the field's Enter.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("Z");
        ctx->ItemClick("Sink##TextField");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "Z");
        IM_CHECK_EQ(g_textProbe.strCommits, 2);
        IM_CHECK_EQ(g_textProbe.strEnters, 1);

        // Ctrl+Enter commits and stays the dialog's Save key: not the field's Enter.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("W");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "W");
        IM_CHECK_EQ(g_textProbe.strCommits, 3);
        IM_CHECK_EQ(g_textProbe.strEnters, 1);

        // Tab commits too and moves on to the next field: not the field's Enter either.
        ctx->ItemClick("##StrField");
        ctx->KeyChars("  V  ");
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.str.c_str(), "V"); // committed and trimmed
        IM_CHECK_EQ(g_textProbe.strCommits, 4);
        IM_CHECK_EQ(g_textProbe.strEnters, 1);

        // The fixed-buffer variant trims on commit as well.
        ctx->ItemClick("##BufField");
        ctx->KeyChars("  k  ");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.buf, "k");
        IM_CHECK_EQ(g_textProbe.bufCommits, 1);
    };
}

// After a bare Enter in an add-another field the caret is still in it: the next entry needs no click (#4).
static void RegisterTextFieldRefocusAfterEnter(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "EnterKeepsTheCaretForTheNextEntry");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);

        ctx->ItemClick("##AddField");
        ctx->KeyChars("one");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        // No click: the keyboard is still in the field, so the second entry types straight in.
        ctx->KeyChars("two");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);

        IM_CHECK_EQ(static_cast<int>(g_textProbe.addLog.size()), 2);
        if (g_textProbe.addLog.size() == 2u) {
            IM_CHECK_STR_EQ(g_textProbe.addLog[0].c_str(), "one");
            IM_CHECK_STR_EQ(g_textProbe.addLog[1].c_str(), "two");
        }
    };
}

// A field that appears (a Rename swapped it in, a popup opened) takes the caret on its first
// frame, every time it appears, with no click (#5).
static void RegisterTextFieldFocusOnAppear(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "FieldThatAppearsTakesTheCaret");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        ImGui::ClearActiveID();
        ctx->Yield();

        g_textProbe.showFocusField = true;
        ctx->Yield(3);
        const ImGuiID focusId = ctx->ItemInfo("##FocusField", ImGuiTestOpFlags_NoError).ID;
        IM_CHECK(focusId != 0);
        IM_CHECK_EQ(ImGui::GetActiveID(), focusId);
        ctx->KeyChars("ab");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.focusVal.c_str(), "ab"); // typed with no click

        // Gone, then back: a new appearance takes the caret again.
        g_textProbe.showFocusField = false;
        ctx->Yield(3);
        ImGui::ClearActiveID();
        ctx->Yield();
        g_textProbe.showFocusField = true;
        ctx->Yield(3);
        IM_CHECK_EQ(ImGui::GetActiveID(), ctx->ItemInfo("##FocusField", ImGuiTestOpFlags_NoError).ID);

        // Staying drawn does not keep taking it back: click away and the caret stays away.
        ctx->ItemClick("Sink##TextField");
        ctx->Yield(3);
        IM_CHECK(ImGui::GetActiveID() != ctx->ItemInfo("##FocusField", ImGuiTestOpFlags_NoError).ID);
        g_textProbe.showFocusField = false;
        ctx->Yield(2);
    };
}

// § 3 multiline row: Enter types a newline, Ctrl+Enter submits, the first Esc leaves the field and
// keeps what was typed.
static void RegisterTextFieldMultilineKeys(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "MultilineEnterNewlineCtrlEnterSubmitsEscKeepsText");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);

        ctx->ItemClick("##Composer");
        ctx->KeyChars("a");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->KeyChars("b");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), "a\nb"); // Enter typed a newline
        IM_CHECK_EQ(g_textProbe.mlSubmits, 0);

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_textProbe.mlSubmits, 1);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), "a\nb"); // no stray newline from the submit

        // The first Esc leaves the field and KEEPS the text (ImGui alone would revert the edit).
        ctx->ItemClick("##Composer");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End); // caret at the end whatever the line height is
        ctx->KeyChars("c");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_EQ(g_textProbe.mlLeft, 1);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), "a\nbc");
        IM_CHECK(ImGui::GetActiveID() != ctx->ItemInfo("##Composer", ImGuiTestOpFlags_NoError).ID);
    };
}

// The comment-template Body box of Preferences > Editing (#2503). The docked Preferences body clips its lower
// rows out of the engine's item table and the editor's selection is a function-static, so the probe hosts the
// same function the editor calls.
namespace {
struct TemplateBodyProbe {
    std::string body;
    int edits = 0; // frames the field reported a change: each one is copied to cfg and autosaved
};
TemplateBodyProbe g_templateBody;

void DrawTemplateBodyProbe() {
    ImGui::SetNextWindowSize(ImVec2(520, 160), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::TemplateBody", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (SmatchetPreferencesUiDetail::DrawCommentTemplateBodyField("##TemplateBody", g_templateBody.body)) {
            ++g_templateBody.edits;
        }
    }
    ImGui::End();
}
} // namespace

static void RegisterTextFieldTemplateBodyEscKeepsText(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "CommentTemplateBodyEscKeepsTypedText");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTemplateBodyProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_templateBody = TemplateBodyProbe{};
        g_templateBody.body = "Seed for {key}";
        ctx->SetRef("SmatchetTest::TemplateBody");
        ctx->Yield(2);
        const ImGuiWindow* probe = ImGui::FindWindowByName("SmatchetTest::TemplateBody");
        IM_CHECK_NO_RET(probe != nullptr);
        if (probe != nullptr) {
            ctx->WindowFocus(probe->ID);
        }
        ctx->Yield();

        ctx->ItemClick("##TemplateBody");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End); // caret at the end wherever the click landed
        ctx->KeyChars(" typed");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_templateBody.body.c_str(), "Seed for {key} typed");
        const int editsBeforeEsc = g_templateBody.edits;
        IM_CHECK(editsBeforeEsc > 0);

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_templateBody.body.c_str(), "Seed for {key} typed"); // kept, not reverted to the seed
        IM_CHECK_EQ(g_templateBody.edits, editsBeforeEsc);                    // Esc is not an edit: nothing to save
        IM_CHECK(ImGui::GetActiveID() != ctx->ItemInfo("##TemplateBody", ImGuiTestOpFlags_NoError).ID); // left the box
    };
}

// A text field inside a dialog scope (piece 4.1): DialogReadKeys takes the first Esc, leaves the field
// and keeps what was typed, before the field is drawn. ImGui then never runs its own revert, so the
// field must report a commit (trimmed, saved by a caller that saves on `committed`), not a revert.
namespace {

struct DialogFieldProbe {
    bool requestOpen = false;
    bool requestClose = false;
    std::string value;
    int commits = 0;
    int reverts = 0;
};

DialogFieldProbe g_dialogField;
smatchet::ui::DialogScopeState g_dialogFieldScope;

void DrawDialogFieldProbe() {
    DialogFieldProbe& p = g_dialogField;
    ImGui::SetNextWindowSize(ImVec2(420, 200), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::TextFieldDialogHost", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (p.requestOpen) {
            p.requestOpen = false;
            ImGui::OpenPopup("Probe dialog###TextFieldDialogProbe");
        }
        if (smatchet::ui::BeginDialog(g_dialogFieldScope, "Probe dialog###TextFieldDialogProbe", nullptr,
                                      ImGuiWindowFlags_NoSavedSettings)) {
            smatchet::ui::DialogReadKeys(g_dialogFieldScope, false); // typed text: the first Esc leaves the field
            smatchet::ui::DialogFocusHere(g_dialogFieldScope);
            SmatchetInput::TextOptions opts;
            opts.trimOnCommit = true;
            const SmatchetInput::TextResult r = SmatchetInput::Text("##DialogField", p.value, opts);
            p.commits += r.committed ? 1 : 0;
            p.reverts += r.reverted ? 1 : 0;
            if (p.requestClose) {
                p.requestClose = false;
                ImGui::CloseCurrentPopup();
            }
            smatchet::ui::EndDialog(g_dialogFieldScope);
        }
    }
    ImGui::End();
}

} // namespace

#if defined(SMATCHET_WITH_WHISPER) // the router is a no-op stub without Whisper
// Dictated text lands at the caret of the std::string field that has it, or over its selection, while it is being
// edited, and typing goes on after it. The other fields stay as they are.
static void RegisterTextFieldTakesDictation(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "StringFieldsTakeDictation");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawTextFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        BeginTextFieldProbe(ctx);
        // Longer than the string's first capacity, so the value has to move its storage.
        const std::string spoken = " and a dictated sentence that is longer than any small string buffer";
        const auto dictate = [ctx](const std::string& text) {
            g_dictationRouter.InsertIntoFocusedInputText(text, ImGui::GetActiveID());
            ctx->Yield(2);
        };
        ctx->ItemClick("##AddField");
        ctx->KeyChars("typed");
        ctx->Yield();
        g_textProbe.addEdits = 0;
        dictate(spoken);
        IM_CHECK_EQ(g_textProbe.addEdits, 1); // callers save on `edited`
        IM_CHECK_STR_EQ(g_textProbe.add.c_str(), ("typed" + spoken).c_str());
        ctx->KeyChars("!");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.add.c_str(), ("typed" + spoken + "!").c_str());

        ctx->ItemClick("##Composer");
        ctx->KeyChars("line");
        ctx->Yield();
        g_textProbe.mlEdits = 0;
        dictate(spoken);
        IM_CHECK_EQ(g_textProbe.mlEdits, 1);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), ("line" + spoken).c_str());
        IM_CHECK_STR_EQ(g_textProbe.add.c_str(), ("typed" + spoken + "!").c_str());

        // Dictated on the very frame Esc leaves the field: kept, with what was typed before it.
        ctx->ItemClick("##Composer");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        ctx->KeyChars("?");
        ctx->Yield();
        g_dictationRouter.InsertIntoFocusedInputText("late", ImGui::GetActiveID());
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), ("line" + spoken + "?late").c_str());

        // In the middle of the text, over a selection, then typing on from there.
        ctx->ItemClick("##AddField");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("ab yz");
        ctx->KeyPress(ImGuiKey_Home);
        ctx->KeyPress(ImGuiKey_RightArrow, 2);
        ctx->Yield();
        dictate(" cd");
        IM_CHECK_STR_EQ(g_textProbe.add.c_str(), "ab cd yz");
        ctx->KeyChars("e");
        ctx->Yield();
        IM_CHECK_STR_EQ(g_textProbe.add.c_str(), "ab cde yz");
        ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_Home);
        ctx->Yield();
        dictate("new");
        IM_CHECK_STR_EQ(g_textProbe.add.c_str(), "new yz");

        // No field has the caret: the text goes to none of them, now or later. It opens the Assistant instead, which
        // is emptied and closed again here: docked, it narrows the grid pane for the tests that follow.
        ctx->ItemClick("Sink##TextField");
        ctx->Yield();
#if defined(SMATCHET_WITH_AI)
        const bool panelOpen = g_ui.assistantPanelOpen;
        const std::string message = g_ui.assistantInputBuf;
        dictate("lost");
        const bool opened = g_ui.assistantPanelOpen;
        const bool taken = g_ui.assistantInputBuf.find("lost") != std::string::npos;
        smatchet::ai::AiComposerSetText(g_ui, message);
        ctx->Yield(2);
        const std::string restored = g_ui.assistantInputBuf;
        g_ui.assistantPanelOpen = panelOpen;
        ctx->Yield(2);
        IM_CHECK(opened);
        IM_CHECK(taken);
        IM_CHECK_STR_EQ(restored.c_str(), message.c_str());
#else
        dictate("lost");
#endif
        ctx->ItemClick("##Composer");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_textProbe.composer.c_str(), ("line" + spoken + "?late").c_str());
    };
}

// The panes that show a value to copy (the offline conflict dialog) draw a string that lives for one frame. The router
// must never keep such a pointer, so a read-only field is not registered while it has the caret (Issue #3320).
static void RegisterReadOnlyFieldTakesNoDictation(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "ReadOnlyFieldTakesNoDictation");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) {
        ImGui::SetNextWindowSize(ImVec2(420, 160), ImGuiCond_Appearing);
        if (ImGui::Begin("SmatchetTest::ReadOnlyField", nullptr,
                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
            char shown[] = "server value"; // one buffer each: the router tells fields apart by their buffer
            char shownLines[] = "server\nvalue";
            SmatchetLocalizedImGui::InputText("##Shown", shown, sizeof(shown), ImGuiInputTextFlags_ReadOnly);
            SmatchetLocalizedImGui::InputTextMultiline("##ShownLines", shownLines, sizeof(shownLines), ImVec2(200, 50),
                                                       ImGuiInputTextFlags_ReadOnly);
        }
        ImGui::End();
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ctx->SetRef("SmatchetTest::ReadOnlyField");
        ctx->Yield(2);
        const std::size_t routed = g_dictationRouter.RegisteredCountForTest();
        for (const char* field : {"##Shown", "##ShownLines"}) {
            ctx->ItemClick(field);
            ctx->Yield(2);
            IM_CHECK_EQ(ImGui::GetActiveID(), ctx->GetID(field));
            IM_CHECK_EQ(g_dictationRouter.RegisteredCountForTest(), routed);
        }
    };
}
#endif

static void RegisterTextFieldInsideDialogScope(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "EscTakenByTheDialogScopeKeepsTextAndReportsCommit");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawDialogFieldProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_dialogField = DialogFieldProbe{};
        ctx->SetRef("SmatchetTest::TextFieldDialogHost");
        ctx->Yield(2);
        ImGui::ClearActiveID();
        g_dialogField.requestOpen = true;
        for (int i = 0; i < 30 && ImGui::GetCurrentContext()->OpenPopupStack.Size == 0; ++i) {
            ctx->Yield();
        }
        ctx->Yield(3);
        // The dialog's own opening focus put the caret in the field: no click.
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        IM_CHECK(g.ActiveId != 0 && ImGui::GetInputTextState(g.ActiveId) != nullptr);

        ctx->KeyChars("  hi  ");
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK_STR_EQ(g_dialogField.value.c_str(), "hi"); // kept, and trimmed as the edit ended
        IM_CHECK_EQ(g_dialogField.commits, 1);
        IM_CHECK_EQ(g_dialogField.reverts, 0);
        IM_CHECK(g.OpenPopupStack.Size > 0); // the first Esc only left the field; the dialog stays

        g_dialogField.requestClose = true;
        ctx->Yield(3);
        IM_CHECK_EQ(g.OpenPopupStack.Size, 0);
    };
}

// ---------------------------------------------------------------------------
// TextField_BoundedIntCommitsOnlyWhenTheEditEnds (audit #84)
// The number box the Preferences day/interval/limit settings use. A half-typed number never reaches
// the bound value; Enter commits it clamped to the range, and a step button commits at once.
// ---------------------------------------------------------------------------
namespace {

int g_boundedValue = 10;
int g_boundedChanges = 0;

void DrawBoundedIntProbe() {
    ImGui::SetNextWindowSize(ImVec2(420, 120), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::BoundedInt", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        g_boundedChanges += SmatchetInput::BoundedInt("##BoundedProbe", g_boundedValue, 1, 365, 1) ? 1 : 0;
        ImGui::Button("Sink##BoundedInt");
    }
    ImGui::End();
}

} // namespace

static void RegisterTextFieldBoundedInt(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TextField", "BoundedIntCommitsOnlyWhenTheEditEnds");
    t->GuiFunc = [](ImGuiTestContext* /*ctx*/) { DrawBoundedIntProbe(); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_boundedValue = 10;
        g_boundedChanges = 0;
        ctx->SetRef("SmatchetTest::BoundedInt");
        ctx->Yield(2);

        // InputInt's text field takes the id of the label itself (it submits "" under PushID(label)).
        ctx->ItemClick("##BoundedProbe");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("999");
        ctx->Yield();
        IM_CHECK_EQ(g_boundedValue, 10); // still typing: nothing committed, nothing clamped
        IM_CHECK_EQ(g_boundedChanges, 0);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(g_boundedValue, 365); // committed, clamped to the top of the range
        IM_CHECK_EQ(g_boundedChanges, 1);

        ctx->ItemClick("##BoundedProbe");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("0");
        ctx->ItemClick("Sink##BoundedInt"); // a click away ends the edit too
        ctx->Yield(2);
        IM_CHECK_EQ(g_boundedValue, 1); // clamped to the bottom

        ctx->ItemClick("##BoundedProbe/+");
        ctx->Yield(2);
        IM_CHECK_EQ(g_boundedValue, 2); // a step commits at once

        g_boundedValue = 50; // a change from outside shows while the box is idle
        ctx->Yield(2);
        ctx->ItemClick("##BoundedProbe/-");
        ctx->Yield(2);
        IM_CHECK_EQ(g_boundedValue, 49);
    };
}

extern "C" void SmatchetRegisterTextFieldTests(ImGuiTestEngine* engine) {
    RegisterTextFieldClickSelectsAndReplaces(engine);
    RegisterTextFieldLongPasteIsKept(engine);
    RegisterTextFieldEnterEscCommit(engine);
    RegisterTextFieldRefocusAfterEnter(engine);
    RegisterTextFieldFocusOnAppear(engine);
    RegisterTextFieldMultilineKeys(engine);
    RegisterTextFieldTemplateBodyEscKeepsText(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterTextFieldTakesDictation(engine);
    RegisterReadOnlyFieldTakesNoDictation(engine);
#endif
    RegisterTextFieldInsideDialogScope(engine);
    RegisterTextFieldBoundedInt(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
