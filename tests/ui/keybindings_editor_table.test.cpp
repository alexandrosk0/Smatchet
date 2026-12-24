// keybindings_editor_table.test.cpp — bucket-E coverage for the Preferences shortcut table: what a capture, Clear and a
// combo's "x" do to the bindings, and their Undo (docs/audits/INPUT_UX_AUDIT.md #78).
//
// The page is the real DrawKeybindingsPreferencesTab, drawn into a floating replica window: ItemClick is unreliable
// inside the docked Preferences window in the headless suite. The replica has a session and a SmatchetUI of its own, so
// nothing here reaches g_ui.cfg, the dispatch cache or the profile on disk, and the table holds only the rows a test
// puts there. Chips are addressed by their label (the combo), so no two rows of one test may show the same text.

#if defined(SMATCHET_BUILD_UI_TESTS)

#include "AppController.h"
#include "Commands/CommandRegistry.h"
#include "Commands/Scenarios/UiTestScenario.h"
#include "Config/KeybindingsConfig.h"
#include "SmatchetLocalization.h"
#include "SmatchetUI.h"
#include "SmatchetUiSession.h"
#include "Ui/SmatchetHotkeyCapture.h"
#include "Ui/SmatchetToast.h"
#include "../../Source/Core/src/Ui/SmatchetPreferencesUi_detail.h"

#include "imgui.h"
#include "imgui_te_context.h"
#include "imgui_te_engine.h"

#include <nlohmann/json.hpp> // UiDrawSession's vector<json> members need the complete type

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

extern UiDrawSession g_ui;

// Ui/AnnotateAnalysisUi.cpp: the live window's annotate state. Constructing a SmatchetUI points it at the new window's
// state and destroying one nulls it.
extern AnnotateAnalysisUi::AnnotateState* s_stateInstance;

namespace {

const char* const kTableWindow = "SmatchetTest::KeybindingTable";

// Keeps the annotate state of the live window in place over the lifetime of the test's own SmatchetUI. First member of
// TableState, so it is destroyed after that window. The swap never yields, so no frame sees the other pointer; it
// assumes that no annotate worker of an earlier test is still running.
struct LiveAnnotateState {
    LiveAnnotateState() : live(s_stateInstance) {}
    ~LiveAnnotateState() { s_stateInstance = live; }
    LiveAnnotateState(const LiveAnnotateState&) = delete;
    LiveAnnotateState& operator=(const LiveAnnotateState&) = delete;
    AnnotateAnalysisUi::AnnotateState* live;
};

struct TableState {
    TableState() { s_stateInstance = annotate.live; }
    LiveAnnotateState annotate;
    UiDrawSession session;
    SmatchetUI ui;
};

// Non-null while a test runs; the GuiFunc draws nothing otherwise.
std::unique_ptr<TableState> g_table;

void DrawTable(ImGuiTestContext*) {
    AppController* app = SmatchetActiveUiTestAppController();
    if (g_table == nullptr || app == nullptr) {
        return;
    }
    g_ui.appUpdateModalOpen = false; // the update modal inhibits clicks on everything under it
    ImGui::SetNextWindowPos(ImVec2(40.0f, 60.0f), ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(ImVec2(900.0f, 560.0f), ImGuiCond_Appearing);
    if (ImGui::Begin(kTableWindow)) {
        DrawKeybindingsPreferencesTab(g_table->ui, *app, g_table->session);
    }
    ImGui::End();
}

Keybinding Row(const char* commandId, std::vector<std::string> hotkeys) {
    Keybinding b;
    b.CommandId = commandId;
    b.ArgsJson = "{}";
    b.Hotkeys = std::move(hotkeys);
    return b;
}

// Owns the table for one test. The real Preferences window stays closed: the editor's capture state is shared by every
// place that draws the page, and that window drops it on each frame its Shortcuts page is not drawn. On a first-run
// profile the main menu reopens it every frame until the setup is skipped for the session. Live toasts go
// first (one of them could cover a button) and last (an Undo must not outlive the session it edits).
struct TableScope {
    TableScope(ImGuiTestContext* ctx, std::vector<Keybinding> rows)
        : prefsBackup(g_ui.showPreferences), skippedBackup(g_ui.trackerSetupSkipped) {
        g_ui.trackerSetupSkipped = true;
        g_ui.showPreferences = false;
        for (int i = 0; i < 60 && g_ui.preferencesBuffersLoaded; ++i) {
            ctx->Yield();
        }
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetPreferencesUiDetail::ResetKeybindingsCaptureState();
        g_table = std::make_unique<TableState>();
        g_table->session.cfg.Keybindings.Bindings = std::move(rows);
        // System shortcuts, under the table, is long enough to make the replica scroll, and the engine's lookup of an
        // item that is gone leaves it at the end: the table is then not drawn and an armed capture reads no keys.
        g_table->session.prefsCollapsedSections.insert("shortcuts.system");
        g_table->session.prefsCollapsedLoaded = true;
        ctx->Yield(3);
        ctx->SetRef(kTableWindow);
    }
    ~TableScope() {
        SmatchetToastManager::Instance().DismissAllLive();
        SmatchetPreferencesUiDetail::ResetKeybindingsCaptureState();
        // ~SmatchetUI writes a layout save that is still waiting, from its own views: here that would drop the live
        // window's save. Nothing is waiting while it runs.
        const std::chrono::steady_clock::time_point layoutSaveAt = g_ui.viewLayoutSaveAt;
        g_ui.viewLayoutSaveAt = std::chrono::steady_clock::time_point::max();
        g_table.reset();
        g_ui.viewLayoutSaveAt = layoutSaveAt;
        g_ui.showPreferences = prefsBackup;
        g_ui.trackerSetupSkipped = skippedBackup;
    }
    TableScope(const TableScope&) = delete;
    TableScope& operator=(const TableScope&) = delete;

    static Keybinding& At(std::size_t i) { return g_table->session.cfg.Keybindings.Bindings[i]; }

    bool prefsBackup;
    bool skippedBackup;
};

void Click(ImGuiTestContext* ctx, const std::string& label) {
    ctx->ItemClick((std::string("**/") + label).c_str());
    ctx->Yield(2);
}

// Arms the capture behind the chip that shows `combo`.
void ArmChip(ImGuiTestContext* ctx, const char* combo) {
    const std::string chip = std::string(combo) + "##rebindkbchip";
    Click(ctx, chip);
    // The armed chip is drawn as the capture prompt, so its button is gone.
    IM_CHECK_SILENT(!ctx->ItemExists((std::string("**/") + chip).c_str()));
}

void ArmAdd(ImGuiTestContext* ctx) {
    Click(ctx, "###kbAddCombo");
    IM_CHECK_SILENT(!ctx->ItemExists("**/###kbAddCombo"));
}

void ClickClear(ImGuiTestContext* ctx) { Click(ctx, SmatchetLocalization::T("keybindings.editor.clear", "Clear")); }

void Press(ImGuiTestContext* ctx, ImGuiKeyChord chord) {
    ctx->KeyPress(chord);
    ctx->Yield(3);
}

bool AppReady(ImGuiTestContext* ctx) {
    if (SmatchetActiveUiTestAppController() == nullptr) {
        ctx->LogInfo("SKIP: SmatchetActiveUiTestAppController() returned nullptr — app not booted");
        return false;
    }
    return true;
}

const ImGuiKeyChord kCtrlAltY = ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_Y;

void RegisterConflictingCapture(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "KeybindingsTable", "CaptureOfAComboAnotherActionUses");
    t->GuiFunc = DrawTable;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AppReady(ctx)) {
            return;
        }
        // The other action's combo is spelled "Alt+Ctrl+Y": the same keys, another chip label.
        TableScope scope(ctx, {Row("ui.zoom.in", {"Ctrl+="}), Row("ui.zoom.out", {"Alt+Ctrl+Y"})});
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed

        // Nothing is written until the user picks: Replace / Keep both / Cancel.
        ArmChip(ctx, "Ctrl+=");
        Press(ctx, kCtrlAltY);
        IM_CHECK_EQ(TableScope::At(0).Hotkeys.size(), static_cast<std::size_t>(1));
        IM_CHECK_STR_EQ(TableScope::At(0).Hotkeys[0].c_str(), "Ctrl+=");
        IM_CHECK(TableScope::At(1).HasHotkey("Alt+Ctrl+Y"));
        IM_CHECK(!g_table->session.prefsDirty);
        IM_CHECK(ctx->ItemExists("**/###kbConflictKeepBoth"));

        // Keep both writes it, and the other action keeps it too (the table then only warns).
        Click(ctx, "###kbConflictKeepBoth");
        IM_CHECK_EQ(TableScope::At(0).Hotkeys.size(), static_cast<std::size_t>(1));
        IM_CHECK_STR_EQ(TableScope::At(0).Hotkeys[0].c_str(), "Ctrl+Alt+Y");
        IM_CHECK(TableScope::At(1).HasHotkey("Alt+Ctrl+Y"));
        IM_CHECK(g_table->session.prefsDirty);
        IM_CHECK(!ctx->ItemExists("**/###kbConflictKeepBoth"));

        // Capturing the row's own combo again would turn a switched-off row on while the other action is still on
        // that combo, so it asks too; Cancel leaves the row off.
        TableScope::At(0).Enabled = false;
        ctx->Yield(2);
        ArmChip(ctx, "Ctrl+Alt+Y");
        Press(ctx, kCtrlAltY);
        IM_CHECK(!TableScope::At(0).Enabled);
        IM_CHECK(ctx->ItemExists("**/###kbConflictCancel"));
        Click(ctx, "###kbConflictCancel");
        IM_CHECK(!ctx->ItemExists("**/###kbConflictCancel"));
        IM_CHECK(!TableScope::At(0).Enabled);
        IM_CHECK(TableScope::At(1).HasHotkey("Alt+Ctrl+Y"));
    };
}

void RegisterFreeCapture(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "KeybindingsTable", "CaptureOfAFreeCombo");
    t->GuiFunc = DrawTable;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AppReady(ctx)) {
            return;
        }
        TableScope scope(ctx, {Row("ui.zoom.in", {"Ctrl+=", "Ctrl+NumAdd"})});
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed

        // Committing a combo turns a switched-off row on.
        TableScope::At(0).Enabled = false;
        ctx->Yield(2);
        ArmChip(ctx, "Ctrl+NumAdd");
        Press(ctx, kCtrlAltY);
        IM_CHECK_STR_EQ(TableScope::At(0).Hotkeys[1].c_str(), "Ctrl+Alt+Y");
        IM_CHECK(TableScope::At(0).Enabled);

        // A chip given the combo of another chip of its row collapses into it.
        ArmChip(ctx, "Ctrl+=");
        Press(ctx, kCtrlAltY);
        IM_CHECK_EQ(TableScope::At(0).Hotkeys.size(), static_cast<std::size_t>(1));
        IM_CHECK_STR_EQ(TableScope::At(0).Hotkeys[0].c_str(), "Ctrl+Alt+Y");
    };
}

void RegisterClear(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "KeybindingsTable", "ClearAndCtrlZ");
    t->GuiFunc = DrawTable;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AppReady(ctx)) {
            return;
        }
        TableScope scope(ctx, {Row("ui.zoom.in", {"Ctrl+=", "Ctrl+NumAdd"})});
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed

        // Clear drops every combo and keeps the row. Its toast's Undo (Ctrl+Z) puts them back in their order.
        ClickClear(ctx);
        IM_CHECK_EQ(g_table->session.cfg.Keybindings.Bindings.size(), static_cast<std::size_t>(1));
        IM_CHECK(TableScope::At(0).Hotkeys.empty());
        IM_CHECK(g_table->session.prefsDirty);
        Press(ctx, ImGuiMod_Ctrl | ImGuiKey_Z);
        IM_CHECK_EQ(TableScope::At(0).Hotkeys.size(), static_cast<std::size_t>(2));
        IM_CHECK(TableScope::At(0).Hotkeys == std::vector<std::string>({"Ctrl+=", "Ctrl+NumAdd"}));

        // Clear drops a capture armed on the row's "+ Add": the next combo lands nowhere.
        TableScope::At(0).Hotkeys = {"Ctrl+="};
        ctx->Yield(2);
        ArmAdd(ctx);
        ClickClear(ctx);
        IM_CHECK(TableScope::At(0).Hotkeys.empty());
        IM_CHECK(ctx->ItemExists("**/###kbAddCombo"));
        Press(ctx, kCtrlAltY);
        IM_CHECK(TableScope::At(0).Hotkeys.empty());
    };
}

void RegisterRemoveCombo(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "KeybindingsTable", "RemoveComboAndCtrlZ");
    t->GuiFunc = DrawTable;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AppReady(ctx)) {
            return;
        }
        TableScope scope(ctx, {Row("ui.zoom.in", {"Ctrl+="})});
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed

        // "x" drops the combo. Its toast's Undo (Ctrl+Z) puts it back.
        Click(ctx, "x###kbDropCombo");
        IM_CHECK(TableScope::At(0).Hotkeys.empty());
        Press(ctx, ImGuiMod_Ctrl | ImGuiKey_Z);
        IM_CHECK_EQ(TableScope::At(0).Hotkeys.size(), static_cast<std::size_t>(1));
        IM_CHECK(TableScope::At(0).HasHotkey("Ctrl+="));

        // "x" drops a capture armed on the row: the slots have moved, so it would land on another combo. (An armed chip
        // has no "x" of its own, so the first one left belongs to the first chip.)
        TableScope::At(0).Hotkeys = {"Ctrl+=", "Ctrl+NumAdd", "Ctrl+F9"};
        ctx->Yield(2);
        ArmChip(ctx, "Ctrl+NumAdd");
        Click(ctx, "x###kbDropCombo");
        Press(ctx, kCtrlAltY);
        IM_CHECK_EQ(TableScope::At(0).Hotkeys.size(), static_cast<std::size_t>(2));
        IM_CHECK_STR_EQ(TableScope::At(0).Hotkeys[0].c_str(), "Ctrl+NumAdd");
        IM_CHECK_STR_EQ(TableScope::At(0).Hotkeys[1].c_str(), "Ctrl+F9");
    };
}

void RegisterKeysDuringCapture(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "KeybindingsTable", "OtherUsesOfAKeyDuringCapture");
    t->GuiFunc = DrawTable;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AppReady(ctx)) {
            return;
        }
        TableScope scope(ctx, {Row("ui.zoom.in", {"Ctrl+="})});
        IM_CHECK(!g_ui.preferencesBuffersLoaded); // the real Preferences window is closed

        // Ctrl+Z pressed into a capture is only captured: the newest toast's Undo stays put. Once the capture has
        // ended, Ctrl+Z is the toast's Undo again.
        bool undone = false;
        ArmAdd(ctx);
        SmatchetToastManager::Instance().PushUndoable(
            "KeybindingsTable", "undoable", 60000, [&undone] { undone = true; }, std::function<void()>());
        Press(ctx, ImGuiMod_Ctrl | ImGuiKey_Z);
        const bool undoneByCapture = undone;
        Press(ctx, ImGuiMod_Ctrl | ImGuiKey_Z);
        SmatchetToastManager::Instance().DismissAllLive(); // before `undone` can go out of scope
        IM_CHECK(TableScope::At(0).HasHotkey("Ctrl+Z"));
        IM_CHECK(!undoneByCapture);
        IM_CHECK(undone);

        // Ctrl+Alt+D is the default combo of app.dock_debug.toggle. Pressed into a capture it is only captured.
        ctx->Yield(2);
        const bool dockDebugBefore = g_ui.showDockDebug;
        Press(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_D);
        const bool dockDebugToggled = g_ui.showDockDebug != dockDebugBefore;
        g_ui.showDockDebug = dockDebugBefore;
        IM_CHECK(dockDebugToggled); // with no capture armed it runs
        ArmAdd(ctx);
        Press(ctx, ImGuiMod_Ctrl | ImGuiMod_Alt | ImGuiKey_D);
        const bool dockDebugAfter = g_ui.showDockDebug;
        g_ui.showDockDebug = dockDebugBefore;
        IM_CHECK(TableScope::At(0).HasHotkey("Ctrl+Alt+D"));
        IM_CHECK_EQ(dockDebugAfter, dockDebugBefore);
    };
}

// A combo that is also a fixed key is written, and the row says what else reads it (#153).
void RegisterFixedKeyWarning(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "KeybindingsTable", "WarnsWhenAComboIsAlsoAFixedKey");
    t->GuiFunc = DrawTable;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AppReady(ctx)) {
            return;
        }
        TableScope scope(ctx, {Row("ui.zoom.in", {"Ctrl+="})});

        const int clean = smatchet::ui::FixedKeyWarningCountForTest();
        ctx->Yield(3);
        IM_CHECK_EQ(smatchet::ui::FixedKeyWarningCountForTest(), clean);

        ArmChip(ctx, "Ctrl+=");
        Press(ctx, ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_V); // paste as plain text, in every text field
        IM_CHECK(TableScope::At(0).HasHotkey("Ctrl+Shift+V"));
        const int before = smatchet::ui::FixedKeyWarningCountForTest();
        ctx->Yield(3);
        IM_CHECK(smatchet::ui::FixedKeyWarningCountForTest() > before);
    };
}

// The picker offers no command that needs arguments: a row added there has none to give it.
void RegisterAddSkipsArgCommands(ImGuiTestEngine* engine) {
    ImGuiTest* t = IM_REGISTER_TEST(engine, "KeybindingsTable", "AddShortcutSkipsCommandsThatNeedArgs");
    t->GuiFunc = DrawTable;
    t->TestFunc = [](ImGuiTestContext* ctx) {
        if (!AppReady(ctx)) {
            return;
        }
        TableScope scope(ctx, {Row("ui.zoom.in", {"Ctrl+="})});
        const auto pick = [ctx](const char* commandId) {
            Click(ctx, SmatchetLocalization::T("keybindings.editor.addCommand", "Add shortcut for a command..."));
            ctx->Yield(3);
            ctx->KeyChars(commandId);
            ctx->Yield(3);
            ctx->KeyPress(ImGuiKey_Enter);
            ctx->Yield(3);
            ctx->PopupCloseAll();
            ctx->Yield(2);
        };
        std::vector<Keybinding>& rows = g_table->session.cfg.Keybindings.Bindings;
        IM_CHECK(SmatchetActiveUiTestAppController()->Commands().HasExact("ticket.set_field")); // it needs an id
        pick("ticket.set_field");
        IM_CHECK_EQ(rows.size(), static_cast<std::size_t>(1));
        pick("app.fullscreen.toggle");
        IM_CHECK_EQ(rows.size(), static_cast<std::size_t>(2));
        IM_CHECK_STR_EQ(rows[1].CommandId.c_str(), "app.fullscreen.toggle");
    };
}

} // namespace

extern "C" void SmatchetRegisterKeybindingsEditorTableTests(ImGuiTestEngine* engine) {
    RegisterConflictingCapture(engine);
    RegisterFreeCapture(engine);
    RegisterClear(engine);
    RegisterRemoveCombo(engine);
    RegisterKeysDuringCapture(engine);
    RegisterFixedKeyWarning(engine);
    RegisterAddSkipsArgCommands(engine);
}

#endif // SMATCHET_BUILD_UI_TESTS
