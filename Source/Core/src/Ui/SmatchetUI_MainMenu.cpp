// SmatchetUI_MainMenu — `SmatchetUI::drawMainMenuBar`, the 449-LOC top-menu
// composition extracted out of `SmatchetUI.cpp` per
// `docs/plans/shipped/large-files-and-phase-2.md` § A4. Only call site is
// `SmatchetUI::Draw` (root TU).
// The include + macro setup mirrors `SmatchetUI.cpp` byte-for-byte. We do NOT
// include `SmatchetUI_Internal.h` here because its `#define ImGui
// SmatchetLocalizedImGui` after `imgui.h` clashes with `imgui_internal.h`
// consumers. Order matters: `imgui_internal.h` must be pulled BEFORE the
// macro redefinition.

#include "SmatchetUI.h"
#include "AppController.h"
#include "Commands/CommandPaletteUi.h"
#include "Commands/CommandRegistry.h"
#include "ConfigManager.h"
#include "KeybindingsConfig.h" // BoundHotkeyDisplay — live shortcut hints on menu items
#include "Logger.h"
#include "NavigationHistory.h"
#include "SmatchetGridUiSupport.h"
#include "SmatchetImGuiFonts.h"
#include "SmatchetTheme.h"
#include "Ui/SmatchetPrefsSearchFocus.h"
#include "SmatchetToast.h"
#include "SmatchetBottomPanelDrag.h"
#include "Ui/StatusBarAutoHidePure.h"
#include "SmatchetUiSession.h"
#include "TicketGridModel.h"
#include "TrackerGridFieldDisplay.h"
#include "TrackerSetupPure.h"
#include "Ui/EditMenuPure.h"
#if defined(SMATCHET_WITH_WHISPER)
#include "DictationInsertionRouter.h"
#include "SmatchetLocalization.h"
#endif
#include "imgui.h"
#include "imgui_internal.h"
#include "Ui/SmatchetDialogScope.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// Helpers shared with `SmatchetUI.cpp` / `SmatchetUI_Layout.cpp`. Declared here
// inline (rather than via `SmatchetUI_Internal.h`) to keep the macro-order
// safety described in the file banner.
namespace smatchet {
namespace ui_detail {
void StartAppUpdateCheck(UiDrawSession& d, AppController& app, bool manual);
} // namespace ui_detail
} // namespace smatchet

// Per-frame state shared by the drawMainMenuBar section helpers. Captured once at the top of
// the menu-bar frame and passed by reference into each per-menu helper, so no helper re-fetches
// the snapshot or recomputes the derived selection flags. Mirrors the ActiveProjectDrawCtx
// pattern; declared at file scope (forward-declared in SmatchetUI.h).
struct MainMenuDrawCtx {
    AppController& app;
    UiDrawSession& d;
    const std::vector<CachedTicket>& tickets;
    const TrackerFieldCatalogIndex& catalogIndex;
    const std::vector<TicketGridColumn>& columns;
    bool hasSelection;
    bool hasTickets;
    bool trackerLocked;      // first-run menu lock (TrackerSetupPure::FirstRunMenuLocked)
    bool trackerUnreachable; // never connected: tracker-dependent items stay off even after a skip
};

// Live shortcut text for a menu item bound to a registry command. The keybinding registry is
// authoritative (KeybindingsConfig::Defaults() is seeded on every config load — ConfigManager
// load path), so the menu hint tracks user rebinds and clears instead of a stale literal. The
// `fallback` literal is used only when the command has no binding row at all (not possible
// post-seed, kept as a defensive default). A row whose hotkey was cleared shows no hint.
static std::string MenuShortcut(const MainMenuDrawCtx& ctx, const char* commandId, const char* fallback) {
    for (const Keybinding& b : ctx.d.cfg.Keybindings.Bindings) {
        if (b.CommandId == commandId) {
            return BoundHotkeyDisplay(ctx.d.cfg.Keybindings.Bindings, commandId);
        }
    }
    return std::string(fallback);
}

// Args-aware variant of MenuShortcut: one command id may carry several distinct-args
// bindings on distinct keys (e.g. view.toggle.views_dashboard for both "Open Project
// View" and "Views Dashboard"); BoundHotkeyDisplayForArgs picks the row matching
// argsJson by JSON semantic equality. Same fallback contract as MenuShortcut.
static std::string MenuShortcutArgs(const MainMenuDrawCtx& ctx, const char* commandId, const char* argsJson,
                                    const char* fallback) {
    for (const Keybinding& b : ctx.d.cfg.Keybindings.Bindings) {
        if (b.CommandId == commandId) {
            return BoundHotkeyDisplayForArgs(ctx.d.cfg.Keybindings.Bindings, commandId, argsJson);
        }
    }
    return std::string(fallback);
}

// Hints of the File > Exit and Edit items. None of these is a registry command: Ctrl+Z / Ctrl+Y / Ctrl+X / Ctrl+C /
// Ctrl+V / Ctrl+A are fixed grid chords (`ApplyGridChords`, the grid's own Ctrl+C / Ctrl+A tests) that the rebinding
// editor cannot move, and Alt+F4 is the window system's. So the hint is a literal that names the key as it works
// today, not a `MenuShortcut` lookup that could never change (audit #153 lists the fixed chords in one table).
static constexpr const char* kExitHint = "Alt+F4";
static constexpr const char* kUndoHint = "Ctrl+Z";
static constexpr const char* kRedoHint = "Ctrl+Y";
static constexpr const char* kCutHint = "Ctrl+X";
static constexpr const char* kCopyHint = "Ctrl+C";
static constexpr const char* kPasteHint = "Ctrl+V";
static constexpr const char* kSelectAllHint = "Ctrl+A";

// Dispatch a zero-arg registry command from a menu click so the menu and the
// keybinding share one code path (zoom items). This runs on the UI thread, but the
// command's effect is still deferred: RunOnUiThreadAsCommandResult re-posts the body
// to the main-thread dispatcher, so the config mutation + Save land on the next drain
// rather than inline here. Source mirrors the recently-used-views menu dispatch below.
static void DispatchMenuCommandWithArgs(MainMenuDrawCtx& ctx, const char* commandId, const nlohmann::json& args) {
    smatchet::cmd::CommandContext cmdCtx;
    cmdCtx.ScenarioHost = &ctx.app;
    cmdCtx.Threading = &ctx.app;
    cmdCtx.Source = smatchet::cmd::CommandSource::Palette;
    const smatchet::cmd::CommandResult r = ctx.app.Commands().Dispatch(commandId, args, cmdCtx);
    if (!r.Ok) {
        LOG_DEBUG("SmatchetUI: menu command dispatch failed: %s", commandId);
    }
}

static void DispatchMenuCommand(MainMenuDrawCtx& ctx, const char* commandId) {
    DispatchMenuCommandWithArgs(ctx, commandId, nlohmann::json::object());
}

// Human display label for a Recently Used Views entry. The command registry's Title is
// the id→label seam (alias-aware via FindLocked); the title-cased-slug fallback ensures a
// raw dotted command id never reaches the menu even for an unregistered id. The Title is
// copied out immediately — the FindLocked pointer must not be retained.
static std::string RecentViewDisplayLabel(MainMenuDrawCtx& ctx, const std::string& cmdId) {
    const smatchet::cmd::Command* c = ctx.app.Commands().FindLocked(cmdId);
    if (c != nullptr && !c->Title.empty()) {
        return c->Title;
    }
    return smatchet::cmd::TitleCasedSlugFromCommandId(cmdId);
}

void SmatchetUI::drawMainMenuBar(AppController& app, UiDrawSession& d) {
    if (!ImGui::BeginMainMenuBar()) {
        return;
    }
    // NC 2.01 menu bar: white text on gray strip. Other themes inherit ImGuiCol_Text.
    const bool nortonMenuTint = (d.cfg.Theme == ThemeId::NortonCommander);
    if (nortonMenuTint) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    }
    auto ticketsSnap = app.GetActiveTicketsSnapshot();
    const std::vector<CachedTicket> emptyTickets;
    const std::vector<CachedTicket>& tickets = ticketsSnap ? *ticketsSnap : emptyTickets;

    // First-launch tracker gate: lock everything except Tools -> Preferences (which
    // hosts the Tracker tab) until the backend probe confirms a working connection, or
    // the user picks "Skip for now (read-only)" for this session (INPUT_UX_AUDIT #83).
    // After a skip the menus open, but what needs a tracker keeps reading the
    // unreachable flag: the inline palette, Open Project View, Import Issues, the
    // Read-Only Mode toggle and the MCP server.
    const bool trackerLocked = TrackerSetupPure::FirstRunMenuLocked(d.cfg, d.trackerSetupSkipped);
    const bool trackerUnreachable = !d.cfg.BackendHasBeenReachable;
    if (trackerLocked) {
        d.showPreferences = true;
    }

    MainMenuDrawCtx ctx{app,
                        d,
                        tickets,
                        *gridFrameCtx_.catalogIndex,
                        gridFrameCtx_.columns,
                        d.focusedPane().gridState.RectSel.HasAnySelection(),
                        !tickets.empty(),
                        trackerLocked,
                        trackerUnreachable};

    if (trackerLocked)
        ImGui::BeginDisabled();
    drawMenuBarFileMenu(ctx);
    drawMenuBarEditMenu(ctx);
    drawMenuBarSelectionMenu(ctx);
    drawMenuBarViewMenu(ctx);
    drawMenuBarWindowsMenu(ctx);
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    drawMenuBarRunMenu(ctx);
#endif
    if (trackerLocked)
        ImGui::EndDisabled();
    // Tools menu stays enabled when locked — but only the Preferences entry inside.
    drawMenuBarToolsMenu(ctx);
    // Help menu likewise: About must stay reachable in exactly the first-launch /
    // backend-down state where a user most needs to copy build info for a support
    // thread. The two tracker-dependent items disable themselves inside.
    drawMenuBarHelpMenu(ctx);
#if !defined(SMATCHET_WITH_LUA_AUTOMATION)
    {
        static bool s_loggedLuaMenuAbsent = false;
        if (!s_loggedLuaMenuAbsent) {
            s_loggedLuaMenuAbsent = true;
            LOG_WARN("SmatchetUI: Lua automation disabled in this binary (no Scripts & Actions window).");
        }
    }
#endif

    // Command-palette launcher: a click or Ctrl+Shift+P opens the palette (no text of its own, #23).
    // The palette dispatches registry commands, tracker writes among them: it stays off until a
    // connection works, skip or not (the Ctrl+Shift+P toggle reads the same flag).
    if (trackerUnreachable) {
        ImGui::BeginDisabled();
    }
    drawMenuBarInlinePalette(ctx);
    if (trackerUnreachable)
        ImGui::EndDisabled();

#if defined(SMATCHET_WITH_WHISPER)
    drawMenuBarDictationIndicator(ctx);
#endif
#ifdef SMATCHET_EMBEDDED_IN_UNREAL
    drawMenuBarUnrealCloseButton(ctx);
#endif
    if (nortonMenuTint) {
        ImGui::PopStyleColor();
    }
    ImGui::EndMainMenuBar();
    // The layout-reset confirm modal latched by the View items above is drawn from
    // drawGlobalOverlays, NOT here: this menu-bar path is skipped in Zen mode (and in the
    // mobile shell), and a modal left in ImGui's popup stack without being submitted
    // blocks all mouse input invisibly (the Ctrl+M,Z chord can flip Zen mid-confirm).
}

#if defined(SMATCHET_WITH_WHISPER)
// Phase E — push-to-talk REC indicator in the menu bar, just before
// the (Unreal) Close button. Polls the lock-free recording flag on
// the router; cheap (one atomic load per frame). Per Pillar 2 the
// indicator must appear < 100 ms after hotkey press; the worker
// flips the atomic immediately on onPress, and the next UI frame
// picks it up.
// REC indicator stays red while audio is being captured; switches to
// an amber "Transcribing" indicator once the user releases the hotkey
// and the worker is running. Closes the visual gap between mic stop
// and text insertion for the multi-second local-model path.
void SmatchetUI::drawMenuBarDictationIndicator(MainMenuDrawCtx& ctx) {
    (void)ctx;
    const bool isRec = g_dictationRouter.IsRecording();
    const bool isTx = !isRec && g_dictationRouter.IsTranscribing();
    if (isRec || isTx) {
        const char* label =
            isRec ? SmatchetLocalization::T("whisper.statusBar.recording", "\xE2\x97\x8F REC")
                  : SmatchetLocalization::T("whisper.statusBar.transcribing", "\xE2\x97\x90 Transcribing...");
        const float labelW = ImGui::CalcTextSize(label).x;
        constexpr float kRightMarginRec = 12.0f;
#ifdef SMATCHET_EMBEDDED_IN_UNREAL
        constexpr float kReservedForCloseButton = 80.0f;
#else
        constexpr float kReservedForCloseButton = 0.0f;
#endif
        const float xPosRec = (std::max)(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - labelW -
                                                                     kRightMarginRec - kReservedForCloseButton);
        ImGui::SetCursorPosX(xPosRec);
        const ImVec4 col = isRec ? ImVec4(1.0f, 0.35f, 0.35f, 1.0f)   // red
                                 : ImVec4(0.95f, 0.78f, 0.20f, 1.0f); // amber
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        ImGui::TextUnformatted(label);
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            const char* tip = isRec ? SmatchetLocalization::T("whisper.statusBar.recordingTooltip",
                                                              "Recording for dictation — release hotkey to "
                                                              "transcribe; press Esc to cancel")
                                    : SmatchetLocalization::T("whisper.statusBar.transcribingTooltip",
                                                              "Transcribing captured audio — text will appear in the "
                                                              "last-focused input field when done");
            ImGui::SetTooltip("%s", tip);
        }
    }
}
#endif

#ifdef SMATCHET_EMBEDDED_IN_UNREAL
// Embedded-overlay Close button, right-aligned in the menu bar. Hides the Smatchet
// overlay (same effect as Ctrl+Shift+J). Only present in the Unreal-embedded build.
void SmatchetUI::drawMenuBarUnrealCloseButton(MainMenuDrawCtx& ctx) {
    AppController& app = ctx.app;
    const char* closeLabel = "Close";
    const float btnW = ImGui::CalcTextSize(closeLabel).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    constexpr float kRightMargin = 10.0f;
    const float xPos = (std::max)(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - btnW - kRightMargin);
    ImGui::SetCursorPosX(xPos);
    if (ImGui::SmallButton(closeLabel)) {
        app.CloseEmbeddedUi();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Hide Smatchet overlay (same as Ctrl+Shift+J)");
    }
}
#endif

// Rect-select "Select All" over the active filtered/unfiltered row set. Was the
// `selectAllRows` lambda inside the menu-bar body.
void SmatchetUI::selectAllGridRows(MainMenuDrawCtx& ctx) {
    // Menu actions target the FOCUSED pane (ADR-0018 focused-pane semantics).
    // Shared with the grid-local Ctrl+A handler via GridSelectAllRows.
    // The pane's own tickets: its row indices do not fit the live roster (see drawMenuBarEditMenu).
    GridPane& pane = ctx.d.focusedPane();
    if (pane.ticketsSnapshot) {
        GridSelectAllRows(pane, *pane.ticketsSnapshot);
    }
}

// File menu. Owns its own BeginMenu/EndMenu pair (EndMenu only when BeginMenu returns true).
void SmatchetUI::drawMenuBarFileMenu(MainMenuDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (ImGui::BeginMenu("File")) {
        // After a first-run skip (#83) these need a tracker that was never reached: Views & Queries
        // does not draw, an import would write, and read-only mode is what keeps writes off.
        const bool needsTracker = ctx.trackerUnreachable;
        if (ImGui::MenuItem("Open Project View...",
                            MenuShortcutArgs(ctx, "view.toggle.views_dashboard",
                                             "{\"action\":\"show\",\"via\":\"open_project_view\"}", "Ctrl+O")
                                .c_str(),
                            false, !needsTracker)) {
            d.showViewsDashboard = true;
            d.requestViewsDashboardFocus = true;
        }
        // The keys of the app-wide action commands; each item runs the command its key runs. Save View and
        // Save View as New... are on only while the active view has an unsaved query change.
        if (ImGui::MenuItem("New Issue", MenuShortcut(ctx, "issue.new_draft", "").c_str(), false,
                            !needsTracker && !d.cfg.ReadOnlyMode)) {
            DispatchMenuCommand(ctx, "issue.new_draft");
        }
        if (ImGui::MenuItem("Save View", MenuShortcut(ctx, "view.save_active", "").c_str(), false, d.viewsDirty)) {
            DispatchMenuCommand(ctx, "view.save_active");
        }
        if (ImGui::MenuItem("Save View as New...", MenuShortcut(ctx, "view.save_as_new", "").c_str(), false,
                            d.viewsDirty)) {
            DispatchMenuCommand(ctx, "view.save_as_new");
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Import Issues...", nullptr, false, !needsTracker)) {
            d.showBulkImport = true;
        }
        if (ImGui::MenuItem("Export Issues...")) {
            d.showBulkExport = true;
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Read-Only Mode", nullptr, d.cfg.ReadOnlyMode, !needsTracker)) {
            d.cfg.ReadOnlyMode = !d.cfg.ReadOnlyMode;
            ConfigManager::Save(d.cfg);
        }
#ifndef SMATCHET_EMBEDDED_IN_UNREAL
        // The embedded overlay has its own Close button and must not take the engine down with it.
        ImGui::Separator();
        if (ImGui::MenuItem("Exit", kExitHint)) {
            DispatchMenuCommand(ctx, "app.quit"); // the registry command the CLI and MCP run
        }
#endif
        ImGui::EndMenu();
    }
}

// Edit menu: Undo, Redo, Cut, Copy, Paste and Select All on the focused grid pane. Each item runs what its key runs:
// undo / redo through the history the keys use, Cut / Paste as a `GridBulkCommand` the grid's cursor keys consume the
// same frame (the one bulk-write entry), Copy and Select All through the helpers the keys call. Owns its own
// begin-menu and end-menu calls.
void SmatchetUI::drawMenuBarEditMenu(MainMenuDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (!ImGui::BeginMenu("Edit")) {
        return;
    }
    GridPane& pane = d.focusedPane();
    SpreadsheetState& gs = pane.gridState;
    smatchet::ui::EditMenuInputs in;
    // The pane's window as of last frame (this menu draws before the panes): a pane behind another dock tab skips its
    // body, so it would never consume a Cut or Paste request.
    const ImGuiWindow* paneWindow = ImGui::FindWindowByName(pane.cachedWindowName.c_str());
    in.PaneDrawn = paneWindow != nullptr && !paneWindow->Hidden && !paneWindow->SkipItems;
    in.GridHasCells = !ctx.columns.empty() && !pane.filteredIndices.empty();
    in.HasSelection = ctx.hasSelection;
    in.HasSelectionOrActiveCell = ctx.hasSelection || (gs.ActiveRow >= 0 && gs.ActiveCol >= 0);
    in.ReadOnlyMode = d.cfg.ReadOnlyMode;
    in.HasUndoEntry = d.gridUndo.Has(pane.id, smatchet::grid::undo::Stack::Undo);
    in.HasRedoEntry = d.gridUndo.Has(pane.id, smatchet::grid::undo::Stack::Redo);
    const smatchet::ui::EditMenuState on = smatchet::ui::ComputeEditMenuState(in);
    if (ImGui::MenuItem("Undo", kUndoHint, false, on.Undo)) {
        UndoNewestGridEntry(ctx.app, d, pane.id);
    }
    if (ImGui::MenuItem("Redo", kRedoHint, false, on.Redo)) {
        RedoNewestGridEntry(ctx.app, d, pane.id);
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Cut", kCutHint, false, on.Cut)) {
        gs.ClearBulkCommand();
        gs.BulkCommand = GridBulkCommand::Cut;
    }
    // The pane's own tickets: `filteredIndices` index the snapshot it last drew, and a pane behind another dock tab
    // keeps an old one while the live roster moves on, so the live tickets would copy other issues (#2915).
    if (ImGui::MenuItem("Copy", kCopyHint, false, on.Copy) && pane.ticketsSnapshot) {
        CopyGridRectAsTsv(*pane.ticketsSnapshot, pane.filteredIndices, ctx.columns, ctx.catalogIndex, gs.RectSel);
    }
    if (ImGui::MenuItem("Paste", kPasteHint, false, on.Paste)) {
        gs.ClearBulkCommand();
        gs.BulkCommand = GridBulkCommand::Paste;
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Select All", kSelectAllHint, false, on.SelectAll)) {
        selectAllGridRows(ctx);
    }
    ImGui::EndMenu();
}

// Selection menu. Owns its own BeginMenu/EndMenu pair.
void SmatchetUI::drawMenuBarSelectionMenu(MainMenuDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (ImGui::BeginMenu("Selection")) {
        if (ImGui::MenuItem("Clear Selection", MenuShortcut(ctx, "grid.clear_selection", "Ctrl+Shift+G").c_str(), false,
                            ctx.hasSelection)) {
            d.focusedPane().gridState.RectSel.ClearAll();
        }
        ImGui::EndMenu();
    }
}

// Theme / Density / Font nested submenus inside View. Each opens and closes its own
// BeginMenu/EndMenu pair; runs inside the active View scope (no scope of its own).
void SmatchetUI::drawViewMenuThemeDensityFont(MainMenuDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (ImGui::BeginMenu("Theme")) {
        struct ThemeEntry {
            ThemeId id;
            const char* label;
        };
        constexpr ThemeEntry kEntries[] = {
            // Display name only — the persisted config string stays "ImGuiDefaultDark".
            // "ImGui" is framework vocabulary users don't know (UX critique L3).
            {ThemeId::ImGuiDefaultDark, "Classic Bright"},  {ThemeId::SmatchetDark, "Smatchet Dark"},
            {ThemeId::ModernDark, "Modern Dark"},           {ThemeId::Vs2022Dark, "VS 2022 Dark"},
            {ThemeId::Vs2022Light, "VS 2022 Light"},        {ThemeId::HighContrast, "High Contrast"},
            {ThemeId::NortonCommander, "Norton Commander"},
        };
        for (const ThemeEntry& e : kEntries) {
            if (ImGui::MenuItem(e.label, nullptr, d.cfg.Theme == e.id)) {
                d.cfg.Theme = e.id;
                ConfigManager::Save(d.cfg);
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Density")) {
        struct DensityEntry {
            TrackerConfig::UiDensity id;
            const char* label;
        };
        const DensityEntry kDensities[] = {
            {TrackerConfig::UiDensity::Compact, "Compact"},
            {TrackerConfig::UiDensity::Normal, "Normal"},
            {TrackerConfig::UiDensity::Comfortable, "Comfortable"},
        };
        for (const DensityEntry& e : kDensities) {
            if (ImGui::MenuItem(e.label, nullptr, d.cfg.Density == e.id)) {
                d.cfg.Density = e.id;
                ConfigManager::Save(d.cfg);
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Font")) {
        // Always-working baseline: the bundled default font needs no system TTF, so on a
        // machine missing the named fonts the picker still offers a choice that does
        // something (UX critique L4).
        const bool defaultSelected = (d.cfg.SelectedFontName == "Default");
        if (ImGui::MenuItem("Built-in Default", nullptr, defaultSelected)) {
            d.cfg.SelectedFontName = "Default";
            ConfigManager::Save(d.cfg);
            SmatchetRequestFontReload(d.cfg.SelectedFontName, static_cast<float>(d.cfg.FontSizePt));
        }
        ImGui::Separator();
        const char* kFonts[] = {
            "Segoe UI", "Consolas", "Calibri", "Arial", "Cascadia Code", "JetBrains Mono",
        };
        const int kFontCount = static_cast<int>(sizeof(kFonts) / sizeof(kFonts[0]));
        for (int fi = 0; fi < kFontCount; ++fi) {
            const bool selected = (d.cfg.SelectedFontName == kFonts[fi]);
            // Annotate fonts whose TTF is missing on this machine — selecting one silently
            // falls back to the built-in default, so say so up front.
            const bool available = SmatchetIsFontAvailable(kFonts[fi]);
            const std::string label =
                available ? std::string(kFonts[fi]) : std::string(kFonts[fi]) + " (not installed)";
            if (ImGui::MenuItem(label.c_str(), nullptr, selected)) {
                d.cfg.SelectedFontName = kFonts[fi];
                ConfigManager::Save(d.cfg);
                SmatchetRequestFontReload(d.cfg.SelectedFontName, static_cast<float>(d.cfg.FontSizePt));
            }
        }
        ImGui::EndMenu();
    }
}

// Panel Position nested submenu inside View. Owns its own BeginMenu/EndMenu pair; runs
// inside the active View scope. Both entries (and the side-bar swap) currently apply
// by resetting the whole window layout (dock rebuild is complex and fragile), which would
// silently destroy a user-arranged layout — so the change is latched and confirmed via the
// modal in drawLayoutResetConfirmModal before anything is destroyed.
void SmatchetUI::drawViewMenuPanelPosition(MainMenuDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (ImGui::BeginMenu("Panel Position")) {
        if (ImGui::MenuItem("Bottom", nullptr, d.cfg.PanelDockSide == TrackerConfig::PanelPosition::Bottom)) {
            if (d.cfg.PanelDockSide != TrackerConfig::PanelPosition::Bottom) {
                requestLayoutResetAction(d, PendingLayoutResetAction::PanelBottom);
            }
        }
        if (ImGui::MenuItem("Right", nullptr, d.cfg.PanelDockSide == TrackerConfig::PanelPosition::Right)) {
            if (d.cfg.PanelDockSide != TrackerConfig::PanelPosition::Right) {
                requestLayoutResetAction(d, PendingLayoutResetAction::PanelRight);
            }
        }
        ImGui::EndMenu();
    }
}

// Latch a layout-resetting appearance change: applied immediately when the user opted out
// of the confirm ("Don't ask again"), otherwise deferred to the confirm modal.
void SmatchetUI::requestLayoutResetAction(UiDrawSession& d, PendingLayoutResetAction action) {
    d.pendingLayoutResetAction = action;
    if (d.cfg.SkipLayoutResetConfirm) {
        applyPendingLayoutResetAction(d);
    } else {
        d.openLayoutResetConfirm = true;
        d.layoutResetDontAskStaged = false; // fresh modal, fresh checkbox
    }
}

// Apply the confirmed layout-resetting change: mutate the config, persist, reset the dock
// layout. The panel is repositioned as part of the default-layout rebuild.
void SmatchetUI::applyPendingLayoutResetAction(UiDrawSession& d) {
    switch (d.pendingLayoutResetAction) {
    case PendingLayoutResetAction::PanelBottom:
        d.cfg.PanelDockSide = TrackerConfig::PanelPosition::Bottom;
        break;
    case PendingLayoutResetAction::PanelRight:
        d.cfg.PanelDockSide = TrackerConfig::PanelPosition::Right;
        break;
    case PendingLayoutResetAction::SwapPrimarySideBar:
        d.cfg.PrimarySideBarOnRight = !d.cfg.PrimarySideBarOnRight;
        break;
    case PendingLayoutResetAction::ResetLayoutOnly:
        break; // no config change - the shared tail below resets the layout (P2-M6)
    case PendingLayoutResetAction::None:
    default:
        return;
    }
    d.pendingLayoutResetAction = PendingLayoutResetAction::None;
    ConfigManager::Save(d.cfg);
    resetWindowLayoutToDefault(d);
}

// Confirm modal for layout-destroying appearance changes (H3): warns that the window
// layout will be reset, with a persisted "Don't ask again" opt-out. Drawn after
// EndMainMenuBar so OpenPopup and BeginPopupModal share one ID scope (DR22 pattern).
void SmatchetUI::drawLayoutResetConfirmModal(UiDrawSession& d) {
    if (d.openLayoutResetConfirm) {
        ImGui::OpenPopup("Reset window layout?");
        d.openLayoutResetConfirm = false;
    }
    // Keys: smatchet::ui::ConfirmFooter. The reset cannot be undone, so Cancel takes the keyboard on open and
    // Enter cancels.
    static smatchet::ui::DialogScopeState s_layoutResetDialog;
    if (smatchet::ui::BeginDialog(s_layoutResetDialog, "Reset window layout?", nullptr,
                                  ImGuiWindowFlags_AlwaysAutoResize)) {
        // Whole sentences per action (not a "%s resets..." fragment) so translations
        // are never forced into English sentence order (pass-1 L7 follow-up).
        const char* sentence =
            SmatchetLocalization::T("layoutReset.confirm.generic", "This appearance change resets the window layout.");
        switch (d.pendingLayoutResetAction) {
        case PendingLayoutResetAction::PanelBottom:
            sentence = SmatchetLocalization::T("layoutReset.confirm.panelBottom",
                                               "Moving the panel to the bottom resets the window layout.");
            break;
        case PendingLayoutResetAction::PanelRight:
            sentence = SmatchetLocalization::T("layoutReset.confirm.panelRight",
                                               "Moving the panel to the right resets the window layout.");
            break;
        case PendingLayoutResetAction::SwapPrimarySideBar:
            sentence = SmatchetLocalization::T("layoutReset.confirm.sideBar",
                                               "Moving the primary side bar resets the window layout.");
            break;
        case PendingLayoutResetAction::ResetLayoutOnly:
            sentence = SmatchetLocalization::T("layoutReset.confirm.resetOnly",
                                               "This resets the window layout to the default arrangement.");
            break;
        case PendingLayoutResetAction::None:
        default:
            break;
        }
        ImGui::TextUnformatted(sentence);
        ImGui::TextWrapped("Your current window arrangement (docked panes, sizes, floating windows) will be replaced "
                           "with the default layout. This cannot be undone.");
        ImGui::Spacing();
        // Staged: committed only on confirm (P2-M6) - ticking the box then cancelling
        // must not silently disable every future confirmation.
        ImGui::Checkbox("Don't ask again", &d.layoutResetDontAskStaged);
        ImGui::Spacing();
        const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::ConfirmFooter(
            s_layoutResetDialog, smatchet::ui::DestructiveFooter("Reset layout and continue"));
        if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
            if (d.layoutResetDontAskStaged && !d.cfg.SkipLayoutResetConfirm) {
                d.cfg.SkipLayoutResetConfirm = true; // persisted by the Save in apply below
            }
            applyPendingLayoutResetAction(d);
            ImGui::CloseCurrentPopup();
        } else if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
            d.pendingLayoutResetAction = PendingLayoutResetAction::None;
            d.layoutResetDontAskStaged = false;
        }
        smatchet::ui::EndDialog(s_layoutResetDialog);
    }
}

// View menu (themes, density, font, panel position, zoom, panel toggles).
// Owns its own BeginMenu/EndMenu pair; nested theme/density/font/panel submenus own theirs.
void SmatchetUI::drawMenuBarViewMenu(MainMenuDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (!ImGui::BeginMenu("View")) {
        return;
    }
#ifndef SMATCHET_EMBEDDED_IN_UNREAL
    if (ImGui::MenuItem("Full Screen", MenuShortcut(ctx, "app.fullscreen.toggle", "F11").c_str(), d.cfg.FullScreen)) {
        d.requestFullScreenToggle = true;
    }
#endif
    if (ImGui::MenuItem("Zen Mode", "Ctrl+M, Z", d.cfg.ZenMode)) {
        d.cfg.ZenMode = !d.cfg.ZenMode;
    }
    ImGui::Separator();
    // Re-run the active view's query: only the tickets that changed, or every ticket again (the browser's
    // reload and hard reload).
    const bool canRefresh = !ctx.trackerUnreachable;
    if (ImGui::MenuItem("Refresh View", MenuShortcutArgs(ctx, "view.refresh_active", "{}", "").c_str(), false,
                        canRefresh)) {
        DispatchMenuCommand(ctx, "view.refresh_active");
    }
    if (ImGui::MenuItem("Refresh View (Full Download)",
                        MenuShortcutArgs(ctx, "view.refresh_active", "{\"full\":true}", "").c_str(), false,
                        canRefresh)) {
        DispatchMenuCommandWithArgs(ctx, "view.refresh_active", nlohmann::json{{"full", true}});
    }
    ImGui::Separator();
    drawViewMenuThemeDensityFont(ctx);
    ImGui::Separator();
    drawViewMenuPanelPosition(ctx);
    {
        const char* swapLabel =
            d.cfg.PrimarySideBarOnRight ? "Move Primary Side Bar Left" : "Move Primary Side Bar Right";
        if (ImGui::MenuItem(swapLabel)) {
            requestLayoutResetAction(d, PendingLayoutResetAction::SwapPrimarySideBar);
        }
    }
    ImGui::Separator();
    // Zoom clicks route through the command registry (ui.zoom.*) so the menu and the
    // Ctrl+= / Ctrl+- / Ctrl+0 keybindings share one clamp+Save path. Enable-gates keep
    // the pre-registry min/max bounds (the command clamps too).
    if (ImGui::MenuItem("Zoom In", MenuShortcut(ctx, "ui.zoom.in", "Ctrl+=").c_str(), false,
                        d.cfg.FontSizePt < SmatchetDefaults::kFontSizeMaxPt)) {
        DispatchMenuCommand(ctx, "ui.zoom.in");
    }
    if (ImGui::MenuItem("Zoom Out", MenuShortcut(ctx, "ui.zoom.out", "Ctrl+-").c_str(), false,
                        d.cfg.FontSizePt > SmatchetDefaults::kFontSizeMinPt)) {
        DispatchMenuCommand(ctx, "ui.zoom.out");
    }
    if (ImGui::MenuItem("Reset Zoom", MenuShortcut(ctx, "ui.zoom.reset", "Ctrl+0").c_str(), false,
                        d.cfg.FontSizePt != SmatchetDefaults::kFontSizeDefaultPt)) {
        DispatchMenuCommand(ctx, "ui.zoom.reset");
    }
    ImGui::Separator();
    // recentViews_.Touch ids below are registered view.toggle.* ALIASES of the chrome
    // commands (view.sidebar.* / view.panel.bottom) so the Recently Used Views submenu can
    // re-dispatch them. Status Bar has no backing command, so it is not recorded.
    // The side bars route through SmatchetBottomPanelDrag like the Panel item below: hide
    // remembers + closes the tabs docked in the column(s), show restores them. Primary is the
    // whole right side (Views column + primary side bar); checkmarks key off LIVE visibility.
    const bool primaryVisible = SmatchetBottomPanelDrag::IsSideBarVisible(SmatchetBottomPanelDrag::SideBar::Primary);
    if (ImGui::MenuItem("Primary Side Bar", MenuShortcut(ctx, "view.sidebar.primary", "Ctrl+B").c_str(), primaryVisible,
                        primaryVisible ||
                            SmatchetBottomPanelDrag::CanExpandSideBar(d, SmatchetBottomPanelDrag::SideBar::Primary))) {
        if (primaryVisible) {
            SmatchetBottomPanelDrag::CollapseSideBar(d, SmatchetBottomPanelDrag::SideBar::Primary);
        } else {
            SmatchetBottomPanelDrag::ExpandSideBar(d, SmatchetBottomPanelDrag::SideBar::Primary);
        }
        recentViews_.Touch("view.toggle.primary_side_bar");
        ConfigManager::Save(d.cfg);
    }
    const bool secondaryVisible =
        SmatchetBottomPanelDrag::IsSideBarVisible(SmatchetBottomPanelDrag::SideBar::Secondary);
    if (ImGui::MenuItem(
            "Secondary Side Bar", MenuShortcut(ctx, "view.sidebar.secondary", "Ctrl+Alt+B").c_str(), secondaryVisible,
            secondaryVisible ||
                SmatchetBottomPanelDrag::CanExpandSideBar(d, SmatchetBottomPanelDrag::SideBar::Secondary))) {
        if (secondaryVisible) {
            SmatchetBottomPanelDrag::CollapseSideBar(d, SmatchetBottomPanelDrag::SideBar::Secondary);
        } else {
            SmatchetBottomPanelDrag::ExpandSideBar(d, SmatchetBottomPanelDrag::SideBar::Secondary);
        }
        recentViews_.Touch("view.toggle.secondary_side_bar");
        ConfigManager::Save(d.cfg);
    }
    // Status bar mode: Always Show / Auto-Hide / Hidden (three radio items in a submenu).
    if (ImGui::BeginMenu("Status Bar")) {
        const auto sbMode = StatusBarAutoHidePure::ModeFromConfig(d.cfg.ShowStatusBar, d.cfg.StatusBarAutoHide);
        if (ImGui::MenuItem("Always Show", nullptr, sbMode == StatusBarAutoHidePure::Mode::Always)) {
            d.cfg.ShowStatusBar = true;
            d.cfg.StatusBarAutoHide = false;
            ConfigManager::Save(d.cfg);
        }
        if (ImGui::MenuItem("Auto-Hide", nullptr, sbMode == StatusBarAutoHidePure::Mode::AutoHide)) {
            d.cfg.ShowStatusBar = true;
            d.cfg.StatusBarAutoHide = true;
            ConfigManager::Save(d.cfg);
        }
        if (ImGui::MenuItem("Hidden", nullptr, sbMode == StatusBarAutoHidePure::Mode::Hidden)) {
            d.cfg.ShowStatusBar = false;
            d.cfg.StatusBarAutoHide = false;
            ConfigManager::Save(d.cfg);
        }
        ImGui::EndMenu();
    }
    // The bottom panel routes through SmatchetBottomPanelDrag rather than the bare cfg
    // flag: hiding must remember + close the docked tabs (an empty node is what actually
    // collapses the panel) and showing must restore them — the same mechanism as the
    // P4V-style splitter drag-to-hide / drag-up reveal. The checkmark keys off the LIVE
    // node visibility because the user can also empty the panel one tab-close at a time.
    const bool panelVisible = SmatchetBottomPanelDrag::IsPanelVisible();
    if (ImGui::MenuItem("Panel", MenuShortcut(ctx, "view.panel.bottom", "Ctrl+J").c_str(), panelVisible)) {
        if (panelVisible) {
            SmatchetBottomPanelDrag::Collapse(d);
        } else {
            SmatchetBottomPanelDrag::Expand(d, 0.0f);
        }
        recentViews_.Touch("view.toggle.panel");
        ConfigManager::Save(d.cfg);
    }
    ImGui::EndMenu();
}

// Windows menu — palette, toolbar, window toggles, Recently Used Views, and Reset Layout.
// Owns its own begin-menu and end-menu calls; delegates the window-toggle block to a
// sub-helper.
void SmatchetUI::drawMenuBarWindowsMenu(MainMenuDrawCtx& ctx) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;
    if (!ImGui::BeginMenu("Windows")) {
        return;
    }
    // After a first-run skip (#83) the palette and the tracker windows stay off until a connection works:
    // the palette is not drawn then (SmatchetUI.cpp), and an import or an MCP client could write.
    const bool needsTracker = ctx.trackerUnreachable;
    if (ImGui::MenuItem("Command Palette...", MenuShortcut(ctx, "ui.command_palette", "Ctrl+Shift+P").c_str(), false,
                        !needsTracker)) {
        commandPalette_.Open();
    }
    if (ImGui::MenuItem("Open View...", MenuShortcut(ctx, "ui.open_view", "").c_str(), false, !needsTracker)) {
        commandPalette_.Open();
        commandPalette_.SetCategoryPrefix("view.toggle.", "Views"); // P2-M7: no raw id in the box
    }
    // The saved views by name (#65); routed through the command so the palette opens the one way it does
    // for a binding, the CLI or MCP.
    if (ImGui::MenuItem("Switch to View...", MenuShortcut(ctx, "view.switcher", "").c_str(), false, !needsTracker)) {
        DispatchMenuCommand(ctx, "view.switcher");
    }
    if (ImGui::MenuItem("Show Toolbar", nullptr, d.cfg.Toolbar.Visible)) {
        d.cfg.Toolbar.Visible = !d.cfg.Toolbar.Visible;
        ConfigManager::Save(d.cfg);
    }
    if (ImGui::MenuItem("Customize Toolbar...")) {
        toolbar_.OpenEditor();
    }
    drawMenuBarWindowToggles(ctx);
    ImGui::Separator();
    // Recently Used Views submenu: lists the last 5 toggled view ids, oldest first.
    if (ImGui::BeginMenu("Recently Used Views")) {
        const std::vector<std::string> recent = recentViews_.Snapshot();
        if (recent.empty()) {
            ImGui::BeginDisabled();
            ImGui::MenuItem("(none yet)");
            ImGui::EndDisabled();
        } else {
            for (int ri = static_cast<int>(recent.size()) - 1; ri >= 0; --ri) {
                const std::string& cmdId = recent[static_cast<size_t>(ri)];
                // Display label, never the raw command id (H2): resolve through the
                // registry's Title seam; dispatch still uses the id below.
                const std::string label = RecentViewDisplayLabel(ctx, cmdId);
                if (ImGui::MenuItem(label.c_str())) {
                    smatchet::cmd::CommandContext cmdCtx;
                    cmdCtx.ScenarioHost = &app;
                    cmdCtx.Threading = &app;
                    cmdCtx.Source = smatchet::cmd::CommandSource::Palette;
                    const nlohmann::json emptyArgs = nlohmann::json::object();
                    smatchet::cmd::CommandResult r = app.Commands().Dispatch(cmdId, emptyArgs, cmdCtx);
                    if (!r.Ok) {
                        LOG_DEBUG("SmatchetUI: recently used view command not found: %s", cmdId.c_str());
                    }
                }
            }
        }
        ImGui::EndMenu();
    }
    if (ImGui::MenuItem("Reset Layout")) {
        // P2-M6: the most destructive layout action now shares the same confirm modal
        // as the lesser panel moves (honoring the same "Don't ask again" opt-out).
        requestLayoutResetAction(d, PendingLayoutResetAction::ResetLayoutOnly);
    }
    ImGui::EndMenu();
}

// Window-visibility toggle MenuItems inside the Windows menu (Views Dashboard through the
// optional Scripts & Actions entry). Split out of drawMenuBarWindowsMenu to keep both under the
// branch cap; runs inside the active Windows BeginMenu scope (no Begin/End pair of its own).
// Grouped by intent (Workspace / Diagnostics / Data / System) so the 13 toggles read as
// four small clusters instead of one undifferentiated list. recentViews_.Touch ids are the
// REGISTERED command ids (underscore scheme) — they are dispatched verbatim from the
// Recently Used Views submenu, so a drifting id silently broke that menu.
void SmatchetUI::drawMenuBarWindowToggles(MainMenuDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    ImGui::SeparatorText("Workspace");
    if (ImGui::MenuItem(
            "Views Dashboard",
            MenuShortcutArgs(ctx, "view.toggle.views_dashboard", "{\"action\":\"show\"}", "Ctrl+Shift+E").c_str(),
            d.showViewsDashboard)) {
        // Menu click always reveals + focuses the window. Closing happens via the
        // window's X button (the p_open arg to ImGui::Begin flips d.showViewsDashboard
        // back to false). See AGENTS.md for the always-reveal contract. Click stays
        // inline (not Dispatch) to preserve the recentViews_.Touch the command lacks.
        d.showViewsDashboard = true;
        d.requestViewsDashboardFocus = true;
        recentViews_.Touch("view.toggle.views_dashboard");
    }
    if (ImGui::MenuItem("Annotate", MenuShortcut(ctx, "view.toggle.source_annotate", "Ctrl+Shift+N").c_str(),
                        d.showAnnotateAnalysis)) {
        d.showAnnotateAnalysis = !d.showAnnotateAnalysis;
        recentViews_.Touch("view.toggle.source_annotate");
    }
    ImGui::SeparatorText("Diagnostics");
    if (ImGui::MenuItem("Log", MenuShortcut(ctx, "view.toggle.log", "Ctrl+Shift+U").c_str(), d.showLogWindow)) {
        d.showLogWindow = true;
        d.requestLogFocus = true;
        recentViews_.Touch("view.toggle.log");
    }
    if (ImGui::MenuItem("Backend Audit", MenuShortcut(ctx, "view.toggle.backend_audit", "Ctrl+Shift+M").c_str(),
                        d.showAuditTrail)) {
        d.showAuditTrail = true;
        d.requestAuditTrailFocus = true;
        recentViews_.Touch("view.toggle.backend_audit");
    }
    if (ImGui::MenuItem("Performance", MenuShortcut(ctx, "view.toggle.performance", "Ctrl+Shift+F").c_str(),
                        d.showPerformance)) {
        d.showPerformance = true;
        d.requestPerformanceFocus = true;
        recentViews_.Touch("view.toggle.performance");
    }
    if (ImGui::MenuItem("Plan Docs", MenuShortcut(ctx, "view.toggle.plan_doc_viewer", "Ctrl+Shift+D").c_str(),
                        d.showPlanDocViewer)) {
        d.showPlanDocViewer = true;
        d.requestPlanDocViewerFocus = true;
        recentViews_.Touch("view.toggle.plan_doc_viewer");
    }
    ImGui::SeparatorText("Data");
    if (ImGui::MenuItem("Bulk Import", MenuShortcut(ctx, "view.toggle.bulk_import", "Ctrl+Shift+I").c_str(),
                        d.showBulkImport, !ctx.trackerUnreachable)) {
        d.showBulkImport = true;
        d.requestBulkImportFocus = true;
        recentViews_.Touch("view.toggle.bulk_import");
    }
    if (ImGui::MenuItem("Bulk Export", MenuShortcut(ctx, "view.toggle.bulk_export", "Ctrl+Shift+X").c_str(),
                        d.showBulkExport)) {
        d.showBulkExport = true;
        d.requestBulkExportFocus = true;
        recentViews_.Touch("view.toggle.bulk_export");
    }
    ImGui::SeparatorText("System");
    if (ImGui::MenuItem("Notifications", MenuShortcut(ctx, "view.toggle.notifications", "Ctrl+Shift+Y").c_str(),
                        d.showNotificationCenterWindow)) {
        d.showNotificationCenterWindow = true;
        d.requestNotificationCenterFocus = true;
        recentViews_.Touch("view.toggle.notifications");
    }
    if (ImGui::MenuItem("Issues That Left Views", nullptr, d.showLeftViewHistory)) {
        d.showLeftViewHistory = true;
        d.requestLeftViewHistoryFocus = true;
        recentViews_.Touch("view.toggle.left_view_history");
    }
    if (ImGui::MenuItem("Preferences", MenuShortcut(ctx, "view.toggle.preferences", "Ctrl+,").c_str(),
                        d.showPreferences)) {
        d.showPreferences = true;
        d.requestPreferencesFocus = true;
        recentViews_.Touch("view.toggle.preferences");
    }
#if defined(SMATCHET_WITH_MCP)
    if (ImGui::MenuItem("MCP Server", MenuShortcut(ctx, "view.toggle.mcp_server", "Ctrl+Shift+K").c_str(),
                        d.showMcpServerWindow, !ctx.trackerUnreachable)) {
        d.showMcpServerWindow = true;
        d.requestMcpServerFocus = true;
        recentViews_.Touch("view.toggle.mcp_server");
    }
#endif
#if defined(SMATCHET_WITH_AI)
    if (ImGui::MenuItem("Assistant", MenuShortcut(ctx, "view.assistant", "Ctrl+Shift+A").c_str(),
                        d.assistantPanelOpen)) {
        d.assistantPanelOpen = true;
        d.requestAssistantFocus = true;
        // Registered alias of view.assistant — satisfies the LRU's view.toggle.* filter
        // AND dispatches (the previous unregistered id silently failed from Recents).
        recentViews_.Touch("view.toggle.assistant");
    }
#endif
#if defined(SMATCHET_WITH_LUA_AUTOMATION)
    if (ImGui::MenuItem("Scripts & Actions", MenuShortcut(ctx, "view.toggle.scripts", "Ctrl+Shift+L").c_str(),
                        d.showLuaAutomationWindow)) {
        d.showLuaAutomationWindow = true;
        d.requestLuaAutomationFocus = true;
        d.requestScriptingEditorTabFocus = true;
        recentViews_.Touch("view.toggle.scripts");
    }
#endif
}

#if defined(SMATCHET_WITH_LUA_AUTOMATION)
// Run menu for the Lua automation entry. Owns its own begin-menu and end-menu calls.
void SmatchetUI::drawMenuBarRunMenu(MainMenuDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (ImGui::BeginMenu("Run")) {
        if (ImGui::MenuItem("Scripts & Actions...")) {
            d.showLuaAutomationWindow = true;
            d.requestLuaAutomationFocus = true;
            d.requestScriptingEditorTabFocus = true;
        }
        ImGui::EndMenu();
    }
}
#endif

// Tools menu — stays enabled when the tracker gate is locked, but the MCP entry inside is
// disabled. Owns its own BeginMenu/EndMenu pair (and the inner BeginDisabled/EndDisabled).
void SmatchetUI::drawMenuBarToolsMenu(MainMenuDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    if (ImGui::BeginMenu("Tools")) {
        if (ImGui::MenuItem("Preferences...", MenuShortcut(ctx, "view.toggle.preferences", "Ctrl+,").c_str())) {
            d.showPreferences = true;
            d.requestPreferencesFocus = true;
        }
#if defined(SMATCHET_WITH_MCP)
        if (ctx.trackerUnreachable)
            ImGui::BeginDisabled();
        if (ImGui::MenuItem("MCP Server...")) {
            d.showMcpServerWindow = true;
            d.requestMcpServerFocus = true;
        }
        if (ctx.trackerUnreachable)
            ImGui::EndDisabled();
#endif
        ImGui::EndMenu();
    }
}

// Help menu with the Check-for-Updates, Report-a-Bug and About items. Owns its own
// begin-menu and end-menu calls. The menu itself is NOT wrapped in the caller's
// tracker-locked BeginDisabled bracket — the two tracker-dependent items disable
// themselves here (same shape as drawMenuBarToolsMenu) so About stays reachable.
void SmatchetUI::drawMenuBarHelpMenu(MainMenuDrawCtx& ctx) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;
    if (ImGui::BeginMenu("Help")) {
        // Outside the tracker-locked bracket: the keys are worth reading before the first connection.
        if (ImGui::MenuItem("Keyboard Shortcuts...", MenuShortcut(ctx, "app.shortcuts.open", "").c_str())) {
            smatchet::ui::OpenShortcutEditor(d);
        }
        if (ctx.trackerLocked)
            ImGui::BeginDisabled();
        if (ImGui::MenuItem("Check for Updates...", nullptr, false, !d.appUpdateCheckInFlight)) {
            smatchet::ui_detail::StartAppUpdateCheck(d, app, true);
        }
        if (ImGui::MenuItem("Report a Bug...",
                            MenuShortcut(ctx, "app.bug_report.open", d.cfg.BugReportHotkey.c_str()).c_str())) {
            d.showBugReport = true;
            d.bugReportOpenLatch = true;
            // Opener owns the screenshot toggle — seed from config (the modal no longer does).
            d.bugReportInclScreenshot = d.cfg.BugReportScreenshotDefault;
        }
        if (ctx.trackerLocked)
            ImGui::EndDisabled();
        ImGui::Separator();
        // Empty fallback, not nullptr: MenuShortcut returns std::string(fallback), and
        // About ships with no default binding — only a user rebind shows a hint.
        if (ImGui::MenuItem("About Smatchet...", MenuShortcut(ctx, "app.about.open", "").c_str())) {
            d.showAbout = true;
            d.aboutOpenLatch = true;
        }
        ImGui::EndMenu();
    }
}

// Command-palette launcher anchored to the right of the menu bar (INPUT_UX_AUDIT.md #23). It looks like
// a search box but holds no text: a click (or its shortcut, Ctrl+Shift+P by default) opens the palette,
// whose own filter takes the typing, so there is only ever one box with the query in it.
void SmatchetUI::drawMenuBarInlinePalette(MainMenuDrawCtx& ctx) {
    constexpr float kInlineMaxWidthPx = 640.0f;
    constexpr float kInlineMinWidthPx = 200.0f;
    constexpr float kRightReservedPx = 140.0f;
    const float menuRightEdge = ImGui::GetCursorPosX();
    const float rightLimit = ImGui::GetWindowContentRegionMax().x - kRightReservedPx;
    const float availW = (std::max)(0.0f, rightLimit - menuRightEdge);
    if (availW < kInlineMinWidthPx) {
        return;
    }
    const float boxW = (std::min)(kInlineMaxWidthPx, availW * 0.55f);
    const float xPad = (availW - boxW) * 0.5f;
    ImGui::SetCursorPosX(menuRightEdge + xPad);
    // Placeholder says COMMANDS explicitly so this box is not mistaken for the top grid header search
    // box (issue search) — each search entry point states what it searches (M7). The key is the live
    // binding, so a rebind shows at once.
    const std::string key = MenuShortcut(ctx, "ui.command_palette", "Ctrl+Shift+P");
    const std::string hint =
        key.empty() ? std::string(SmatchetLocalization::T("menubar.palette_launcher", "Search commands, not issues"))
                    : SmatchetLocalization::Format("menubar.palette_launcher_key", "Search commands, not issues (%s)",
                                                   key.c_str());
    const ImVec2 framePad(6.0f, 2.0f);
    const ImVec2 boxSize(boxW, ImGui::GetTextLineHeight() + framePad.y * 2.0f);
    const ImVec2 boxMin = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##cmd-palette-launcher", boxSize);
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    // The palette draws before the menu bar and usually holds the active item, so the hover that counts is
    // last frame's, read past that active item: a click here must not count as a click outside the palette.
    if (hovered) {
        commandPalette_.KeepOpenOnClick();
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
    if (clicked) {
        // Already open: keep what is typed (and the scope) and give the search box the keyboard back.
        if (commandPalette_.IsOpen()) {
            commandPalette_.FocusFilterInput();
        } else {
            commandPalette_.Open();
        }
    }
    // Drawn as the input it replaces: a frame with the placeholder in the disabled text colour.
    const ImVec2 boxMax(boxMin.x + boxSize.x, boxMin.y + boxSize.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(boxMin, boxMax, ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg),
                      ImGui::GetStyle().FrameRounding);
    ImGui::RenderNavCursor(ImRect(boxMin, boxMax), ImGui::GetItemID());
    dl->PushClipRect(boxMin, boxMax, true);
    dl->AddText(ImVec2(boxMin.x + framePad.x, boxMin.y + framePad.y), ImGui::GetColorU32(ImGuiCol_TextDisabled),
                hint.c_str());
    dl->PopClipRect();
}
