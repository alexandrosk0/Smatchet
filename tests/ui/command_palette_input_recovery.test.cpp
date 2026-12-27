// command_palette_input_recovery.test.cpp — bucket-E coverage for three command
// palette input behaviours (docs/audits/INPUT_UX_AUDIT.md #14, #15, #16):
//
//   #14  A failed run keeps the palette (and its argument form, when one is up) open,
//        with the typed values intact, the failure message on screen and the caret
//        back in the field, so the input can be corrected and re-run. The palette
//        closes only on success.
//   #15  The list scrolls to the selected row only when the selection moves, so the
//        mouse wheel is not snapped back to that row on the next frame.
//   #16  Editing the query moves the highlight back to the best match (row 0)
//        instead of leaving it at a stale index in the re-ranked list.
//   #17  The argument form replaces the search box, offers a fixed set of values as a
//        combo, and Esc goes back to the list (Esc in an open combo closes the combo only).
//   #18  A click outside the palette closes it, but not while a popup is up or argument
//        values are typed.
//   #19  Up/Down wrap at the ends; PageUp/PageDown and Ctrl+Home/Ctrl+End move the
//        highlight while the caret stays in the search box.
//   #21  A query that matches nothing says so and, under a category scope, offers to
//        search all commands.
//   #22  Enter on a destructive command without Shift says why it did not run.
//   #25  With no query, the recently run commands are counted apart from the rest (the
//        list labels them "Recent" and "All commands").
//
// Same replica harness as command_palette_deferred_dispatch.test.cpp: a TU-owned
// CommandPaletteUi drawn every frame against the live AppController's registry,
// which runs the production Draw / drainPendingDispatch / drawCommandList code.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/CommandPaletteUi.h"
#include "Commands/CommandRegistry.h"
#include "SmatchetLocalization.h"
#include "Ui/SmatchetToast.h"

#include "imgui.h"
#include "imgui_internal.h" // ImGuiContext::Windows, ImGuiWindow::Scroll
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp> // Command.h is json_fwd; this TU reads and builds nlohmann::json

// Defined in Source/Core/src/Commands/Scenarios/UiTestScenario.cpp.
AppController* SmatchetActiveUiTestAppController();

namespace {

const char* kFailCmd = "buckete.palette.zqxfail_probe";
const char* kFailMessage = "zqxfail rejected the value";

int g_runCount = 0;
std::string g_lastValue;

// One required string argument; only the value "good" succeeds.
void EnsureFailCommand(AppController& app) {
    using smatchet::cmd::Command;
    smatchet::cmd::CommandRegistry& reg = app.Commands();
    if (reg.HasExact(kFailCmd)) {
        return;
    }
    Command c;
    c.Name = kFailCmd;
    c.Category = "buckete";
    c.Summary = "Synthetic failing-dispatch probe (zqxfail)";
    smatchet::cmd::ParamSpec p;
    p.Name = "value";
    p.Required = true;
    p.Description = "Only the value good succeeds.";
    c.Params.push_back(std::move(p));
    c.Handler = [](const nlohmann::json& args, const smatchet::cmd::CommandContext&) {
        ++g_runCount;
        g_lastValue = args.value("value", std::string());
        if (g_lastValue != "good") {
            return smatchet::cmd::CommandResult::Failure(smatchet::cmd::ErrorCode::ValidationError, kFailMessage);
        }
        return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
    };
    reg.Register(std::move(c));
}

const char* kAlwaysFailCmd = "buckete.palette.zqwnoarg_probe";
int g_alwaysFailRuns = 0;

// No arguments; always fails.
void EnsureAlwaysFailCommand(AppController& app) {
    using smatchet::cmd::Command;
    smatchet::cmd::CommandRegistry& reg = app.Commands();
    if (reg.HasExact(kAlwaysFailCmd)) {
        return;
    }
    Command c;
    c.Name = kAlwaysFailCmd;
    c.Category = "buckete";
    c.Summary = "Synthetic always-failing probe (zqwnoarg)";
    c.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
        ++g_alwaysFailRuns;
        return smatchet::cmd::CommandResult::Failure(smatchet::cmd::ErrorCode::HandlerError, kFailMessage);
    };
    reg.Register(std::move(c));
}

const char* kDestructiveCmd = "buckete.palette.zqvdestroy_probe";
int g_destructiveRuns = 0;

// No arguments, destructive: runs only with Shift.
void EnsureDestructiveCommand(AppController& app) {
    smatchet::cmd::CommandRegistry& reg = app.Commands();
    if (reg.HasExact(kDestructiveCmd)) {
        return;
    }
    smatchet::cmd::Command c;
    c.Name = kDestructiveCmd;
    c.Category = "buckete";
    c.Summary = "Synthetic destructive probe (zqvdestroy)";
    c.Destructive = true;
    c.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
        ++g_destructiveRuns;
        return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
    };
    reg.Register(std::move(c));
}

const char* kChoiceCmd = "buckete.palette.zqcchoice_probe";
int g_choiceRuns = 0;
std::string g_choiceMode;

// A required enum argument and a required free-text one.
void EnsureChoiceCommand(AppController& app) {
    smatchet::cmd::CommandRegistry& reg = app.Commands();
    if (reg.HasExact(kChoiceCmd)) {
        return;
    }
    smatchet::cmd::Command c;
    c.Name = kChoiceCmd;
    c.Category = "buckete";
    c.Summary = "Synthetic argument-form probe (zqcchoice)";
    smatchet::cmd::ParamSpec mode;
    mode.Name = "mode";
    mode.Required = true;
    mode.Enum = {"alpha", "beta"};
    c.Params.push_back(std::move(mode));
    smatchet::cmd::ParamSpec note;
    note.Name = "note";
    note.Required = true;
    note.Description = "Any text";
    c.Params.push_back(std::move(note));
    c.Handler = [](const nlohmann::json& args, const smatchet::cmd::CommandContext&) {
        ++g_choiceRuns;
        g_choiceMode = args.value("mode", std::string());
        return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
    };
    reg.Register(std::move(c));
}

struct RecoveryState {
    smatchet::cmd::CommandPaletteUi palette;
    AppController* app = nullptr;
    bool drawClickTarget = false;     // a window beside the palette to click on (#18)
    bool targetDrivesPalette = false; // the target stands in for the menu-bar command box
};

const char* kClickTarget = "PaletteOutsideClickTarget";

RecoveryState g_recovery;

void DrawHarness(ImGuiTestContext* ctx) {
    auto* s = static_cast<RecoveryState*>(ctx->Test->UserData);
    if (s->app == nullptr) {
        return;
    }
    s->palette.Draw(*s->app);
    if (s->drawClickTarget) {
        // Drawn after the palette, as the menu bar is. Bottom-left of the work area, clear of the centred palette and
        // of the menu bar.
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 8.0f, vp->WorkPos.y + vp->WorkSize.y - 70.0f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(120.0f, 60.0f), ImGuiCond_Always);
        ImGui::Begin(kClickTarget, nullptr, ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextUnformatted("click target");
        // What the menu-bar command box does, in the same order: drawn after the palette, read past the
        // palette's active search box.
        if (s->targetDrivesPalette && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
            s->palette.KeepOpenOnClick();
        }
        ImGui::End();
    }
}

// A real left click in the middle of the click-target window, outside the palette.
void ClickOutsidePalette(ImGuiTestContext* ctx) {
    const ImGuiWindow* target = ImGui::FindWindowByName(kClickTarget);
    IM_CHECK(target != nullptr);
    // The target's text line, where the hover check reads its item.
    ctx->MouseMoveToPos(ImVec2(target->DC.CursorStartPos.x + 10.0f, target->DC.CursorStartPos.y + 4.0f));
    ctx->MouseClick(ImGuiMouseButton_Left);
}

// The palette's scrolling list is a child window named "##cmdpalette/##cmdlist_<id>". The parent
// is part of the match, so no other window's "##cmdlist" child is taken for it.
ImGuiWindow* FindPaletteListWindow() {
    static const char kPrefix[] = "##cmdpalette/##cmdlist";
    const ImGuiContext& g = *GImGui;
    for (int i = 0; i < g.Windows.Size; ++i) {
        ImGuiWindow* w = g.Windows[i];
        if (w != nullptr && w->Name != nullptr && std::strncmp(w->Name, kPrefix, sizeof(kPrefix) - 1) == 0) {
            return w;
        }
    }
    return nullptr;
}

AppController* OpenPalette(ImGuiTestContext* ctx) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (app == nullptr) {
        ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
        return nullptr;
    }
    g_recovery.app = app;
    g_recovery.palette.Open();
    ctx->Yield();
    ctx->Yield();
    ctx->SetRef("##cmdpalette");
    return app;
}

void ClosePalette(ImGuiTestContext* ctx) {
    g_recovery.drawClickTarget = false;
    g_recovery.targetDrivesPalette = false;
    g_recovery.palette.Close();
    g_recovery.app = nullptr;
    ctx->Yield();
}

void RegisterFailedRunKeepsArgs(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "FailedRunKeepsPaletteAndArguments");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureFailCommand(*app);
        g_runCount = 0;
        g_lastValue.clear();
        if (OpenPalette(ctx) == nullptr) {
            return;
        }

        // Select the probe and press Enter: a required argument opens the form.
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqxfail");
        ctx->Yield();
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield();
        ctx->Yield();
        IM_CHECK(g_recovery.palette.IsArgFormOpen());
        IM_CHECK_EQ(g_runCount, 0);

        // A rejected value: ItemInputValue types it and presses Enter, which runs it.
        ctx->ItemInputValue("##arg0", "bad");
        ctx->Yield();
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_runCount, 1);
        IM_CHECK_STR_EQ(g_lastValue.c_str(), "bad");
        // The failure is shown and nothing was thrown away.
        IM_CHECK(g_recovery.palette.IsOpen());
        IM_CHECK(g_recovery.palette.IsArgFormOpen());
        IM_CHECK(g_recovery.palette.DispatchError().find(kFailMessage) != std::string::npos);
        // The caret is back in the argument field. (A key-press check alone would not
        // prove this: the form's Enter handler fires whichever widget is active.)
        IM_CHECK_EQ(GImGui->ActiveId, ctx->GetID("##arg0"));

        // Enter again without retyping re-runs with the SAME value: the buffer survived.
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield();
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_runCount, 2);
        IM_CHECK_STR_EQ(g_lastValue.c_str(), "bad");
        IM_CHECK(g_recovery.palette.IsOpen());

        // A long value reaches the command whole (INPUT_UX_AUDIT.md #1).
        const std::string longValue(600, 'x');
        ctx->ItemInputValue("##arg0", longValue.c_str());
        ctx->Yield(3);
        IM_CHECK_EQ(g_runCount, 3);
        IM_CHECK_STR_EQ(g_lastValue.c_str(), longValue.c_str());

        // Correcting the value succeeds, clears the message and closes the palette.
        ctx->ItemInputValue("##arg0", "good");
        ctx->Yield();
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_runCount, 4);
        IM_CHECK_STR_EQ(g_lastValue.c_str(), "good");
        IM_CHECK(!g_recovery.palette.IsOpen());
        IM_CHECK(g_recovery.palette.DispatchError().empty());

        // The successful run already closed the palette.
        g_recovery.app = nullptr;
        ctx->Yield();
    };
}

// A command with no arguments that fails: the list stays up, the failure is shown in
// the footer, and the caret returns to the query so the next keystroke refines it.
void RegisterFailedRunWithoutArgsKeepsPalette(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "FailedRunWithoutArgumentsKeepsPalette");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureAlwaysFailCommand(*app);
        g_alwaysFailRuns = 0;
        if (OpenPalette(ctx) == nullptr) {
            return;
        }

        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqwnoarg");
        ctx->Yield();
        ctx->Yield();
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield();
        ctx->Yield();
        ctx->Yield();

        IM_CHECK_EQ(g_alwaysFailRuns, 1);
        IM_CHECK(g_recovery.palette.IsOpen());
        IM_CHECK(!g_recovery.palette.IsArgFormOpen());
        IM_CHECK(g_recovery.palette.DispatchError().find(kFailMessage) != std::string::npos);
        // Enter deactivated the query input; the failure path re-activated it.
        IM_CHECK_EQ(GImGui->ActiveId, ctx->GetID("##cmdq"));
        IM_CHECK_STR_EQ(g_recovery.palette.FilterText(), "zqwnoarg");

        // The next edit drops the message: it described the previous attempt.
        ctx->KeyChars("x");
        ctx->Yield();
        ctx->Yield();
        IM_CHECK(g_recovery.palette.DispatchError().empty());
        IM_CHECK_EQ(g_alwaysFailRuns, 1);

        ClosePalette(ctx);
    };
}

void RegisterQueryEditResetsSelection(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "QueryEditResetsSelectionToBestMatch");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), 0);

        // The unfiltered list holds every registered command, so three steps down fit.
        ctx->KeyPress(ImGuiKey_DownArrow, 3);
        ctx->Yield();
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), 3);
        // The arrows moved the highlight, not the focus: the query input is still active.
        IM_CHECK_EQ(GImGui->ActiveId, ctx->GetID("##cmdq"));

        // Typing re-ranks the list; the highlight returns to the best match.
        ctx->KeyChars("a");
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), 0);

        ClosePalette(ctx);
    };
}

void RegisterWheelScrollNotSnappedBack(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "WheelScrollIsNotSnappedBackToSelection");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ImGuiWindow* list = FindPaletteListWindow();
        IM_CHECK(list != nullptr);
        // The unfiltered registry is far longer than the list is tall.
        IM_CHECK(list->ScrollMax.y > 0.0f);
        IM_CHECK_EQ(list->Scroll.y, 0.0f);

        // Wheel down over the list, then let several frames pass. Scrolling to the
        // selected row (still row 0) every frame would put the list back at the top.
        ctx->MouseMoveToPos(list->Rect().GetCenter());
        ctx->MouseWheelY(-3.0f);
        ctx->Yield();
        ctx->Yield();
        ctx->Yield();
        ctx->Yield();
        IM_CHECK(list->Scroll.y > 0.0f);
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), 0);

        // Moving the selection by keyboard still brings it into view: one step down
        // from row 0 scrolls the wheel-displaced list back to the top.
        ctx->ItemInput("##cmdq");
        ctx->KeyPress(ImGuiKey_DownArrow);
        ctx->Yield();
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), 1);
        IM_CHECK_EQ(list->Scroll.y, 0.0f);

        ClosePalette(ctx);
    };
}

// #19: the list keys move the highlight while the caret stays in the query.
void RegisterListKeysWrapPageAndJump(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "ListKeysWrapPageAndJump");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        const int last = g_recovery.palette.FilteredCount() - 1;
        IM_CHECK_GT(last, 20); // the unfiltered registry is many pages long

        ctx->KeyPress(ImGuiKey_UpArrow); // at the top: wraps to the bottom
        ctx->Yield();
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), last);
        ctx->KeyPress(ImGuiKey_DownArrow); // at the bottom: wraps to the top
        ctx->Yield();
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), 0);

        ctx->KeyPress(ImGuiKey_PageDown);
        ctx->Yield();
        const int page = g_recovery.palette.SelectedIndex();
        IM_CHECK_GT(page, 1);
        IM_CHECK_LT(page, last);
        ctx->KeyPress(ImGuiKey_PageUp);
        ctx->Yield();
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), 0);

        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_End);
        ctx->Yield();
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), last);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_Home);
        ctx->Yield();
        IM_CHECK_EQ(g_recovery.palette.SelectedIndex(), 0);

        // None of that took the caret out of the query.
        IM_CHECK_EQ(GImGui->ActiveId, ctx->GetID("##cmdq"));
        ClosePalette(ctx);
    };
}

// #21: no match is said in words; under a scope, one click searches everything.
void RegisterNoMatchOffersAllCommands(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "NoMatchSaysSoAndOffersAllCommands");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureFailCommand(*app);
        EnsureAlwaysFailCommand(*app);
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        // Scoped to the zqxfail probe, a query for the other probe matches nothing.
        g_recovery.palette.SetCategoryPrefix(kFailCmd, "Probe");
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqwnoarg");
        ctx->Yield(3);
        IM_CHECK_EQ(g_recovery.palette.FilteredCount(), 0);
        const char* showAll = SmatchetLocalization::T("cmdpalette.show_all", "Search all commands");
        const std::string ref = std::string("**/") + showAll;
        IM_CHECK(ctx->ItemExists(ref.c_str()));
        // Enter on nothing runs nothing and says nothing went wrong.
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(2);
        IM_CHECK(g_recovery.palette.IsOpen());
        IM_CHECK(g_recovery.palette.DispatchError().empty());

        ctx->ItemClick(ref.c_str());
        ctx->Yield(3);
        IM_CHECK_GE(g_recovery.palette.FilteredCount(), 1);
        IM_CHECK_STR_EQ(g_recovery.palette.FilteredName(0), kAlwaysFailCmd);
        IM_CHECK_STR_EQ(g_recovery.palette.FilterText(), "zqwnoarg");
        IM_CHECK_EQ(GImGui->ActiveId, ctx->GetID("##cmdq"));
        IM_CHECK(!ctx->ItemExists(ref.c_str()));
        ClosePalette(ctx);
    };
}

// #22: a plain Enter on a destructive command explains itself; Shift+Enter runs it.
void RegisterDestructiveEnterSaysWhy(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "DestructiveEnterWithoutShiftSaysWhy");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureDestructiveCommand(*app);
        g_destructiveRuns = 0;
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqvdestroy");
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_recovery.palette.FilteredName(0), kDestructiveCmd);

        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ(g_destructiveRuns, 0);
        IM_CHECK(g_recovery.palette.IsOpen());
        IM_CHECK_STR_EQ(g_recovery.palette.DispatchError().c_str(),
                        SmatchetLocalization::T("cmdpalette.destructive_blocked",
                                                "This command is destructive: press Shift+Enter, or Shift+click "
                                                "it, to run it."));

        ctx->KeyPress(ImGuiMod_Shift | ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ(g_destructiveRuns, 1);
        IM_CHECK(!g_recovery.palette.IsOpen());
        g_recovery.app = nullptr;
        ctx->Yield();
    };
}

// #25: with no query the recents lead the list and are counted apart; a query ranks everything together.
void RegisterRecentsCountedApart(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "RecentsAreCountedApartWithNoQuery");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureAlwaysFailCommand(*app);
        app->Commands().RecordRecent(kAlwaysFailCmd);
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        const int recent = g_recovery.palette.RecentCount();
        IM_CHECK_GE(recent, 1);
        IM_CHECK_LT(recent, g_recovery.palette.FilteredCount());
        IM_CHECK_STR_EQ(g_recovery.palette.FilteredName(0), kAlwaysFailCmd); // the latest run leads

        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqwnoarg");
        ctx->Yield(2);
        IM_CHECK_EQ(g_recovery.palette.RecentCount(), 0);
        ClosePalette(ctx);
    };
}

// #17: the form replaces the query, a fixed set of values is a combo, Esc steps back to the list.
void RegisterArgFormChoicesAndBack(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "ArgFormOffersChoicesAndEscGoesBack");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureChoiceCommand(*app);
        g_choiceRuns = 0;
        g_choiceMode.clear();
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqcchoice");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsArgFormOpen());
        IM_CHECK(!ctx->ItemExists("##cmdq"));             // the search box gives way to the form
        IM_CHECK_EQ(GImGui->NavId, ctx->GetID("##arg0")); // the keyboard is on the first argument

        // With the choice still unmade, Enter in the note runs nothing.
        ctx->ItemInputValue("##arg1", "hello");
        ctx->Yield(3);
        IM_CHECK_EQ(g_choiceRuns, 0);
        IM_CHECK(g_recovery.palette.IsArgFormOpen());

        // Esc in the open combo closes the combo, not the form.
        ctx->ItemClick("##arg0");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsArgFormOpen());

        // Esc in the form goes back to the list with the query intact.
        ctx->KeyPress(ImGuiKey_Escape);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsOpen());
        IM_CHECK(!g_recovery.palette.IsArgFormOpen());
        IM_CHECK_STR_EQ(g_recovery.palette.FilterText(), "zqcchoice");
        IM_CHECK_EQ(GImGui->ActiveId, ctx->GetID("##cmdq"));

        // Back in and fill both, then Enter with the keyboard on Back: that presses Back, it does not run.
        const char* backLabel = SmatchetLocalization::T("cmdpalette.back", "Back");
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsArgFormOpen());
        ctx->ComboClick("##arg0/beta");
        ctx->Yield(2);
        ctx->ItemInput("##arg1");
        ctx->KeyChars("hello");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Tab, 2); // from the note, past Run, onto Back
        ctx->Yield(2);
        IM_CHECK_EQ(GImGui->NavId, ctx->GetID(backLabel));
        IM_CHECK_EQ(GImGui->ActiveId, static_cast<ImGuiID>(0));
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ(g_choiceRuns, 0);
        IM_CHECK(g_recovery.palette.IsOpen());
        IM_CHECK(!g_recovery.palette.IsArgFormOpen());

        // Back in again, pick from the combo, type the note, run.
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsArgFormOpen());
        ctx->ComboClick("##arg0/beta");
        ctx->Yield(2);
        ctx->ItemInputValue("##arg1", "hello");
        ctx->Yield(3);
        IM_CHECK_EQ(g_choiceRuns, 1);
        IM_CHECK_STR_EQ(g_choiceMode.c_str(), "beta");
        IM_CHECK(!g_recovery.palette.IsOpen());
        g_recovery.app = nullptr;
        ctx->Yield();
    };
}

// #18: a click outside closes the palette, unless it closes a popup first or would lose typed arguments.
void RegisterOutsideClickCloses(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "OutsideClickClosesUnlessPopupOrTypedArgs");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureFailCommand(*app);
        EnsureAlwaysFailCommand(*app);
        g_alwaysFailRuns = 0;
        g_recovery.drawClickTarget = true;

        // A row's context menu is up: the first outside click closes the menu only.
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqwnoarg");
        ctx->Yield(2);
        ImGuiWindow* list = FindPaletteListWindow();
        IM_CHECK(list != nullptr);
        ctx->MouseMoveToPos(ImVec2(list->InnerRect.Min.x + 20.0f, list->InnerRect.Min.y + 4.0f));
        ctx->MouseClick(ImGuiMouseButton_Right);
        ctx->Yield(2);
        IM_CHECK(ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
        ClickOutsidePalette(ctx);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsOpen());
        // The next one closes the palette, running nothing.
        ClickOutsidePalette(ctx);
        ctx->Yield(3);
        IM_CHECK(!g_recovery.palette.IsOpen());
        IM_CHECK_EQ(g_alwaysFailRuns, 0);

        // A click on a control that drives the palette does not dismiss it.
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        // Limit: the engine's ItemInput activation does not block hover the way the palette's own
        // SetKeyboardFocusHere activation can, so this step cannot tell a plain IsItemHovered() from the
        // AllowWhenBlockedByActiveItem one the menu box uses; it covers the keep-open path itself.
        g_recovery.targetDrivesPalette = true;
        ctx->ItemInput("##cmdq"); // the palette holds the active item, as it does when opened
        ctx->Yield();
        IM_CHECK_EQ(GImGui->ActiveId, ctx->GetID("##cmdq"));
        ClickOutsidePalette(ctx);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsOpen());
        g_recovery.targetDrivesPalette = false;

        // Typed argument values hold the palette open.
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqxfail");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsArgFormOpen());
        ctx->ItemInput("##arg0");
        ctx->KeyChars("typed");
        ctx->Yield(2);
        ClickOutsidePalette(ctx);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsOpen());
        IM_CHECK(g_recovery.palette.IsArgFormOpen());
        ClosePalette(ctx);
    };
}

// #3107: the argument field holds any length; a fixed 255-byte buffer cut a pasted comment silently.
void RegisterLongArgumentIsNotCut(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "LongArgumentIsNotCut");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureFailCommand(*app);
        g_runCount = 0;
        g_lastValue.clear();
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqxfail");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsArgFormOpen());
        const std::string longText(700, 'x');
        ImGui::SetClipboardText(longText.c_str());
        ctx->ItemInput("##arg0");
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_V);
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ(g_runCount, 1);
        IM_CHECK_EQ(g_lastValue.size(), longText.size());
        ClosePalette(ctx);
    };
}

const char* kSoftFailCmd = "buckete.palette.zqysoft_probe";
const char* kAnswerCmd = "buckete.palette.zqyanswer_probe";

// #3109: a Success that reports a failure in its data is shown as one, not closed over.
void RegisterReportedFailureKeepsPalette(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "FailureReportedInTheResultIsShown");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        if (!app->Commands().HasExact(kSoftFailCmd)) {
            smatchet::cmd::Command c;
            c.Name = kSoftFailCmd;
            c.Category = "buckete";
            c.Summary = "Synthetic probe whose result reports a failure (zqysoft)";
            c.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
                return smatchet::cmd::CommandResult::Success({{"ok", false}, {"error", kFailMessage}});
            };
            app->Commands().Register(std::move(c));
        }
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqysoft");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(g_recovery.palette.IsOpen());
        IM_CHECK(g_recovery.palette.DispatchError().find(kFailMessage) != std::string::npos);
        ClosePalette(ctx);
    };
}

// #3109: a command whose result is an answer shows it, because the palette closes.
void RegisterAnswerIsShown(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "AnswerIsShownAsAToast");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        if (!app->Commands().HasExact(kAnswerCmd)) {
            smatchet::cmd::Command c;
            c.Name = kAnswerCmd;
            c.Category = "buckete";
            c.Summary = "Synthetic probe whose result is an answer (zqyanswer)";
            c.ResultIsAnswer = true;
            c.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
                return smatchet::cmd::CommandResult::Success({{"probe", "zqyanswered"}});
            };
            app->Commands().Register(std::move(c));
        }
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqyanswer");
        ctx->Yield(2);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK(!g_recovery.palette.IsOpen());
        const std::vector<ToastHistoryEntry>& history = SmatchetToastManager::Instance().History();
        IM_CHECK(std::any_of(history.begin(), history.end(), [](const ToastHistoryEntry& e) {
            return e.Message.find("zqyanswered") != std::string::npos;
        }));
        ClosePalette(ctx);
    };
}

// #3111: a blocked click on a destructive row leaves the keyboard with the search box, and Enter runs one command.
void RegisterOneEnterRunsOneCommand(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "EnterAfterABlockedClickRunsOneCommand");
    t->UserData = &g_recovery;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureDestructiveCommand(*app);
        EnsureAlwaysFailCommand(*app);
        g_destructiveRuns = 0;
        g_alwaysFailRuns = 0;
        if (OpenPalette(ctx) == nullptr) {
            return;
        }
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("buckete.palette");
        ctx->Yield(3);
        ImGuiWindow* list = FindPaletteListWindow();
        IM_CHECK(list != nullptr);
        ctx->ItemClick(ImHashStr((std::string("###row_") + kDestructiveCmd).c_str(), 0, list->ID));
        ctx->Yield(3);
        IM_CHECK_EQ(g_destructiveRuns, 0);
        IM_CHECK(!g_recovery.palette.DispatchError().empty());
        IM_CHECK_EQ(GImGui->ActiveId, ctx->GetID("##cmdq"));

        ctx->KeyDown(ImGuiMod_Shift);
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->KeyUp(ImGuiMod_Shift);
        ctx->Yield(3);
        IM_CHECK_EQ(g_destructiveRuns + g_alwaysFailRuns, 1);
        ClosePalette(ctx);
    };
}

} // namespace

extern "C" void SmatchetRegisterCommandPaletteInputRecoveryTests(ImGuiTestEngine* engine) {
    RegisterFailedRunKeepsArgs(engine);
    RegisterFailedRunWithoutArgsKeepsPalette(engine);
    RegisterQueryEditResetsSelection(engine);
    RegisterWheelScrollNotSnappedBack(engine);
    RegisterListKeysWrapPageAndJump(engine);
    RegisterNoMatchOffersAllCommands(engine);
    RegisterDestructiveEnterSaysWhy(engine);
    RegisterRecentsCountedApart(engine);
    RegisterArgFormChoicesAndBack(engine);
    RegisterOutsideClickCloses(engine);
    RegisterLongArgumentIsNotCut(engine);
    RegisterReportedFailureKeepsPalette(engine);
    RegisterAnswerIsShown(engine);
    RegisterOneEnterRunsOneCommand(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
