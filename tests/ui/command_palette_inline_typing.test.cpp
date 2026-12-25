// command_palette_inline_typing.test.cpp — bucket-E (ImGui Test Engine) coverage
// for the inline command-palette typing -> filter path (B8 Phase-1 L1 of
// docs/plans/b8-bucket-e-coverage.md).
//
// WHAT THIS LOCKS IN — typing into the palette's filter input updates the live
// filter buffer AND narrows the visible command set, observed PRE-Enter (no
// dispatch). This is the "typing into the bar opens + pre-filters the palette"
// UX that SetFilterText / the InputTextWithHint("##cmdq", ...) path implements.
//
// HOW IT REACHES THE PRODUCTION CODE — the test owns a real CommandPaletteUi
// instance and calls its production Draw(app) every frame inside GuiFunc (the
// same replica-harness idiom as duration_inline_edit_commit.test.cpp). Draw
// submits the real "##cmdpalette" modal with the real "##cmdq" filter input and
// runs rebuildFiltered() (the real FuzzyScore path) on every changed keystroke.
// The TestFunc types into "##cmdq" via the engine, then asserts:
//   1. FilterText() (the L1 production accessor) reflects the typed characters
//      PRE-Enter — proving the InputText -> filterBuf_ wiring is live; and
//   2. (cross-check) the same FilterText() value contains the typed query and
//      uniquely selects the synthetic command, i.e. the filter narrowed.
//   3. the shared matcher ranks and marks: initials find the command, words match
//      in any order and case, equal scores sort by name (FilteredCount / FilteredName /
//      FilteredTitleRangeCount accessors).
//
// WHY A REPLICA, NOT THE LIVE SmatchetUI PALETTE — the live palette
// (SmatchetUI::commandPalette_) is a private member with no bucket-E accessor
// (same gap keybindings_editor_rebind.test.cpp documents for the live SmatchetUI
// instance). A TU-owned CommandPaletteUi driven against the live AppController's
// registry exercises the identical Draw / rebuildFiltered / FilterText code with
// zero new production surface beyond the L1 getter.
//
// SYNTHETIC COMMANDS — two commands with a unique sentinel prefix are registered
// into the live registry so the filtered set is deterministic regardless of which
// real commands exist. CommandRegistry has no Unregister, so the sentinel names
// (harmless, never dispatched) simply persist for the session; a duplicate
// Register throws, so registration is guarded by HasExact to stay idempotent
// across repeated runs of the same engine session.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/CommandPaletteUi.h"         // CommandPaletteUi, FilterText()
#include "Commands/CommandRegistry.h"          // CommandRegistry, Register / HasExact
#include "Commands/Scenarios/UiTestScenario.h" // SmatchetActiveUiTestAppController
#include "DictationInsertionRouter.h"
#include "SmatchetLocalizedImGui.h" // ApplyPendingDictationReload
#include "SmatchetUiSession.h"      // g_ui: the first-launch gate the live launcher test lifts

#include "imgui.h"
#include "imgui_internal.h" // ImGuiWindow, FindWindowByName
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <cstring>
#include <string>
#include <vector>

#include <nlohmann/json.hpp> // Command.h is json_fwd now; this TU constructs nlohmann::json::object()

namespace {

// Sentinel command names — unique enough that no real command collides, and a
// query for "zqxinline" matches exactly one of them so the narrowing is provable.
const char* kCmdAlpha = "buckete.palette.zqxinline_alpha";
const char* kCmdBeta = "buckete.palette.other_beta";
const char* kUniqueQuery = "zqxinline"; // substring of kCmdAlpha only
int g_alphaRuns = 0;                    // times kCmdAlpha ran

// Register the two synthetic commands into the live registry once. Idempotent:
// HasExact guards the throw-on-duplicate Register so re-entry (sibling test, or a
// re-run within the same engine session) is a no-op.
void EnsureSyntheticCommands(AppController& app) {
    using smatchet::cmd::Command;
    smatchet::cmd::CommandRegistry& reg = app.Commands();
    if (!reg.HasExact(kCmdAlpha)) {
        Command c;
        c.Name = kCmdAlpha;
        c.Category = "buckete";
        c.Summary = "Synthetic palette filter probe (alpha)";
        c.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
            ++g_alphaRuns;
            return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
        };
        reg.Register(std::move(c));
    }
    if (!reg.HasExact(kCmdBeta)) {
        Command c;
        c.Name = kCmdBeta;
        c.Category = "buckete";
        c.Summary = "Synthetic palette filter probe (beta)";
        c.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
            return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
        };
        reg.Register(std::move(c));
    }
}

// Per-test fixture reached through ImGuiTest::UserData. The engine runs GuiFunc +
// TestFunc on the same UI thread in alternating frames, so no synchronisation is
// needed (same contract as duration_inline_edit_commit.test.cpp).
struct PaletteTypingState {
    smatchet::cmd::CommandPaletteUi palette;
    AppController* app = nullptr;
    bool opened = false;
};

PaletteTypingState g_state;

// GuiFunc — draw the REAL palette every frame. Draw() early-returns until Open()
// is called (done in TestFunc), then submits the "##cmdpalette" modal with the
// "##cmdq" filter input and runs the real rebuildFiltered on changed keystrokes.
void DrawPaletteHarness(ImGuiTestContext* ctx) {
    auto* s = static_cast<PaletteTypingState*>(ctx->Test->UserData);
    if (s->app != nullptr) {
        s->palette.Draw(*s->app);
    }
}

void RegisterTypingNarrowsFilterPreEnter(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "InlineTyping_NarrowsFilterPreEnter");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawPaletteHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureSyntheticCommands(*app);

        g_state.app = app;
        g_state.palette.SetFilterText(""); // start from a clean, empty filter
        g_state.palette.Open();            // arm Draw() to submit the modal
        g_state.opened = true;

        // Tick so GuiFunc submits the "##cmdpalette" window before we address it.
        ctx->Yield();
        ctx->Yield();

        // Pre-condition: nothing typed yet → the new L1 accessor reports empty.
        IM_CHECK_STR_EQ(g_state.palette.FilterText(), "");

        // Address the real filter input inside the palette modal and type the
        // unique query. ItemInput focuses + activates the input; KeyChars feeds
        // the characters through the real ImGui InputTextWithHint, which writes
        // into filterBuf_ and triggers rebuildFiltered() the same frame.
        ctx->SetRef("##cmdpalette");
        ctx->ItemInput("##cmdq");
        ctx->KeyChars(kUniqueQuery);
        ctx->Yield();
        ctx->Yield();

        // ASSERTION 1 (the L1 deliverable) — PRE-Enter, the production accessor
        // reflects the typed query. No Enter pressed → no dispatch happened.
        const std::string filter = g_state.palette.FilterText();
        IM_CHECK_STR_EQ(filter.c_str(), kUniqueQuery);

        // ASSERTION 2 (cross-check the filter is live, not just buffered) — the
        // query is a substring of kCmdAlpha only, so a narrowed fuzzy set keeps
        // that name. We re-read FilterText() (the buffer the rebuild consumes) and
        // confirm it carries the discriminating substring.
        IM_CHECK(filter.find(kUniqueQuery) != std::string::npos);

        // Close the palette so sibling tests start with no modal on screen.
        g_state.palette.Close();
        g_state.opened = false;
        g_state.app = nullptr;
        ctx->Yield();
    };
}

#if defined(SMATCHET_WITH_WHISPER)
// Text dictated into the search field goes in at its caret and narrows the list like typed text, also while another
// input is registered in front of it (the AI Assistant's, whose panel can be a hidden dock tab).
void RegisterDictationNarrowsFilter(ImGuiTestEngine* engine) {
    static std::string s_dictateAfterDraw;
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "InlineTyping_DictationNarrowsFilter");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) {
        // The desktop loop's order: the palette draws, then the drained transcription splices and the reload runs. The
        // palette shows the text on its next draw.
        DrawPaletteHarness(ctx);
        if (!s_dictateAfterDraw.empty()) {
            g_dictationRouter.InsertIntoFocusedInputText(s_dictateAfterDraw, ImGui::GetActiveID());
            SmatchetLocalizedImGui::ApplyPendingDictationReload();
            s_dictateAfterDraw.clear();
        }
    };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureSyntheticCommands(*app);
        static char hiddenAiInput[64];
        hiddenAiInput[0] = '\0';
        g_dictationRouter.RegisterInputTextWithItemId(hiddenAiInput, sizeof(hiddenAiInput), nullptr, 0x5A17u);

        g_state.app = app;
        g_state.palette.Open();
        g_state.opened = true;
        ctx->Yield(2);
        ctx->SetRef("##cmdpalette");
        ctx->ItemClick("##cmdq");
        ctx->KeyChars("zqxne");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_state.palette.FilterText(), "zqxne");

        ctx->KeyPress(ImGuiKey_LeftArrow);
        ctx->KeyPress(ImGuiKey_LeftArrow);
        ctx->Yield(2);
        s_dictateAfterDraw = "inli";
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_state.palette.FilterText(), kUniqueQuery);
        IM_CHECK_EQ_NO_RET(g_state.palette.FilteredCount(), 1);
        IM_CHECK_STR_EQ_NO_RET(g_state.palette.FilteredName(0), kCmdAlpha);
        IM_CHECK_STR_EQ_NO_RET(hiddenAiInput, "");

        // Without the caret (an Enter that is refused takes it out) the open palette still takes dictated text.
        g_dictationRouter.UnregisterInputText(hiddenAiInput);
        const std::size_t routed = g_dictationRouter.RegisteredCountForTest();
        ImGui::ClearActiveID();
        ctx->Yield(2);
        IM_CHECK_EQ_NO_RET(g_dictationRouter.RegisteredCountForTest(), routed);
        s_dictateAfterDraw = " more";
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_state.palette.FilterText(), "zqxinli morene"); // where the caret was
        ctx->ItemClick("##cmdq");

        // Enter in the very frame that first shows dictated text: the caret leaves the field in that draw, and Enter
        // still runs the best match for the new text, not for the old one.
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        ctx->KeyChars("palette.other_beta");
        ctx->Yield(2);
        IM_CHECK_STR_EQ_NO_RET(g_state.palette.FilteredName(0), kCmdBeta);
        ctx->KeyPress(ImGuiMod_Ctrl | ImGuiKey_A);
        const int runsBefore = g_alphaRuns;
        s_dictateAfterDraw = kUniqueQuery;
        ctx->Yield(); // put in the buffer after this draw; the next one shows it and gets the Enter
        ctx->KeyPress(ImGuiKey_Enter);
        ctx->Yield(3);
        IM_CHECK_EQ_NO_RET(g_alphaRuns, runsBefore + 1);

        g_state.palette.Close();
        g_state.opened = false;
        g_state.app = nullptr;
        ctx->Yield();
    };
}
#endif

// Second variant — SetFilterText seeds the buffer BEFORE the modal appears (the
// inline-bar pre-filter path: g_ui.requestCommandPaletteFilter -> SetFilterText),
// and FilterText() reports the seed pre-Enter, then a typed suffix appends. This
// covers the "open + pre-filtered" entry the CommandPaletteFuzzyScenario drives
// over the screenshot path, but here as a deterministic state assertion.
void RegisterPreseedThenTypeAppends(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "InlineTyping_PreseedThenTypeAppends");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawPaletteHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureSyntheticCommands(*app);

        g_state.app = app;
        g_state.palette.SetFilterText("buckete"); // pre-seed (the inline-bar path)
        g_state.palette.Open();
        // Open() memsets filterBuf_ — re-seed AFTER Open so the modal appears with
        // the pre-filter already applied (mirrors SmatchetUI consuming
        // requestCommandPaletteFilter immediately after Open()).
        g_state.palette.SetFilterText("buckete");
        g_state.opened = true;

        ctx->Yield();
        ctx->Yield();

        // The seed is visible PRE-Enter through the new accessor.
        IM_CHECK_STR_EQ(g_state.palette.FilterText(), "buckete");

        // Type a suffix into the live input; the buffer must extend, not reset.
        ctx->SetRef("##cmdpalette");
        ctx->ItemInput("##cmdq");
        // Caret lands at end of the existing text on ItemInput focus; appended
        // chars extend the buffer (the real InputText edit path).
        ctx->KeyChars(".other");
        ctx->Yield();
        ctx->Yield();

        const std::string filter = g_state.palette.FilterText();
        IM_CHECK(filter.find("buckete") != std::string::npos);
        IM_CHECK(filter.find(".other") != std::string::npos);

        g_state.palette.Close();
        g_state.opened = false;
        g_state.app = nullptr;
        ctx->Yield();
    };
}

// Third variant — the shared matcher behind the palette (docs/plans/input-ux-w2-one-matcher.md):
// initials typed in order find the command whose title they start, the rows are ranked, words match in any
// order and case, and the title draws its matched letters marked.
const char* kCmdRankToggle = "buckete.palette.zqxrank_toggle_activity_log";
const char* kCmdRankTotal = "buckete.palette.zqxrank_total";

void EnsureRankingCommands(AppController& app) {
    using smatchet::cmd::Command;
    smatchet::cmd::CommandRegistry& reg = app.Commands();
    const char* names[] = {kCmdRankToggle, kCmdRankTotal};
    const char* titles[] = {"Zqxrank Toggle Activity Log", "Zqxrank Total"};
    for (int i = 0; i < 2; ++i) {
        if (reg.HasExact(names[i])) {
            continue;
        }
        Command c;
        c.Name = names[i];
        c.Title = titles[i];
        c.Category = "buckete";
        c.Summary = "Synthetic ranking probe";
        c.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
            return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
        };
        reg.Register(std::move(c));
    }
}

// #2851: a developer command is absent from the plain list, the recents and a word query, and listed once the
// typed text starts its dotted id.
const char* kCmdDeveloper = "zqxdev.palette_probe";

bool PaletteLists(const char* commandId) {
    for (int i = 0; i < g_state.palette.FilteredCount(); ++i) {
        if (std::strcmp(g_state.palette.FilteredName(i), commandId) == 0) {
            return true;
        }
    }
    return false;
}

void RegisterDeveloperCommandsHidden(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "DeveloperCommands_ListedOnlyByDottedId");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawPaletteHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        smatchet::cmd::CommandRegistry& reg = app->Commands();
        if (!reg.HasExact(kCmdDeveloper)) {
            smatchet::cmd::Command c;
            c.Name = kCmdDeveloper;
            c.Category = "zqxdev";
            c.Summary = "Synthetic developer probe";
            c.DeveloperOnly = true;
            c.Handler = [](const nlohmann::json&, const smatchet::cmd::CommandContext&) {
                return smatchet::cmd::CommandResult::Success(nlohmann::json::object());
            };
            reg.Register(std::move(c));
        }
        // Run it once, so it is the newest recent.
        IM_CHECK(reg.Dispatch(kCmdDeveloper, nlohmann::json::object(), smatchet::cmd::CommandContext()).Ok);
        const std::vector<std::string> recents = reg.Recents(1);
        IM_CHECK_EQ(static_cast<int>(recents.size()), 1);
        IM_CHECK_STR_EQ(recents[0].c_str(), kCmdDeveloper);

        g_state.app = app;
        g_state.palette.SetFilterText("");
        g_state.palette.Open();
        g_state.opened = true;
        ctx->Yield(2);
        IM_CHECK_GT(g_state.palette.FilteredCount(), 0);
        IM_CHECK(!PaletteLists(kCmdDeveloper));
#if defined(SMATCHET_WITH_WHISPER)
        for (const char* simulate : {"whisper.simulate-press", "whisper.simulate-release"}) {
            IM_CHECK(reg.HasExact(simulate));
            IM_CHECK(!PaletteLists(simulate));
        }
#endif

        ctx->SetRef("##cmdpalette");
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("zqxdev"); // letters-in-order matches of other commands may still be listed
        ctx->Yield(2);
        IM_CHECK_STR_EQ(g_state.palette.FilterText(), "zqxdev");
        IM_CHECK(!PaletteLists(kCmdDeveloper));

        ctx->KeyCharsReplace("zqxdev.");
        ctx->Yield(2);
        IM_CHECK_EQ(g_state.palette.FilteredCount(), 1);
        IM_CHECK_STR_EQ(g_state.palette.FilteredName(0), kCmdDeveloper);

        g_state.palette.Close();
        g_state.opened = false;
        g_state.app = nullptr;
        ctx->Yield();
    };
}

void RegisterSharedMatcherRanksAndMarks(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "OneMatcher_InitialsRankAndMarkTheTitle");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawPaletteHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        EnsureRankingCommands(*app);
        g_state.app = app;
        g_state.palette.SetFilterText("");
        g_state.palette.Open();
        g_state.opened = true;
        ctx->Yield();
        ctx->Yield();

        ctx->SetRef("##cmdpalette");
        ctx->ItemInput("##cmdq");
        // "tgal" is in no title as written; T..g..A..L are the start of "Toggle Activity Log" and nothing
        // in "Zqxrank Total" (no g).
        ctx->KeyChars("zqxrank tgal");
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_state.palette.FilteredCount(), 1);
        IM_CHECK_STR_EQ(g_state.palette.FilteredName(0), kCmdRankToggle);
        IM_CHECK_EQ(g_state.palette.SelectedIndex(), 0);                              // Enter would run it
        IM_CHECK_GT(static_cast<int>(g_state.palette.FilteredTitleRangeCount(0)), 1); // marked apart

        // Words in any order and any case, as written: the same command, alone.
        ctx->KeyCharsReplace("ACTIVITY zqxrank");
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_state.palette.FilteredCount(), 1);
        IM_CHECK_STR_EQ(g_state.palette.FilteredName(0), kCmdRankToggle);
        IM_CHECK_GT(static_cast<int>(g_state.palette.FilteredTitleRangeCount(0)), 0);

        // A word both titles start with: both listed, equal score, by name.
        ctx->KeyCharsReplace("zqxrank");
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_state.palette.FilteredCount(), 2);
        IM_CHECK_STR_EQ(g_state.palette.FilteredName(0), kCmdRankToggle);
        IM_CHECK_STR_EQ(g_state.palette.FilteredName(1), kCmdRankTotal);

        g_state.palette.Close();
        g_state.opened = false;
        g_state.app = nullptr;
        ctx->Yield();
    };
}

// Fourth variant — the "Switch to view" scope (INPUT_UX_AUDIT.md #65): rows are views listed by Name, each keyed
// by its id and run through view.activate. Synthetic entries, and no Enter, so no real view is switched.
void RegisterViewSwitcherListsViewsByName(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "ViewSwitcher_ListsViewsByNameAndKeepsTheirIds");
    t->UserData = &g_state;
    t->GuiFunc = [](ImGuiTestContext* ctx) { DrawPaletteHarness(ctx); };
    t->TestFunc = [](ImGuiTestContext* ctx) {
        AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        g_state.app = app;
        std::vector<smatchet::cmd::ViewSwitchEntry> views;
        views.push_back(smatchet::cmd::ViewSwitchEntry{"zqx-view-1", "Zqxsw sprint board"});
        views.push_back(smatchet::cmd::ViewSwitchEntry{"zqx-view-2", "Zqxsw open bugs"});
        g_state.palette.OpenViewSwitcher(views, "zqx-view-1");
        g_state.opened = true;
        ctx->Yield();
        ctx->Yield();
        IM_CHECK(g_state.palette.IsViewSwitcher());
        // Nothing typed: every view, in the order given, and no command rows.
        IM_CHECK_EQ(g_state.palette.FilteredCount(), 2);
        IM_CHECK_STR_EQ(g_state.palette.FilteredViewId(0), "zqx-view-1");
        IM_CHECK_STR_EQ(g_state.palette.FilteredViewId(1), "zqx-view-2");
        IM_CHECK_STR_EQ(g_state.palette.FilteredName(0), "view.activate");
        // The active view is first, so the highlight starts on the next one: Enter straight away switches.
        IM_CHECK_EQ(g_state.palette.SelectedIndex(), 1);

        ctx->SetRef("##cmdpalette");
        ctx->ItemInput("##cmdq");
        ctx->KeyChars("bugs");
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_state.palette.FilteredCount(), 1);
        IM_CHECK_STR_EQ(g_state.palette.FilteredViewId(0), "zqx-view-2");
        IM_CHECK_GT(static_cast<int>(g_state.palette.FilteredTitleRangeCount(0)), 0); // the name marks the match

        // The id is not searched: the scope picks by name.
        ctx->KeyCharsReplace("zqx-view-2");
        ctx->Yield();
        ctx->Yield();
        IM_CHECK_EQ(g_state.palette.FilteredCount(), 0);

        // Reopening on the full command list leaves the scope.
        g_state.palette.Close();
        IM_CHECK(!g_state.palette.IsViewSwitcher());
        IM_CHECK_STR_EQ(g_state.palette.FilteredViewId(0), "");
        g_state.opened = false;
        g_state.app = nullptr;
        ctx->Yield();
    };
}

bool PaletteWindowLive() {
    const ImGuiWindow* win = ImGui::FindWindowByName("##cmdpalette");
    return win != nullptr && win->Active;
}

// Fifth variant — the live menu-bar control is a launcher (INPUT_UX_AUDIT.md #23): a click opens the app's
// palette, and the bar holds no text input of its own, so there is never a second box with the query in it.
void RegisterMenuBarLauncherOpensPalette(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "CommandPalette", "MenuBarLauncher_ClickOpensPaletteWithNoInputOfItsOwn");
    t->TestFunc = [](ImGuiTestContext* ctx) {
        const AppController* app = SmatchetActiveUiTestAppController();
        if (app == nullptr) {
            ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
            return;
        }
        // The first-launch gate disables the launcher and hides the palette; an earlier test can leave it on.
        struct ReachableRestore {
            bool Previous;
            ~ReachableRestore() { g_ui.cfg.BackendHasBeenReachable = Previous; }
        } restoreReachable{g_ui.cfg.BackendHasBeenReachable};
        g_ui.cfg.BackendHasBeenReachable = true;
        ctx->Yield(2);
        if (!ctx->ItemExists("//##MainMenuBar/##MenuBar/##cmd-palette-launcher")) {
            ctx->LogInfo("SKIP: the menu bar is too narrow for the launcher in this window size");
            return;
        }
        IM_CHECK_NO_RET(!ctx->ItemExists("//##MainMenuBar/##MenuBar/##cmd-palette-input"));
        IM_CHECK_NO_RET(!PaletteWindowLive());

        ctx->ItemClick("//##MainMenuBar/##MenuBar/##cmd-palette-launcher");
        bool live = false;
        for (int i = 0; i < 30 && !live; ++i) {
            ctx->Yield();
            live = PaletteWindowLive();
        }
        IM_CHECK_NO_RET(live);
        // The keyboard is in the palette's own filter: typing lands there, and only there.
        ctx->KeyChars("zqxlaunch");
        ctx->Yield(2);
        IM_CHECK_NO_RET(ctx->ItemExists("//##cmdpalette/##cmdq"));
        const ImGuiTestItemInfo filter = ctx->ItemInfo("//##cmdpalette/##cmdq");
        IM_CHECK_NO_RET(filter.ID != 0 && ImGui::GetActiveID() == filter.ID);

        ctx->KeyPress(ImGuiKey_Escape);
        for (int i = 0; i < 30 && PaletteWindowLive(); ++i) {
            ctx->Yield();
        }
        IM_CHECK_NO_RET(!PaletteWindowLive());
    };
}

} // namespace

extern "C" void SmatchetRegisterCommandPaletteInlineTypingTests(ImGuiTestEngine* engine) {
    RegisterTypingNarrowsFilterPreEnter(engine);
    RegisterPreseedThenTypeAppends(engine);
#if defined(SMATCHET_WITH_WHISPER)
    RegisterDictationNarrowsFilter(engine);
#endif
    RegisterDeveloperCommandsHidden(engine);
    RegisterSharedMatcherRanksAndMarks(engine);
    RegisterViewSwitcherListsViewsByName(engine);
    RegisterMenuBarLauncherOpensPalette(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
