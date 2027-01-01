// duration_inline_edit_commit.test.cpp — bucket-E (ImGui Test Engine) coverage for the inline
// duration-cell editor's COMMIT / CANCEL contract.
//
// WHAT THIS LOCKS IN — three recently-fixed bugs in TicketFieldEditor.cpp
// RenderTextInlineEdit (the duration path = DrawDurationFieldWithSuggestions):
//   1. No-op edit must NEVER PUT — exiting an EMPTY cell that was already empty, or releasing an
//      existing value unchanged, must queue NO PendingFieldEdit (dirty-check: `valueChanged`).
//   2. Focus-loss must END the edit even when the value is unchanged (the editor must not stick
//      open) — driven by ShouldEndInlineEdit + IsItemDeactivated (not ...AfterEdit).
//   3. Escape cancels with no PUT.
//
// COMPLEMENTS, does NOT duplicate, tests/Core/TicketFieldEditorCommitPolicyPure.test.cpp. That
// suite unit-tests the pure DECISION functions (ShouldCommitInlineFieldEdit / ShouldEndInlineEdit).
// THIS suite drives the REAL ImGui editor through the engine (type / Escape / click-away) and
// asserts the END-TO-END glue produces the right commit-vs-no-commit OUTCOME: that the production
// InputText + IsItemDeactivated + dirty-check wiring actually feeds those pure functions correctly.
//
// HOW IT REACHES THE PRODUCTION CODE — RenderTextInlineEdit is in an anonymous namespace in
// TicketFieldEditor.cpp; SmatchetTest_RenderTextInlineEdit (declared in TicketFieldEditor_detail.h,
// SMATCHET_BUILD_UI_TESTS-only) is a thin external-linkage forwarder onto it. The GuiFunc below
// calls that forwarder every frame the cell is "editing", exactly as RenderTextEditor's editing
// branch does in production — so the duration widget, its list, the dirty-check, and the
// session-end logic are all the REAL code. The only thing the test owns is the per-frame call site
// (which is a 1:1 mirror of RenderTextEditor.cpp:602-604) and the observation of the caller-owned
// pendingEdits vector (the exact vector the production caller passes and later drains to the PUT
// queue) — so a queued edit here is the same signal a real grid edit produces.
//
// ALSO HERE — the worklog dialog's keyboard contract (cases E-K at the end of this file). The dialog
// is the other user of the duration field and steers that field's popup state, so its cases run in
// the same group.
//
// OBSERVATION SURFACE — pendingEdits (std::vector<PendingFieldEdit>), the caller-owned sink
// RenderTextInlineEdit::QueueEdit appends to. A spurious commit = a non-empty vector; a correct
// no-op = an empty vector. Deterministic, in-process, no network, no golden image.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "GridListEdit.h"              // FinishClosed: the grid step that sends a closed dropdown's ticks
#include "TicketFieldEditor.h"         // RenderFieldCell: the touch cases draw whole cells
#include "TicketFieldEditor_detail.h"  // SmatchetTest_RenderTextInlineEdit forwarder
#include "TicketFieldEditor_Worklog.h" // the worklog dialog + its test snapshot
#include "Ui/SmatchetSubmitKeys.h"     // what the key-hint button and the placeholder drew

#include "AppController.h"                         // IAppThreading for the dialog's worker; IssueCreateResult
#include "CachedTicketTypes.h"                     // CachedTicket
#include "DictationInsertionRouter.h"              // speaks into the text cell
#include "DraftStore.h"                            // the entry the worklog dialog keeps
#include "Commands/Scenarios/UiTestScenario.h"     // SmatchetActiveUiTestAppController
#include "GridPane.h"                              // the pane the harness draws the dialog in
#include "Interfaces/IAppTicketMutations.h"        // the facet the dialog saves through
#include "PendingActionTypes.h"                    // PendingActionSubmitResult
#include "RecentSelections.h"                      // the test scope of the picked options
#include "SmatchetUiSession.h"                     // PendingFieldEdit; g_ui.activePaneForDraw
#include "SpreadsheetState.h"                      // SpreadsheetState
#include "TicketGridModel.h"                       // TicketGridColumn
#include "TouchCellEditGesture.h"                  // the touch rules and their test switch
#include "Tracker/TrackerGridFieldDisplay.h"       // TrackerGridFieldAsyncState
#include "Tracker/TrackerFieldValueParseExplain.h" // the dialog and the field explain a bad time with it
#include "TrackerFieldSchema.h"                    // TrackerField
#include "FakeTrackerClient.h"                     // a tracker per pane
#include "SmatchetLocalization.h"
#include "ToastHistoryTestHelpers.h"
#include "Tracker/TrackerDateTimePure.h"
#include "Ui/SmatchetInlineError.h"
#include "Ui/TextCapPure.h"      // the cap of a growing text field
#include "Ui/TouchInputRouter.h" // a finger's taps go in through the router, as on a phone
#include "Ui/SmatchetToast.h"    // the toast a save result goes to when no dialog shows it

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern "C" void SmatchetUiTestMarkKeybindingsDirty(); // Ui/SmatchetUI_Keybindings.cpp, UI-test builds only

namespace {

// Per-test fixture. TU-local global reached through ImGuiTest::UserData (the engine runs GuiFunc and
// TestFunc on the same UI thread in alternating frames, so no synchronisation is needed — same
// pattern as ai_assistant_enter_send.test.cpp).
struct DurationEditState {
    CachedTicket ticket;
    TrackerField field;
    SpreadsheetState state;
    std::vector<PendingFieldEdit> pendingEdits;

    // The dummy "elsewhere" widget the TestFunc clicks to simulate clicking a DIFFERENT cell:
    // its activation deactivates the duration InputText → IsItemDeactivated() fires, exactly as a
    // click on another grid cell does. Counter only exists so the widget has visible side-effect.
    int elsewhereClicks = 0;
};

DurationEditState g_state;

const char* kIssueId = "SMAT-1";
const char* kFieldId = "timeoriginalestimate"; // IsTimeDurationField(...) == true → duration path

// Reset the fixture and seed the cell. `seedValue` is the value already stored on the ticket (the
// "current" pre-edit value); empty string models an empty estimate cell.
void ResetFixture(const std::string& seedValue) {
    g_state.ticket = CachedTicket{};
    g_state.ticket.id = kIssueId;
    if (!seedValue.empty()) {
        g_state.ticket.fieldValues[kFieldId] = seedValue;
    }

    g_state.field = TrackerField{};
    g_state.field.Id = kFieldId;
    g_state.field.Name = "Original estimate";

    g_state.state = SpreadsheetState{};
    g_state.pendingEdits.clear();
    g_state.elsewhereClicks = 0;
}

// Begin editing the duration cell with `currentValue` as the pre-populated buffer — the same call
// RenderTextEditor makes when the user opens the cell (StartEditingField copies the value into
// EditBuffer and arms EditJustStarted).
void StartEditing(const std::string& currentValue) {
    g_state.state.StartEditingField(kIssueId, kFieldId, currentValue);
}

bool IsEditing() { return g_state.state.IsEditingField(kIssueId, kFieldId); }

// GuiFunc — mirrors RenderTextEditor.cpp's editing branch (lines 602-604): while the cell is in
// the editing state, draw the REAL inline editor. A dummy button above it gives the TestFunc a
// concrete "other cell" to click for the focus-loss / click-away gesture.
void DrawDurationEditorHarness(ImGuiTestContext* ctx) {
    auto* s = static_cast<DurationEditState*>(ctx->Test->UserData);
    ImGui::SetNextWindowSize(ImVec2(420, 160), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::DurationInlineEdit", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        // Above the editor: the suggestions list opens below it and must not cover the "other cell".
        if (ImGui::Button("Elsewhere##other_cell")) {
            ++s->elsewhereClicks;
        }
        if (s->state.IsEditingField(kIssueId, kFieldId)) {
            // THE PRODUCTION CALL — duration widget, popup, dirty-check, session-end logic.
            SmatchetTest_RenderTextInlineEdit(s->ticket, s->field, s->state, s->pendingEdits);
        } else {
            ImGui::TextUnformatted("(not editing)");
        }
    }
    ImGui::End();
}

const char* kElsewhereRef = "Elsewhere##other_cell";

// Drive the focus-loss / click-away gesture until the edit session ends, or the frame budget is
// spent. The caret needs a frame or two to reach the field, and a click before that does not end the
// edit, so a single click is not always enough. Re-click "Elsewhere" each iteration until the
// editor closes (IsEditing() == false). Returns true if the session ended within the budget.
bool ClickAwayUntilEnded(ImGuiTestContext* ctx, int maxAttempts = 12) {
    for (int i = 0; i < maxAttempts && IsEditing(); ++i) {
        ctx->MouseMove(kElsewhereRef);
        ctx->MouseClick(0);
        ctx->Yield();
        ctx->Yield();
    }
    return !IsEditing();
}

// ============================================================================
// A. Exit an unchanged EMPTY duration cell → NO commit, session ends.
// ============================================================================
void RegisterExitEmptyUnchangedNoCommit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "ExitEmptyUnchanged_NoCommit");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetFixture(/*seedValue=*/"");
        StartEditing(/*currentValue=*/"");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield();
        ctx->Yield();

        // Do NOT type anything — the empty cell stays empty (the no-op case). End the edit by
        // clicking another cell.
        const bool ended = ClickAwayUntilEnded(ctx);
        IM_CHECK(ended); // bug 2: focus-loss must END the edit even when unchanged

        // bug 1: an unchanged empty cell must queue NO edit (no spurious empty-valued PUT).
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 0);
    };
}

// ============================================================================
// B. Open an EMPTY editor, type a value, COMMIT → exactly one edit with the typed value.
// ============================================================================
// The commit-side complement that proves the no-commit assertions (A/C/D) are not vacuous: a
// genuine change DOES queue exactly one edit carrying the typed value. The suggestions list is up over
// an empty cell and leaves the caret in the field. The
// commit gesture is Enter (EnterReturnsTrue) — the deterministic submit for the duration widget,
// whose focus self-management makes a synthetic pure-focus-loss commit unreliable in the headless
// engine (see the residue NOTE at the end of this file).
void RegisterChangeThenCommit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "TypeIntoEmptyThenCommit_CommitsOnce");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetFixture(/*seedValue=*/""); // empty cell
        StartEditing(/*currentValue=*/"");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield();
        ctx->Yield();

        // Editor auto-focuses; type straight into it.
        ctx->KeyChars("2h");
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_STR_EQ(g_state.state.EditBuffer, "2h"); // the real buffer took the typed value

        // Explicit submit — EnterReturnsTrue inside DrawDurationFieldWithSuggestions.
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield();
        ctx->Yield();
        IM_CHECK(!IsEditing());

        // Exactly one commit, carrying the typed value for this issue+field (changed "" -> "2h").
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 1);
        if (!g_state.pendingEdits.empty()) {
            const PendingFieldEdit& e = g_state.pendingEdits.front();
            IM_CHECK_STR_EQ(e.IssueId.c_str(), kIssueId);
            IM_CHECK_STR_EQ(e.Field->Id.c_str(), kFieldId);
            IM_CHECK_EQ(static_cast<int>(e.Values.size()), 1);
            if (!e.Values.empty()) {
                IM_CHECK_STR_EQ(e.Values.front().c_str(), "2h");
            }
        }
    };
}

// A refresh that replaces the value under the open editor: the edit records the value it opened on, which the offline
// replay compares with the server (ADR-0016), and apart from it the value it replaces.
void RegisterRefreshUnderEditorKeepsBase(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "RefreshUnderTheEditor_KeepsTheOpeningBase");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        for (const bool refreshed : {false, true}) {
            ResetFixture(/*seedValue=*/"");
            StartEditing(/*currentValue=*/"");
            ctx->SetRef("SmatchetTest::DurationInlineEdit");
            ctx->Yield(2);
            ctx->KeyChars("2h");
            ctx->Yield(2);
            if (refreshed) {
                g_state.ticket.fieldValues[kFieldId] = "5h";
            }
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(2);
            IM_CHECK(!IsEditing());
            IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 1);
            const PendingFieldEdit& e = g_state.pendingEdits.front();
            IM_CHECK_NO_RET(e.HasOriginalValue);
            IM_CHECK_STR_EQ_NO_RET(e.OriginalValue.c_str(), "");
            IM_CHECK_EQ_NO_RET(e.HasReplacedValue, refreshed);
            IM_CHECK_STR_EQ_NO_RET(e.ReplacedValue.c_str(), refreshed ? "5h" : "");
        }
    };
}

// ============================================================================
// C. Escape after focusing an existing value → NO commit, session ends.
// ============================================================================
void RegisterEscapeCancelsNoCommit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "EscapeOnExistingValue_NoCommit");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetFixture(/*seedValue=*/"1h"); // cell already holds a value
        StartEditing(/*currentValue=*/"1h");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield();
        ctx->Yield();

        // Editor auto-focuses on StartEditing; the existing value "1h" is in the focused input.
        // Escape — ImGui reverts the buffer and the edit must cancel with no PUT.
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield();
        ctx->Yield();

        IM_CHECK(!IsEditing());                                        // bug 3: Escape ends the session
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 0); // bug 3: Escape never PUTs
    };
}

// ============================================================================
// D. Open editor on a cell WITH a value, click another cell without changing it → ENDS, NO commit.
// ============================================================================
// Faithful to production: the buffer seed and the stored value are the SAME value (the grid passes
// `ticket.GetFieldValue(field.Id)` both as the cell's currentValue and as the dirty-check baseline —
// SmatchetActiveProjectGridUi.cpp:1207), and duration values are stored already-formatted ("3h"),
// so there is NO raw-vs-formatted split. The two invariants under test are the real remaining bugs:
//   - bug "stuck editor" (focus-loss must END an UNCHANGED duration edit): the duration widget's
//     deactivation now flows through IsItemDeactivated() (not ...AfterEdit, which fires only after a
//     real edit). A click away, which may first close the suggestions popup, ends the
//     session. NO Escape fallback here — the IM_CHECK(!IsEditing()) below has
//     teeth: against the pre-fix ...AfterEdit it stays open and FAILS.
//   - bug "no-op PUT" (unchanged value must NEVER commit): the dirty check (valueChanged) keeps the
//     session-end from queuing an edit.
void RegisterUnchangedExistingValueNoCommit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "UnchangedExistingValue_NoCommit");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetFixture(/*seedValue=*/"3h"); // production: buffer seed == stored value == GetFieldValue
        StartEditing(/*currentValue=*/"3h");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield();
        ctx->Yield();

        // Focus-loss ONLY: click another cell, value untouched. No Escape fallback.
        const bool ended = ClickAwayUntilEnded(ctx);
        IM_CHECK(ended); // stuck-editor fix: focus-loss ENDS an unchanged duration edit

        // bug 1 (the load-bearing assertion): an unchanged existing value must NEVER PUT.
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 0);
    };
}

// ============================================================================
// D8. A stored duration longer than the editor's fixed buffer: its cut copy is never committed.
// ============================================================================
void RegisterTooLongStoredValueNeverCommits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "TooLongStoredValue_NeverCommits");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        std::string stored = "1h";
        while (stored.size() < 600) {
            stored += " 1h";
        }
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        for (const bool enter : {true, false}) {
            ResetFixture(stored);
            StartEditing(stored);
            ctx->Yield(2);
            IM_CHECK(IsEditing());
            // A sync shortens the stored value meanwhile: what counts is the value the editor was opened on.
            g_state.ticket.fieldValues[kFieldId] = "2h";
            ctx->Yield(2);
            if (enter) {
                IM_CHECK(ImGui::GetActiveID() != 0);
                ctx->KeyPress(ImGuiKey_Enter);
                ctx->Yield(2);
            } else {
                IM_CHECK(ClickAwayUntilEnded(ctx));
            }
            IM_CHECK(!IsEditing());
            IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 0);
        }
    };
}

// The suggestions list row that reads `text`, in whichever window shows it. Zero when no list shows it.
ImGuiID SuggestionRow(ImGuiTestContext* ctx, const char* text) {
    // The ids first: looking one up yields frames, and a frame may reorder or grow the window list.
    std::vector<ImGuiID> candidates;
    for (const ImGuiWindow* w : GImGui->Windows) {
        if (w->Active && std::string(w->Name) != "SmatchetTest::DurationInlineEdit") {
            candidates.push_back(ImHashStr(text, 0, w->ID));
        }
    }
    for (const ImGuiID id : candidates) {
        if (ctx->ItemInfo(id, ImGuiTestOpFlags_NoError).ID != 0) {
            return id;
        }
    }
    return 0;
}

bool ClickSuggestionRow(ImGuiTestContext* ctx, const char* text) {
    const ImGuiID id = SuggestionRow(ctx, text);
    if (id == 0) {
        return false;
    }
    ctx->MouseMoveToPos(ctx->ItemInfo(id).RectClipped.GetCenter());
    ctx->MouseClick(0);
    ctx->Yield(6); // the caret goes back to the field over the next frames
    return true;
}

// D2. Down in the field opens the suggestions; clicking one puts it in the field, keeps the cell open and commits
// nothing until Enter.
void RegisterPickSuggestionThenCommit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "PickSuggestion_FillsField_EnterCommits");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::vector<std::string> offered = g_ui.cfg.DurationSuggestions;
        IM_CHECK(!offered.empty());
        ResetFixture("");
        StartEditing("");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield(4);
        if (SuggestionRow(ctx, offered.back().c_str()) == 0) {
            ctx->KeyPress(ImGuiKey_DownArrow);
            ctx->Yield(3);
        }
        IM_CHECK(ClickSuggestionRow(ctx, offered.back().c_str()));
        IM_CHECK(IsEditing());
        IM_CHECK_STR_EQ(g_state.state.EditBuffer, offered.back().c_str());
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 0);

        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(!IsEditing());
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 1);
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits[0].Values.size()), 1);
        IM_CHECK_STR_EQ(g_state.pendingEdits[0].Values[0].c_str(), offered.back().c_str());
    };
}

// Sets the configured suggestions for one test.
class SuggestionsForTest {
  public:
    explicit SuggestionsForTest(std::vector<std::string> suggestions) : m_Before(g_ui.cfg.DurationSuggestions) {
        g_ui.cfg.DurationSuggestions = std::move(suggestions);
    }
    ~SuggestionsForTest() { g_ui.cfg.DurationSuggestions = m_Before; }
    SuggestionsForTest(const SuggestionsForTest&) = delete;
    SuggestionsForTest& operator=(const SuggestionsForTest&) = delete;

  private:
    std::vector<std::string> m_Before;
};

// D3. The list follows the typed text while the caret stays in the field, and the arrows and Enter pick from it
// (audit #46).
void RegisterSuggestionsFollowTyping(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "Suggestions_FollowTypingWithoutTakingTheCaret");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const SuggestionsForTest suggestions({"15m", "1h", "1h 30m", "2h"});
        ResetFixture("");
        StartEditing("");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield(4);
        IM_CHECK_NO_RET(SuggestionRow(ctx, "15m") != 0);
        IM_CHECK_NO_RET(SuggestionRow(ctx, "2h") != 0);
        const ImGuiID field = GImGui->ActiveId;
        IM_CHECK(field != 0);

        ctx->KeyChars("1");
        ctx->KeyChars("h");
        ctx->Yield(2);
        IM_CHECK_NO_RET(SuggestionRow(ctx, "1h 30m") != 0);
        IM_CHECK_NO_RET(SuggestionRow(ctx, "2h") == 0);
        IM_CHECK_EQ_NO_RET(GImGui->ActiveId, field);
        ctx->KeyChars(" 3"); // typing goes on in the field with the list up
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_state.state.EditBuffer, "1h 3");

        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK(IsEditing()); // Enter took the row, not the edit
        IM_CHECK_STR_EQ_NO_RET(g_state.state.EditBuffer, "1h 30m");
        IM_CHECK_EQ_NO_RET(GImGui->ActiveId, field);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!IsEditing());
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 1);
        IM_CHECK_STR_EQ_NO_RET(g_state.pendingEdits[0].Values[0].c_str(), "1h 30m");
    };
}

// D4. A list longer than it shows scrolls with the arrows. Esc closes the list first, then cancels the edit.
void RegisterSuggestionsScrollAndEsc(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "Suggestions_LongListScrolls_EscClosesItFirst");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        std::vector<std::string> many;
        for (int i = 1; i <= 14; ++i) {
            many.push_back(std::to_string(i) + "h");
        }
        const SuggestionsForTest suggestions(many);
        ResetFixture("");
        StartEditing("");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield(4);
        ctx->KeyPress(ImGuiKey_DownArrow, 14);
        ctx->Yield(3);
        const ImGuiID last = SuggestionRow(ctx, "14h");
        IM_CHECK(last != 0);
        IM_CHECK_GT_NO_RET(ctx->ItemInfo(last).RectClipped.GetHeight(), 4.0f);

        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK(IsEditing());
        IM_CHECK_NO_RET(SuggestionRow(ctx, "14h") == 0);
        IM_CHECK_STR_EQ_NO_RET(g_state.state.EditBuffer, "");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!IsEditing());
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_state.pendingEdits.size()), 0);
    };
}

// The suggestions list window, while one is up.
ImGuiWindow* SuggestionsWindow() {
    for (ImGuiWindow* w : GImGui->Windows) {
        if (w->Active && std::strncmp(w->Name, "##duration_suggestions_", 23) == 0) {
            return w;
        }
    }
    return nullptr;
}

// Presses the left button at `pos` for a few frames, as a hand does.
void PressAt(ImGuiTestContext* ctx, const ImVec2& pos) {
    ctx->MouseMoveToPos(pos);
    ctx->MouseDown(0);
    ctx->Yield(3);
    ctx->MouseUp(0);
    ctx->Yield(3);
}

// D5. The list button opens and closes the list, a press on it or beside the rows keeps the edit and gives the caret
// back, and a press elsewhere still ends the edit.
void RegisterSuggestionsButton(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "Suggestions_ButtonAndPaddingKeepTheEdit");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        std::vector<std::string> many;
        for (int i = 1; i <= 14; ++i) {
            many.push_back(std::to_string(i) + "h");
        }
        const SuggestionsForTest suggestions(many);
        ResetFixture("3h");
        StartEditing("3h");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield(4);
        const ImGuiID field = GImGui->ActiveId;
        IM_CHECK(field != 0);
        const ImRect box = ctx->ItemInfo(field).RectFull;
        const ImVec2 button(box.Max.x + 12.0f, box.GetCenter().y);
        IM_CHECK(SuggestionsWindow() != nullptr); // the edit opened it
        PressAt(ctx, button);
        IM_CHECK_NO_RET(SuggestionsWindow() == nullptr);
        IM_CHECK(IsEditing());
        IM_CHECK_EQ_NO_RET(GImGui->ActiveId, field);

        PressAt(ctx, button);
        IM_CHECK(SuggestionsWindow() != nullptr);
        IM_CHECK_EQ_NO_RET(GImGui->ActiveId, field);

        // The scrollbar, then a press on the button that is let go elsewhere.
        const ImRect bar = ImGui::GetWindowScrollbarRect(SuggestionsWindow(), ImGuiAxis_Y);
        PressAt(ctx, bar.GetCenter());
        IM_CHECK(IsEditing());
        IM_CHECK_NO_RET(SuggestionsWindow() != nullptr);
        IM_CHECK_EQ_NO_RET(GImGui->ActiveId, field);
        ctx->MouseMoveToPos(button);
        ctx->MouseDown(0);
        ctx->Yield(2);
        ctx->MouseMoveToPos(ImVec2(box.Min.x + 10.0f, box.Min.y - 60.0f));
        ctx->MouseUp(0);
        ctx->Yield(3);
        IM_CHECK(IsEditing());
        IM_CHECK_EQ_NO_RET(GImGui->ActiveId, field);
        IM_CHECK_STR_EQ_NO_RET(g_state.state.EditBuffer, "3h");

        IM_CHECK_NO_RET(ClickAwayUntilEnded(ctx));
        IM_CHECK_NO_RET(SuggestionsWindow() == nullptr);
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_state.pendingEdits.size()), 0);
    };
}

// D6. A press elsewhere while the caret is on its way back from the list ends the edit.
void RegisterPressWhileCaretReturns(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "Suggestions_PressElsewhereWhileTheCaretReturnsEnds");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const SuggestionsForTest suggestions({"15m", "1h"});
        ResetFixture("3h");
        StartEditing("3h");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield(4);
        const ImRect box = ctx->ItemInfo(GImGui->ActiveId).RectFull;
        const ImVec2 elsewhere = ctx->ItemInfo(kElsewhereRef).RectFull.GetCenter();
        ctx->MouseMoveToPos(ImVec2(box.Max.x + 12.0f, box.GetCenter().y));
        ctx->MouseDown(0);
        ctx->MouseMoveToPos(elsewhere);
        IM_CHECK(IsEditing());
        ctx->MouseUp(0); // asks for the caret; the next press comes before it is back
        ctx->MouseDown(0);
        ctx->Yield(3);
        ctx->MouseUp(0);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!IsEditing());
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_state.pendingEdits.size()), 0);
    };
}

// D7. A typed character that opens the cell already narrows the list (type-to-edit), and Esc then closes the list
// before it drops the text.
void RegisterSuggestionsTypedOpen(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "Suggestions_TypedOpenIsNarrowed");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const SuggestionsForTest suggestions({"15m", "30m", "2h", "2h 30m"});
        ResetFixture("1h");
        g_state.state.StartEditingFieldWithText(kIssueId, kFieldId, "1h", "2");
        ctx->SetRef("SmatchetTest::DurationInlineEdit");
        ctx->Yield(4);
        IM_CHECK_NO_RET(SuggestionRow(ctx, "2h 30m") != 0);
        IM_CHECK_NO_RET(SuggestionRow(ctx, "15m") == 0);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK(IsEditing());
        IM_CHECK_NO_RET(SuggestionsWindow() == nullptr);
        IM_CHECK_STR_EQ_NO_RET(g_state.state.EditBuffer, "2");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!IsEditing());
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_state.pendingEdits.size()), 0);
    };
}

// Bare unit. The row offered for a number with no unit follows the user's setting: "90" is 1h 30m in minutes only.
void RegisterSuggestionsReadTheBareUnit(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "Suggestions_BareNumberFollowsTheSetting");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDurationEditorHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        struct RestoreSetting {
            bool Saved = g_ui.cfg.BareDurationIsHours;
            ~RestoreSetting() { g_ui.cfg.BareDurationIsHours = Saved; }
        } restore;
        const SuggestionsForTest suggestions({"15m", "1h 30m"});
        for (const bool hours : {false, true}) {
            g_ui.cfg.BareDurationIsHours = hours;
            ResetFixture("");
            StartEditing("");
            ctx->SetRef("SmatchetTest::DurationInlineEdit");
            ctx->Yield(4);
            IM_CHECK(SuggestionRow(ctx, "1h 30m") != 0);
            ctx->KeyChars("90");
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(g_state.state.EditBuffer, "90");
            IM_CHECK_NO_RET((SuggestionRow(ctx, "1h 30m") != 0) == !hours);
            ctx->KeyPress(ImGuiKey_Escape); // the list, when it is up
            if (IsEditing()) {
                ctx->KeyPress(ImGuiKey_Escape);
            }
            ctx->Yield(2);
            IM_CHECK(!IsEditing());
        }
    };
}

// NOTE on the two duration gestures NOT covered as bucket-E here:
//   - Pure FOCUS-LOSS commit of a *changed* duration value, and
//   - In-place EDIT (backspace/replace) of an existing duration value,
// both were not drivable with synthetic engine input while the suggestions were a popup that took the caret. The COMMIT
// path itself is proven by case B (type → Enter), and the no-op/no-PUT + session-end invariants (the three fixed bugs)
// are fully covered by A/C/D. The pure DECISION logic for those gestures is already covered by
// tests/Core/TicketFieldEditorCommitPolicyPure.test.cpp.

// ============================================================================
// Worklog dialog keyboard contract (TicketFieldEditor_Worklog.cpp)
// ============================================================================
// The dialog is the other user of the duration field, and it tells that field to keep its list closed
// while the caret lands in Time spent on open (PrimeTimeSpentFocus). These cases drive the REAL dialog:
// the caret on open, Enter in Time spent, Ctrl+Enter from any field, and Esc. The save goes to a
// recording IAppTicketMutations, so a test counts saves and reads what was sent without a tracker.

// Records every worklog the dialog's worker submits. The dialog reaches nothing else on this facet.
class RecordingWorklogMutations final : public IAppTicketMutations {
  public:
    struct Call {
        std::string IssueId;
        std::string TimeSpent;
        std::string Description;
        /// The pane and tracker site the worklog was sent to.
        std::string TargetPaneId;
        std::string TargetBackendKey;
        /// What the send-or-queue route was told about the tracker.
        TrackerConnectivityState TargetConnectivity = TrackerConnectivityState::Unknown;
        std::string TimeRemaining;
        std::string AdjustEstimate;
        std::string Started;
    };

    using IAppTicketMutations::QueueCreateOffline;

    std::shared_ptr<const TrackerField> FindFieldSnapshotById(const std::string&) const override { return nullptr; }
    /// The focused pane, as the controller latches it: it can still be another pane than the one that
    /// draws the dialog (the pane focus follows a click a frame or two late).
    PendingActionTarget LatchPendingActionTarget() const override {
        PendingActionTarget target;
        target.PaneId = m_FocusedPaneId;
        target.BackendKey = m_BackendKey;
        return target;
    }
    /// A named pane, as the controller latches it: its tracker site when the pane is known (SetPaneSite),
    /// otherwise a target with no backend and no backend key, like a pane with no live context.
    PendingActionTarget LatchPendingActionTargetForPane(const std::string& paneId) const override {
        PendingActionTarget target;
        target.PaneId = paneId;
        const auto it = m_PaneSites.find(paneId);
        if (it != m_PaneSites.end()) {
            target.BackendKey = it->second;
        }
        const auto backend = m_PaneBackends.find(paneId);
        if (backend != m_PaneBackends.end()) {
            target.Backend = backend->second;
        }
        return target;
    }
    PendingActionSubmitResult SubmitFieldEditOrQueue(const PendingActionTarget&, const std::string&,
                                                     const TrackerField&, const std::vector<std::string>&) override {
        return PendingActionSubmitResult();
    }
    PendingActionSubmitResult QueueFieldEditWithoutSending(const PendingActionTarget&, const std::string&,
                                                           const TrackerField&,
                                                           const std::vector<std::string>&) override {
        return PendingActionSubmitResult();
    }
    void StashUnrunFieldEdits(UnrunFieldEditJob) override {}
    void StashUnrunWrite(UnrunWrite) override {}
    PendingActionSubmitResult SubmitOrQueueComment(const PendingActionTarget&, const std::string&,
                                                   const std::string&) override {
        return PendingActionSubmitResult();
    }
    // Runs on the dialog's worker thread.
    PendingActionSubmitResult SubmitOrQueueWorklog(const PendingActionTarget& target, const std::string& issueId,
                                                   const std::string& timeSpent, const std::string& timeRemaining,
                                                   const std::string& adjustEstimate,
                                                   const std::string& workDescription,
                                                   const std::string& started) override {
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            Call call;
            call.IssueId = issueId;
            call.TimeSpent = timeSpent;
            call.Description = workDescription;
            call.TargetPaneId = target.PaneId;
            call.TargetBackendKey = target.BackendKey;
            call.TargetConnectivity = target.Connectivity;
            call.TimeRemaining = timeRemaining;
            call.AdjustEstimate = adjustEstimate;
            call.Started = started;
            m_Calls.push_back(std::move(call));
        }
        while (m_Hold.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        PendingActionSubmitResult result;
        result.K = m_Fail.load() ? PendingActionSubmitResult::Kind::Failed : PendingActionSubmitResult::Kind::Sent;
        return result;
    }
    std::int64_t QueueCreateOffline(const IssueDraft&) override { return 0; }
    std::future<IssueCreateResult> CreateIssueAsync(const IssueDraft&, smatchet::ui::CancelToken) override {
        return std::future<IssueCreateResult>();
    }
    std::future<IssueCreateResult> CreateOrQueueIssueAsync(const IssueDraft&, smatchet::ui::CancelToken) override {
        return std::future<IssueCreateResult>();
    }
    std::shared_ptr<const std::vector<CachedTicket>> GetActiveTicketsSnapshot() const override { return nullptr; }
    // Bulk-edit pre-flight reads; the single-worklog dialog never calls them.
    TrackerConnectivityState GetLastTrackerConnectivityState() const override { return m_Connectivity.load(); }
    bool IsShuttingDown() const override { return false; }

    /// The focused pane and its tracker site. UI-thread only, like the open request: the test coroutine
    /// and the GuiFunc never run at once. Reset leaves it alone.
    void SetFocusedPane(const std::string& paneId, const std::string& backendKey) {
        m_FocusedPaneId = paneId;
        m_BackendKey = backendKey;
    }
    /// The panes LatchPendingActionTargetForPane knows, each with its tracker site. UI-thread only, like
    /// SetFocusedPane. Reset leaves them alone.
    void SetPaneSite(const std::string& paneId, const std::string& backendKey) { m_PaneSites[paneId] = backendKey; }
    void ClearPaneSites() { m_PaneSites.clear(); }
    /// The tracker client of a named pane. UI-thread only, like SetPaneSite.
    void SetPaneBackend(const std::string& paneId, std::shared_ptr<ITrackerBackend> backend) {
        m_PaneBackends[paneId] = std::move(backend);
    }
    void ClearPaneBackends() { m_PaneBackends.clear(); }
    /// The last connectivity probe, as the controller reports it. Reset puts it back to reachable.
    void SetConnectivity(TrackerConnectivityState state) { m_Connectivity.store(state); }
    /// While held, a submit stays "in flight" (the worker waits) so a test can act during the save.
    void SetHold(bool hold) { m_Hold.store(hold); }
    /// The tracker turns the next submits down. Reset ends it.
    void SetFail(bool fail) { m_Fail.store(fail); }
    std::vector<Call> Calls() const {
        std::lock_guard<std::mutex> lock(m_Mutex);
        return m_Calls;
    }
    int CallCount() const { return static_cast<int>(Calls().size()); }
    void Reset() {
        m_Hold.store(false);
        m_Fail.store(false);
        m_Connectivity.store(TrackerConnectivityState::AuthenticatedReachable);
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Calls.clear();
    }

  private:
    mutable std::mutex m_Mutex;
    std::vector<Call> m_Calls;
    std::atomic<bool> m_Hold{false};
    std::atomic<bool> m_Fail{false};
    std::atomic<TrackerConnectivityState> m_Connectivity{TrackerConnectivityState::AuthenticatedReachable};
    std::string m_FocusedPaneId;
    std::string m_BackendKey;
    std::map<std::string, std::string> m_PaneSites;
    std::map<std::string, std::shared_ptr<ITrackerBackend>> m_PaneBackends;
};

// TU-lifetime: the dialog's worker keeps a pointer to the facet until its submit returns.
RecordingWorklogMutations g_worklogMutations;
CachedTicket g_worklogTicket;
bool g_worklogOpenRequested = false;
// The grid pane the harness draws the dialog in, as the pane-window loop does (g_ui.activePaneForDraw).
// An empty id draws it outside any pane, like the field viewer.
GridPane g_worklogDrawingPane;
// Another grid pane that shows the same issue in the same column and draws the dialog first each frame, as a
// second visible pane window does. Empty: no such pane.
GridPane g_worklogOtherDrawingPane;
// The owning pane stopped drawing the cell (the pane was closed or hidden, or the row left its grid).
bool g_worklogOwnerPaneHidden = false;

const char* kWorklogHostWindow = "SmatchetTest::WorklogDialog";
const char* kWorklogIssueId = "WLOGTEST-1"; // no grid row has it, so only this harness draws the dialog
const char* kWorklogOwnerField = "timespent";
// Two tracker sites that both have an issue with the harness's key.
const char* kWorklogSiteKey = "Jira@site-a.example";
const char* kWorklogOtherSiteKey = "Jira@site-b.example";
// The draft-store scope the dialog keeps its entry under: the site, then the issue. Spelled out here
// rather than taken from the product helper, so a change of shape shows up as a failing case.
std::string WorklogDraftScopeForTest(const char* backendKey = kWorklogSiteKey) {
    return std::string(backendKey) + "|" + kWorklogIssueId;
}
// "0m" reads as a duration but logs nothing, so the dialog asks for a time above zero (the same words the field
// shows under itself). Built with the parser's own text so the case holds in any language.
std::string WorklogBadTimeError() {
    TrackerParseExplain::ParseMessage zero;
    zero.Id = TrackerParseExplain::ParseMessageId::DurationRequiredPositive;
    return TrackerParseExplain::DescribeParseMessage(zero);
}

using TicketFieldEditorWorklog::GetWorklogDialogSnapshotForTests;
using TicketFieldEditorWorklog::WorklogDialogTestSnapshot;

// GuiFunc: a host window that opens the dialog on request and draws it every frame, the way the
// owning grid cell does.
void DrawWorklogDialogHarness(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (!app) {
        return;
    }
    ImGui::SetNextWindowSize(ImVec2(420, 120), ImGuiCond_Appearing);
    if (ImGui::Begin(kWorklogHostWindow, nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted("worklog dialog host");
        // The pane loop has already run this frame, so the slot is free; it is put back right after.
        GridPane* const savedPane = g_ui.activePaneForDraw;
        if (!g_worklogOtherDrawingPane.id.empty()) {
            // Its own id scope, as its own pane window has: the open popup is not under it.
            g_ui.activePaneForDraw = &g_worklogOtherDrawingPane;
            ImGui::PushID(g_worklogOtherDrawingPane.id.c_str());
            TicketFieldEditorWorklog::RenderTimeTrackingModal(*app, g_worklogMutations, g_worklogTicket,
                                                              kWorklogOwnerField);
            ImGui::PopID();
        }
        g_ui.activePaneForDraw = g_worklogDrawingPane.id.empty() ? savedPane : &g_worklogDrawingPane;
        // Opened inside the pane's draw, as the grid cell does on a click.
        if (g_worklogOpenRequested) {
            g_worklogOpenRequested = false;
            TicketFieldEditorWorklog::OpenWorklogDialog(g_worklogTicket, kWorklogOwnerField);
        }
        if (!g_worklogOwnerPaneHidden) {
            TicketFieldEditorWorklog::RenderTimeTrackingModal(*app, g_worklogMutations, g_worklogTicket,
                                                              kWorklogOwnerField);
        }
        g_ui.activePaneForDraw = savedPane;
    }
    ImGui::End();
}

template <typename Pred> bool WorklogYieldUntil(ImGuiTestContext* ctx, int maxFrames, Pred done) {
    for (int i = 0; i < maxFrames && !done(); ++i) {
        ctx->Yield();
    }
    return done();
}

// The dialog's window while it is the topmost popup; null when it is closed or a popup of its own
// (the duration suggestions, the date picker, the templates) is open above it.
ImGuiWindow* WorklogDialogOnTop() {
    ImGuiContext& g = *GImGui;
    if (g.OpenPopupStack.Size == 0) {
        return nullptr;
    }
    ImGuiWindow* top = g.OpenPopupStack.back().Window;
    return (top != nullptr && (top->Flags & ImGuiWindowFlags_Modal) != 0) ? top : nullptr;
}

// Closes the dialog the way a finished save does and releases a held submit. Every case ends here,
// passed or failed: an open modal or a waiting worker would break the tests that follow.
void CloseWorklogDialog(ImGuiTestContext* ctx) {
    g_worklogMutations.SetHold(false);
    TicketFieldEditorWorklog::RequestCloseWorklogDialogForTests();
    if (!WorklogYieldUntil(ctx, 120, []() { return !GetWorklogDialogSnapshotForTests().Active; })) {
        ctx->LogError("worklog dialog still open after the close request");
    }
}

// Opens a fresh dialog and waits for its first draw. False (and a failed check) when the app is
// missing or the dialog never appeared.
// `focusedPaneId` / `backendKey` are the focused pane the controller latches; `drawingPaneId` is the pane
// the dialog is opened from and drawn in (empty: outside any pane), on site `drawingPaneBackendKey` (null:
// the controller knows no such pane, so it has no tracker).
bool OpenWorklogDialogForTest(ImGuiTestContext* ctx, bool keepDrafts = false, const char* backendKey = kWorklogSiteKey,
                              const char* focusedPaneId = "", const char* drawingPaneId = "",
                              const char* drawingPaneBackendKey = nullptr) {
    if (!keepDrafts) {
        smatchet::drafts::ResetForTests(); // an entry an earlier case kept must not prefill this one
    }
    if (SmatchetActiveUiTestAppController() == nullptr) {
        IM_CHECK_NO_RET(SmatchetActiveUiTestAppController() != nullptr);
        return false;
    }
    if (GetWorklogDialogSnapshotForTests().Active) {
        CloseWorklogDialog(ctx); // left open by a case that failed part-way
    }
    g_worklogMutations.Reset();
    g_worklogMutations.SetFocusedPane(focusedPaneId, backendKey);
    g_worklogMutations.ClearPaneSites();
    if (!std::string(focusedPaneId).empty()) {
        g_worklogMutations.SetPaneSite(focusedPaneId, backendKey);
    }
    if (!std::string(drawingPaneId).empty() && drawingPaneBackendKey != nullptr) {
        g_worklogMutations.SetPaneSite(drawingPaneId, drawingPaneBackendKey);
    }
    g_worklogDrawingPane = GridPane{};
    g_worklogDrawingPane.id = drawingPaneId;
    g_worklogOtherDrawingPane = GridPane{};
    g_worklogOwnerPaneHidden = false;
    g_worklogTicket = CachedTicket{};
    g_worklogTicket.id = kWorklogIssueId;
    g_worklogTicket.fieldValues["timeestimate"] = "4h";
    g_worklogOpenRequested = true;
    const bool opened = WorklogYieldUntil(
        ctx, 60, []() { return GetWorklogDialogSnapshotForTests().Active && WorklogDialogOnTop() != nullptr; });
    IM_CHECK_NO_RET(opened);
    return opened;
}

bool WaitForCaretInTimeSpent(ImGuiTestContext* ctx) {
    return WorklogYieldUntil(ctx, 30, []() { return GetWorklogDialogSnapshotForTests().TimeSpentActive; });
}

ImGuiTest* RegisterWorklogDialogTest(ImGuiTestEngine* engine, const char* name) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", name);
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        if (ctx->IsFirstGuiFrame()) {
            smatchet::recents::BeginSharedTestScope(); // a save remembers its values; not in the user's own list
        }
        DrawWorklogDialogHarness(ctx);
    };
    t->TeardownFunc = [](ImGuiTestContext*) { smatchet::recents::EndSharedTestScope(); };
    return t;
}

// E. The dialog opens with the caret in Time spent and nothing on top of it, so typing lands there.
// Fails if PrimeTimeSpentFocus stops keeping the suggestions list closed for a caret the dialog placed.
void RegisterWorklogOpensWithCaretInTimeSpent(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_OpensWithCaretInTimeSpent");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->Yield(6); // long enough for a suggestions popup to have opened, had the field asked for one
        IM_CHECK_NO_RET(WorklogDialogOnTop() != nullptr);
        IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().TimeSpentActive);

        ctx->KeyChars("1h");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().TimeSpent.c_str(), "1h");
        IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);
        CloseWorklogDialog(ctx);
    };
}

// F. Enter in Time spent on a value that does not parse: the error shows, nothing is sent, and the
// caret goes back into the field with the text still there.
void RegisterWorklogEnterOnBadTimeSpent(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_EnterOnBadTimeSpent_ErrorAndCaretBack");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("0m");
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(WorklogYieldUntil(
            ctx, 30, []() { return GetWorklogDialogSnapshotForTests().ErrorMsg == WorklogBadTimeError(); }));
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->Yield(6);
        const WorklogDialogTestSnapshot snap = GetWorklogDialogSnapshotForTests();
        IM_CHECK_NO_RET(snap.Active);
        IM_CHECK_NO_RET(snap.TimeSpentActive);
        IM_CHECK_NO_RET(WorklogDialogOnTop() != nullptr);
        IM_CHECK_STR_EQ_NO_RET(snap.TimeSpent.c_str(), "0m");
        IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);
        CloseWorklogDialog(ctx);
    };
}

// A time with no unit is minutes or hours, as the user's setting says, in what the dialog sends.
void RegisterWorklogBareNumberFollowsSetting(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_BareNumberFollowsTheSetting");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        struct RestoreSetting {
            bool Saved = g_ui.cfg.BareDurationIsHours;
            ~RestoreSetting() { g_ui.cfg.BareDurationIsHours = Saved; }
        } restore;
        for (const bool hours : {false, true}) {
            g_ui.cfg.BareDurationIsHours = hours;
            if (!OpenWorklogDialogForTest(ctx)) {
                return;
            }
            IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
            ctx->KeyChars("2");
            ctx->KeyPress(ImGuiKey_Enter);
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
            IM_CHECK_NO_RET(calls.size() == 1);
            if (!calls.empty()) {
                IM_CHECK_STR_EQ_NO_RET(calls.front().TimeSpent.c_str(), hours ? "2h" : "2m");
            }
            CloseWorklogDialog(ctx);
        }
    };
}

// G. Enter in Time spent saves; Ctrl+Enter while that save is running sends nothing more; the dialog
// closes when the save lands.
void RegisterWorklogEnterSavesOnce(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_EnterSaves_CtrlEnterWhileSavingSendsNothing");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        g_worklogMutations.SetHold(true);
        ctx->KeyChars("30m");
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 120, []() {
            return g_worklogMutations.CallCount() == 1 && GetWorklogDialogSnapshotForTests().SubmitInFlight;
        }));

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(6);
        IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 1);
        IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().Active);

        g_worklogMutations.SetHold(false);
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
        IM_CHECK_NO_RET(calls.size() == 1);
        if (calls.size() == 1) {
            IM_CHECK_STR_EQ_NO_RET(calls.front().IssueId.c_str(), kWorklogIssueId);
            IM_CHECK_STR_EQ_NO_RET(calls.front().TimeSpent.c_str(), "30m");
        }
        CloseWorklogDialog(ctx);
    };
}

// H. Ctrl+Enter from the description saves once, with the description as typed (no newline added).
void RegisterWorklogCtrlEnterFromDescription(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_CtrlEnterInDescription_SavesOnce");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("1h");
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("##WorklogDesc");
            ctx->KeyChars("notes");
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().Description.c_str(), "notes");
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
            IM_CHECK_NO_RET(calls.size() == 1);
            if (calls.size() == 1) {
                IM_CHECK_STR_EQ_NO_RET(calls.front().TimeSpent.c_str(), "1h");
                IM_CHECK_STR_EQ_NO_RET(calls.front().Description.c_str(), "notes");
            }
        }
        CloseWorklogDialog(ctx);
    };
}

// #2981: a Time remaining that was typed and never confirmed with Enter is what Save sends.
void RegisterWorklogTypedRemainingIsSent(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_TypedTimeRemaining_SentWithoutEnter");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("1h");
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("##WorklogDesc"); // closes the suggestions that opened under Time spent
            ctx->Yield(2);
            ctx->ItemClick("##WorklogTimeRemaining/##duration_input");
            ctx->Yield(2);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
            ctx->KeyChars("2h");
            ctx->Yield(2);
            IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().TimeRemainingManuallyEdited);
            ctx->ItemClick("Save");
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
            IM_CHECK_NO_RET(calls.size() == 1);
            if (calls.size() == 1) {
                IM_CHECK_STR_EQ_NO_RET(calls.front().TimeRemaining.c_str(), "2h");
                IM_CHECK_STR_EQ_NO_RET(calls.front().AdjustEstimate.c_str(), "new");
            }
        }
        CloseWorklogDialog(ctx);
    };
}

// #2981: a Time remaining that was cleared names no estimate, so the tracker works it out: "new" without one is
// refused.
void RegisterWorklogBlankRemainingIsAuto(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_ClearedTimeRemaining_LeavesItToTheTracker");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("1h");
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("##WorklogDesc"); // closes the suggestions that opened under Time spent
            ctx->Yield(2);
            ctx->ItemClick("##WorklogTimeRemaining/##duration_input");
            ctx->Yield(2);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
            ctx->KeyPress(ImGuiKey_Delete);
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(2);
            IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().TimeRemainingManuallyEdited);
            ctx->ItemClick("Save");
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
            IM_CHECK_NO_RET(calls.size() == 1);
            if (calls.size() == 1) {
                IM_CHECK_STR_EQ_NO_RET(calls.front().TimeRemaining.c_str(), "");
                IM_CHECK_STR_EQ_NO_RET(calls.front().AdjustEstimate.c_str(), "auto");
            }
        }
        CloseWorklogDialog(ctx);
    };
}

// #2981: a kept Time remaining corrected to the issue's own figure is still a typed one, because the kept Time spent
// makes the dialog's figure another one.
void RegisterWorklogRestoredRemainingCorrected(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_TypedTimeRemaining_CorrectedAfterRestore");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        smatchet::drafts::ResetForTests();
        smatchet::drafts::Put("worklog.time", WorklogDraftScopeForTest(), "1h");
        smatchet::drafts::Put("worklog.remaining", WorklogDraftScopeForTest(), "2h");
        if (!OpenWorklogDialogForTest(ctx, /*keepDrafts=*/true)) {
            return;
        }
        ctx->Yield(3);
        IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().TimeRemaining.c_str(), "2h");
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("##WorklogTimeRemaining/##duration_input");
            ctx->Yield(2);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
            ctx->KeyChars("4h"); // what the issue has
            ctx->Yield(2);
            IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().TimeRemainingManuallyEdited);
            ctx->ItemClick("Save");
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
            IM_CHECK_NO_RET(calls.size() == 1);
            if (calls.size() == 1) {
                IM_CHECK_STR_EQ_NO_RET(calls.front().TimeRemaining.c_str(), "4h");
                IM_CHECK_STR_EQ_NO_RET(calls.front().AdjustEstimate.c_str(), "new");
            }
        }
        CloseWorklogDialog(ctx);
    };
}

// A typed Time remaining comes back with the restored line after the dialog was closed; Clear drops it and puts the
// issue's own estimate back.
void RegisterWorklogRemainingDraftComesBack(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_TypedTimeRemaining_ComesBackAndClears");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(!GetWorklogDialogSnapshotForTests().DraftRestored);
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("##WorklogTimeRemaining/##duration_input");
            ctx->Yield(2);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
            ctx->KeyChars("2h");
            ctx->Yield(2);
        }
        CloseWorklogDialog(ctx);
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("worklog.remaining", WorklogDraftScopeForTest(), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "2h");

        if (!OpenWorklogDialogForTest(ctx, /*keepDrafts=*/true)) {
            return;
        }
        ctx->Yield(3);
        const WorklogDialogTestSnapshot reopened = GetWorklogDialogSnapshotForTests();
        IM_CHECK_NO_RET(reopened.DraftRestored);
        IM_CHECK_NO_RET(reopened.TimeRemainingManuallyEdited);
        IM_CHECK_STR_EQ_NO_RET(reopened.TimeRemaining.c_str(), "2h");
        dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("Clear");
            ctx->Yield(3);
            const WorklogDialogTestSnapshot cleared = GetWorklogDialogSnapshotForTests();
            IM_CHECK_NO_RET(!cleared.DraftRestored);
            IM_CHECK_NO_RET(!cleared.TimeRemainingManuallyEdited);
            IM_CHECK_STR_EQ_NO_RET(cleared.TimeRemaining.c_str(), "4h"); // what the issue has
            IM_CHECK_NO_RET(!smatchet::drafts::Get("worklog.remaining", WorklogDraftScopeForTest(), stored));
        }
        IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);
        CloseWorklogDialog(ctx);
    };
}

// N. Save prints its key (Ctrl+Enter) and the empty description shows its placeholder inside the box,
// which goes once something is typed (INPUT_UX_AUDIT.md #6). Fails if the dialog goes back to a plain
// Save button or a bare multiline field.
void RegisterWorklogSaveNamesItsKey(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_SaveNamesItsKey_DescriptionPlaceholder");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(smatchet::ui::KeyHintDrawnForTest("Save").c_str(), "Ctrl+Enter");
        IM_CHECK_NO_RET(smatchet::ui::PlaceholderDrawnForTest("##WorklogDesc"));
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("##WorklogDesc");
            ctx->KeyChars("notes");
            ctx->Yield(3); // the last placeholder draw ages out of the seam's two-frame window
            IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().Description.c_str(), "notes");
            IM_CHECK_NO_RET(!smatchet::ui::PlaceholderDrawnForTest("##WorklogDesc"));
        }
        CloseWorklogDialog(ctx);
    };
}

// I. Esc on a dialog nothing was typed into closes it at once, although the caret is in a field.
void RegisterWorklogEscOnUntouchedDialog(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_EscUntouched_ClosesAtOnce");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 10, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);
        CloseWorklogDialog(ctx);
    };
}

// J. Esc with text typed only leaves the field: the text and the dialog stay. The next Esc cancels.
void RegisterWorklogEscKeepsTypedText(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_EscWithText_LeavesFieldThenCancels");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("1h");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(4);
        const WorklogDialogTestSnapshot afterFirst = GetWorklogDialogSnapshotForTests();
        IM_CHECK_NO_RET(afterFirst.Active);
        IM_CHECK_NO_RET(!afterFirst.TimeSpentActive);
        IM_CHECK_STR_EQ_NO_RET(afterFirst.TimeSpent.c_str(), "1h");

        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 10, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);
        CloseWorklogDialog(ctx);
    };
}

// K. Ctrl+Enter saves even when the keyboard cursor sits on Cancel: the key must not also press the
// button under the cursor (that would close the dialog instead of showing the validation error).
void RegisterWorklogCtrlEnterDoesNotPressFocusedButton(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_CtrlEnterOnCancel_SavesInsteadOfCancelling");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("0m");
        ctx->KeyPress(ImGuiKey_Escape); // leaves the field, text kept: no item is active any more
        ctx->Yield(2);
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->NavMoveTo("Cancel");
            ctx->Yield(2);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(WorklogYieldUntil(
                ctx, 30, []() { return GetWorklogDialogSnapshotForTests().ErrorMsg == WorklogBadTimeError(); }));
            ctx->Yield(4);
            IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().Active);
            IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);
        }
        CloseWorklogDialog(ctx);
    };
}

// L. Esc with something typed into the start date (reached from the keyboard)
// only leaves that field, although Time spent and the description are still empty.
void RegisterWorklogEscKeepsTypedDate(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_EscWithTypedDate_LeavesFieldThenCancels");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyPress(ImGuiKey_Tab); // out of Time spent, onto the suggestions button: no field is active
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 10, []() { return GImGui->ActiveId == 0; }));
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            const ImGuiID dateId = ctx->GetID("##WorklogDateStarted/##FriendlyDate");
            ctx->NavMoveTo("##WorklogDateStarted/##FriendlyDate");
            ctx->NavInput(); // Enter on the keyboard cursor: the caret goes into the date field
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 10, [dateId]() { return GImGui->ActiveId == dateId; }));
            ctx->KeyChars("x");
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(4);
            IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().Active);
            IM_CHECK_NO_RET(WorklogDialogOnTop() != nullptr);
            IM_CHECK_NO_RET(GImGui->ActiveId == 0);

            ctx->KeyPress(ImGuiKey_Escape);
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 10, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);
        }
        CloseWorklogDialog(ctx);
    };
}

// #2945: a start date that does not read is not replaced by the old one behind the user's back: neither Ctrl+Enter nor
// Save sends the worklog, and the text stays with its error until it is fixed.
void CheckUnreadableDateBlocksSave(ImGuiTestContext* ctx, bool withKeyboard) {
    if (!OpenWorklogDialogForTest(ctx)) {
        return;
    }
    IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
    ctx->KeyChars("1h");
    ImGuiWindow* dialog = WorklogDialogOnTop();
    IM_CHECK_NO_RET(dialog != nullptr);
    if (dialog != nullptr) {
        ctx->SetRef(dialog->ID);
        const char* const dateRef = "##WorklogDateStarted/##FriendlyDate";
        ctx->ItemClick("##WorklogDesc"); // closes the suggestions that opened under Time spent
        ctx->Yield(2);
        ctx->ItemClick(dateRef);
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("yesterdy");
        ctx->Yield(2);
        const auto save = [ctx, withKeyboard]() {
            if (withKeyboard) {
                ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            } else {
                ctx->ItemClick("Save");
            }
            ctx->Yield(6);
        };
        const std::string unreadable =
            SmatchetLocalization::T("worklog.date_unreadable",
                                    "The start date cannot be read, so the worklog was not saved. Fix the date first.");
        for (int i = 0; i < 2; ++i) { // a second press must not get past it either
            save();
            IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().Active);
            IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);
            IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().ErrorMsg.c_str(), unreadable.c_str());
        }

        ctx->ItemClick(dateRef);
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("2026-03-04");
        ctx->Yield(2);
        save();
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
        IM_CHECK_NO_RET(calls.size() == 1);
        if (calls.size() == 1) {
            IM_CHECK_STR_EQ_NO_RET(calls.front().Started.substr(0, 10).c_str(), "2026-03-04");
        }
    }
    CloseWorklogDialog(ctx);
}

void RegisterWorklogUnreadableDate(ImGuiTestEngine* engine) {
    ImGuiTest* keyboard = RegisterWorklogDialogTest(engine, "WorklogDialog_UnreadableDate_CtrlEnterSavesNothing");
    keyboard->TestFunc = [](ImGuiTestContext* ctx) { CheckUnreadableDateBlocksSave(ctx, true); };
    ImGuiTest* button = RegisterWorklogDialogTest(engine, "WorklogDialog_UnreadableDate_SaveSavesNothing");
    button->TestFunc = [](ImGuiTestContext* ctx) { CheckUnreadableDateBlocksSave(ctx, false); };
}

// #2945, the ways out of an unreadable start date: Enter keeps the caret in the field, one Esc only leaves the field
// (the old date is back), Enter in Time spent sends nothing and does not take the caret, and a day picked in the
// calendar replaces the text.
void RegisterWorklogUnreadableDateWaysOut(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_UnreadableDate_EnterEscAndCalendar");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            const char* const dateRef = "##WorklogDateStarted/##FriendlyDate";
            const ImGuiID dateId = ctx->GetID(dateRef);
            ctx->ItemClick("##WorklogDesc"); // closes suggestions; nothing is typed in any other field
            ctx->Yield(2);
            ctx->ItemClick(dateRef);
            ctx->KeyChars("yesterdy");
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(4);
            IM_CHECK_NO_RET(GImGui->ActiveId == dateId);
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(4);
            IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().Active);
            IM_CHECK_NO_RET(GImGui->ActiveId == 0);

            ctx->ItemClick(dateRef);
            ctx->KeyChars("yesterdy");
            ctx->Yield(2);
            ctx->ItemClick("##WorklogTimeSpent/##duration_input");
            ctx->Yield(3);
            IM_CHECK_STR_EQ_NO_RET(smatchet::ui::InlineErrorTextForTests().c_str(), ""); // not over the field in use
            ctx->KeyChars("1h");
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(6);
            IM_CHECK_NO_RET(!smatchet::ui::InlineErrorTextForTests().empty()); // nothing in use: it says why
            IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().Active);
            IM_CHECK_NO_RET(!GetWorklogDialogSnapshotForTests().TimeSpentActive);
            IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);

            int y = 0;
            int m = 0;
            int d = 0;
            TrackerDateTimePure::TodayLocalDate(y, m, d);
            TrackerDateTimePure::AddDaysToDate(y, m, d, 7);
            char nextWeek[16];
            std::snprintf(nextWeek, sizeof(nextWeek), "%04d-%02d-%02d", y, m, d);
            ctx->ItemClick("##WorklogDateStarted/📅");
            ctx->Yield(3);
            IM_CHECK_STR_EQ_NO_RET(smatchet::ui::InlineErrorTextForTests().c_str(), ""); // not over the calendar
            ctx->SetRef(GImGui->OpenPopupStack.back().Window->ID);
            ctx->ItemClick((std::string("$$2/") + SmatchetLocalization::T("calendar.in_a_week", "In a week")).c_str());
            ctx->Yield(3);
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("Save");
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
            IM_CHECK_NO_RET(calls.size() == 1);
            if (calls.size() == 1) {
                IM_CHECK_STR_EQ_NO_RET(calls.front().Started.substr(0, 10).c_str(), nextWeek);
            }
        }
        CloseWorklogDialog(ctx);
    };
}

// #2945: text refused in a cancelled dialog is gone on the next open, and does not block its save.
void RegisterWorklogReopenAfterUnreadableDate(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_UnreadableDate_GoneOnReopen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("##WorklogDesc");
            ctx->Yield(2);
            ctx->ItemClick("##WorklogDateStarted/##FriendlyDate");
            ctx->KeyChars("yesterdy");
            ctx->Yield(2);
            ctx->ItemClick("Cancel");
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 30, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            if (OpenWorklogDialogForTest(ctx)) {
                IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
                ctx->KeyChars("1h");
                ctx->KeyPress(ImGuiKey_Enter);
                IM_CHECK_NO_RET(
                    WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
                IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 1);
            }
        }
        CloseWorklogDialog(ctx);
    };
}

// #2946: a click on the start date or time puts the caret there and typing replaces the text; no popup takes the
// keyboard away.
void RegisterWorklogClickedDateTakesTyping(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_ClickedDateAndTimeTakeTyping");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("1h");
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("##WorklogDesc");
            ctx->Yield(2);
            ctx->ItemClick("##WorklogDateStarted/##FriendlyDate");
            ctx->Yield(3);
            IM_CHECK_NO_RET(WorklogDialogOnTop() == dialog); // no calendar on top
            ctx->KeyChars("2026-03-04");
            ctx->Yield(2);
            ctx->ItemClick("##WorklogDateStarted/##FriendlyTime");
            ctx->Yield(3);
            IM_CHECK_NO_RET(WorklogDialogOnTop() == dialog);
            ctx->KeyChars("9:15");
            ctx->Yield(2);
            ctx->ItemClick("Save");
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
            IM_CHECK_NO_RET(calls.size() == 1);
            if (calls.size() == 1) {
                IM_CHECK_STR_EQ_NO_RET(calls.front().Started.substr(0, 16).c_str(), "2026-03-04T09:15");
            }
        }
        CloseWorklogDialog(ctx);
    };
}

// M. Cancel (or the second Esc) with something typed keeps it: the entry is stored as it is typed, and
// the next open of the same issue puts it back with a line that says so. Clear drops it.
void RegisterWorklogCancelKeepsEntry(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_EscKeepsEntry_RestoredOnReopen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("1h");
        ctx->Yield(2);
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "1h");

        ctx->KeyPress(ImGuiKey_Escape); // leaves the field
        ctx->Yield(4);
        ctx->KeyPress(ImGuiKey_Escape); // cancels
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 10, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        IM_CHECK_NO_RET(smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(), stored));
        IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);

        IM_CHECK_NO_RET(OpenWorklogDialogForTest(ctx, /*keepDrafts=*/true));
        ctx->Yield(3);
        const WorklogDialogTestSnapshot reopened = GetWorklogDialogSnapshotForTests();
        IM_CHECK_STR_EQ_NO_RET(reopened.TimeSpent.c_str(), "1h");
        IM_CHECK_NO_RET(reopened.DraftRestored);

        // Clear empties the box and drops the entry.
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("Clear");
            ctx->Yield(4);
            IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().TimeSpent.c_str(), "");
            IM_CHECK_NO_RET(!smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(), stored));
        }
        CloseWorklogDialog(ctx);
    };
}

// O. The kept entry belongs to one tracker site (#2505). Two sites can have an issue with the same key:
// opening it on the other site starts empty, and a save there does not erase the first site's entry.
void RegisterWorklogKeptEntryStaysOnItsSite(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_KeptEntryStaysOnItsTrackerSite");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("1h");
        ctx->Yield(2);
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "1h");
        IM_CHECK_NO_RET(!smatchet::drafts::Get("worklog.time", kWorklogIssueId, stored));

        ctx->KeyPress(ImGuiKey_Escape); // leaves the field
        ctx->Yield(4);
        ctx->KeyPress(ImGuiKey_Escape); // cancels
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 10, []() { return !GetWorklogDialogSnapshotForTests().Active; }));

        IM_CHECK_NO_RET(OpenWorklogDialogForTest(ctx, /*keepDrafts=*/true, kWorklogOtherSiteKey));
        ctx->Yield(3);
        const WorklogDialogTestSnapshot otherSite = GetWorklogDialogSnapshotForTests();
        IM_CHECK_STR_EQ_NO_RET(otherSite.TimeSpent.c_str(), "");
        IM_CHECK_NO_RET(!otherSite.DraftRestored);

        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("30m");
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
        IM_CHECK_NO_RET(calls.size() == 1);
        if (calls.size() == 1) {
            IM_CHECK_STR_EQ_NO_RET(calls.front().TimeSpent.c_str(), "30m");
        }
        IM_CHECK_NO_RET(smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "1h");
        IM_CHECK_NO_RET(!smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(kWorklogOtherSiteKey), stored));

        IM_CHECK_NO_RET(OpenWorklogDialogForTest(ctx, /*keepDrafts=*/true, kWorklogSiteKey));
        ctx->Yield(3);
        const WorklogDialogTestSnapshot ownSite = GetWorklogDialogSnapshotForTests();
        IM_CHECK_STR_EQ_NO_RET(ownSite.TimeSpent.c_str(), "1h");
        IM_CHECK_NO_RET(ownSite.DraftRestored);
        CloseWorklogDialog(ctx);
    };
}

// P. A click in a pane that is not focused (#2505). The pane focus follows the click a frame or two late,
// so when the dialog opens the focused pane is still another pane, on another tracker site. The dialog
// acts for the pane whose cell opened it from its first draw, with no wait for the focus: it shows and
// erases that site's kept entry, never the focused pane's, and Save sends there with focus still elsewhere.
void RegisterWorklogActsForThePaneThatDrawsIt(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_ActsForThePaneThatDrawsIt");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const char* kClickedPane = "worklog-pane-a"; // on kWorklogSiteKey, opens and draws the dialog
        const char* kFocusedPane = "worklog-pane-b"; // on kWorklogOtherSiteKey, focused the whole time
        smatchet::drafts::ResetForTests();
        smatchet::drafts::Put("worklog.time", WorklogDraftScopeForTest(), "1h");
        smatchet::drafts::Put("worklog.time", WorklogDraftScopeForTest(kWorklogOtherSiteKey), "9h");
        if (!OpenWorklogDialogForTest(ctx, /*keepDrafts=*/true, kWorklogOtherSiteKey, kFocusedPane, kClickedPane,
                                      kWorklogSiteKey)) {
            g_worklogDrawingPane = GridPane{};
            return;
        }
        // Site A's entry is back on the first draw, while pane B still holds focus.
        const WorklogDialogTestSnapshot opened = GetWorklogDialogSnapshotForTests();
        IM_CHECK_STR_EQ_NO_RET(opened.TimeSpent.c_str(), "1h");
        IM_CHECK_NO_RET(opened.DraftRestored);

        // The tracker drops while the dialog is up: the route must see that, not the state at the open.
        g_worklogMutations.SetConnectivity(TrackerConnectivityState::TransportDown);
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
        IM_CHECK_NO_RET(calls.size() == 1);
        if (calls.size() == 1) {
            IM_CHECK_STR_EQ_NO_RET(calls.front().TimeSpent.c_str(), "1h");
            IM_CHECK_STR_EQ_NO_RET(calls.front().TargetPaneId.c_str(), kClickedPane);
            IM_CHECK_STR_EQ_NO_RET(calls.front().TargetBackendKey.c_str(), kWorklogSiteKey);
            IM_CHECK_NO_RET(calls.front().TargetConnectivity == TrackerConnectivityState::TransportDown);
        }
        g_worklogMutations.SetConnectivity(TrackerConnectivityState::AuthenticatedReachable);
        smatchet::drafts::DraftEntry stored;
        // The entry the save finished is the one it sent: site A's is erased, site B's is untouched.
        IM_CHECK_NO_RET(!smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(), stored));
        IM_CHECK_NO_RET(smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(kWorklogOtherSiteKey), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "9h");
        if (GetWorklogDialogSnapshotForTests().Active) {
            CloseWorklogDialog(ctx); // the owning pane must still draw it to close it
        }
        g_worklogDrawingPane = GridPane{};
    };
}

// Q. Another visible pane shows the same issue in the same column and draws it before the owning pane each
// frame. Its draw leaves the open alone: the dialog stays up, and the owning pane still saves it.
void RegisterWorklogOtherPaneDrawKeepsTheOpen(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_AnotherPaneDrawingTheIssueKeepsItOpen");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const char* kOwnerPane = "worklog-pane-a";
        const char* kOtherPane = "worklog-pane-b";
        if (!OpenWorklogDialogForTest(ctx, /*keepDrafts=*/false, kWorklogSiteKey, kOwnerPane, kOwnerPane,
                                      kWorklogSiteKey)) {
            g_worklogDrawingPane = GridPane{};
            return;
        }
        g_worklogOtherDrawingPane = GridPane{};
        g_worklogOtherDrawingPane.id = kOtherPane;
        ctx->Yield(10);
        IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().Active);
        IM_CHECK_NO_RET(WorklogDialogOnTop() != nullptr);

        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("2h");
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
        IM_CHECK_NO_RET(calls.size() == 1);
        if (calls.size() == 1) {
            IM_CHECK_STR_EQ_NO_RET(calls.front().TimeSpent.c_str(), "2h");
            IM_CHECK_STR_EQ_NO_RET(calls.front().TargetPaneId.c_str(), kOwnerPane);
        }
        if (GetWorklogDialogSnapshotForTests().Active) {
            CloseWorklogDialog(ctx);
        }
        g_worklogOtherDrawingPane = GridPane{};
        g_worklogDrawingPane = GridPane{};
    };
}

// R. The owning pane has no tracker (no live context): the dialog fails closed. It puts back no entry, not
// even the focused pane's site's, keeps nothing of what is typed, and Save says why in the dialog and sends
// nothing.
void RegisterWorklogOwnerPaneWithoutTrackerFailsClosed(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_PaneWithoutTrackerKeepsNothingAndCannotSave");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const char* kGonePane = "worklog-pane-gone"; // the controller knows no such pane
        const char* kFocusedPane = "worklog-pane-b"; // on kWorklogOtherSiteKey
        smatchet::drafts::ResetForTests();
        smatchet::drafts::Put("worklog.time", WorklogDraftScopeForTest(kWorklogOtherSiteKey), "9h");
        if (!OpenWorklogDialogForTest(ctx, /*keepDrafts=*/true, kWorklogOtherSiteKey, kFocusedPane, kGonePane,
                                      /*drawingPaneBackendKey=*/nullptr)) {
            g_worklogDrawingPane = GridPane{};
            return;
        }
        ctx->Yield(30); // longer than any wait for the focus: the dialog never falls back to the focused pane
        const WorklogDialogTestSnapshot opened = GetWorklogDialogSnapshotForTests();
        IM_CHECK_STR_EQ_NO_RET(opened.TimeSpent.c_str(), "");
        IM_CHECK_NO_RET(!opened.DraftRestored);

        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("1h");
        ctx->Yield(2);
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(!smatchet::drafts::Get("worklog.time", std::string("|") + kWorklogIssueId, stored));
        IM_CHECK_NO_RET(!smatchet::drafts::Get("worklog.time", kWorklogIssueId, stored));
        IM_CHECK_NO_RET(smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(kWorklogOtherSiteKey), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "9h");

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(10);
        const WorklogDialogTestSnapshot afterSave = GetWorklogDialogSnapshotForTests();
        IM_CHECK_NO_RET(afterSave.Active);
        IM_CHECK_NO_RET(!afterSave.SubmitInFlight);
        IM_CHECK_NO_RET(!afterSave.ErrorMsg.empty());
        IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 0);
        CloseWorklogDialog(ctx);
        g_worklogDrawingPane = GridPane{};
    };
}

// Whether the toast history holds a success toast for the harness's issue.
bool WorklogSavedToastShown() {
    const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
    for (const ToastHistoryEntry& entry : history) {
        if (entry.Type == ToastType::Success && entry.Message == kWorklogIssueId) {
            return true;
        }
    }
    return false;
}

// S. The owning pane stops drawing the cell while a save is running (the pane closed or hid, or the row left
// its grid). With another pane still drawing the issue, the open ends at once; without one, it ends when the
// save lands. Either way the outcome reaches the user as a toast, never only a dialog nobody can see.
void RunWorklogOwnerPaneStopsDrawing(ImGuiTestContext* ctx, bool otherPaneDraws) {
    const char* kOwnerPane = "worklog-pane-a";
    const char* kOtherPane = "worklog-pane-b";
    if (!OpenWorklogDialogForTest(ctx, /*keepDrafts=*/false, kWorklogSiteKey, kOwnerPane, kOwnerPane,
                                  kWorklogSiteKey)) {
        g_worklogDrawingPane = GridPane{};
        return;
    }
    if (otherPaneDraws) {
        g_worklogOtherDrawingPane = GridPane{};
        g_worklogOtherDrawingPane.id = kOtherPane;
    }
    IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
    g_worklogMutations.SetHold(true);
    ctx->KeyChars("1h");
    ctx->KeyPress(ImGuiKey_Enter);
    IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 120, []() {
        return g_worklogMutations.CallCount() == 1 && GetWorklogDialogSnapshotForTests().SubmitInFlight;
    }));
    SmatchetToastManager::Instance().ClearHistory();
    g_worklogOwnerPaneHidden = true;
    if (otherPaneDraws) {
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 10, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
    } else {
        ctx->Yield(4);
    }
    g_worklogMutations.SetHold(false);
    IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return WorklogSavedToastShown(); }));
    IM_CHECK_NO_RET(!GetWorklogDialogSnapshotForTests().Active);
    IM_CHECK_NO_RET(g_worklogMutations.CallCount() == 1);
    g_worklogOwnerPaneHidden = false;
    if (GetWorklogDialogSnapshotForTests().Active) {
        CloseWorklogDialog(ctx);
    }
    g_worklogOtherDrawingPane = GridPane{};
    g_worklogDrawingPane = GridPane{};
}

void RegisterWorklogOwnerPaneStopsDrawing(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_OwnerPaneStopsDrawing_OtherPaneEndsTheOpen");
    t->TestFunc = [](ImGuiTestContext* ctx) { RunWorklogOwnerPaneStopsDrawing(ctx, /*otherPaneDraws=*/true); };
    ImGuiTest* alone = RegisterWorklogDialogTest(engine, "WorklogDialog_OwnerPaneStopsDrawing_SaveResultIsAToast");
    alone->TestFunc = [](ImGuiTestContext* ctx) { RunWorklogOwnerPaneStopsDrawing(ctx, /*otherPaneDraws=*/false); };
}

// T. Two tracker sites share an issue key. A save running for it on site A neither blocks Save on site B nor
// holds back site B's kept entry, and site A's save landing leaves that entry alone.
void RegisterWorklogSubmitOnOneSiteLeavesTheOther(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_SaveOnOneSiteLeavesTheOtherSitesEntry");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        smatchet::drafts::ResetForTests();
        smatchet::drafts::Put("worklog.time", WorklogDraftScopeForTest(kWorklogOtherSiteKey), "2h");
        if (!OpenWorklogDialogForTest(ctx, /*keepDrafts=*/true, kWorklogSiteKey)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        g_worklogMutations.SetHold(true);
        ctx->KeyChars("1h");
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 120, []() {
            return g_worklogMutations.CallCount() == 1 && GetWorklogDialogSnapshotForTests().SubmitInFlight;
        }));
        TicketFieldEditorWorklog::RequestCloseWorklogDialogForTests(); // closed while site A's save runs
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 30, []() { return !GetWorklogDialogSnapshotForTests().Active; }));

        // The same issue key, now on site B; the held save on site A keeps running (no Reset here).
        g_worklogMutations.SetFocusedPane("", kWorklogOtherSiteKey);
        g_worklogOpenRequested = true;
        IM_CHECK_NO_RET(WorklogYieldUntil(
            ctx, 60, []() { return GetWorklogDialogSnapshotForTests().Active && WorklogDialogOnTop() != nullptr; }));
        ctx->Yield(2);
        const WorklogDialogTestSnapshot otherSite = GetWorklogDialogSnapshotForTests();
        IM_CHECK_NO_RET(!otherSite.SubmitInFlight);
        IM_CHECK_STR_EQ_NO_RET(otherSite.TimeSpent.c_str(), "2h");
        IM_CHECK_NO_RET(otherSite.DraftRestored);

        g_worklogMutations.SetHold(false);
        smatchet::drafts::DraftEntry stored;
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, [&stored]() {
            return !smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(), stored);
        }));
        IM_CHECK_NO_RET(smatchet::drafts::Get("worklog.time", WorklogDraftScopeForTest(kWorklogOtherSiteKey), stored));
        IM_CHECK_STR_EQ_NO_RET(stored.Text.c_str(), "2h");
        IM_CHECK_NO_RET(GetWorklogDialogSnapshotForTests().Active);
        IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().TimeSpent.c_str(), "2h");

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
        IM_CHECK_NO_RET(calls.size() == 2);
        if (calls.size() == 2) {
            IM_CHECK_STR_EQ_NO_RET(calls[0].TargetBackendKey.c_str(), kWorklogSiteKey);
            IM_CHECK_STR_EQ_NO_RET(calls[1].TargetBackendKey.c_str(), kWorklogOtherSiteKey);
            IM_CHECK_STR_EQ_NO_RET(calls[1].TimeSpent.c_str(), "2h");
        }
        if (GetWorklogDialogSnapshotForTests().Active) {
            CloseWorklogDialog(ctx);
        }
    };
}

// U. A description longer than the old 1,024-byte box is sent whole (audit #36).
void RegisterWorklogLongDescription(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_LongDescriptionIsSentWhole");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!OpenWorklogDialogForTest(ctx)) {
            return;
        }
        IM_CHECK_NO_RET(WaitForCaretInTimeSpent(ctx));
        ctx->KeyChars("1h");
        ImGuiWindow* dialog = WorklogDialogOnTop();
        IM_CHECK_NO_RET(dialog != nullptr);
        if (dialog != nullptr) {
            const std::string text = std::string(3000, 'd') + "\nend";
            ctx->SetRef(dialog->ID);
            ctx->ItemClick("##WorklogDesc");
            ImGui::SetClipboardText(text.c_str());
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
            ctx->Yield(2);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
            IM_CHECK_NO_RET(calls.size() == 1 && calls.front().Description == text);
        }
        CloseWorklogDialog(ctx);
    };
}

// V. What a worklog used comes back as chips on the next one: a duration fills Time spent and lowers Time remaining, a
// description goes under what is typed. Another tracker site has its own (audit #47).
void RegisterWorklogRecentChips(ImGuiTestEngine* engine) {
    ImGuiTest* t = RegisterWorklogDialogTest(engine, "WorklogDialog_RecentValuesAreChips");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const char* const timeChip = "worklog_recent_times/$$0/##chip";
        const char* const descriptionChip = "worklog_recent_descriptions/$$0/##chip";
        const auto dialogRef = [ctx] {
            ImGuiWindow* dialog = WorklogDialogOnTop();
            IM_CHECK_NO_RET(dialog != nullptr);
            ctx->SetRef(dialog != nullptr ? dialog->ID : 0);
            return dialog != nullptr;
        };
        if (OpenWorklogDialogForTest(ctx) && WaitForCaretInTimeSpent(ctx) && dialogRef()) {
            IM_CHECK_NO_RET(!ctx->ItemExists(timeChip)); // nothing logged yet, so no row
            ctx->KeyChars("45m");
            ctx->ItemClick("##WorklogDesc");
            ctx->KeyChars("Code review ");    // remembered without the space
            g_worklogMutations.SetFail(true); // a worklog the tracker turned down is not remembered
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(
                WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().ErrorMsg.empty(); }));
            ctx->Yield(2);
            IM_CHECK_NO_RET(!ctx->ItemExists(timeChip));
            g_worklogMutations.SetFail(false);
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
        }
        if (OpenWorklogDialogForTest(ctx) && WaitForCaretInTimeSpent(ctx) && dialogRef()) {
            ctx->KeyPress(ImGuiKey_Tab); // the chips are not on the Tab path
            ctx->Yield(2);
            IM_CHECK_NO_RET(GImGui->NavId != ctx->GetID(timeChip));
            ctx->ItemClick(timeChip);
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().TimeSpent.c_str(), "45m");
            IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().TimeRemaining.c_str(), "3h 15m");
            ctx->ItemClick("##WorklogDesc");
            ctx->KeyChars("Mine");
            ctx->ItemClick(descriptionChip);
            ctx->Yield(2);
            IM_CHECK_STR_EQ_NO_RET(GetWorklogDialogSnapshotForTests().Description.c_str(), "Mine\nCode review");
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK_NO_RET(WorklogYieldUntil(ctx, 300, []() { return !GetWorklogDialogSnapshotForTests().Active; }));
            const std::vector<RecordingWorklogMutations::Call> calls = g_worklogMutations.Calls();
            IM_CHECK_NO_RET(calls.size() == 1 && calls.front().TimeSpent == "45m" &&
                            calls.front().Description == "Mine\nCode review");
        }
        if (OpenWorklogDialogForTest(ctx, /*keepDrafts=*/false, kWorklogOtherSiteKey) && dialogRef()) {
            ctx->Yield(2);
            IM_CHECK_NO_RET(!ctx->ItemExists(timeChip));
        }
        CloseWorklogDialog(ctx);
    };
}
} // namespace

// ============================================================================
// A text cell (not the duration path): what Ctrl+Tab does to an open edit.
// ============================================================================
static constexpr const char* kTextFieldId = "summary";

// Ctrl+Tab also runs pane.next, which focuses the grid window and so ends an edit in this harness window by focus
// loss. That path is GridPanes/CtrlTabHeld's; with the binding off, only the editor's own key read is under test.
static void DisableNextTabBinding() {
    for (Keybinding& b : g_ui.cfg.Keybindings.Bindings) {
        if (b.CommandId == "pane.next") {
            b.Enabled = false;
        }
    }
    SmatchetUiTestMarkKeybindingsDirty();
}

static void DrawTextCellHarness(ImGuiTestContext* ctx) {
    auto* s = static_cast<DurationEditState*>(ctx->Test->UserData);
    ImGui::SetNextWindowSize(ImVec2(420, 160), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::TextCellInlineEdit", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (s->state.IsEditingField(kIssueId, kTextFieldId)) {
            SmatchetTest_RenderTextInlineEdit(s->ticket, s->field, s->state, s->pendingEdits);
        } else {
            ImGui::TextUnformatted("(not editing)");
        }
    }
    ImGui::End();
}

static void RegisterTextCellCtrlTab(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "TextCell_CtrlTab");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawTextCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetFixture(/*seedValue=*/"");
        g_state.field.Id = kTextFieldId;
        g_state.field.Name = "Summary";
        g_state.ticket.fieldValues[kTextFieldId] = "Old";
        g_state.state.StartEditingField(kIssueId, kTextFieldId, "Old");
        ctx->SetRef("SmatchetTest::TextCellInlineEdit");
        ctx->Yield(3);
        ctx->KeyChars("New");
        ctx->Yield(2);

        const KeybindingsConfig original = g_ui.cfg.Keybindings;
        DisableNextTabBinding();
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Tab);
        ctx->Yield(5);
        g_ui.cfg.Keybindings = original;
        SmatchetUiTestMarkKeybindingsDirty();

        IM_CHECK(g_state.state.IsEditingField(kIssueId, kTextFieldId));
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 0);
    };
}

static void StartTextCell(ImGuiTestContext* ctx, const std::string& value) {
    ResetFixture(/*seedValue=*/"");
    g_state.field.Id = kTextFieldId;
    g_state.field.Name = "Summary";
    g_state.ticket.fieldValues[kTextFieldId] = value;
    g_state.state.StartEditingField(kIssueId, kTextFieldId, value);
    ctx->SetRef("SmatchetTest::TextCellInlineEdit");
}

// A value longer than the old 512-byte box edits and saves whole (audit #2).
static void RegisterTextCellLongValue(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "TextCell_LongValueSavesWhole");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawTextCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string value = std::string(2000, 'v') + " tail";
        StartTextCell(ctx, value);
        ctx->Yield(3);
        ctx->KeyChars(" more");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_EQ(static_cast<int>(g_state.pendingEdits.size()), 1);
        IM_CHECK_NO_RET(g_state.pendingEdits[0].Values[0] == value + " more");
    };
}

static std::size_t CountTextLimitToasts() {
    return toast_ui_test::CountToasts(SmatchetLocalization::T("input.text_limit_title", "Text limit reached"));
}

// Text past the cap is left out and a toast says so.
static void RegisterTextCellCap(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "TextCell_PastingPastTheLimitSaysSo");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawTextCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetToastManager::Instance().ClearHistory();
        StartTextCell(ctx, "Old");
        ctx->Yield(3);
        ImGui::SetClipboardText(std::string(40000, 'p').c_str());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(g_state.state.EditText.size(), smatchet::textinput::kMaxFieldChars);
        IM_CHECK_STR_EQ_NO_RET(g_state.state.EditText.substr(0, 4).c_str(), "Oldp");
        IM_CHECK_EQ_NO_RET(static_cast<int>(CountTextLimitToasts()), 1);
        // The toast names the limit in characters, in the active language's own sentence.
        std::string expected = SmatchetLocalization::T("input.text_limit_message",
                                                       "This field takes up to %d characters. The rest was left out.");
        const std::size_t number = expected.find("%d");
        IM_CHECK_NO_RET(number != std::string::npos);
        if (number != std::string::npos) {
            expected.replace(number, 2, std::to_string(smatchet::textinput::kMaxFieldChars));
        }
        IM_CHECK_NO_RET(SmatchetToastManager::Instance().HasLive(
            SmatchetLocalization::T("input.text_limit_title", "Text limit reached"), expected));
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetToastManager::Instance().ClearHistory();
    };
}

// A value that came in past the cap can be shortened and the deletion undone.
static void RegisterTextCellPastCapUndo(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "TextCell_UndoRestoresAValuePastTheLimit");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawTextCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetToastManager::Instance().ClearHistory();
        const std::string value(smatchet::textinput::kMaxFieldChars + 500, 'v');
        StartTextCell(ctx, value);
        ctx->Yield(3);
        ctx->KeyPress(ImGuiKey_Backspace, 3);
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(g_state.state.EditText.size(), value.size() - 3);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Z, 3);
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(g_state.state.EditText.size(), value.size());
        IM_CHECK_EQ_NO_RET(static_cast<int>(CountTextLimitToasts()), 0);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
    };
}

#if defined(SMATCHET_WITH_WHISPER) // the router is a no-op stub without Whisper
// Dictated text goes in at the caret of the cell, and in a full one the part past the cap is left out, not the text
// that was there.
static void RegisterTextCellDictation(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "TextCell_DictationGoesInAtTheCaret");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawTextCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string full = std::string(smatchet::textinput::kMaxFieldChars - 3, 'v') + "e";
        for (const std::string& value : {std::string("Old"), full}) {
            StartTextCell(ctx, value);
            ctx->Yield(3);
            ctx->KeyPress(ImGuiKey_Home);
            ctx->Yield();
            g_dictationRouter.InsertIntoFocusedInputText("Said ", ImGui::GetActiveID());
            ctx->Yield(3);
            IM_CHECK(g_state.state.IsEditingField(kIssueId, kTextFieldId));
            IM_CHECK_NO_RET(g_state.state.EditText == (value == full ? "Sa" : "Said ") + value);
            ctx->KeyPress(ImGuiKey_Escape);
            ctx->Yield(2);
        }
        // Tab ends the edit with the field still active: the router must not keep it.
        const std::size_t registered = g_dictationRouter.RegisteredCountForTest();
        StartTextCell(ctx, "Old");
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(g_dictationRouter.RegisteredCountForTest(), registered + 1);
        ctx->KeyPress(ImGuiKey_Tab);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_state.state.IsEditingField(kIssueId, kTextFieldId));
        IM_CHECK_EQ_NO_RET(g_dictationRouter.RegisteredCountForTest(), registered);
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetToastManager::Instance().ClearHistory();
    };
}
#endif // SMATCHET_WITH_WHISPER

// An Esc still held from closing something else does not cancel an edit that opens under it (audit #91).
static void RegisterTextCellHeldEsc(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "TextCell_HeldEscDoesNotCancel");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawTextCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const auto heldFor = [ctx](float seconds) {
            return WorklogYieldUntil(
                ctx, 600, [seconds]() { return ImGui::GetKeyData(ImGuiKey_Escape)->DownDuration > seconds; });
        };
        ctx->KeyDown(ImGuiKey_Escape);
        IM_CHECK_NO_RET(heldFor(0.5f)); // repeating by now
        StartTextCell(ctx, "Old");
        IM_CHECK_NO_RET(heldFor(1.2f));
        IM_CHECK_NO_RET(g_state.state.IsEditingField(kIssueId, kTextFieldId));
        ctx->KeyUp(ImGuiKey_Escape);
        ctx->KeyChars(" new");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_state.state.EditText.c_str(), "Old new");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!g_state.state.IsEditingField(kIssueId, kTextFieldId));
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_state.pendingEdits.size()), 0);
    };
}

// ============================================================================
// Touch: how each cell editor opens, saves and is dismissed on a phone.
// ============================================================================
namespace {

enum class TouchCommit { TypeAndEnter, PickByFilter, PickMenuItem, ClearButton };

struct TouchCell {
    const char* FieldId;
    const char* Type;
    TicketGridColumn::RenderPlan Plan;
    const char* Value;
    TouchCommit Commit;
    std::vector<std::string> Queued; ///< what the commit gesture queues
};

const std::vector<TouchCell>& TouchCells() {
    using Plan = TicketGridColumn::RenderPlan;
    static const std::vector<TouchCell> cells = {
        {"summary", "string", Plan::TextEditor, "Old", TouchCommit::TypeAndEnter, {"New"}},
        {"customfield_single", "option", Plan::SingleSelect, "Alpha", TouchCommit::PickByFilter, {"b"}},
        {"customfield_multi", "array", Plan::MultiSelect, "Alpha", TouchCommit::PickByFilter, {"a", "b"}},
        {"customfield_cascade", "option", Plan::Cascading, "Alpha", TouchCommit::PickMenuItem, {"b\x1f"}},
        {"labels", "array", Plan::Labels, "Alpha, Beta", TouchCommit::PickByFilter, {"Alpha"}},
        {"duedate", "date", Plan::DateTimeEditor, "2026-03-04", TouchCommit::ClearButton, {}},
    };
    return cells;
}

struct TouchHost {
    CachedTicket ticket;
    std::vector<TrackerField> fields;
    std::vector<TicketGridColumn> columns;
    std::vector<ImVec2> cellPos;
    SpreadsheetState state;
    TrackerGridFieldAsyncState async;
    std::vector<PendingFieldEdit> pendingEdits;
    ImVec2 outside;
};

std::unique_ptr<TouchHost> g_touch;

void ResetTouchHost() {
    g_touch = std::make_unique<TouchHost>();
    g_touch->ticket.id = "SMAT-7";
    for (const TouchCell& cell : TouchCells()) {
        TrackerField field;
        field.Id = cell.FieldId;
        field.Name = cell.FieldId;
        field.Type = cell.Type;
        TrackerFieldOption alpha;
        alpha.Id = "a";
        alpha.Value = "Alpha";
        TrackerFieldOption beta;
        beta.Id = "b";
        beta.Value = "Beta";
        field.AllowedValueOptions = {alpha, beta};
        g_touch->fields.push_back(field);
        TicketGridColumn column;
        column.ColumnKind = TicketGridColumn::Kind::FieldValue;
        column.FieldId = cell.FieldId;
        column.Plan = cell.Plan;
        column.CatalogResolved = true;
        g_touch->columns.push_back(column);
        g_touch->ticket.fieldValues[cell.FieldId] = cell.Value;
    }
    g_touch->cellPos.resize(TouchCells().size());
}

// Every editor kind in one window, drawn by the call the grid makes for its cells.
void DrawTouchHost(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (g_touch == nullptr || app == nullptr) {
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(80, 80), ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(360, 420), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::TouchCells", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        for (std::size_t i = 0; i < g_touch->columns.size(); ++i) {
            g_touch->cellPos[i] = ImGui::GetCursorScreenPos();
            const std::string& value = g_touch->ticket.fieldValues[g_touch->columns[i].FieldId];
            TicketFieldEditor::RenderFieldCell(*app, g_touch->ticket, g_touch->columns[i], static_cast<int>(i),
                                               &g_touch->fields[i], value, ImGui::GetContentRegionAvail().x,
                                               /*tooltipsEnabled=*/false, /*allowEdits=*/true, g_touch->state,
                                               g_touch->pendingEdits, g_touch->async, "ISO", 0,
                                               /*singleClickToEdit=*/false, std::string(),
                                               app->FocusedCacheBackendKey());
        }
        const ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        g_touch->outside = ImVec2(pos.x + size.x - 20.0f, pos.y + 8.0f); // the title bar: no popup reaches up to it
    }
    ImGui::End();
    // As the grid does after its panes drew: a tick-box dropdown that closed sends its ticks as one edit.
    smatchet::gridlist::FinishClosed(g_touch->state, ImGui::GetFrameCount(), g_touch->pendingEdits);
}

bool TouchCellOpen(std::size_t i) {
    const std::string& fieldId = g_touch->columns[i].FieldId;
    return g_touch->state.IsEditingField(g_touch->ticket.id, fieldId) ||
           g_touch->state.EditArmedKey == g_touch->ticket.id + "::" + fieldId;
}

bool AnyTouchCellOpen() { return !g_touch->state.EditingId.empty() || !g_touch->state.EditArmedKey.empty(); }

// Presses a cell and holds until the long-press time has passed, or the editor opened; true when it opened.
bool HoldTouchCell(ImGuiTestContext* ctx, std::size_t i, float dragX = 0.0f) {
    const ImVec2 at(g_touch->cellPos[i].x + 6.0f, g_touch->cellPos[i].y + 6.0f);
    ctx->MouseMoveToPos(at);
    ctx->MouseDown(0);
    if (dragX != 0.0f) {
        ctx->MouseMoveToPos(ImVec2(at.x + dragX, at.y));
    }
    for (int frame = 0; frame < 600 && !TouchCellOpen(i) &&
                        ImGui::GetIO().MouseDownDuration[0] < SmatchetTouchEdit::kCellLongPressOpenSeconds + 0.2f;
         ++frame) {
        ctx->Yield();
    }
    const bool opened = TouchCellOpen(i);
    ctx->Yield(2); // the popup is up before the finger lifts
    ctx->MouseUp(0);
    ctx->Yield(2);
    return opened && TouchCellOpen(i); // and lifting it does not close it
}

void CommitTouchCell(ImGuiTestContext* ctx, const TouchCell& cell) {
    switch (cell.Commit) {
    case TouchCommit::TypeAndEnter:
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("New");
        ctx->KeyPress(ImGuiKey_Enter);
        break;
    case TouchCommit::PickByFilter:
        ctx->KeyChars("Beta");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        break;
    case TouchCommit::PickMenuItem:
        ctx->ItemClick("//$FOCUSED/Beta");
        break;
    case TouchCommit::ClearButton:
        ctx->ItemClick("//$FOCUSED/Clear");
        break;
    }
    ctx->Yield(2);
}

void CloseTouchCell(ImGuiTestContext* ctx) {
    for (int i = 0; i < 5 && AnyTouchCellOpen(); ++i) {
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(2);
    }
    IM_CHECK_NO_RET(!AnyTouchCellOpen());
}

// Runs `body` over a fresh host with the touch rules on, and switches them off again. `gestures` is the Touch input
// preference for the run: Off is a touch build whose fingers no touch router handles (the hold opens an editor); with
// Auto the router handles them, as on a phone, and the editors open as on desktop.
void WithTouchRules(ImGuiTestContext* ctx, const std::function<void()>& body,
                    TouchInputMode gestures = TouchInputMode::Off) {
    ResetTouchHost();
    smatchet::recents::BeginSharedTestScope(); // what the test picks is not a recent choice of the user's
    bool& touch = SmatchetTouchEdit::TouchRulesForTests();
    const bool before = touch;
    const TouchInputMode gesturesBefore = g_ui.cfg.TouchInput;
    touch = true;
    g_ui.cfg.TouchInput = gestures;
    ctx->Yield(2); // SmatchetUI tells the editors whether the router handles fingers
    ctx->WindowFocus("//SmatchetTest::TouchCells");
    body();
    CloseTouchCell(ctx);
    touch = before;
    g_ui.cfg.TouchInput = gesturesBefore;
    ctx->Yield(2);
    smatchet::recents::EndSharedTestScope();
    g_touch.reset();
}

void CheckTouchOpenGesture(ImGuiTestContext* ctx) {
    WithTouchRules(ctx, [ctx] {
        for (std::size_t i = 0; i < TouchCells().size() && !ctx->IsError(); ++i) {
            ctx->LogInfo("cell: %s", TouchCells()[i].FieldId);
            // A tap, two quick taps and a drag belong to selecting and scrolling the grid.
            ctx->MouseMoveToPos(ImVec2(g_touch->cellPos[i].x + 6.0f, g_touch->cellPos[i].y + 6.0f));
            ctx->MouseClick(0);
            ctx->Yield(2);
            IM_CHECK_NO_RET(!AnyTouchCellOpen());
            ctx->MouseDoubleClick(0);
            ctx->Yield(2);
            IM_CHECK_NO_RET(!AnyTouchCellOpen());
            IM_CHECK_NO_RET(!HoldTouchCell(ctx, i, /*dragX=*/40.0f));
            IM_CHECK_NO_RET(!AnyTouchCellOpen());

            IM_CHECK_NO_RET(HoldTouchCell(ctx, i));
            CloseTouchCell(ctx);
        }
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_touch->pendingEdits.size()), 0);
    });
}

// Where the touch router handles fingers (a phone, a desktop touchscreen), the hold belongs to the context menu and
// two quick taps reach the cell as a double click, which opens its editor.
// A finger's tap through the touch router: down and up one frame apart, as a quick tap is.
void FingerTap(ImGuiTestContext* ctx, ImVec2 p) {
    smatchet::ui::touch::TouchInputRouter* router = smatchet::ui::touch::TouchInputRouter::ForContext(ctx->UiContext);
    IM_CHECK(router != nullptr);
    const ImGuiTestRunFlags before = ctx->RunFlags;
    ctx->RunFlags |= ImGuiTestRunFlags_EnableRawInputs;
    router->OnRawMove(p.x, p.y);
    router->OnRawButton(0, true);
    ctx->SleepNoSkip(1.0f / 60.0f, 1.0f / 60.0f);
    router->OnRawButton(0, false);
    ctx->SleepNoSkip(1.0f / 60.0f, 1.0f / 60.0f);
    ctx->RunFlags = before;
}

void CheckRoutedOpenGesture(ImGuiTestContext* ctx) {
    WithTouchRules(
        ctx,
        [ctx] {
            IM_CHECK_NO_RET(SmatchetTouchEdit::GesturesRouted());
            for (std::size_t i = 0; i < TouchCells().size() && !ctx->IsError(); ++i) {
                ctx->LogInfo("cell: %s", TouchCells()[i].FieldId);
                IM_CHECK_NO_RET(!HoldTouchCell(ctx, i)); // not open while held
                CloseTouchCell(ctx);                     // a cell that opens on one click did so on the release
                ctx->MouseMoveToPos(ImVec2(g_touch->cellPos[i].x + 6.0f, g_touch->cellPos[i].y + 6.0f));
                ctx->MouseDoubleClick(0);
                ctx->Yield(3);
                IM_CHECK_NO_RET(AnyTouchCellOpen());
                CloseTouchCell(ctx);
                // The same with a finger: two quick taps, the second a few pixels off the first.
                const ImVec2 at(g_touch->cellPos[i].x + 6.0f, g_touch->cellPos[i].y + 6.0f);
                ctx->SleepNoSkip(0.5f, 0.1f); // past the double-click time: the mouse clicks above do not count
                FingerTap(ctx, at);
                FingerTap(ctx, ImVec2(at.x + 4.0f, at.y + 2.0f));
                ctx->SleepNoSkip(0.05f, 1.0f / 60.0f);
                IM_CHECK_NO_RET(AnyTouchCellOpen());
                CloseTouchCell(ctx);
            }
        },
        TouchInputMode::Auto);
}

// Changes the value without saving it: text is typed, the date picker moves a month on. The option lists save on pick.
void EditTouchCell(ImGuiTestContext* ctx, const TouchCell& cell) {
    if (cell.Commit == TouchCommit::TypeAndEnter) {
        ctx->KeyChars("typed");
    } else if (cell.Commit == TouchCommit::ClearButton) {
        ctx->KeyPress(ImGuiKey_PageDown);
        ctx->Yield(2);
    }
}

void CheckTouchCommit(ImGuiTestContext* ctx) {
    WithTouchRules(ctx, [ctx] {
        for (std::size_t i = 0; i < TouchCells().size() && !ctx->IsError(); ++i) {
            const TouchCell& cell = TouchCells()[i];
            ctx->LogInfo("cell: %s", cell.FieldId);
            g_touch->pendingEdits.clear();
            IM_CHECK_NO_RET(HoldTouchCell(ctx, i));
            CommitTouchCell(ctx, cell);
            CloseTouchCell(ctx);
            IM_CHECK_EQ_NO_RET(static_cast<int>(g_touch->pendingEdits.size()), 1);
            if (!g_touch->pendingEdits.empty()) {
                IM_CHECK_STR_EQ_NO_RET(g_touch->pendingEdits.front().Field->Id.c_str(), cell.FieldId);
                IM_CHECK_NO_RET(g_touch->pendingEdits.front().Values == cell.Queued);
            }
        }

        // Saving a value that did not change sends nothing.
        g_touch->pendingEdits.clear();
        IM_CHECK_NO_RET(HoldTouchCell(ctx, 0));
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_NO_RET(!AnyTouchCellOpen());
        const std::size_t date = TouchCells().size() - 1;
        IM_CHECK_NO_RET(HoldTouchCell(ctx, date));
        ctx->ItemClick("//$FOCUSED/Apply");
        ctx->Yield(2);
        IM_CHECK_NO_RET(!AnyTouchCellOpen());
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_touch->pendingEdits.size()), 0);

        // A date moved by a month is sent by the same Apply.
        IM_CHECK_NO_RET(HoldTouchCell(ctx, date));
        EditTouchCell(ctx, TouchCells()[date]);
        ctx->ItemClick("//$FOCUSED/Apply");
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(static_cast<int>(g_touch->pendingEdits.size()), 1);
        if (!g_touch->pendingEdits.empty()) {
            IM_CHECK_NO_RET(g_touch->pendingEdits.front().Values == std::vector<std::string>{"2026-04-04"});
        }
    });
}

void CheckTouchDiscard(ImGuiTestContext* ctx) {
    WithTouchRules(ctx, [ctx] {
        for (std::size_t i = 0; i < TouchCells().size() && !ctx->IsError(); ++i) {
            const TouchCell& cell = TouchCells()[i];
            const bool isDate = cell.Commit == TouchCommit::ClearButton;
            ctx->LogInfo("cell: %s", cell.FieldId);
            // Back.
            IM_CHECK_NO_RET(HoldTouchCell(ctx, i));
            EditTouchCell(ctx, cell);
            CloseTouchCell(ctx);
            // A tap elsewhere; the date picker is a dialog, so there it is the Cancel button.
            IM_CHECK_NO_RET(HoldTouchCell(ctx, i));
            EditTouchCell(ctx, cell);
            if (isDate) {
                ctx->ItemClick("//$FOCUSED/Cancel");
            } else {
                ctx->MouseMoveToPos(g_touch->outside);
                ctx->MouseClick(0);
            }
            ctx->Yield(3);
            IM_CHECK_NO_RET(!AnyTouchCellOpen());
            IM_CHECK_EQ_NO_RET(static_cast<int>(g_touch->pendingEdits.size()), 0);
        }
    });
}

// At the finger the picker would hang off the screen edge of a phone, with its buttons out of reach.
void CheckTouchDatePickerIsCentered(ImGuiTestContext* ctx) {
    WithTouchRules(ctx, [ctx] {
        IM_CHECK_NO_RET(HoldTouchCell(ctx, TouchCells().size() - 1));
        const ImGuiContext& g = *ImGui::GetCurrentContext();
        IM_CHECK_NO_RET(g.OpenPopupStack.Size > 0);
        const ImGuiWindow* picker = g.OpenPopupStack.Size > 0 ? g.OpenPopupStack.back().Window : nullptr;
        IM_CHECK_NO_RET(picker != nullptr);
        if (picker != nullptr) {
            const ImVec2 center = picker->Rect().GetCenter();
            IM_CHECK_LE_NO_RET(ImFabs(center.x - g.IO.DisplaySize.x * 0.5f), 2.0f);
            IM_CHECK_LE_NO_RET(ImFabs(center.y - g.IO.DisplaySize.y * 0.5f), 2.0f);
        }
    });
}

void RegisterTouchCellEditors(ImGuiTestEngine* engine) {
    const auto add = [engine](const char* name, ImGuiTestTestFunc body) {
        ImGuiTest* t = IM_REGISTER_TEST(engine, "TouchCellEditor", name);
        t->GuiFunc = DrawTouchHost;
        t->TestFunc = body;
    };
    add("LongPressOpens_TapAndDragDoNot", CheckTouchOpenGesture);
    add("GesturesRouted_DoubleTapOpens_HoldDoesNot", CheckRoutedOpenGesture);
    add("SaveQueuesOneEdit_UnchangedQueuesNone", CheckTouchCommit);
    add("BackAndTapAwayQueueNothing", CheckTouchDiscard);
    add("DatePickerIsCentered", CheckTouchDatePickerIsCentered);
}

} // namespace

// A tracker that knows the name behind every id, as Plane does for its users, states and cycles.
class NamingTracker final : public smatchet_tests::FakeTrackerClient {
  public:
    explicit NamingTracker(std::string site) : m_Site(std::move(site)) {}
    std::string ResolveDisplayValue(const std::string&, const TrackerField*, const std::string& value) const override {
        return m_Site + ":" + value;
    }

  private:
    std::string m_Site;
};

// U. Two panes on two trackers drawn in one frame: each names a value with its own tracker, and a pane with no tracker
//    yet shows the value as stored.
void RegisterDisplayValueFollowsTheDrawingPane(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "DisplayValueFollowsTheDrawingPane");
    t->TestFunc = [](ImGuiTestContext*) {
        RecordingWorklogMutations app;
        app.SetPaneBackend("pane-a", std::make_shared<NamingTracker>("a"));
        app.SetPaneBackend("pane-b", std::make_shared<NamingTracker>("b"));
        GridPane panes[3];
        panes[0].id = "pane-a";
        panes[1].id = "pane-b";
        panes[2].id = "pane-new";
        GridPane* const previous = g_ui.activePaneForDraw;
        std::string shown[4];
        for (int i = 0; i < 3; ++i) {
            g_ui.activePaneForDraw = &panes[i];
            shown[i] = ResolveDrawingPaneDisplayValue(app, "assignee", nullptr, "id-1");
        }
        // The tracker of pane-b is switched away within the frame: nothing keeps the old client alive.
        g_ui.activePaneForDraw = &panes[1];
        (void)ResolveDrawingPaneDisplayValue(app, "assignee", nullptr, "id-1");
        app.ClearPaneBackends();
        shown[3] = ResolveDrawingPaneDisplayValue(app, "assignee", nullptr, "id-1");
        g_ui.activePaneForDraw = previous;
        IM_CHECK_STR_EQ(shown[0].c_str(), "a:id-1");
        IM_CHECK_STR_EQ(shown[1].c_str(), "b:id-1");
        IM_CHECK_STR_EQ(shown[2].c_str(), "id-1");
        IM_CHECK_STR_EQ(shown[3].c_str(), "id-1");
    };
}

// V. A second pane on a site takes the first pane's catalog, so its own client never fetched the lists behind an id and
//    hands the id back. The cell names it from the catalog; an id the catalog does not list stays as stored.
void RegisterDisplayValueFallsBackToTheCatalog(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "DisplayValueFallsBackToTheCatalog");
    t->TestFunc = [](ImGuiTestContext*) {
        RecordingWorklogMutations app;
        app.SetPaneBackend("pane-a", std::make_shared<smatchet_tests::FakeTrackerClient>());
        app.SetPaneBackend("pane-b", std::make_shared<NamingTracker>("b"));
        TrackerFieldOption option;
        option.Id = "uuid-1";
        option.Value = "Named";
        TrackerField field;
        field.Id = "status";
        field.AllowedValueOptions.push_back(option);
        GridPane panes[2];
        panes[0].id = "pane-a";
        panes[1].id = "pane-b";
        GridPane* const previous = g_ui.activePaneForDraw;
        g_ui.activePaneForDraw = &panes[0];
        const std::string listed = ResolveDrawingPaneDisplayValue(app, "status", &field, "uuid-1");
        const std::string unlisted = ResolveDrawingPaneDisplayValue(app, "status", &field, "uuid-2");
        g_ui.activePaneForDraw = &panes[1];
        const std::string named = ResolveDrawingPaneDisplayValue(app, "status", &field, "uuid-1");
        g_ui.activePaneForDraw = previous;
        IM_CHECK_STR_EQ(listed.c_str(), "Named");
        IM_CHECK_STR_EQ(unlisted.c_str(), "uuid-2");
        IM_CHECK_STR_EQ(named.c_str(), "b:uuid-1"); // the tracker's own name wins
    };
}

// W. A description is asked of the tracker up to 4096 bytes, and shown as stored beyond: a crafted one would cost time
//    every frame. Other fields have no such limit.
void RegisterLongDescriptionIsDrawnAsStored(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DurationInlineEdit", "LongDescriptionIsDrawnAsStored");
    t->TestFunc = [](ImGuiTestContext*) {
        RecordingWorklogMutations app;
        app.SetPaneBackend("pane-a", std::make_shared<NamingTracker>("a"));
        GridPane pane;
        pane.id = "pane-a";
        const std::string atLimit(4096, 'x');
        const std::string beyond(4097, 'x');
        GridPane* const previous = g_ui.activePaneForDraw;
        g_ui.activePaneForDraw = &pane;
        const std::string resolved = ResolveDrawingPaneDisplayValue(app, "description", nullptr, atLimit);
        const std::string stored = ResolveDrawingPaneDisplayValue(app, "description", nullptr, beyond);
        const std::string other = ResolveDrawingPaneDisplayValue(app, "summary", nullptr, beyond);
        g_ui.activePaneForDraw = previous;
        IM_CHECK(resolved == "a:" + atLimit);
        IM_CHECK(stored == beyond);
        IM_CHECK(other == "a:" + beyond);
    };
}

extern "C" void SmatchetRegisterDurationInlineEditCommitTests(ImGuiTestEngine* engine) {
    RegisterTouchCellEditors(engine);
    RegisterDisplayValueFollowsTheDrawingPane(engine);
    RegisterDisplayValueFallsBackToTheCatalog(engine);
    RegisterLongDescriptionIsDrawnAsStored(engine);
    RegisterTextCellCtrlTab(engine);
    RegisterTextCellLongValue(engine);
    RegisterTextCellCap(engine);
    RegisterTextCellPastCapUndo(engine);
    RegisterTextCellHeldEsc(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterTextCellDictation(engine);
#endif
    RegisterExitEmptyUnchangedNoCommit(engine); // A: empty unchanged exit → no PUT, ends
    RegisterChangeThenCommit(engine);           // B: type → Enter → exactly one commit
    RegisterRefreshUnderEditorKeepsBase(engine);
    RegisterEscapeCancelsNoCommit(engine);                     // C: Escape → no PUT, ends
    RegisterUnchangedExistingValueNoCommit(engine);            // D: existing unchanged → no PUT, ends
    RegisterPickSuggestionThenCommit(engine);                  // D2: a picked suggestion fills the field
    RegisterSuggestionsFollowTyping(engine);                   // D3: the list filters, arrows and Enter pick
    RegisterSuggestionsScrollAndEsc(engine);                   // D4: a long list scrolls, Esc closes it first
    RegisterSuggestionsButton(engine);                         // D5: the button, the scrollbar
    RegisterPressWhileCaretReturns(engine);                    // D6: a press elsewhere still ends the edit
    RegisterSuggestionsTypedOpen(engine);                      // D7: a typed character narrows the list
    RegisterSuggestionsReadTheBareUnit(engine);                // Bare unit: "90" in minutes or hours
    RegisterTooLongStoredValueNeverCommits(engine);            // D8: too long for the buffer → no PUT, ends
    RegisterWorklogOpensWithCaretInTimeSpent(engine);          // E: worklog dialog, caret on open
    RegisterWorklogEnterOnBadTimeSpent(engine);                // F: Enter on a bad value
    RegisterWorklogBareNumberFollowsSetting(engine);           // the unit of a number typed alone
    RegisterWorklogEnterSavesOnce(engine);                     // G: Enter saves once
    RegisterWorklogCtrlEnterFromDescription(engine);           // H: Ctrl+Enter from the description
    RegisterWorklogEscOnUntouchedDialog(engine);               // I: Esc, nothing typed
    RegisterWorklogEscKeepsTypedText(engine);                  // J: Esc, text typed
    RegisterWorklogCtrlEnterDoesNotPressFocusedButton(engine); // K: Ctrl+Enter with the cursor on Cancel
    RegisterWorklogEscKeepsTypedDate(engine);                  // L: Esc, start date typed into
    RegisterWorklogUnreadableDate(engine);
    RegisterWorklogUnreadableDateWaysOut(engine);
    RegisterWorklogReopenAfterUnreadableDate(engine);
    RegisterWorklogClickedDateTakesTyping(engine);
    RegisterWorklogCancelKeepsEntry(engine); // M: Esc Esc keeps the entry, reopen restores
    RegisterWorklogTypedRemainingIsSent(engine);
    RegisterWorklogBlankRemainingIsAuto(engine);
    RegisterWorklogRestoredRemainingCorrected(engine);
    RegisterWorklogRemainingDraftComesBack(engine);
    RegisterWorklogSaveNamesItsKey(engine);                    // N: Save names Ctrl+Enter, placeholder
    RegisterWorklogKeptEntryStaysOnItsSite(engine);            // O: the kept entry is per tracker site
    RegisterWorklogActsForThePaneThatDrawsIt(engine);          // P: a click in a pane focus has not reached
    RegisterWorklogOtherPaneDrawKeepsTheOpen(engine);          // Q: another pane's draw keeps the open
    RegisterWorklogOwnerPaneWithoutTrackerFailsClosed(engine); // R: a pane with no tracker fails closed
    RegisterWorklogOwnerPaneStopsDrawing(engine);              // S: the owning pane stops drawing mid-save
    RegisterWorklogSubmitOnOneSiteLeavesTheOther(engine);      // T: a save on one site, the same key on another
    RegisterWorklogLongDescription(engine);                    // U: a long description is sent whole
    RegisterWorklogRecentChips(engine);                        // V: recent durations and descriptions
}

#endif // SMATCHET_BUILD_UI_TESTS
