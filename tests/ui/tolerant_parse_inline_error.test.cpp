// tolerant_parse_inline_error.test.cpp — bucket-E (ImGui Test Engine) coverage for the parse-and-explain layer
// as the user meets it (INPUT_UX_AUDIT.md § 4.5: #38 durations, #40 dates).
//
// WHAT THIS LOCKS IN, through the real editors:
//   * The grid's inline duration cell explains text that does not read, under the field, while it is typed;
//     Enter on it keeps the cell open and commits nothing; a natural spelling ("90 m") commits the canonical
//     form ("1h 30m"); losing focus on text that does not read saves nothing and says why in a toast.
//   * The generic date field (worklog start date, annotate "before" date) reads "tomorrow", shows the date it
//     read under the field, commits it on Enter, and explains text that is not a date without touching the value.
//   * The grid's date picker has a "Type a date" row that explains an unreadable date.
//
// OBSERVATION SURFACE — what the editors do, not how they draw it: the PendingFieldEdit vector the duration cell
// appends to, the string the date field edits, the values the date picker queues, the live toasts, and
// smatchet::ui::InlineErrorTextForTests() (the last text the shared inline-error widget drew). The expected
// texts are built with the same TrackerParseExplain calls the editors use, so the cases hold in any language.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "TicketFieldEditor_detail.h" // SmatchetTest_RenderTextInlineEdit forwarder

#include "CachedTicketTypes.h"
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "ConfigManager.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h" // PendingFieldEdit
#include "SpreadsheetState.h"
#include "Tracker/TrackerDateTimePure.h"
#include "Tracker/TrackerFieldValueParseExplain.h"
#include "Tracker/TrackerInputNormalisePure.h"
#include "TrackerDateTimeFieldEditor.h"
#include "TrackerFieldSchema.h"
#include "Ui/SmatchetInlineError.h"
#include "Ui/SmatchetToast.h"

#include "prefs_test_fixture.h" // OpenPreferences, ArmPreferencesFrame

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstring>
#include <string>
#include <vector>

namespace {

using TrackerParseExplain::BareNumberUnit;
using TrackerParseExplain::DateOrder;
using TrackerParseExplain::DescribeParseMessage;
using TrackerParseExplain::ParseDateInput;
using TrackerParseExplain::ParseDurationInput;

// -----------------------------------------------------------------------------------------------------------
// The grid's inline duration cell
// -----------------------------------------------------------------------------------------------------------

struct DurationCellFixture {
    CachedTicket Ticket;
    TrackerField Field;
    SpreadsheetState State;
    std::vector<PendingFieldEdit> Edits;
    int ElsewhereClicks = 0;
};
DurationCellFixture g_cell;

const char* kCellIssue = "TOL-1";
const char* kCellField = "timeoriginalestimate"; // a duration field: the cell uses the duration widget
const char* kCellWindow = "SmatchetTest::TolerantDurationCell";

void ResetCell() {
    g_cell.Ticket = CachedTicket{};
    g_cell.Ticket.id = kCellIssue;
    g_cell.Field = TrackerField{};
    g_cell.Field.Id = kCellField;
    g_cell.Field.Name = "Original estimate";
    g_cell.State = SpreadsheetState{};
    g_cell.Edits.clear();
    g_cell.ElsewhereClicks = 0;
    smatchet::ui::ResetInlineErrorForTests();
}

bool CellEditing() { return g_cell.State.IsEditingField(kCellIssue, kCellField); }

void DrawCellHarness(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(420, 160), ImGuiCond_Appearing);
    if (ImGui::Begin(kCellWindow, nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        // Above the editor: the suggestions list opens below it and must not cover the "other cell".
        if (ImGui::Button("Elsewhere##tolerant_cell")) {
            ++g_cell.ElsewhereClicks;
        }
        if (CellEditing()) {
            SmatchetTest_RenderTextInlineEdit(g_cell.Ticket, g_cell.Field, g_cell.State, g_cell.Edits);
        } else {
            ImGui::TextUnformatted("(not editing)");
        }
    }
    ImGui::End();
}

// The text the cell should be explaining for `typed`, built the way the editor builds it.
std::string ExplainedDuration(const char* typed) {
    return DescribeParseMessage(ParseDurationInput(typed, BareNumberUnit::Minutes).Message);
}

// Opens the cell on an empty value and types `typed` into it.
void OpenCellAndType(ImGuiTestContext* ctx, const char* typed) {
    ResetCell();
    g_cell.State.StartEditingField(kCellIssue, kCellField, "");
    ctx->SetRef(kCellWindow);
    ctx->Yield(2);
    ctx->KeyChars(typed);
    ctx->Yield(2);
}

template <typename Pred> bool YieldUntil(ImGuiTestContext* ctx, int maxFrames, Pred done) {
    for (int i = 0; i < maxFrames && !done(); ++i) {
        ctx->Yield();
    }
    return done();
}

void RegisterUnreadableDurationExplainedEnterKeepsEditing(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "DurationCell_UnreadableExplained_EnterKeepsEditing");
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        OpenCellAndType(ctx, "1.5x");
        IM_CHECK_STR_EQ(g_cell.State.EditBuffer, "1.5x");

        // While typing: the reason is under the field, naming the part that is wrong.
        const std::string expected = ExplainedDuration("1.5x");
        IM_CHECK(!expected.empty());
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), expected.c_str());
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorKindForTests().c_str(), "overlay");

        // Enter on text that does not read: the cell stays open, nothing is committed, the reason stays.
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(CellEditing());
        IM_CHECK_EQ(static_cast<int>(g_cell.Edits.size()), 0);
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), expected.c_str());

        // Put the caret back (the cell takes it on its own), replace the text, and it commits canonically.
        IM_CHECK(YieldUntil(ctx, 20, [] { return GImGui->ActiveId != 0; }));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("1.5h");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), ""); // it reads now: no reason
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(!CellEditing());
        IM_CHECK_EQ(static_cast<int>(g_cell.Edits.size()), 1);
        if (!g_cell.Edits.empty()) {
            IM_CHECK_EQ(static_cast<int>(g_cell.Edits.front().Values.size()), 1);
            IM_CHECK_STR_EQ(g_cell.Edits.front().Values.front().c_str(), "1h 30m");
        }
    };
}

void RegisterNaturalDurationCommitsCanonical(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "DurationCell_NaturalSpellingCommitsCanonical");
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        OpenCellAndType(ctx, "90 m");
        IM_CHECK_STR_EQ(g_cell.State.EditBuffer, "90 m");
        // It reads, so no reason is shown.
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), "");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(!CellEditing());
        IM_CHECK_EQ(static_cast<int>(g_cell.Edits.size()), 1);
        if (!g_cell.Edits.empty() && !g_cell.Edits.front().Values.empty()) {
            // "90 m" is 90 minutes: the committed text is the spelling the tracker and the sort understand.
            IM_CHECK_STR_EQ(g_cell.Edits.front().Values.front().c_str(), "1h 30m");
        }
    };
}

void RegisterBareNumberFollowsSetting(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "DurationCell_BareNumberFollowsTheSetting");
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        struct RestoreSetting {
            bool Saved = g_ui.cfg.BareDurationIsHours;
            ~RestoreSetting() { g_ui.cfg.BareDurationIsHours = Saved; }
        } restore;
        for (const bool hours : {false, true}) {
            g_ui.cfg.BareDurationIsHours = hours;
            OpenCellAndType(ctx, "2");
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(3);
            IM_CHECK_EQ(static_cast<int>(g_cell.Edits.size()), 1);
            IM_CHECK(!g_cell.Edits.front().Values.empty());
            IM_CHECK_STR_EQ(g_cell.Edits.front().Values.front().c_str(), hours ? "2h" : "2m");
        }
    };
}

void RegisterFocusLossOnUnreadableToasts(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "DurationCell_FocusLossOnUnreadable_NothingSavedAndToast");
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        OpenCellAndType(ctx, "3x");
        // Click another cell until the edit ends (the suggestions popup may eat the first click).
        for (int i = 0; i < 12 && CellEditing(); ++i) {
            ctx->MouseMove("Elsewhere##tolerant_cell");
            ctx->MouseClick(0);
            ctx->Yield(2);
        }
        IM_CHECK(!CellEditing());
        IM_CHECK_EQ(static_cast<int>(g_cell.Edits.size()), 0); // nothing was saved
        const std::string title = SmatchetLocalization::T("field_editor.duration_not_saved", "Time not saved");
        const std::string body = std::string("Original estimate: ") + ExplainedDuration("3x");
        IM_CHECK(SmatchetToastManager::Instance().HasLive(title, body)); // and the user is told why
    };
}

// The reason is painted over every window, so it waits while the suggestions are under the field.
void RegisterReasonWaitsForTheList(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "DurationCell_ReasonDoesNotCoverTheSuggestions");
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        OpenCellAndType(ctx, "1.5x");
        const std::string expected = ExplainedDuration("1.5x");
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), expected.c_str());
        ctx->KeyPress(ImGuiKey_DownArrow); // the whole list
        ctx->Yield(3);
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), "");
        ctx->KeyPress(ImGuiKey_Escape); // closes the list only
        ctx->Yield(3);
        IM_CHECK(CellEditing());
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), expected.c_str());

        // The tracker's reason for a value it turned down does the same.
        const std::string rejected = "3h";
        const std::string message = "Estimate is not allowed here.";
        ctx->KeyPress(ImGuiKey_Escape); // ends the edit above
        ctx->Yield(3);
        IM_CHECK(!CellEditing());
        ResetCell();
        g_cell.State.CellRejectedValue = &rejected;
        g_cell.State.CellRejectedMessage = &message;
        g_cell.State.StartEditingField(kCellIssue, kCellField, "1h");
        ctx->Yield(4);
        g_cell.State.CellRejectedValue = nullptr;
        g_cell.State.CellRejectedMessage = nullptr;
        IM_CHECK_STR_EQ(g_cell.State.EditText.c_str(), "3h");
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), message.c_str());
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield(3);
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), "");
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK(CellEditing());
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), message.c_str());
        ResetCell();
    };
}

// A stored value longer than the duration box is shown cut. Untouched, it is no typing mistake; changed into text that
// does not read, it is explained like any other. Neither is saved.
void RegisterCutDurationIsNotATypingMistake(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "DurationCell_CutValueExplainedOnlyOnceTyped");
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawCellHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const std::string stored(600, 'q');
        for (const bool typed : {false, true}) {
            ResetCell();
            g_cell.Ticket.fieldValues[kCellField] = stored;
            g_cell.State.StartEditingField(kCellIssue, kCellField, stored);
            ctx->Yield(4);
            if (typed) {
                ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
                ctx->KeyChars("3x");
                ctx->Yield(2);
            }
            const std::string expected = typed ? ExplainedDuration("3x") : std::string();
            IM_CHECK_STR_EQ_NO_RET(smatchet::ui::InlineErrorTextForTests().c_str(), expected.c_str());
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(3);
            IM_CHECK_EQ_NO_RET(CellEditing(), typed);
            IM_CHECK_EQ_NO_RET(static_cast<int>(g_cell.Edits.size()), 0);
        }
        ResetCell();
    };
}

// -----------------------------------------------------------------------------------------------------------
// The generic date field
// -----------------------------------------------------------------------------------------------------------

std::string g_dateValue;
int g_dateChanges = 0;
const char* kDateWindow = "SmatchetTest::TolerantDate";
const char* kDateFieldRef = "##TolerantDate/##FriendlyDate";

void DrawDateHarness(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(520, 160), ImGuiCond_Appearing);
    if (ImGui::Begin(kDateWindow, nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (TrackerDateTimeFieldEditor::RenderGenericDatePicker("##TolerantDate", g_dateValue, false, 340.0f)) {
            ++g_dateChanges;
        }
        ImGui::Button("Elsewhere##tolerant_date");
    }
    ImGui::End();
}

// Today on the user's calendar, as the field reads it.
TrackerParseExplain::CivilDate LocalToday() {
    TrackerParseExplain::CivilDate today;
    TrackerDateTimePure::TodayLocalYmd(today.Year, today.Month, today.Day);
    return today;
}

// The caret goes into the date field from the keyboard.
bool FocusDateField(ImGuiTestContext* ctx) {
    ctx->SetRef(kDateWindow);
    const ImGuiID id = ctx->GetID(kDateFieldRef);
    ctx->NavMoveTo(kDateFieldRef);
    ctx->NavInput(); // Enter on the keyboard cursor: the caret goes into the field
    return YieldUntil(ctx, 20, [id] { return GImGui->ActiveId == id; });
}

void ResetDate(const char* value) {
    g_dateValue = value;
    g_dateChanges = 0;
    smatchet::ui::ResetInlineErrorForTests();
}

void RegisterDateTomorrowPreviewsAndCommits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "DateField_TomorrowPreviewedAndCommittedOnEnter");
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDateHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetDate("2026-01-01");
        ctx->Yield(2);
        IM_CHECK(FocusDateField(ctx));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("tomorrow");
        ctx->Yield(2);

        // While typing: the date it read, under the field. Nothing is committed yet.
        const TrackerParseExplain::CivilDate tomorrow = TrackerParseExplain::AddDays(LocalToday(), 1);
        const std::string iso = TrackerParseExplain::FormatIsoDate(tomorrow);
        const std::string preview = SmatchetLocalization::Format("parse.date.preview", "= %s", iso.c_str());
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), preview.c_str());
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorKindForTests().c_str(), "hint");
        IM_CHECK_STR_EQ(g_dateValue.c_str(), "2026-01-01");

        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_STR_EQ(g_dateValue.c_str(), iso.c_str()); // the date field now holds tomorrow
        IM_CHECK(g_dateChanges >= 1);
    };
}

void RegisterDateUnreadableExplainedValueKept(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "DateField_UnreadableExplained_ValueKept");
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawDateHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetDate("2026-01-01");
        ctx->Yield(2);
        IM_CHECK(FocusDateField(ctx));
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("32/13");
        ctx->Yield(2);

        const std::string expected =
            DescribeParseMessage(ParseDateInput("32/13", LocalToday(), DateOrder::MonthFirst).Message);
        IM_CHECK(!expected.empty());
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), expected.c_str());
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorKindForTests().c_str(), "overlay");

        // Enter on it changes nothing, and the reason is still there.
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_dateValue.c_str(), "2026-01-01");
        IM_CHECK_EQ(g_dateChanges, 0);
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), expected.c_str());

        // The caret comes back by itself, with the same text still in the box and still explained.
        const ImGuiID fieldId = ctx->GetID(kDateFieldRef);
        IM_CHECK(YieldUntil(ctx, 30, [fieldId] { return GImGui->ActiveId == fieldId; }));
        ctx->Yield(3);
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), expected.c_str());

        // Clicking away from it now says why the date did not change, and leaves the value alone: it must not
        // silently snap back to the stored date as if nothing had been typed.
        ctx->MouseMove("Elsewhere##tolerant_date");
        ctx->MouseClick(0);
        ctx->Yield(3);
        IM_CHECK_STR_EQ(g_dateValue.c_str(), "2026-01-01");
        IM_CHECK_EQ(g_dateChanges, 0);
        const std::string title = SmatchetLocalization::T("date_field.not_changed", "Date not changed");
        IM_CHECK(SmatchetToastManager::Instance().HasLive(title, expected));
    };
}

// -----------------------------------------------------------------------------------------------------------
// The grid's date picker: its "Type a date" row
// -----------------------------------------------------------------------------------------------------------

struct DatePickerFixture {
    CachedTicket Ticket;
    TrackerField Field;
    SpreadsheetState State;
    std::vector<std::vector<std::string>> Queued;
};
DatePickerFixture g_picker;
const char* kPickerWindow = "SmatchetTest::TolerantDatePicker";

void DrawPickerHarness(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(420, 160), ImGuiCond_Appearing);
    if (ImGui::Begin(kPickerWindow, nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (g_picker.State.IsEditingField(g_picker.Ticket.id, g_picker.Field.Id)) {
            TrackerDateTimeFieldEditor::RenderDateTimeFieldEditor(
                g_picker.Ticket, g_picker.Field, "2026-01-01", g_picker.State,
                [](const std::string&, const TrackerField&, const std::vector<std::string>& values) {
                    g_picker.Queued.push_back(values);
                },
                "compact", 21, true);
        } else {
            ImGui::TextUnformatted("(not editing)");
        }
    }
    ImGui::End();
}

// The modal picker while it is the topmost popup, or null.
ImGuiWindow* PickerOnTop() {
    ImGuiContext& g = *GImGui;
    if (g.OpenPopupStack.Size == 0) {
        return nullptr;
    }
    ImGuiWindow* top = g.OpenPopupStack.back().Window;
    return (top != nullptr && (top->Flags & ImGuiWindowFlags_Modal) != 0) ? top : nullptr;
}

void RegisterGridDatePickerTypedRow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "GridDatePicker_TypedRowExplainsAndApplies");
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawPickerHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        g_picker.Ticket = CachedTicket{};
        g_picker.Ticket.id = "TOL-2";
        g_picker.Field = TrackerField{};
        g_picker.Field.Id = "duedate";
        g_picker.Field.Name = "Due date";
        g_picker.Field.Type = "date";
        g_picker.State = SpreadsheetState{};
        g_picker.Queued.clear();
        smatchet::ui::ResetInlineErrorForTests();
        g_picker.State.StartEditingField(g_picker.Ticket.id, g_picker.Field.Id, "2026-01-01");

        IM_CHECK(YieldUntil(ctx, 30, [] { return PickerOnTop() != nullptr; }));
        ImGuiWindow* picker = PickerOnTop();
        IM_CHECK(picker != nullptr);
        if (picker == nullptr) {
            return;
        }
        ctx->SetRef(picker->ID);

        // A date that is not on the calendar: the reason shows under the row and Enter applies nothing.
        ctx->ItemClick("##typedDate");
        ctx->KeyChars("32/13");
        ctx->Yield(2);
        const std::string expected =
            DescribeParseMessage(ParseDateInput("32/13", LocalToday(), DateOrder::MonthFirst).Message);
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorTextForTests().c_str(), expected.c_str());
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorKindForTests().c_str(), "error");
        // Apply is off while the text does not read, so a half-typed date is never applied by accident.
        IM_CHECK((ctx->ItemInfo("Apply").ItemFlags & ImGuiItemFlags_Disabled) != 0);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ(static_cast<int>(g_picker.Queued.size()), 0);
        IM_CHECK(g_picker.State.IsEditingField(g_picker.Ticket.id, g_picker.Field.Id));

        // A date that reads: Enter applies it, as the Apply button would.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("2026-12-24");
        ctx->Yield(2);
        IM_CHECK((ctx->ItemInfo("Apply").ItemFlags & ImGuiItemFlags_Disabled) == 0);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ(static_cast<int>(g_picker.Queued.size()), 1);
        if (!g_picker.Queued.empty() && !g_picker.Queued.front().empty()) {
            IM_CHECK_STR_EQ(g_picker.Queued.front().front().c_str(), "2026-12-24");
        }
        IM_CHECK(!g_picker.State.IsEditingField(g_picker.Ticket.id, g_picker.Field.Id));
    };
}

// -----------------------------------------------------------------------------------------------------------
// The Perforce executable fields in Preferences (AnnotateAnalysisUi_Preferences.cpp, DrawCheckedSettingField)
// -----------------------------------------------------------------------------------------------------------

bool g_armPerforcePrefs = false;

// A widget of the connections.perforce section. The engine's wildcard does not reach the Preferences body, so
// this rebuilds the id chain the draw code uses: the PrefsBody child, the section id, the label.
ImGuiID PerforceItemId(const char* label) {
    for (const ImGuiWindow* win : GImGui->Windows) {
        if (win->Active && std::strstr(win->Name, "PrefsBody") != nullptr) {
            return ImHashStr(label, 0, ImHashStr("connections.perforce", 0, win->ID));
        }
    }
    return 0;
}

// The saved value, as the next start of the app reads it. The save runs on a worker, so this waits for it.
bool SavedP4ExeBecomes(ImGuiTestContext* ctx, const std::string& want) {
    return YieldUntil(ctx, 300, [&want] { return ConfigManager::LoadAnnotateAnalysis().P4Executable == want; });
}

void RetypeP4Exe(ImGuiTestContext* ctx, const char* text) {
    const ImGuiID id = PerforceItemId("p4 executable");
    ctx->ItemClick(id);
    IM_CHECK(YieldUntil(ctx, 20, [id] { return GImGui->ActiveId == id; }));
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
    ctx->KeyChars(text);
    ctx->Yield(2);
}

void RegisterPerforcePathFieldCommits(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "PerforcePathField_CleansQuotesAndRefusesAFolder");
    t->GuiFunc = [](ImGuiTestContext*) {
        if (g_armPerforcePrefs) {
            prefs_test::ArmPreferencesFrame();
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (SmatchetActiveUiTestAppController() == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        const std::string original = ConfigManager::LoadAnnotateAnalysis().P4Executable;
        const PreferencesCategory categoryBefore = g_ui.preferencesCategory;
        const bool shownBefore = g_ui.showPreferences;
        g_ui.prefsSearch.clear();
        g_armPerforcePrefs = true;
        const bool open = prefs_test::OpenPreferences(ctx);
        IM_CHECK_NO_RET(open);
        g_ui.preferencesCategory = PreferencesCategory::Connections;
        ctx->Yield(5);
        const bool drawn = open && ctx->ItemExists(PerforceItemId("p4 executable"));
        IM_CHECK_NO_RET(drawn);
        if (drawn) {
            // "Copy as path" quotes come off, in the field and in the saved config.
            const std::string clean = "C:\\NoSuchFolder\\p4.exe";
            RetypeP4Exe(ctx, "\"C:\\NoSuchFolder\\p4.exe\"");
            ctx->KeyPress(ImGuiKey_Enter);
            IM_CHECK_NO_RET(SavedP4ExeBecomes(ctx, clean));
            RetypeP4Exe(ctx, ""); // nothing typed yet: select all and copy what the field shows
            ImGui::SetClipboardText("");
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_C);
            IM_CHECK_STR_EQ_NO_RET(ImGui::GetClipboardText(), clean.c_str());

            // A folder is explained under the field and never saved, also when the user clicks away.
            smatchet::ui::ResetInlineErrorForTests();
            const char* const folder = "C:\\NoSuchFolder\\";
            RetypeP4Exe(ctx, folder);
            const std::string reason =
                DescribeParseMessage(TrackerInputNormalise::NormaliseExecutablePath(folder).Message);
            IM_CHECK_NO_RET(!reason.empty());
            IM_CHECK_STR_EQ_NO_RET(smatchet::ui::InlineErrorTextForTests().c_str(), reason.c_str());
            ctx->ItemClick(PerforceItemId("p4vc executable")); // focus leaves the field
            ctx->Yield(60);
            IM_CHECK_STR_EQ_NO_RET(ConfigManager::LoadAnnotateAnalysis().P4Executable.c_str(), clean.c_str());

            RetypeP4Exe(ctx, original.c_str());
            ctx->KeyPress(ImGuiKey_Enter);
            IM_CHECK_NO_RET(SavedP4ExeBecomes(ctx, original));
        }
        g_armPerforcePrefs = false;
        g_ui.preferencesCategory = categoryBefore;
        g_ui.showPreferences = shownBefore;
        ctx->Yield(2);
    };
}

// -----------------------------------------------------------------------------------------------------------
// Where the overlay is painted (#3250)
// -----------------------------------------------------------------------------------------------------------

const char* const kOverlayWindow = "SmatchetTest::InlineErrorPlacement";
const char* const kOverlayText =
    "A reason that is long enough to need several lines when it is wrapped to the width of a "
    "narrow cell, so its box is much larger than the cell it explains.";
struct OverlayProbe {
    bool Shown = false;
    ImVec2 At;            // the cell's top left corner on screen
    bool Outside = false; // draw the cell outside the window's clip rect
} g_overlay;

void DrawOverlayProbe(ImGuiTestContext*) {
    if (!g_overlay.Shown) {
        return;
    }
    const ImVec2 cell(60.0f, 18.0f);
    ImGui::SetNextWindowPos(g_overlay.At);
    ImGui::SetNextWindowSize(cell);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
    ImGui::Begin(kOverlayWindow, nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    const float shift = g_overlay.Outside ? 100.0f : 0.0f;
    smatchet::ui::DrawInlineTextErrorBelowRect(kOverlayText, ImVec2(g_overlay.At.x, g_overlay.At.y + shift),
                                               ImVec2(g_overlay.At.x + cell.x, g_overlay.At.y + cell.y + shift));
    ImGui::End();
    ImGui::PopStyleVar();
}

// The box stays inside the work area at the right and the bottom edge, above the cell when there is no room below, and
// is not painted for a cell that is scrolled out of sight.
void RegisterOverlayStaysInTheWindow(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "TolerantParse", "Overlay_StaysInsideTheWindow");
    t->GuiFunc = DrawOverlayProbe;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const ImVec2 lo = viewport->WorkPos;
        const ImVec2 hi(lo.x + viewport->WorkSize.x, lo.y + viewport->WorkSize.y);
        ImVec2 boxMin;
        ImVec2 boxMax;
        const auto draw = [&](const ImVec2& at, bool outside) {
            g_overlay.At = at;
            g_overlay.Outside = outside;
            g_overlay.Shown = true;
            smatchet::ui::ResetInlineErrorForTests();
            ctx->Yield(2);
            return smatchet::ui::InlineErrorBoxForTests(boxMin, boxMax);
        };
        IM_CHECK_NO_RET(draw(ImVec2(lo.x + 100.0f, lo.y + 100.0f), false));
        IM_CHECK_NO_RET(boxMin.y >= lo.y + 118.0f); // under the cell where there is room

        IM_CHECK_NO_RET(draw(ImVec2(hi.x - 62.0f, lo.y + 100.0f), false));
        IM_CHECK_NO_RET(boxMax.x <= hi.x && boxMin.x >= lo.x);

        IM_CHECK_NO_RET(draw(ImVec2(lo.x + 100.0f, hi.y - 20.0f), false));
        IM_CHECK_NO_RET(boxMax.y <= hi.y - 20.0f); // above the cell

        IM_CHECK_NO_RET(!draw(ImVec2(lo.x + 100.0f, lo.y + 100.0f), true));
        g_overlay.Shown = false;
        ctx->Yield();
        smatchet::ui::ResetInlineErrorForTests();
    };
}

} // namespace

extern "C" void SmatchetRegisterTolerantParseInlineErrorTests(ImGuiTestEngine* engine) {
    RegisterUnreadableDurationExplainedEnterKeepsEditing(engine); // 1: grid duration cell, unreadable then fixed
    RegisterNaturalDurationCommitsCanonical(engine);              // 2: "90 m" commits "1h 30m"
    RegisterFocusLossOnUnreadableToasts(engine);                  // 3: click away on "3x": nothing saved, toast
    RegisterReasonWaitsForTheList(engine);                        // 3b: no reason over the suggestions
    RegisterCutDurationIsNotATypingMistake(engine);               // 3c: a cut stored value
    RegisterDateTomorrowPreviewsAndCommits(engine);               // 4: generic date field, "tomorrow"
    RegisterDateUnreadableExplainedValueKept(engine);             // 5: generic date field, "32/13"
    RegisterGridDatePickerTypedRow(engine);                       // 6: grid date picker "Type a date" row
    RegisterPerforcePathFieldCommits(engine);                     // 7: Preferences > Perforce, a pasted path
    RegisterBareNumberFollowsSetting(engine);                     // 8: "2" is 2m or 2h, as Preferences says
    RegisterOverlayStaysInTheWindow(engine);                      // 9: the overlay near a window edge
}

#endif // SMATCHET_BUILD_UI_TESTS
