#ifndef SMATCHET_COMMANDS_COMMAND_PALETTE_UI_H
#define SMATCHET_COMMANDS_COMMAND_PALETTE_UI_H

// Ctrl+Shift+P command palette modal.
// See docs/plans/shipped/command-system-plan.md §"Command Palette".
// This header includes only imgui.h — no GLFW / OpenGL / Win32 — so it
// compiles into both SmatchetStandalone and SmatchetCore_DX12 (Unreal).

#include "Commands/Command.h"
#include "Commands/PaletteRowsPure.h"
#include "TextMatchPure.h"

#include <memory>
#include <string>
#include <vector>

#include "imgui.h"

class AppController;
struct Keybinding; // global-namespace, from Config/KeybindingsConfig.h (borrowed by pointer)

namespace smatchet {
namespace cmd {

/// One view the palette's "Switch to view" scope lists (INPUT_UX_AUDIT.md #65): picked by Name, activated by Id
/// through view.activate. A copy, taken when the scope opens, so the palette never points into the view store.
struct ViewSwitchEntry {
    std::string Id;
    std::string Name;
};

class CommandPaletteUi {
  public:
    /// Open/close the palette programmatically (also toggled by Ctrl+Shift+P in Draw). Close is the
    /// cancel path: the keyboard, and the caret if a text field had it, go back to where they were
    /// when the palette opened (#24). A command that ran closes the palette without that, since the
    /// command may have moved the user on.
    void Open();
    void Close();
    bool IsOpen() const { return open_; }

    /// Replace the filter text without changing open/closed state.
    /// Used by the inline Command Palette input field in the menu bar
    /// so typing into the bar opens + pre-filters the palette.
    void SetFilterText(const char* query);

    /// Re-arm keyboard focus on the filter input for the next Draw. Open() already
    /// does this, but the auto-focus is otherwise tied to the palette WINDOW
    /// appearing: once another window (the first-run Preferences surface, a modal)
    /// takes focus afterwards, the input goes inactive and never regains focus on
    /// its own. Idempotent, and a no-op while the palette is closed.
    void FocusFilterInput() { focusFilterPending_ = true; }

    /// A click in this frame or the next one is not a click outside the palette. For other controls
    /// that drive the palette (the menu-bar command box): call it while the control is hovered, so the
    /// click on it does not close the palette it is about to fill, whichever is drawn first.
    void KeepOpenOnClick() { keepOpenOnClickUntilFrame_ = ImGui::GetFrameCount() + 1; }

    /// Restrict the palette to commands whose id starts with `prefix`, shown to the
    /// user as `label` (e.g. "Views") — the "Open View..." funnel pre-scopes with this
    /// instead of stuffing the literal `view.toggle.` id into the search box (P2-M7).
    /// Cleared by Open()/Close(); the user types WITHIN the scope.
    void SetCategoryPrefix(const char* prefix, const char* label);

    /// Open the palette on its "Switch to view" scope (INPUT_UX_AUDIT.md #65): the rows are `views`, listed and
    /// matched by Name, and the picked row runs view.activate with its id, the path the CLI, MCP and Lua use.
    /// `activeId` marks the current view. The list is a copy taken now; Open(), Close() and
    /// SetCategoryPrefix() leave the scope.
    void OpenViewSwitcher(std::vector<ViewSwitchEntry> views, const std::string& activeId);
    bool IsViewSwitcher() const { return viewSwitcher_; }

    /// The view id behind listed row `i` on the "Switch to view" scope ("" past the end, or on another scope).
    /// Test-observability accessor.
    const char* FilteredViewId(int i) const;

    /// Read the current filter buffer (NUL-terminated). Test-observability accessor
    /// for the inline typing -> filter path (bucket-E coverage); zero-cost inline,
    /// not on any per-frame/render path. See tests/ui/command_palette_inline_typing.test.cpp.
    const char* FilterText() const { return filterBuf_; }

    /// Index of the highlighted row in the filtered list. Test-observability accessor.
    int SelectedIndex() const { return selected_; }

    /// The listed rows, best match first: their count, the command id of row `i` ("" past the end) and how
    /// many marked runs the row's title draws. Test-observability accessors.
    int FilteredCount() const;
    const char* FilteredName(int i) const;
    std::size_t FilteredTitleRangeCount(int i) const;

    /// The line shown for the last failed dispatch ("Could not run: ..."), kept until the
    /// next input; empty when the last run succeeded. Test-observability accessor.
    const std::string& DispatchError() const { return dispatchError_; }

    /// True while the required-argument form is showing. Test-observability accessor.
    bool IsArgFormOpen() const { return argFormStep_ >= 0; }

    /// How many rows at the top of the list are recently run commands, listed under a
    /// "Recent" label (0 under a query, which ranks everything together). Test-observability accessor.
    int RecentCount() const { return recentCount_; }

    /// Call once per frame from SmatchetUI::Draw. Handles Ctrl+Shift+P detection,
    /// renders the BeginPopupModal, and dispatches the selected command.
    void Draw(AppController& app);

    /// Borrow the active keybinding table for the frame so rows can surface their bound
    /// combo. SmatchetUI re-points this each Draw from d.cfg.Keybindings.Bindings; the
    /// pointer is not owned and must outlive the next Draw. Null = no combo surfacing.
    void SetKeybindings(const std::vector<Keybinding>* binds) { keybindings_ = binds; }

    /// Poll-and-clear the latched "Set shortcut…" request: the command id whose row
    /// right-click menu fired the item since the last call (empty = none). SmatchetUI
    /// polls this each frame to drive the shared quick-bind modal.
    std::string TakeQuickBindRequest();

  private:
    bool open_ = false;
    /// Who had the keyboard when the palette opened (a smatchet::ui::FocusOpener, held as its two ids so
    /// this header stays below Ui/ in the include layers); given it back by Close().
    unsigned int openerWindow_ = 0;
    unsigned int openerTextField_ = 0;
    void closePalette(bool returnFocus);
    /// Pending "focus the filter input on the next Draw" latch (see FocusFilterInput()).
    bool focusFilterPending_ = false;
    /// Frame Open() ran on: the click that opened the palette must not count as a click outside it.
    int openedFrame_ = -1;
    /// Last frame a click does not close the palette (see KeepOpenOnClick()).
    int keepOpenOnClickUntilFrame_ = -1;
    /// Set when a popup or combo of the palette was open at the end of the last frame. Esc and Enter
    /// close that popup first (ImGui closes it before the palette draws), so they must not also act on
    /// the palette in that frame.
    bool popupOpenLastFrame_ = false;

    /// Borrowed (non-owning) keybinding table for combo surfacing; re-pointed each frame.
    const std::vector<Keybinding>* keybindings_ = nullptr;
    /// One-shot latch set by a row's "Set shortcut…" item; drained by TakeQuickBindRequest().
    std::string requestQuickBindCommandId_;

    /// Text filter buffer.
    char filterBuf_[256] = {};

    /// Optional command-id prefix scope + its human label (see SetCategoryPrefix).
    std::string categoryPrefix_;
    std::string categoryLabel_;

    /// "Switch to view" scope (see OpenViewSwitcher): the views it lists, the active one, and the view id behind
    /// each row of `filtered_` (parallel to it while the scope is on).
    bool viewSwitcher_ = false;
    std::vector<ViewSwitchEntry> switchViews_;
    std::string switchActiveId_;
    std::vector<std::string> filteredViewIds_;
    textmatch::Scratch switchScratch_;

    /// Leave any scope (a category prefix or the view switcher) for the whole command list.
    void clearScope();

    /// `filtered_` for the "Switch to view" scope: one view.activate row per listed view, titled by its Name.
    void rebuildViewRows();

    /// Index into the current filtered list.
    int selected_ = 0;
    /// Rows at the top of `filtered_` that are recents (empty query only); see RecentCount().
    int recentCount_ = 0;
    /// Rows the list showed last frame, less one: how far PageUp / PageDown move the highlight.
    int pageRows_ = 1;
    /// Set when `filtered_` must be rebuilt on the next Draw (opened, query replaced, scope changed).
    /// A query that matches nothing leaves `filtered_` empty, so emptiness cannot be the signal.
    bool listStale_ = true;
    /// One-shot "bring the selected row into view" latch, set only when the selection
    /// moves by keyboard or the list is re-ranked. Scrolling to the selection every
    /// frame would fight the mouse wheel and the scrollbar.
    bool scrollToSelected_ = false;

    /// The localized line for the last failed dispatch, formatted once when it fails
    /// (empty = no failure to show). A failed run keeps the palette and any argument
    /// form open so the input can be corrected and re-run.
    std::string dispatchError_;

    /// If a required-arg form is active, holds the param index being collected.
    int argFormStep_ = -1;
    /// One-shot "focus the first argument field" latch: set when the form opens and
    /// after a failed run, so the caret is where the correction goes.
    bool argFocusPending_ = false;
    /// Per-param input buffers (one per ParamSpec, allocated when arg form opens).
    std::vector<std::vector<char>> argFormBufs_;
    /// What each buffer was seeded with (the parameter's default, or ""): a value left as seeded is not
    /// typed input an outside click would throw away.
    std::vector<std::string> argFormSeeds_;
    /// Set while drawing the form when the keyboard is on an argument field this frame (focused, active,
    /// or just left by Enter): only then does Enter run the form.
    bool argKeyboardOnField_ = false;
    /// The command being arg-prompted.
    Command argFormCmd_;

    /// #1703 deferred-dispatch latch. dispatchSelected() / drawArgForm()'s "Run"
    /// run INSIDE the palette's ImGui::Begin("##cmdpalette")/End() scope;
    /// dispatching a command there corrupts the ImGui window stack when the
    /// command touches it (a mid-frame Begin/End imbalance — Pillar-3 abort,
    /// seed 424242). Instead they latch here and Draw() drains the latch at
    /// top-of-frame, OUTSIDE the palette's Begin/End — mirroring the ViewState
    /// top-of-Draw deferral latch mandated by Source/Core/src/Ui/AGENTS.md.
    /// Args are a shared_ptr<json> (null = empty-object) to keep json_fwd-only
    /// header hygiene (see Command.h).
    bool hasPendingDispatch_ = false;
    std::string pendingDispatchName_;
    std::shared_ptr<nlohmann::json> pendingDispatchArgs_;
    bool pendingDispatchDestructive_ = false;
    /// The latched run is a view switcher row: it is listed in recents as view.switcher, not view.activate.
    bool pendingDispatchViewRow_ = false;

    /// Filtered command list for the current frame.
    std::vector<Command> filtered_;

    /// What matched the query in each `filtered_` row (parallel to it; empty ranges with no query).
    struct RowRanges {
        std::vector<textmatch::ByteRange> Title;
        std::vector<textmatch::ByteRange> Summary;
        bool Exact = false; // every word occurred as written
    };
    std::vector<RowRanges> filteredRanges_;

    /// Recent commands listed first with no query, and boosted under one.
    static constexpr std::size_t kRecentCount = 8;

    /// Populate `filtered_` from the registry based on `filterBuf_`.
    void rebuildFiltered(AppController& app);

    /// `filtered_` / `filteredRanges_` for a non-empty query, ranked (consumes `all`).
    void rankByQuery(const textmatch::Query& query, std::vector<Command>& all, const std::vector<std::string>& recents);

    /// One row's title and summary with the matched letters marked, at the row's text origin.
    void drawRowText(int row, const std::string& primary, const std::string& summary, const PaletteRowLayout& layout,
                     const ImVec2& pos) const;

    /// Share a row's width between its parts (LayoutPaletteRow over their measured widths; `id` and `combo` may be
    /// empty), and draw the id and the shortcut where it put them.
    static PaletteRowLayout layoutRow(const std::string& primary, const std::string& summary, const std::string& id,
                                      const std::string& combo, float rowWidth);
    static void drawRowIdAndCombo(const std::string& id, const std::string& combo, const PaletteRowLayout& layout);

    /// Dispatch the currently-selected command (or show arg form for required params).
    void dispatchSelected();
    /// Show the argument form for `cmd`, each field seeded with its parameter's default.
    void openArgForm(const Command& cmd);

    /// Drain the #1703 deferred-dispatch latch: run the latched command, then Close()
    /// on success or keep the palette open with dispatchError_ set on failure.
    /// Called at the top of Draw(), before the palette's Begin(), so any command
    /// that touches the ImGui window stack runs at a clean nesting level.
    void drainPendingDispatch(AppController& app);

    /// Render the required-args input form for argFormCmd_.
    void drawArgForm();

    /// One argument's input: a combo for a parameter with a fixed set of values (Enum, or Bool),
    /// otherwise a text field whose hint is the parameter's description. True when it changed.
    bool drawArgInput(std::size_t i);

    /// The form's footer: Run (disabled until every required argument has a value, with a tooltip
    /// saying which are missing), Back to the list, and the Enter / Esc keys for both.
    void drawArgFormButtons();

    /// Leave the argument form for the command list, keeping the query.
    void backToList();

    /// Close on a left click outside the palette, unless a popup is up or argument values are typed.
    void closeOnOutsideClick();

    /// The list's empty state: what matched nothing and, under a category scope, a way out of it.
    void drawNoMatch();

    /// Move the highlight by the list keys (Up/Down wrap at the ends, PageUp/PageDown, Ctrl+Home/End).
    void moveSelectionByKeys(const ImGuiIO& io);

    /// Render dispatchError_ as wrapped error text; no-op when there is none.
    void drawDispatchError() const;

    /// Up/Down selection + Enter/Escape dispatch for the command list (split out of Draw for
    /// function-size compliance; runs inside the active palette Begin scope).
    void handleListNavigation(const ImGuiIO& io);

    /// Scrollable command-list child window (owns its own BeginChild/EndChild pair).
    void drawCommandList(const ImGuiIO& io);
};

} // namespace cmd
} // namespace smatchet

#endif // SMATCHET_COMMANDS_COMMAND_PALETTE_UI_H
