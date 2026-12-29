// date_picker.test.cpp — bucket-E (ImGui Test Engine) coverage of the date pickers' commit paths, asserting the
// value each one hands back.
//
// The three hosts of the picker code in TrackerDateTimeFieldEditor.cpp, each through its public entry point:
//   * the grid cell editor (RenderDateTimeFieldEditor): day click, quick pick, time footer, Apply / Clear / Cancel /
//     Esc, Ctrl+Enter and the raw ISO editor, observed as the values it queues;
//   * the compact field (RenderGenericDatePicker, used by the worklog dialog and Annotate): day click, quick pick,
//     a typed date left with the caret, Esc, and the time column, observed as the string it edits;
//   * the full picker the bulk edit embeds (DrawFullDateTimePicker), observed as its outcome and value.
//
// The typed-date row, the compact field's Enter commit and unreadable-date paths are in
// tolerant_parse_inline_error.test.cpp; the calendar keys in gesture_keys.test.cpp; the bulk dialog's wiring of the
// full picker in bulk_field_edit.test.cpp.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "CachedTicketTypes.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "DictationInsertionRouter.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h"
#include "SpreadsheetState.h"
#include "TicketFieldEditor.h"
#include "TicketGridModel.h"
#include "Tracker/TrackerDateTimePure.h"
#include "TrackerDateTimeFieldEditor.h"
#include "TrackerFieldSchema.h"
#include "Ui/SmatchetInlineError.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

// November 2026 starts on a Sunday, so the calendar cell of day d is index d - 1 of the 6x7 grid.
const char* const kSeedDate = "2026-11-16";
const char* const kSeedDateTime = "2026-11-16T09:30:00.000+0000";
// A non-zero offset: a commit that drops or rewrites it moves the saved instant.
const char* const kSeedOffset = "2026-11-16T09:30:00.000+0200";

// The day button at `index` (0..41) of the grid: each cell is pushed as row * 10 + column.
std::string CellRef(int index, int label) {
    char ref[32];
    std::snprintf(ref, sizeof(ref), "$$%d/%d", (index / 7) * 10 + index % 7, label);
    return ref;
}
std::string NovemberDay(int day) { return CellRef(day - 1, day); }

// Quick pick `index` (0 Today, 1 Tomorrow, 2 In a week), by its translated label.
std::string QuickPickRef(int index, const char* key, const char* fallback) {
    return "$$" + std::to_string(index) + "/" + SmatchetLocalization::T(key, fallback);
}

std::string LocalDatePlus(int days) {
    int y = 0;
    int m = 0;
    int d = 0;
    TrackerDateTimePure::TodayLocalDate(y, m, d);
    TrackerDateTimePure::AddDaysToDate(y, m, d, days);
    char iso[16];
    std::snprintf(iso, sizeof(iso), "%04d-%02d-%02d", y, m, d);
    return iso;
}

bool IsDatePlus(const std::string& value, const std::string& before, int days) {
    return value == before || value == LocalDatePlus(days);
}

template <typename Pred> bool WaitFor(ImGuiTestContext* ctx, Pred done) {
    for (int i = 0; i < 30 && !done(); ++i) {
        ctx->Yield();
    }
    return done();
}

ImGuiWindow* TopPopup() {
    ImGuiContext& g = *GImGui;
    return g.OpenPopupStack.Size == 0 ? nullptr : g.OpenPopupStack.back().Window;
}

// Waits for a popup and points the test refs at it.
bool RefTopPopup(ImGuiTestContext* ctx) {
    if (!WaitFor(ctx, [] { return TopPopup() != nullptr && !TopPopup()->Hidden; })) {
        return false;
    }
    ctx->SetRef(TopPopup()->ID);
    return true;
}

bool PopupClosed(ImGuiTestContext* ctx) {
    return WaitFor(ctx, [] { return TopPopup() == nullptr; });
}

// Replaces the text of the full picker's time box, leaving the caret in it.
void TypeTime(ImGuiTestContext* ctx, const char* text) {
    ctx->ItemClick("##typedTime");
    ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
    ctx->KeyChars(text);
    ctx->Yield(2);
}

// What the time box shows, read from the caret's own copy.
std::string ShownTime(ImGuiTestContext* ctx) {
    ctx->ItemClick("##typedTime");
    const ImGuiInputTextState* state = ImGui::GetInputTextState(ctx->GetID("##typedTime"));
    return state != nullptr ? std::string(state->TextA.Data) : std::string("<no caret>");
}

bool ApplyDisabled(ImGuiTestContext* ctx) { return (ctx->ItemInfo("Apply").ItemFlags & ImGuiItemFlags_Disabled) != 0; }

// -----------------------------------------------------------------------------------------------------------
// The grid cell editor
// -----------------------------------------------------------------------------------------------------------

struct GridFixture {
    CachedTicket Ticket;
    TrackerField Field;
    SpreadsheetState State;
    std::string Value;
    std::vector<std::vector<std::string>> Queued;
};
GridFixture g_grid;

void DrawGridHarness(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(420, 160), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::DatePickerGrid", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (g_grid.State.IsEditingField(g_grid.Ticket.id, g_grid.Field.Id)) {
            TrackerDateTimeFieldEditor::RenderDateTimeFieldEditor(
                g_grid.Ticket, g_grid.Field, g_grid.Value, g_grid.State,
                [](const std::string&, const TrackerField&, const std::vector<std::string>& values) {
                    g_grid.Queued.push_back(values);
                },
                "compact", 21, true);
        } else {
            ImGui::TextUnformatted("(not editing)");
        }
    }
    ImGui::End();
}

void ResetGrid(const char* type) {
    g_grid = GridFixture{};
    g_grid.Ticket.id = "DP-1";
    g_grid.Field.Id = "duedate";
    g_grid.Field.Name = "Due date";
    g_grid.Field.Type = type;
    smatchet::ui::ResetInlineErrorForTests();
}

// Opens the picker on `value` and points the refs at it.
bool OpenGrid(ImGuiTestContext* ctx, const char* value) {
    if (!PopupClosed(ctx)) {
        return false;
    }
    // The picker opens at the mouse: keep it clear of the toasts in the bottom right corner.
    const ImVec2 origin = ImGui::GetMainViewport()->Pos;
    ctx->MouseMoveToPos(ImVec2(origin.x + 120.0f, origin.y + 120.0f));
    g_grid.Value = value;
    g_grid.Queued.clear();
    g_grid.State.StartEditingField(g_grid.Ticket.id, g_grid.Field.Id, value);
    return RefTopPopup(ctx);
}

bool GridClosed(ImGuiTestContext* ctx) {
    return PopupClosed(ctx) && !g_grid.State.IsEditingField(g_grid.Ticket.id, g_grid.Field.Id);
}

// The one value of the one edit queued, or a marker no date can equal.
std::string QueuedValue() {
    if (g_grid.Queued.size() != 1) {
        return "<" + std::to_string(g_grid.Queued.size()) + " edits>";
    }
    return g_grid.Queued.front().empty() ? std::string() : g_grid.Queued.front().front();
}

void RegisterGridTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DatePicker", "Grid_DayClickApplyClearCancelEsc");
    t->GuiFunc = DrawGridHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetGrid("date");

        // A day click only moves the selection; Apply queues it.
        IM_CHECK(OpenGrid(ctx, kSeedDate));
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->Yield(2);
        IM_CHECK_EQ(static_cast<int>(g_grid.Queued.size()), 0);
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-11-20");

        // Apply on an unchanged value queues nothing.
        IM_CHECK(OpenGrid(ctx, kSeedDate));
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_EQ(static_cast<int>(g_grid.Queued.size()), 0);

        // A greyed day of the next month moves to that month.
        IM_CHECK(OpenGrid(ctx, kSeedDate));
        ctx->ItemClick(CellRef(30, 1).c_str());
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-12-01");

        IM_CHECK(OpenGrid(ctx, kSeedDate));
        ctx->ItemClick("Clear");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "");

        IM_CHECK(OpenGrid(ctx, kSeedDate));
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->ItemClick("Cancel");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_EQ(static_cast<int>(g_grid.Queued.size()), 0);

        IM_CHECK(OpenGrid(ctx, kSeedDate));
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_EQ(static_cast<int>(g_grid.Queued.size()), 0);
    };

    t = IM_REGISTER_TEST(engine, "DatePicker", "Grid_QuickPickAndCtrlEnter");
    t->GuiFunc = DrawGridHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetGrid("date");

        // In the full picker a quick pick only moves the selection.
        IM_CHECK(OpenGrid(ctx, kSeedDate));
        const std::string tomorrow = LocalDatePlus(1);
        ctx->ItemClick(QuickPickRef(1, "calendar.tomorrow", "Tomorrow").c_str());
        ctx->Yield(2);
        IM_CHECK_EQ(static_cast<int>(g_grid.Queued.size()), 0);
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK(IsDatePlus(QueuedValue(), tomorrow, 1));

        IM_CHECK(OpenGrid(ctx, kSeedDate));
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-11-20");
    };

    // #2947: Ctrl+Enter applies the picked day; it does not also press the button under the keyboard cursor.
    t = IM_REGISTER_TEST(engine, "DatePicker", "Grid_CtrlEnterIgnoresTheFocusedButton");
    t->GuiFunc = DrawGridHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetGrid("date");
        const std::string buttons[] = {"Clear", QuickPickRef(0, "calendar.today", "Today")};
        for (const std::string& button : buttons) {
            IM_CHECK(OpenGrid(ctx, kSeedDate));
            ctx->ItemClick(NovemberDay(20).c_str());
            ctx->NavMoveTo(button.c_str());
            ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
            IM_CHECK(GridClosed(ctx));
            IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-11-20");
        }
        // A day under the keyboard cursor is a choice, not a button beside it: it is picked and applied.
        IM_CHECK(OpenGrid(ctx, kSeedDate));
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->KeyPress(ImGuiKey_RightArrow);
        ctx->Yield(2);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-11-21");
    };

    t = IM_REGISTER_TEST(engine, "DatePicker", "Grid_TimeFooterAndRawIso");
    t->GuiFunc = DrawGridHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetGrid("datetime");

        IM_CHECK(OpenGrid(ctx, kSeedDateTime));
        TypeTime(ctx, "14:45:05");
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-11-16T14:45:05.000+0000");

        // The cell editor edits the stored wall time and keeps its offset.
        IM_CHECK(OpenGrid(ctx, kSeedOffset));
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-11-20T09:30:00.000+0200");

        // "Raw ISO..." opens on the selection; text that does not parse cannot be applied.
        IM_CHECK(OpenGrid(ctx, kSeedDateTime));
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->ItemClick("Raw ISO…");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_grid.State.EditBuffer, "2026-11-20T09:30:00.000+0000");
        ctx->ItemInputValue("##rawiso", "nonsense");
        ctx->Yield(2);
        IM_CHECK(g_grid.State.IsEditingField(g_grid.Ticket.id, g_grid.Field.Id));
        IM_CHECK((ctx->ItemInfo("Apply parsed value").ItemFlags & ImGuiItemFlags_Disabled) != 0);
        ctx->ItemInputValue("##rawiso", "2026-12-24T08:00:00.000+0000"); // Enter applies it
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-12-24T08:00:00.000+0000");

        // A stored value that does not parse opens straight in the raw editor.
        IM_CHECK(OpenGrid(ctx, "next sprint"));
        IM_CHECK(ctx->ItemExists("##rawiso"));
        ctx->ItemClick("Cancel");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_EQ(static_cast<int>(g_grid.Queued.size()), 0);
    };
}

void RegisterGridTimeBoxTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DatePicker", "Grid_TimeBoxShowsSecondsOnlyWhenStored");
    t->GuiFunc = DrawGridHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetGrid("datetime");
        IM_CHECK(OpenGrid(ctx, kSeedDateTime));
        IM_CHECK_STR_EQ(ShownTime(ctx).c_str(), "09:30");
        ctx->ItemClick("Cancel");
        IM_CHECK(GridClosed(ctx));

        // Stored seconds show, and stay when only the day changes.
        IM_CHECK(OpenGrid(ctx, "2026-11-16T09:30:45.000+0000"));
        IM_CHECK_STR_EQ(ShownTime(ctx).c_str(), "09:30:45");
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-11-20T09:30:45.000+0000");

        // Enter in the box applies.
        IM_CHECK(OpenGrid(ctx, kSeedDateTime));
        TypeTime(ctx, "1715");
        ctx->KeyPress(ImGuiKey_Enter);
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-11-16T17:15:00.000+0000");
    };

    t = IM_REGISTER_TEST(engine, "DatePicker", "Grid_UnreadableTimeBlocksEveryApply");
    t->GuiFunc = DrawGridHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetGrid("datetime");
        IM_CHECK(OpenGrid(ctx, kSeedDateTime));
        TypeTime(ctx, "9:3");
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorKindForTests().c_str(), "error");
        IM_CHECK(smatchet::ui::InlineErrorTextForTests().find("9:3") != std::string::npos);
        IM_CHECK(ApplyDisabled(ctx));

        // Enter keeps the caret in the box; the picker stays open and nothing is saved.
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ(GImGui->ActiveId, ctx->GetID("##typedTime"));
        IM_CHECK_EQ(static_cast<int>(g_grid.Queued.size()), 0);

        // Nor does Ctrl+Enter from the calendar, or Enter in the date box.
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_grid.State.IsEditingField(g_grid.Ticket.id, g_grid.Field.Id));
        ctx->ItemClick("##typedDate");
        ctx->KeyChars("2026-11-25");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_grid.State.IsEditingField(g_grid.Ticket.id, g_grid.Field.Id));
        IM_CHECK_EQ(static_cast<int>(g_grid.Queued.size()), 0);

        // A blank box is asked for too; a time that reads frees Apply.
        TypeTime(ctx, " ");
        IM_CHECK(ApplyDisabled(ctx));
        IM_CHECK_STR_EQ(smatchet::ui::InlineErrorKindForTests().c_str(), "error");
        TypeTime(ctx, "9:30 pm");
        IM_CHECK(!ApplyDisabled(ctx));
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_STR_EQ(QueuedValue().c_str(), "2026-11-25T21:30:00.000+0000");
    };

    t = IM_REGISTER_TEST(engine, "DatePicker", "Grid_UnreadableDateBlocksEnterInTheTimeBox");
    t->GuiFunc = DrawGridHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetGrid("datetime");
        IM_CHECK(OpenGrid(ctx, kSeedDateTime));
        ctx->ItemClick("##typedDate");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("32/13");
        ctx->Yield(2);
        IM_CHECK(ApplyDisabled(ctx));
        // A click puts the whole time up for replacement: no Ctrl+A here.
        ctx->ItemClick("##typedTime");
        ctx->KeyChars("14:45");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(ShownTime(ctx).c_str(), "14:45");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_grid.State.IsEditingField(g_grid.Ticket.id, g_grid.Field.Id));
        ctx->ItemClick(NovemberDay(20).c_str());
        IM_CHECK(ApplyDisabled(ctx)); // the day click leaves the unreadable text in the date box
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_grid.State.IsEditingField(g_grid.Ticket.id, g_grid.Field.Id));
        IM_CHECK_EQ(static_cast<int>(g_grid.Queued.size()), 0);
        ctx->ItemClick("Cancel");
        IM_CHECK(GridClosed(ctx));
    };

    t = IM_REGISTER_TEST(engine, "DatePicker", "Grid_EmptyFieldStartsOnTheMinute");
    t->GuiFunc = DrawGridHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetGrid("datetime");
        IM_CHECK(OpenGrid(ctx, ""));
        const std::string shown = ShownTime(ctx);
        IM_CHECK_EQ(static_cast<int>(shown.size()), 5); // HH:MM: the seconds of "now" mean nothing to the user
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK(QueuedValue().find("T" + shown + ":00.000") != std::string::npos);
    };
}

// -----------------------------------------------------------------------------------------------------------
// The grid cell as the grid draws it, with the edit it queues
// -----------------------------------------------------------------------------------------------------------

std::vector<PendingFieldEdit> g_cellEdits;

// The same cell through TicketFieldEditor::RenderFieldCell, which builds the edit the pipeline gets.
void DrawCellHarness(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    ImGui::SetNextWindowSize(ImVec2(420, 160), ImGuiCond_Appearing);
    if (ImGui::Begin("SmatchetTest::DatePickerCell", nullptr,
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (app != nullptr && g_grid.State.IsEditingField(g_grid.Ticket.id, g_grid.Field.Id)) {
            TicketGridColumn column;
            column.ColumnKind = TicketGridColumn::Kind::FieldValue;
            column.FieldId = g_grid.Field.Id;
            column.Plan = TicketGridColumn::RenderPlan::DateTimeEditor;
            column.CatalogResolved = true;
            static TrackerGridFieldAsyncState s_async;
            TicketFieldEditor::RenderFieldCell(*app, g_grid.Ticket, column, 0, &g_grid.Field, g_grid.Value, 200.0f,
                                               false, true, g_grid.State, g_cellEdits, s_async, "compact", 21, true,
                                               std::string(), std::string());
        } else {
            ImGui::TextUnformatted("(not editing)");
        }
    }
    ImGui::End();
}

// DatePicker/Grid_RefreshUnderTheOpenPicker (#3361): a refresh replaces the date while the picker is open on the older
// one. What the user edited is the date they saw, so that one is the conflict base and decides whether anything
// changed; the newer date is what the edit replaces, for an undo.
void RegisterGridRefreshTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DatePicker", "Grid_RefreshUnderTheOpenPicker");
    t->GuiFunc = DrawCellHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const char* const refreshed = "2026-11-25";
        IM_CHECK(SmatchetActiveUiTestAppController() != nullptr);
        ResetGrid("date");

        // Apply with nothing picked leaves the newer date alone.
        g_cellEdits.clear();
        IM_CHECK(OpenGrid(ctx, kSeedDate));
        g_grid.Value = refreshed;
        ctx->Yield(2);
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_EQ(static_cast<int>(g_cellEdits.size()), 0);

        // A picked day is sent with the date the picker opened on as its base.
        IM_CHECK(OpenGrid(ctx, kSeedDate));
        g_grid.Value = refreshed;
        ctx->Yield(2);
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_EQ(static_cast<int>(g_cellEdits.size()), 1);
        IM_CHECK(g_cellEdits.front().Values == std::vector<std::string>{"2026-11-20"});
        IM_CHECK_STR_EQ(g_cellEdits.front().OriginalValue.c_str(), kSeedDate);
        IM_CHECK(g_cellEdits.front().HasReplacedValue);
        IM_CHECK_STR_EQ(g_cellEdits.front().ReplacedValue.c_str(), refreshed);

        // Clear too.
        g_cellEdits.clear();
        IM_CHECK(OpenGrid(ctx, kSeedDate));
        g_grid.Value = refreshed;
        ctx->Yield(2);
        ctx->ItemClick("Clear");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_EQ(static_cast<int>(g_cellEdits.size()), 1);
        IM_CHECK(g_cellEdits.front().Values.empty());
        IM_CHECK_STR_EQ(g_cellEdits.front().OriginalValue.c_str(), kSeedDate);
        IM_CHECK_STR_EQ(g_cellEdits.front().ReplacedValue.c_str(), refreshed);

        // The date changes between the click that opens the picker and its first frame: it shows the date it opened on.
        g_cellEdits.clear();
        IM_CHECK(PopupClosed(ctx));
        g_grid.State.StartEditingField(g_grid.Ticket.id, g_grid.Field.Id, kSeedDate);
        g_grid.Value = refreshed;
        IM_CHECK(RefTopPopup(ctx));
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_EQ(static_cast<int>(g_cellEdits.size()), 0);

        // No refresh: nothing but the base is recorded.
        IM_CHECK(OpenGrid(ctx, kSeedDate));
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->ItemClick("Apply");
        IM_CHECK(GridClosed(ctx));
        IM_CHECK_EQ(static_cast<int>(g_cellEdits.size()), 1);
        IM_CHECK_STR_EQ(g_cellEdits.front().OriginalValue.c_str(), kSeedDate);
        IM_CHECK(!g_cellEdits.front().HasReplacedValue);
        g_cellEdits.clear();
    };
}

// -----------------------------------------------------------------------------------------------------------
// The compact field (worklog dialog, Annotate)
// -----------------------------------------------------------------------------------------------------------

struct CompactFixture {
    std::string Value;
    bool IsDateTime = false;
    int Changes = 0;
};
CompactFixture g_compact;
const char* const kCompactWindow = "SmatchetTest::DatePickerCompact";

void DrawCompactHarness(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(520, 160), ImGuiCond_Appearing);
    if (ImGui::Begin(kCompactWindow, nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings)) {
        if (TrackerDateTimeFieldEditor::RenderGenericDatePicker("##DP", g_compact.Value, g_compact.IsDateTime,
                                                                340.0f)) {
            ++g_compact.Changes;
        }
        ImGui::Button("Elsewhere##date_picker");
    }
    ImGui::End();
}

void ResetCompact(const char* value, bool isDateTime) {
    g_compact.Value = value;
    g_compact.IsDateTime = isDateTime;
    g_compact.Changes = 0;
    smatchet::ui::ResetInlineErrorForTests();
}

bool OpenCompactCalendar(ImGuiTestContext* ctx) {
    ctx->SetRef(kCompactWindow);
    ctx->ItemClick("##DP/📅");
    return RefTopPopup(ctx);
}

// The caret goes into the field from the keyboard.
bool FocusCompactField(ImGuiTestContext* ctx, const char* ref) {
    ctx->SetRef(kCompactWindow);
    const ImGuiID id = ctx->GetID(ref);
    ctx->NavMoveTo(ref);
    ctx->NavInput();
    return WaitFor(ctx, [id] { return GImGui->ActiveId == id; });
}

// The fields the dictation router knows while neither compact field has the keyboard. A window that opens gives its
// first field the keyboard focus, which is enough to register it, so a count taken before a click elsewhere proves
// nothing.
std::size_t RoutedFieldsWithKeyboardElsewhere(ImGuiTestContext* ctx) {
    ctx->SetRef(kCompactWindow);
    ctx->ItemClick("Elsewhere##date_picker");
    ctx->Yield(2);
    return g_dictationRouter.RegisteredCountForTest();
}

void RegisterCompactTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DatePicker", "Compact_DayClickQuickPickEsc");
    t->GuiFunc = DrawCompactHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        // A day click applies at once and keeps the time of day.
        ResetCompact(kSeedOffset, true);
        ctx->Yield(2);
        IM_CHECK(OpenCompactCalendar(ctx));
        ctx->ItemClick(NovemberDay(20).c_str());
        IM_CHECK(PopupClosed(ctx));
        IM_CHECK_STR_EQ(g_compact.Value.c_str(), "2026-11-20T09:30:00.000+0200");
        IM_CHECK_EQ(g_compact.Changes, 1);

        // So does a quick pick.
        ResetCompact(kSeedDate, false);
        ctx->Yield(2);
        IM_CHECK(OpenCompactCalendar(ctx));
        const std::string nextWeek = LocalDatePlus(7);
        ctx->ItemClick(QuickPickRef(2, "calendar.in_a_week", "In a week").c_str());
        IM_CHECK(PopupClosed(ctx));
        IM_CHECK(IsDatePlus(g_compact.Value, nextWeek, 7));
        IM_CHECK_EQ(g_compact.Changes, 1);

        // Esc changes nothing, and the next opening starts on the value again, not on the month browsed to.
        ResetCompact(kSeedDate, false);
        ctx->Yield(2);
        IM_CHECK(OpenCompactCalendar(ctx));
        ctx->ItemClick(">");
        ctx->Yield(2);
        IM_CHECK(ctx->ItemExists(CellRef(2, 1).c_str())); // the month shown is now December
        ctx->KeyPress(ImGuiKey_Escape);
        IM_CHECK(PopupClosed(ctx));
        IM_CHECK_STR_EQ(g_compact.Value.c_str(), kSeedDate);
        IM_CHECK_EQ(g_compact.Changes, 0);
        IM_CHECK(OpenCompactCalendar(ctx));
        ctx->ItemClick(NovemberDay(20).c_str());
        IM_CHECK(PopupClosed(ctx));
        IM_CHECK_STR_EQ(g_compact.Value.c_str(), "2026-11-20");
    };

    t = IM_REGISTER_TEST(engine, "DatePicker", "Compact_TypedDateCommitsOnLeaving");
    t->GuiFunc = DrawCompactHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetCompact(kSeedDate, false);
        ctx->Yield(2);
        const std::size_t routed = RoutedFieldsWithKeyboardElsewhere(ctx);
        IM_CHECK(FocusCompactField(ctx, "##DP/##FriendlyDate"));
        ctx->Yield(2);
        IM_CHECK_EQ(g_dictationRouter.RegisteredCountForTest(), routed); // its text is on the stack: never routed
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("2026-11-25");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_compact.Value.c_str(), kSeedDate);
        ctx->MouseMove("Elsewhere##date_picker");
        ctx->MouseClick(0);
        ctx->Yield(3);
        IM_CHECK_STR_EQ(g_compact.Value.c_str(), "2026-11-25");
        IM_CHECK_EQ(g_compact.Changes, 1);
    };

    t = IM_REGISTER_TEST(engine, "DatePicker", "Compact_TimeColumnTypeClearSlot");
    t->GuiFunc = DrawCompactHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        ResetCompact(kSeedDateTime, true);
        ctx->Yield(2);
        const std::size_t routed = RoutedFieldsWithKeyboardElsewhere(ctx);
        IM_CHECK(FocusCompactField(ctx, "##DP/##FriendlyTime"));
        ctx->Yield(2);
        IM_CHECK_EQ(g_dictationRouter.RegisteredCountForTest(), routed); // its text is on the stack: never routed
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("3:15 PM");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_STR_EQ(g_compact.Value.c_str(), "2026-11-16T15:15:00.000+0000");
        IM_CHECK(g_compact.Changes >= 1);

        ctx->ItemClick("##DP/✖");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_compact.Value.c_str(), "2026-11-16T00:00:00.000+0000");

        ctx->ItemClick("##DP/▼"); // the slots open from their button, not from a click in the field
        IM_CHECK(RefTopPopup(ctx));
        ctx->ItemClick("1:30 PM");
        IM_CHECK(PopupClosed(ctx));
        IM_CHECK_STR_EQ(g_compact.Value.c_str(), "2026-11-16T13:30:00.000+0000");
    };
}

// -----------------------------------------------------------------------------------------------------------
// The full picker the bulk edit embeds
// -----------------------------------------------------------------------------------------------------------

using TrackerDateTimeFieldEditor::FullPickerOutcome;

const char* const kUntouched = "<untouched>";

struct FullFixture {
    std::string Seed;
    bool IsDateTime = false;
    bool Restart = true;
    int Outcomes = 0; // frames that reported something other than None
    FullPickerOutcome Last = FullPickerOutcome::None;
    std::string Value;
};
FullFixture g_full;
const char* const kFullWindow = "SmatchetTest::DatePickerFull";

void DrawFullHarness(ImGuiTestContext*) {
    ImGui::SetNextWindowSize(ImVec2(360, 480), ImGuiCond_Appearing);
    if (ImGui::Begin(kFullWindow, nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings) &&
        !g_full.Seed.empty()) {
        std::string picked = kUntouched;
        const FullPickerOutcome outcome = TrackerDateTimeFieldEditor::DrawFullDateTimePicker(
            g_full.Seed, g_full.IsDateTime, g_full.Restart, picked, true);
        g_full.Restart = false;
        if (outcome != FullPickerOutcome::None) {
            ++g_full.Outcomes;
            g_full.Last = outcome;
            g_full.Value = picked;
        }
    }
    ImGui::End();
}

void OpenFull(ImGuiTestContext* ctx, const char* seed, bool isDateTime) {
    g_full = FullFixture{};
    g_full.Seed = seed;
    g_full.IsDateTime = isDateTime;
    ctx->Yield(3);
    ctx->SetRef(kFullWindow);
}

void RegisterFullPickerTests(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "DatePicker", "Full_ApplyClearCancelAndKeys");
    t->GuiFunc = DrawFullHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        OpenFull(ctx, kSeedDate, false);
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->Yield(2);
        IM_CHECK_EQ(g_full.Outcomes, 0);
        ctx->ItemClick("Apply");
        IM_CHECK_EQ(g_full.Outcomes, 1);
        IM_CHECK(g_full.Last == FullPickerOutcome::Apply);
        IM_CHECK_STR_EQ(g_full.Value.c_str(), "2026-11-20");

        OpenFull(ctx, kSeedDate, false);
        const std::string tomorrow = LocalDatePlus(1);
        ctx->ItemClick(QuickPickRef(1, "calendar.tomorrow", "Tomorrow").c_str());
        ctx->Yield(2);
        IM_CHECK_EQ(g_full.Outcomes, 0);
        ctx->ItemClick("Apply");
        IM_CHECK(IsDatePlus(g_full.Value, tomorrow, 1));

        OpenFull(ctx, kSeedDate, false);
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_full.Last == FullPickerOutcome::Apply);
        IM_CHECK_STR_EQ(g_full.Value.c_str(), "2026-11-20");

        OpenFull(ctx, kSeedDate, false);
        ctx->ItemClick("Clear");
        IM_CHECK(g_full.Last == FullPickerOutcome::Clear);
        IM_CHECK_STR_EQ(g_full.Value.c_str(), "");

        OpenFull(ctx, kSeedDate, false);
        ctx->ItemClick("Cancel");
        IM_CHECK(g_full.Last == FullPickerOutcome::Cancel);
        IM_CHECK_STR_EQ(g_full.Value.c_str(), kUntouched);
    };

    t = IM_REGISTER_TEST(engine, "DatePicker", "Full_TimeFooterAndRawIso");
    t->GuiFunc = DrawFullHarness;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        OpenFull(ctx, kSeedDateTime, true);
        TypeTime(ctx, "2:45 pm");
        ctx->ItemClick("Apply");
        IM_CHECK(g_full.Last == FullPickerOutcome::Apply);
        IM_CHECK_STR_EQ(g_full.Value.c_str(), "2026-11-16T14:45:00.000+0000");

        // The full picker starts on the seed's instant in UTC, as its footer labels the time.
        OpenFull(ctx, kSeedOffset, true);
        ctx->ItemClick("Apply");
        IM_CHECK_STR_EQ(g_full.Value.c_str(), "2026-11-16T07:30:00.000Z");

        OpenFull(ctx, kSeedDateTime, true);
        ctx->ItemClick(NovemberDay(20).c_str());
        ctx->ItemClick("Raw ISO…");
        ctx->Yield(2);
        ctx->ItemInputValue("##rawiso", "2026-12-24T08:00:00.000+0000");
        ctx->Yield(2);
        IM_CHECK(g_full.Last == FullPickerOutcome::Apply);
        IM_CHECK_STR_EQ(g_full.Value.c_str(), "2026-12-24T08:00:00.000+0000");
    };
}

} // namespace

extern "C" void SmatchetRegisterDatePickerTests(ImGuiTestEngine* engine) {
    RegisterGridTests(engine);
    RegisterGridTimeBoxTests(engine);
    RegisterGridRefreshTests(engine);
    RegisterCompactTests(engine);
    RegisterFullPickerTests(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
