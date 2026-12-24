// SMATCHET_DEVIATION(rule=tu-line-ceiling; reason=Views editor TU over the 1,200-line advisory ceiling; split in debt 2026-10-03-ui-tu-ceiling-splits; owner=orchestrator; revisit=2027-04-30)
#include "SmatchetUI.h"

#include "SmatchetViewsDashboardUi_detail.h"
#include "SmatchetAutocompleteUi.h"
#include "AppController.h"
#include "Views.h"
#include "ViewColumnsPure.h"
#include "ConfigManager.h"
#include "Config/KeybindingsConfig.h" // BoundHotkeyDisplay
#include "ConfigSaveWorker.h"
#include "DataFreshnessCue.h"
#include "JiraBackendInstancesPure.h"
#include "SmatchetUiSession.h"
#include "GridPane.h"
#include "Ui/SmatchetGridPaneWindows.h"
#include "SmatchetWindowExpand.h"
#include "SmatchetToast.h"
#include "SmatchetLocalization.h"
#include "Tracker/JqlQueryValidatePure.h"
#include "Ui/SmatchetInlineError.h"
#include "SmatchetTheme.h"
#include "Ui/SmatchetDestructiveButton.h"
#include "SmatchetDragCheckbox.h"
#include "StringUtil.h"
#include "TrackerFieldSchema.h"
#include "Logger.h"
#include "Ui/SmatchetIconButtons.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetMatchHighlight.h"
#include "Ui/SmatchetSecretInput.h"
#include "Ui/SmatchetViewSwitchTooltip.h"
#include "ViewPickerPure.h"
#include "TextMatchPure.h"

#include "IconsFontAwesome6.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "Ui/SmatchetDialogScope.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <functional>
#include <string>
#include <unordered_set>
#include <memory>
#include <vector>

using SmatchetViewsDashboardUiDetail::CategorizeAvailableFields;
using SmatchetViewsDashboardUiDetail::CategorizedFields;
using SmatchetViewsDashboardUiDetail::PrettyColumnLabel;

namespace {

// One enum value per editor tab. Persisted in UiDrawSession::viewsActiveTab.
enum ViewsEditorTab : int {
    Tab_Filter = 0,
    Tab_Fields = 1,
    Tab_Columns = 2,
    Tab_Sort = 3,
};

// Load the Views editor's draft from a saved view: d.viewDraft (and its rebase ancestor
// d.viewDraftBase) become copies of `view`, and the ImGui text buffers are re-seeded as display
// mirrors of it. Resets autocomplete state too. See UiDrawSession::viewDraft.
void LoadBuffersFromView(UiDrawSession& d, const ViewDefinition& view) {
    std::memset(d.fieldSearchBuf, 0, sizeof(d.fieldSearchBuf));
    TrackerQueryAcp_ResetForNewText(d.viewJqlEditor);

    d.viewDraft = view;
    d.viewDraftBase = view;
    d.viewDraftId = view.Id;
    SmatchetViewsDashboardUiDetail::CopyStringToBuffer(d.viewNameBuf, view.Name);
    SmatchetViewsDashboardUiDetail::CopyStringToBuffer(d.viewJqlEditor.buf, view.Jql);
    d.selectedColumnOrderIndex = -1;
    // viewsHasOriginalSnapshot is the grid query strip's pre-edit copy of the view. Reloading the
    // editor from the same view (its Discard) must keep it while the strip is up, or the strip's
    // Discard has nothing to restore and the layout autosave cannot write the view. A snapshot of
    // another view is stale here and goes.
    if (d.viewsHasOriginalSnapshot && d.viewsOriginalSnapshot.Id != view.Id) {
        d.viewsHasOriginalSnapshot = false;
    }
    d.viewsKeyboardReorderRow = -1;
    d.viewsTitleEditing = false;
}

// Only Jira queries are JQL: the other backends take field:value filters, where an apostrophe and a word
// such as "in" are plain text.
bool ViewsQueryIsJql(const UiDrawSession& d) {
    return smatchet::tracker::BackendIndexFromType(d.cfg.TrackerType) == smatchet::tracker::kBackendJira;
}

TrackerParseExplain::ParseMessage CheckViewsQuery(const std::string& query, bool isJql,
                                                  const std::vector<TrackerField>* catalog) {
    return JqlQueryValidate::ValidateQuery(
        query, isJql ? JqlQueryValidate::QueryDialect::Jql : JqlQueryValidate::QueryDialect::FieldValue, catalog);
}

// Bring the editor draft in line with the active view before anything reads it: reload on a
// view switch, otherwise rebase it onto whatever the saved view became since the last sync
// (grid column drag / resize / sort, Sort tab, grid search query, view.* commands). A part the
// user edited in the editor keeps the user's value; everything else follows the saved view.
void SyncViewsEditorDraft(UiDrawSession& d, const ViewDefinition& active) {
    if (d.viewDraftId != active.Id) {
        LoadBuffersFromView(d, active);
        return;
    }
    const ViewDraftRebaseResult rebased = RebaseViewDraft(d.viewDraft, d.viewDraftBase, active);
    // The inline title editor commits to the draft only on Enter/deactivate, so mid-rename the
    // draft still equals its base; leave the buffer the user is typing into alone.
    if (rebased.NameAdopted && !d.viewsTitleEditing) {
        SmatchetViewsDashboardUiDetail::CopyStringToBuffer(d.viewNameBuf, d.viewDraft.Name);
    }
    if (rebased.JqlAdopted) {
        SmatchetViewsDashboardUiDetail::CopyStringToBuffer(d.viewJqlEditor.buf, d.viewDraft.Jql);
    }
}

} // namespace

// Shared per-frame state for the drawViewsDashboardWindow section helpers (function-size
// decomposition). Constructed once at the top of drawViewsDashboardWindow from orchestrator-
// owned locals; passed by reference into each section helper. The action closures (apply,
// discard, activate, create) are captured once here so the tab bodies stay layout-only.
struct ViewsDashboardDrawCtx {
    AppController& app;
    UiDrawSession& d;
    const ViewsStore& store;
    const ViewDefinition* activeView;
    // Sidebar layout, computed once in the orchestrator and consumed by drawViewsSidebar.
    float sidebarWidth;
    std::function<bool()> applyAndSync; // false: refused, nothing was saved
    std::function<void()> discardChanges;
    std::function<void()> createNewView;
    std::function<void(const std::string&)> requestActivate;
    std::function<void(const std::string&)> activateView;
};

namespace {

// The right-click menu of one views-sidebar row: rename, duplicate, delete.
void DrawViewsSidebarRowMenu(ViewsDashboardDrawCtx& ctx, const ViewDefinition& view) {
    UiDrawSession& d = ctx.d;
    if (!ImGui::BeginPopupContextItem("##ViewRowMenu")) {
        return;
    }
    if (ImGui::MenuItem("Rename...")) {
        // DR13b: the inline title editor is bound to the ACTIVE view, so a rename must
        // switch to the right-clicked row first. A dirty editor defers that switch behind
        // the discard-confirm; arming the rename here would rename the still-active
        // (wrong) view. Begin editing only once a clean switch has actually landed.
        if (view.Id == ctx.activeView->Id) {
            d.viewsTitleEditing = true;
        } else {
            const std::string id = view.Id;
            ctx.requestActivate(id);
            if (!d.viewsShowDiscardConfirm) {
                d.viewsTitleEditing = true;
            }
        }
    }
    if (ImGui::MenuItem("Duplicate")) {
        // DEFERRED create (Pillar 3 crash fix): creating here would reallocate
        // store.Views WHILE the sidebar iterates it (and dangle ctx.activeView for
        // the rest of the frame). Copy the payload now; apply next frame.
        ViewDefinition dup = view;
        dup.Id.clear();
        dup.Name = view.Name + " (copy)";
        d.viewsPendingCreate = true;
        d.viewsPendingCreatePayload = std::move(dup);
        d.viewsPendingCreateToastTitle = "View duplicated";
        d.viewsPendingCreateToastMs = 1500;
        d.viewsPendingCreateAdoptCfg = false;
    }
    ImGui::Separator();
    const bool canDelete = ctx.store.Views.size() > 1;
    if (!canDelete) {
        ImGui::BeginDisabled();
    }
    if (ImGui::MenuItem("Delete view...")) {
        // DR13b: delete targets the RIGHT-CLICKED view id, independent of which view is
        // active or whether the active view's editor is dirty. Previously this force-
        // activated the row (which a dirty editor defers) yet the confirm + latch still
        // targeted the active view — deleting the wrong view. Deleting a non-active view
        // leaves the current editing context untouched.
        d.viewsPendingDeleteId = view.Id;
        d.viewsShowDeleteConfirm = true;
    }
    if (!canDelete) {
        ImGui::EndDisabled();
    }
    ImGui::EndPopup();
}

// One views-sidebar row: "* " on the active view, then the name with the letters the search matched marked.
// The row's id is the view id, so it stays put while the search reorders the list.
// `highlighted`: the row the Up/Down keys in the search box picked, outlined in the keyboard-focus colour so it
// reads apart from the active view's selected fill; `scrollTo` brings it into view (only on the frame it moved).
void DrawViewsSidebarRow(ViewsDashboardDrawCtx& ctx, const ViewDefinition& view,
                         const std::vector<smatchet::textmatch::ByteRange>& nameRanges, bool highlighted,
                         bool scrollTo) {
    const bool isActive = (view.Id == ctx.activeView->Id);
    ImGui::PushID(view.Id.c_str());
    const char* marker = isActive ? "* " : "  ";
    const ImVec2 textPos = ImGui::GetCursorScreenPos();
    if (ImGui::SelectableRaw("##row", isActive, ImGuiSelectableFlags_AllowDoubleClick,
                             ImVec2(0.0f, ImGui::GetTextLineHeight()))) {
        const std::string id = view.Id;
        ctx.requestActivate(id);
    }
    if (highlighted) {
        ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                            ImGui::GetColorU32(ImGuiCol_NavCursor), 0.0f, 0, 2.0f);
        if (scrollTo && !ImGui::IsItemVisible()) {
            ImGui::SetScrollHereY(0.5f);
        }
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 textCol = ImGui::GetColorU32(ImGuiCol_Text);
    dl->AddText(textPos, textCol, marker);
    const ImVec2 namePos(textPos.x + ImGui::CalcTextSize(marker).x, textPos.y);
    SmatchetMatchHighlight::DrawText(dl, namePos, textCol, view.Name.c_str(), view.Name.c_str() + view.Name.size(),
                                     nameRanges.empty() ? nullptr : nameRanges.data(), nameRanges.size());
    DrawViewsSidebarRowMenu(ctx, view);
    ImGui::PopID();
}

} // namespace

void SmatchetUI::drawViewsSidebar(ViewsDashboardDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    const ViewsStore& store = ctx.store;

    ImGui::BeginChild("ViewsSidebar", ImVec2(ctx.sidebarWidth, 0), true);
    {
        ImGui::TextUnformatted("Views");
        ImGui::SameLine();
        const float btnW = ImGui::CalcTextSize("+ New").x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - btnW);
        if (ImGui::SmallButton("+ New")) {
            ctx.createNewView();
        }
        ImGui::Separator();
        ImGui::SetNextItemWidth(-FLT_MIN);
        // Up/Down highlight a row and a bare Enter opens it, as a click would; with no row highlighted Enter
        // opens the first view the search lists, and with nothing typed either it does nothing
        // (INPUT_UX_AUDIT.md #65). Ctrl+Enter stays the dashboard's Apply & Sync key. The history callback
        // keeps Up/Down with the box: without it ImGui's keyboard navigation would take the caret out of it.
        const bool searchEnter =
            ImGui::InputTextWithHint("##ViewsSidebarSearch", "Search views...", d.viewsSidebarSearchBuf,
                                     sizeof(d.viewsSidebarSearchBuf),
                                     ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory,
                                     [](ImGuiInputTextCallbackData*) { return 0; }) &&
            SmatchetTextInputCommittedWithEnter();
        const bool searchActive = ImGui::IsItemActive();
        // The pick belongs to the keyboard in the box: a new search lists other rows, and once the caret leaves
        // the box a later Enter must not open whatever row now sits at that index. (Enter itself deactivates the
        // box, and is read below with the pick it was pressed on.)
        if (ImGui::IsItemEdited() || (ImGui::IsItemDeactivated() && !searchEnter)) {
            d.viewsSidebarHighlight = -1;
        }
        if (ImGui::IsItemHovered()) {
            SmatchetViewSwitchTooltip::Show(
                SmatchetLocalization::T("views.sidebar_search_tooltip",
                                        "Up/Down pick a view; Enter opens it, or the first view listed."),
                d.cfg.Keybindings.Bindings);
        }
        ImGui::Spacing();

        // The shared matcher picks and orders the rows and marks the letters that matched (one-matcher plan).
        // Both kept across frames, so the per-frame scoring and the listed rows allocate nothing once the buffers
        // have grown (Ui AGENTS.md); only the query words are rebuilt while something is typed.
        static smatchet::textmatch::Scratch s_viewsSearchScratch; // UI thread only
        static smatchet::views::ViewListBuffers s_viewsListed;    // UI thread only
        smatchet::views::ListViewsForSearch(
            store.Views.size(), [&store](std::size_t i) -> const std::string& { return store.Views[i].Name; },
            d.viewsSidebarSearchBuf, s_viewsSearchScratch, s_viewsListed);
        const std::vector<smatchet::views::ListedView>& listed = s_viewsListed.Listed;
        const int listedCount = static_cast<int>(listed.size());
        // Views added, removed or reordered meanwhile move rows under the index: drop a pick that went stale.
        static std::size_t s_viewsListedFor = 0; // UI thread only: the listed count the pick was made in
        if (d.viewsSidebarHighlight >= 0 &&
            ((!searchActive && !searchEnter) || static_cast<std::size_t>(listedCount) != s_viewsListedFor)) {
            d.viewsSidebarHighlight = -1;
        }
        if (searchActive && ImGui::IsKeyPressed(ImGuiKey_DownArrow, true)) {
            d.viewsSidebarHighlight = smatchet::views::StepListHighlight(d.viewsSidebarHighlight, listedCount, +1);
            d.viewsSidebarScrollToHighlight = true;
        }
        if (searchActive && ImGui::IsKeyPressed(ImGuiKey_UpArrow, true)) {
            d.viewsSidebarHighlight = smatchet::views::StepListHighlight(d.viewsSidebarHighlight, listedCount, -1);
            d.viewsSidebarScrollToHighlight = true;
        }
        s_viewsListedFor = static_cast<std::size_t>(listedCount);
        if (searchEnter) {
            const int target = smatchet::views::ListEnterTarget(
                d.viewsSidebarHighlight, listedCount, smatchet::textmatch::MakeQuery(d.viewsSidebarSearchBuf).Empty());
            if (target >= 0) {
                const std::string id = store.Views[listed[static_cast<std::size_t>(target)].Index].Id;
                d.viewsSidebarHighlight = -1;
                ctx.requestActivate(id);
            }
        }

        ImGui::BeginChild("ViewsSidebarList", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()), false);
        for (int k = 0; k < listedCount; ++k) {
            const smatchet::views::ListedView& row = listed[static_cast<std::size_t>(k)];
            DrawViewsSidebarRow(ctx, store.Views[row.Index], row.NameRanges, k == d.viewsSidebarHighlight,
                                d.viewsSidebarScrollToHighlight);
        }
        d.viewsSidebarScrollToHighlight = false;
        ImGui::EndChild();

        // Footer line: count of saved views.
        ImGui::TextDisabled("%zu view%s", store.Views.size(), store.Views.size() == 1 ? "" : "s");
    }
    ImGui::EndChild();
}

// Slice 6 — the mobile drawer's saved-views section. Rebuilds the same ctx +
// action closures drawViewsDashboardWindow does and reuses drawViewsSidebar
// verbatim, so the drawer's view list, search, rename/duplicate/delete menu,
// and active marker all match the desktop Views sidebar. requestActivate is
// wrapped to also close the drawer once a view is picked. sidebarWidth is passed
// by the caller — the drawer path supplies its live content-region width; the
// modal-only path (drawMobileViewsModals) passes 0 because GetContentRegionAvail
// must not be queried there (it can run outside a live window → debug-ImGui
// assert), and drawViewsModals never reads sidebarWidth anyway.
ViewsDashboardDrawCtx SmatchetUI::buildMobileViewsCtx(AppController& app, UiDrawSession& d,
                                                      const ViewDefinition* activeView, float sidebarWidth) {
    const ViewsStore& store = ViewState.GetStoreMutable();
    auto applyAndSync = [this, &app, &d, activeView]() { return viewsApplyAndSync(app, d, activeView); };
    auto discardChanges = [this, &d]() { viewsDiscardChanges(d); };
    auto activateView = [this, &app, &d](const std::string& id) { viewsActivateView(app, d, id); };
    auto requestActivate = [this, &app, &d, activeView](const std::string& id) {
        viewsRequestActivate(app, d, activeView, id);
        // Close the drawer only on an immediate (clean) activation. A dirty switch
        // latches viewsShowDiscardConfirm and must keep the drawer open so the
        // confirm flow stays coherent (#1117) — the shell-level modal renders on top.
        if (!d.viewsShowDiscardConfirm) {
            d.mobileDrawerOpen = false;
        }
    };
    auto createNewView = [this, &app, &d, activeView]() { viewsCreateNewView(app, d, activeView); };

    return ViewsDashboardDrawCtx{
        app,         d, store, activeView, sidebarWidth, applyAndSync, discardChanges, createNewView, requestActivate,
        activateView};
}

void SmatchetUI::drawMobileDrawerViews(AppController& app, UiDrawSession& d) {
    ViewState.EnsureLoaded(d.cfg);
    const ViewDefinition* activeView = ViewState.GetActiveView();
    if (!activeView) {
        ImGui::TextDisabled("No views available.");
        return;
    }
    SyncViewsEditorDraft(d, *activeView);

    ViewsDashboardDrawCtx ctx = buildMobileViewsCtx(app, d, activeView, ImGui::GetContentRegionAvail().x);
    drawViewsSidebar(ctx);
}

// P1.2 — touch view quick-switcher band: a horizontal-scroll strip of saved-view tabs shown in
// the grid area (between the app bar and the content dock) so switching saved views needs no
// drawer trip or desktop menu bar. The active view is highlighted; a tap routes through the same
// dirty-aware viewsRequestActivate the drawer uses — a dirty switch latches the shell-level
// discard-confirm modal, kept rendering every frame by drawMobileViewsModals. A trailing "+"
// reuses viewsCreateNewView (deferred-create latch). Both helpers dereference *activeView, so the
// band is skipped when there is no active view. The chosen tab id is applied AFTER the loop so no
// store/activeView reference is used across a potential activation mutation. Mobile-only path.
void SmatchetUI::drawMobileViewQuickSwitcher(AppController& app, UiDrawSession& d, float bandHeight) {
    ViewState.EnsureLoaded(d.cfg);
    const ViewsStore& store = ViewState.GetStoreMutable();
    const ViewDefinition* activeView = ViewState.GetActiveView();
    if (!activeView) {
        return;
    }
    const std::string& activeId = activeView->Id;

    std::string requestedId; // a tap latches the target id; activation runs after the loop
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, ImGui::GetStyle().ItemSpacing.y));
    if (ImGui::BeginChild("##MobileViewSwitcher", ImVec2(0.0f, bandHeight), false,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
        for (std::size_t i = 0; i < store.Views.size(); ++i) {
            const ViewDefinition& v = store.Views[i];
            if (i > 0) {
                ImGui::SameLine();
            }
            const bool active = (v.Id == activeId);
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
            }
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Button(v.Name.c_str()) && v.Id != activeId) {
                requestedId = v.Id;
            }
            ImGui::PopID();
            if (active) {
                ImGui::PopStyleColor();
            }
        }
        if (!store.Views.empty()) {
            ImGui::SameLine();
        }
        if (ImGui::Button("+##MobileNewView")) {
            viewsCreateNewView(app, d, activeView); // deferred-create latch; consumed next frame
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    if (!requestedId.empty()) {
        viewsRequestActivate(app, d, activeView, requestedId);
    }
}

void SmatchetUI::drawMobileViewsModals(AppController& app, UiDrawSession& d) {
    // #1117: render the discard/delete-confirm popups regardless of drawer state. The drawer's
    // requestActivate latches viewsShowDiscardConfirm on a dirty switch, so the modal must be
    // driven from the always-rendered shell, not the drawer body. sidebarWidth is passed as 0:
    // this path can run outside a live window, so GetContentRegionAvail must not be queried, and
    // drawViewsModals never reads sidebarWidth.
    ViewState.EnsureLoaded(d.cfg);
    const ViewDefinition* activeView = ViewState.GetActiveView();
    if (!activeView) {
        return;
    }
    ViewsDashboardDrawCtx ctx = buildMobileViewsCtx(app, d, activeView, 0.0f);
    drawViewsModals(ctx);
}

void SmatchetUI::drawViewsEditorHeader(ViewsDashboardDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    const ViewsStore& store = ctx.store;
    const ViewDefinition* activeView = ctx.activeView;

    // Derived every frame against the live saved view (the draft was synced this frame by
    // drawViewsDashboardWindow), never a stored flag.
    const bool dirty = ViewDraftHasUnsavedEdits(d.viewDraft, *activeView);

    // Title row. The buffer is a display mirror of d.viewDraft.Name (see its doc comment) —
    // committing writes straight into the draft, no separate dirty flag to set.
    // The first frame of a rename: Rename... in the sidebar's row menu (or the mobile drawer's) leaves the
    // keyboard elsewhere, and the field only takes the caret in a focused window.
    static bool s_titleWasEditing = false; // UI thread only; one views editor
    const bool titleRenameStarted = d.viewsTitleEditing && !s_titleWasEditing;
    s_titleWasEditing = d.viewsTitleEditing;
    if (d.viewsTitleEditing) {
        // Rename swaps this field in with the caret in it and the name selected, so typing replaces it
        // (INPUT_UX_AUDIT.md #5). Enter, Tab or a click away keeps the new name; Esc puts the old one
        // back (the field restores the buffer). Either way the edit is over.
        if (titleRenameStarted) {
            ImGui::SetWindowFocus();
        }
        SmatchetInput::TextOptions titleOpts;
        titleOpts.focusOnAppear = true;
        titleOpts.selectAllOnFocus = true;
        titleOpts.trimOnCommit = true;
        ImGui::SetNextItemWidth(-260.0f);
        const SmatchetInput::TextResult title =
            SmatchetInput::TextBuf("##ViewTitle", d.viewNameBuf, sizeof(d.viewNameBuf), titleOpts);
        if (title.committed || title.reverted) {
            d.viewsTitleEditing = false;
            if (SmatchetViewsDashboardUiDetail::FitsBuffer(d.viewNameBuf, d.viewDraft.Name)) {
                d.viewDraft.Name = d.viewNameBuf;
            }
        }
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(d.viewDraft.Name.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Rename")) {
            d.viewsTitleEditing = true;
        }
        if (dirty) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.20f, 1.0f), "  unsaved");
        }
    }

    // Action buttons on a separate row below the title for a more compact header. The commit action
    // comes first and the destructive one last; the ViewsEditorHeader UI test pins the order.
    // The keys named here are read from the bindings, so a rebind (or an unbound key) shows at once.
    const std::string applyKey = BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "view.dashboard.apply");
    const std::string newViewKey = BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "view.dashboard.new_view");
    const std::string applyTip = applyKey.empty() ? std::string("Apply changes and sync issues.")
                                                  : "Apply changes and sync issues (" + applyKey + ").";
    if (SmatchetIconLeadingButton(ICON_FA_ARROWS_ROTATE, "Apply & Sync", applyTip.c_str())) {
        ctx.applyAndSync();
    }
    ImGui::SameLine();
    const bool disableDiscard = !dirty;
    if (disableDiscard) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Discard")) {
        ctx.discardChanges();
    }
    if (disableDiscard) {
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    const bool disableDelete = (store.Views.size() <= 1);
    if (disableDelete) {
        ImGui::BeginDisabled();
    }
    SmatchetPushDestructiveButtonColors();
    if (ImGui::Button("Delete view")) {
        d.viewsPendingDeleteId = activeView->Id; // DR13b: header button deletes the active view.
        d.viewsShowDeleteConfirm = true;
    }
    SmatchetPopDestructiveButtonColors();
    if (disableDelete) {
        ImGui::EndDisabled();
    }

    // Sub-row: status / sync hints.
    std::string hints = "Active view";
    if (!applyKey.empty()) {
        hints += "  ·  press " + applyKey + " to apply";
    }
    if (!newViewKey.empty()) {
        hints += "  ·  " + newViewKey + " to create a new view";
    }
    ImGui::TextDisabled("%s", hints.c_str());
    ImGui::Separator();
}

void SmatchetUI::drawViewsFilterTab(ViewsDashboardDrawCtx& ctx) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;

    if (ImGui::BeginTabItem("Filter")) {
        d.viewsActiveTab = Tab_Filter;
        ImGui::Spacing();
        ImGui::TextUnformatted("Name");
        ImGui::SetNextItemWidth(-FLT_MIN);
        // Buffer is a display mirror of d.viewDraft.Name — every keystroke lands directly on
        // the draft (column-view-save-simplification), no separate dirty flag to set.
        const bool nameFits = SmatchetViewsDashboardUiDetail::FitsBuffer(d.viewNameBuf, d.viewDraft.Name);
        if (ImGui::InputText("##ViewNameInput", d.viewNameBuf, sizeof(d.viewNameBuf),
                             nameFits ? ImGuiInputTextFlags_None : ImGuiInputTextFlags_ReadOnly) &&
            nameFits) {
            d.viewDraft.Name = d.viewNameBuf;
        }

        ImGui::Spacing();
        const bool isPlane = smatchet::tracker::IsPlaneBackendType(d.cfg.TrackerType);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(isPlane ? "Plane filter" : "JQL");
        ImGui::SameLine();
        const std::string currentJql(d.viewJqlEditor.buf);
        const bool disableOpenJql = currentJql.empty() || d.cfg.Domain.empty() || isPlane;
        if (disableOpenJql) {
            ImGui::BeginDisabled();
        }
        if (ImGui::SmallButton(isPlane ? "Open##Query" : "Open in browser")) {
            if (!isPlane) {
                // The buffer holds display names on Jira — hand the browser the id-canonical
                // query (names reverse-mapped) so the search matches what the view runs.
                app.OpenUrl(app.BuildJqlSearchUrl(d.cfg, TrackerQueryAcp_CanonicalQueryForApply(
                                                             d.cfg.TrackerType, *app.GetAvailableFields(),
                                                             app.GetAvailableUsers(), d.viewJqlEditor, currentJql)));
            }
        }
        if (disableOpenJql) {
            ImGui::EndDisabled();
        }

        // A stored query longer than the field is shown, not edited: the field holds only its start, and an edit
        // would save that start over the whole query.
        const bool queryFits = SmatchetViewsDashboardUiDetail::FitsBuffer(d.viewJqlEditor.buf, d.viewDraft.Jql);
        const std::string& beforeJql = currentJql;
        ImGui::BeginDisabled(!queryFits);
        SmatchetViewsDashboardUiDetail::DrawJqlQueryEditorEmbedded(app, d, d.viewJqlEditor);
        ImGui::EndDisabled();
        if (!queryFits) {
            ImGui::TextWrapped("%s", SmatchetLocalization::T("views.query_too_long",
                                                             "This query is too long to edit here. It still runs as "
                                                             "saved; change it with the view.update command."));
        }
        // Compare content, not just length — a same-length edit ("abc" -> "xyz") still counts (#6).
        // The cosmetic id->name rewrite consumes its flag here so it never touches the draft
        // (typing needs focus, the rewrite needs no focus — the two can't co-occur in a frame).
        const bool semanticRewrite = d.viewJqlEditor.jqlBufSemanticRewrite;
        d.viewJqlEditor.jqlBufSemanticRewrite = false;
        if (queryFits && !semanticRewrite && beforeJql != d.viewJqlEditor.buf) {
            // The buffer holds display names on Jira — persist the id-canonical query of
            // record (names reverse-mapped to account ids) into the draft, same conversion
            // the editor's Save used to apply once at commit time (BuildUpdatedView, now
            // gone — the draft IS what gets saved, so this must happen on every edit frame).
            d.viewDraft.Jql = TrackerQueryAcp_CanonicalQueryForApply(d.cfg.TrackerType, *app.GetAvailableFields(),
                                                                     app.GetAvailableUsers(), d.viewJqlEditor,
                                                                     std::string(d.viewJqlEditor.buf));
        }
        // What is wrong with the query, under the editor while the user types (#63). Checked again only when
        // the text changes: the scan is cheap but there is no reason to allocate for it every frame.
        static std::string s_checkedText;
        static bool s_checkedJql = false;
        static const void* s_checkedCatalog = nullptr;
        static std::size_t s_checkedCatalogSize = 0;
        static TrackerParseExplain::ParseMessage s_checkedProblem;
        const bool isJql = ViewsQueryIsJql(d);
        const std::shared_ptr<const std::vector<TrackerField>> catalog = isJql ? app.GetAvailableFields() : nullptr;
        const std::size_t catalogSize = catalog ? catalog->size() : 0;
        if (s_checkedJql != isJql || s_checkedCatalog != catalog.get() || s_checkedCatalogSize != catalogSize ||
            s_checkedText != d.viewJqlEditor.buf) {
            s_checkedJql = isJql;
            s_checkedCatalog = catalog.get();
            s_checkedCatalogSize = catalogSize;
            s_checkedText = d.viewJqlEditor.buf;
            s_checkedProblem = CheckViewsQuery(s_checkedText, isJql, catalog.get());
        }
        smatchet::ui::DrawInlineParseError(s_checkedProblem);
        ImGui::TextDisabled(isPlane
                                ? "field:value AND field:value  ·  Up/Down list  ·  Enter/Tab pick  ·  Esc close list"
                                : "JQL tokens + catalog  ·  Up/Down list  ·  Enter/Tab pick  ·  Esc close list");

        if (d.viewJqlEditor.jqlWantsApplyFromEnter) {
            d.viewJqlEditor.jqlWantsApplyFromEnter = false;
            // Ctrl+Enter is view.dashboard.apply unless the user moved it, and has then already run this frame. The
            // binding is the main Enter key only, not the keypad's.
            const std::vector<Keybinding>& binds = d.cfg.Keybindings.Bindings;
            const bool commandRan = ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Enter, false) &&
                                    std::any_of(binds.begin(), binds.end(), [](const Keybinding& b) {
                                        return b.CommandId == "view.dashboard.apply" && b.HasHotkey("Ctrl+Enter");
                                    });
            if (!commandRan) {
                ctx.applyAndSync();
            }
        }

        ImGui::EndTabItem();
    }
}

namespace {

// One collapsible field group (System / Custom) with a per-field selection checkbox. Extracted from
// the renderFieldGroup lambda in drawViewsFieldsTab (over-100-line decomposition); behaviour-identical.
// `selectedFieldSet` is a per-frame LOCAL working set (drawViewsFieldsTab), not stored session
// state — the caller applies the result onto d.viewDraft.Columns after all groups are drawn
// (ApplyFieldSelectionToDraftColumns), so no dirty flag is set here; dirty is derived.
void DrawViewsFieldGroup(const char* groupName, const std::vector<const TrackerField*>& fields,
                         std::unordered_set<std::string>& selectedFieldSet) {
    if (fields.empty()) {
        return;
    }
    const size_t selectedInGroup = static_cast<size_t>(std::count_if(
        fields.begin(), fields.end(), [&](const TrackerField* f) { return f && selectedFieldSet.count(f->Id); }));
    const std::string label = std::string(groupName) + " (" + std::to_string(selectedInGroup) + "/" +
                              std::to_string(fields.size()) + ")###grp_" + groupName;
    if (!ImGui::CollapsingHeader(label.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    for (const TrackerField* field : fields) {
        bool checked = selectedFieldSet.find(field->Id) != selectedFieldSet.end();
        const std::string checkboxId = "##ViewField_" + field->Id;
        // Drag-to-paint: press one row and drag down the group to tick (or clear) a whole run
        // of fields in one gesture instead of one click per field. The gesture is scoped to the
        // enclosing child, so it carries across the System/Custom group boundary.
        if (SmatchetDragCheckbox(checkboxId.c_str(), &checked)) {
            if (checked) {
                selectedFieldSet.insert(field->Id);
            } else {
                selectedFieldSet.erase(field->Id);
            }
        }
        ImGui::SameLine();
        ImGui::Text("%s (%s)", field->Name.c_str(), field->Id.c_str());
    }
}

// The "Basic fields" group: the locked ID row plus the six core Jira fields in fixed order. Extracted
// from drawViewsFieldsTab during the over-100-line decomposition. Behaviour is identical.
void DrawViewsBasicFieldsGroup(const UiDrawSession& d, const std::vector<const TrackerField*>& basicFields,
                               std::unordered_set<std::string>& selectedFieldSet) {
    // Basic group: ID (always selected, locked) + the six core Jira fields.
    const bool hasVisibleId = SmatchetViewsDashboardUiDetail::ContainsCaseInsensitive("id", d.fieldSearchBuf);
    if (basicFields.empty() && !hasVisibleId) {
        return;
    }
    // ID counts as 1; plus the selected fields in this group.
    const size_t selectedInGroup =
        1 + static_cast<size_t>(std::count_if(basicFields.begin(), basicFields.end(), [&](const TrackerField* f) {
            return f && selectedFieldSet.count(f->Id);
        }));
    const size_t total = basicFields.size() + 1;
    const std::string label =
        std::string("Basic fields (") + std::to_string(selectedInGroup) + "/" + std::to_string(total) + ")###grp_basic";
    if (!ImGui::CollapsingHeader(label.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    bool idChecked = true;
    ImGui::BeginDisabled();
    ImGui::Checkbox("##ViewField_id", &idChecked);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("ID (locked)");
    const char* basicOrder[] = {"summary", "assignee", "priority", "status", "created", "updated"};
    for (const char* fid : basicOrder) {
        auto it = std::find_if(basicFields.begin(), basicFields.end(),
                               [&](const TrackerField* f) { return f && f->Id == fid; });
        if (it == basicFields.end() || !*it) {
            continue;
        }
        const TrackerField* field = *it;
        bool checked = selectedFieldSet.find(field->Id) != selectedFieldSet.end();
        const std::string checkboxId = "##ViewField_" + field->Id;
        // Same drag-to-paint gesture as the System/Custom groups; the locked ID row above is
        // disabled, so a run dragged over it leaves it alone.
        if (SmatchetDragCheckbox(checkboxId.c_str(), &checked)) {
            if (checked) {
                selectedFieldSet.insert(field->Id);
            } else {
                selectedFieldSet.erase(field->Id);
            }
        }
        ImGui::SameLine();
        ImGui::Text("%s (%s)", field->Name.c_str(), field->Id.c_str());
    }
}

// Apply a field-id selection back onto the draft's ordered Columns (column-view-save-
// simplification — replaces ReconcileEditingColumnOrder's std::unordered_set-iteration
// append, which produced hash-order, non-deterministic column placement for a newly checked
// field). A field dropped from `selected` loses its column (its position is simply gone, not
// reused); a field newly present in `selected` is appended at the END, deterministic for a
// single toggle. "id" is never touched — it isn't a field selection at all. Multiple fields
// added in the same frame (Select all visible) are still appended in whatever order
// `selected` (an unordered_set) iterates them in this run — not a per-run coin flip, just not
// alphabetical/insertion order; acceptable since the property this actually needs to hold is
// "the EXISTING columns never reshuffle," which this preserves exactly.
void ApplyFieldSelectionToDraftColumns(const std::unordered_set<std::string>& selected, ViewDefinition& draft) {
    draft.Columns.erase(std::remove_if(draft.Columns.begin(), draft.Columns.end(),
                                       [&](const ViewColumn& c) {
                                           if (c.Key == "id" || c.Key.compare(0, 6, "field:") != 0) {
                                               return false;
                                           }
                                           return selected.find(c.Key.substr(6)) == selected.end();
                                       }),
                        draft.Columns.end());
    std::unordered_set<std::string> present;
    present.reserve(draft.Columns.size());
    for (const auto& col : draft.Columns) {
        present.insert(col.Key);
    }
    for (const auto& fieldId : selected) {
        const std::string key = "field:" + fieldId;
        if (present.insert(key).second) {
            draft.Columns.push_back({key, 0.0f});
        }
    }
}

// Catalog state above the Fields tab (Quality Pillar 6). Cached fields stay usable while the catalog
// refreshes — offline that can take a whole retry window (~90 s) — so only an empty catalog waits on
// the fetch. With no fields and a failed fetch, the error and a Retry replace the silent empty list.
void DrawFieldsTabCatalogState(AppController& app, UiDrawSession& d, bool noFields) {
    if (app.IsFieldCatalogRestoring()) {
        // The saved catalog is being read from disk (Pillar 2: off the UI thread); it lands within a few frames.
        ImGui::TextDisabled("%s", SmatchetLocalization::T("views.fields.loading_saved", "Loading saved fields..."));
        return;
    }
    if (d.fieldCatalogLoading) {
        DataFreshnessCue::Draw(noFields ? smatchet::offline::DataFreshness::LoadingNoCache
                                        : smatchet::offline::DataFreshness::Refreshing);
        return;
    }
    if (d.catalogServedFromSnapshot && !noFields) {
        // Saved catalog inside its lifetime, no fetch running: say so instead of implying a live read, and let the
        // user ask for one now instead of waiting for the snapshot to expire. Offline the fetch could only fail
        // (the saved catalog stays either way), so the button waits for the tracker.
        DataFreshnessCue::Draw(smatchet::offline::DataFreshness::CachedStale);
        ImGui::SameLine();
        ImGui::BeginDisabled(app.IsTrackerOffline());
        if (ImGui::SmallButton(SmatchetLocalization::T("common.refresh", "Refresh"))) {
            d.triggerCatalogRefetch = true;
        }
        ImGui::EndDisabled();
        return;
    }
    const std::string& error = app.GetFieldCatalogError();
    if (!noFields || error.empty()) {
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().ErrorText);
    ImGui::TextWrapped("%s", SmatchetLocalization::Format("views.fields.catalog_failed",
                                                          "Couldn't load the field catalog: %s", error.c_str()));
    ImGui::PopStyleColor();
    if (ImGui::SmallButton(SmatchetLocalization::T("views.fields.retry", "Retry"))) {
        d.triggerCatalogRefetch = true;
    }
}

} // namespace

void SmatchetUI::drawViewsFieldsTab(ViewsDashboardDrawCtx& ctx) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;

    if (ImGui::BeginTabItem("Fields")) {
        d.viewsActiveTab = Tab_Fields;
        ImGui::Spacing();

        const std::shared_ptr<const std::vector<TrackerField>> availableFieldsSnapshot = app.GetAvailableFields();
        const std::vector<TrackerField>& availableFields = *availableFieldsSnapshot;
        DrawFieldsTabCatalogState(app, d, availableFields.empty());

        // Per-frame LOCAL working set, derived from d.viewDraft.Columns (the source of
        // truth) — the toggle handlers / select-all / clear mutate it, and
        // ApplyFieldSelectionToDraftColumns writes the result back onto the draft once, at
        // the end of this function (column-view-save-simplification: no separately-stored
        // #views-field-uncheck selection set to keep in sync with a second column-order list).
        std::unordered_set<std::string> selectedFieldSet;
        for (const auto& col : d.viewDraft.Columns) {
            if (col.Key.compare(0, 6, "field:") == 0) {
                selectedFieldSet.insert(col.Key.substr(6));
            }
        }

        // Single pane: the column-order list lives in the Columns tab.
        const float listHeight = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing();

        ImGui::BeginChild("ViewsFieldsAvailable", ImVec2(0, listHeight), true);
        {
            ImGui::TextUnformatted("Available");
            ImGui::SameLine();
            ImGui::TextDisabled("(%zu)", availableFields.size());
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputTextWithHint("##ViewFieldSearch", "Search field id or name", d.fieldSearchBuf,
                                     sizeof(d.fieldSearchBuf));
            ImGui::TextDisabled(
                "%s", SmatchetLocalization::T("views.remove_column_hint",
                                              "(right-click a grid column header to remove it from the view)"));

            const CategorizedFields categorized = CategorizeAvailableFields(availableFields, d.fieldSearchBuf);
            const std::vector<const TrackerField*>& visibleFields = categorized.visible;
            const std::vector<const TrackerField*>& systemFields = categorized.system;
            const std::vector<const TrackerField*>& customFields = categorized.custom;
            const std::vector<const TrackerField*>& basicFields = categorized.basic;

            // Only an empty catalog that is still loading has nothing to edit yet.
            const bool disableEditing =
                (d.fieldCatalogLoading || app.IsFieldCatalogRestoring()) && availableFields.empty();
            if (disableEditing) {
                ImGui::BeginDisabled();
            }
            ImGui::TextDisabled("Selected: %zu", selectedFieldSet.size());
            ImGui::SameLine();
            ImGui::TextDisabled("Visible: %zu", visibleFields.size());
            if (ImGui::SmallButton("Select all visible")) {
                for (const TrackerField* field : visibleFields) {
                    if (field) {
                        selectedFieldSet.insert(field->Id);
                    }
                }
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear visible")) {
                for (const TrackerField* field : visibleFields) {
                    if (field) {
                        selectedFieldSet.erase(field->Id);
                    }
                }
            }

            ImGui::Spacing();
            ImGui::BeginChild("##AvailableScroll", ImVec2(0, 0), false);

            if (availableFields.empty()) {
                ImGui::TextDisabled("No field catalog loaded yet.");
            } else if (visibleFields.empty()) {
                ImGui::TextDisabled("No fields match current search.");
            } else {
                DrawViewsBasicFieldsGroup(d, basicFields, selectedFieldSet);
                DrawViewsFieldGroup("System fields", systemFields, selectedFieldSet);
                DrawViewsFieldGroup("Custom fields", customFields, selectedFieldSet);
            }

            ImGui::EndChild();
            if (disableEditing) {
                ImGui::EndDisabled();
            }
        }
        ImGui::EndChild();

        // Write the (possibly toggled) selection back onto the draft's Columns — the Columns
        // tab reads d.viewDraft.Columns directly, so this is what keeps it correct when the
        // user switches tabs, without a separate reconcile pass over two independent lists.
        ApplyFieldSelectionToDraftColumns(selectedFieldSet, d.viewDraft);

        ImGui::EndTabItem();
    }
}

void SmatchetUI::drawViewsColumnsTab(ViewsDashboardDrawCtx& ctx) {
    AppController& app = ctx.app;
    UiDrawSession& d = ctx.d;

    if (ImGui::BeginTabItem("Columns")) {
        d.viewsActiveTab = Tab_Columns;
        ImGui::Spacing();
        ImGui::TextUnformatted("Column order");
        ImGui::SameLine();
        ImGui::TextDisabled("— drag the handle or use Alt+↑/↓ on a focused row");

        // Per-frame LOCAL key-order view of d.viewDraft.Columns (the source of truth) — reuses
        // HandleRowReorder unchanged (it operates on a vector<string>&); ReorderViewColumns
        // writes the result back onto the draft, preserving each column's width.
        std::vector<std::string> columnKeys;
        columnKeys.reserve(d.viewDraft.Columns.size());
        for (const auto& col : d.viewDraft.Columns) {
            columnKeys.push_back(col.Key);
        }

        const std::shared_ptr<const std::vector<TrackerField>> availableFieldsSnapshot = app.GetAvailableFields();
        const std::vector<TrackerField>& availableFields = *availableFieldsSnapshot;
        const float listHeight = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing();
        ImGui::BeginChild("##ColumnOrderScroll", ImVec2(0, listHeight), true);
        bool reordered = false;
        for (int i = 0; i < static_cast<int>(columnKeys.size()); ++i) {
            const std::string key = columnKeys[static_cast<size_t>(i)];
            ImGui::PushID(i);
            ImGui::BeginGroup();
            SmatchetViewsDashboardUiDetail::DrawDragHandle("##h", i, "VIEWS_COLUMNS_ROW");
            char rowBuf[64];
            std::snprintf(rowBuf, sizeof(rowBuf), "%d.", i + 1);
            ImGui::TextUnformatted(rowBuf);
            ImGui::SameLine();
            const bool selected = (d.viewsKeyboardReorderRow == i);
            const std::string label = PrettyColumnLabel(key, availableFields);
            if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowOverlap)) {
                d.viewsKeyboardReorderRow = i;
            }
            const float width = EffectiveColumnWidth(d.viewDraft, key);
            if (width > 0.0f) {
                ImGui::SameLine();
                ImGui::TextDisabled("  %.0fpx", width);
            }
            ImGui::EndGroup();
            // BeginDragDropTarget inside HandleRowReorder binds to the
            // group's full-row rect — entire row (handle + label + width
            // hint) accepts drops, including over another row's handle.
            if (SmatchetViewsDashboardUiDetail::HandleRowReorder(i, columnKeys, &d.viewsKeyboardReorderRow,
                                                                 "VIEWS_COLUMNS_ROW")) {
                reordered = true;
            }
            ImGui::PopID();
        }
        SmatchetViewsDashboardUiDetail::TickDragDropAutoScroll();
        ImGui::EndChild();
        if (reordered) {
            ReorderViewColumns(columnKeys, d.viewDraft);
        }

        ImGui::TextDisabled("Tip: Add or remove columns from the Fields tab. Resize columns directly in the grid.");

        ImGui::EndTabItem();
    }
}

void SmatchetUI::drawViewsSortTab(ViewsDashboardDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;

    if (ImGui::BeginTabItem("Sort")) {
        d.viewsActiveTab = Tab_Sort;
        ImGui::Spacing();
        ImGui::TextUnformatted("Sort order");
        ImGui::SameLine();
        ImGui::TextDisabled("— drag to reorder, click direction to toggle");

        // We mutate the active view's SortSpecs in-place; bump revision after.
        ViewDefinition* mutableActive = ViewState.GetActiveViewMutable();
        const float listHeight = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 2.0f;

        ImGui::BeginChild("##SortScroll", ImVec2(0, listHeight), true);
        if (!mutableActive || mutableActive->SortSpecs.empty()) {
            ImGui::TextDisabled("(no sort keys) — click \"+ Add sort key\" below.");
        }
        if (mutableActive) {
            drawViewsSortRows(ctx, mutableActive);
        }
        SmatchetViewsDashboardUiDetail::TickDragDropAutoScroll();
        ImGui::EndChild();

        drawViewsAddSortKeyPopup(ctx, mutableActive);

        ImGui::EndTabItem();
    }
}

// After an edit of the view's sort keys: re-sort every pane that shows it, and arm the layout autosave.
void SmatchetUI::commitViewsSortEdit(UiDrawSession& d, const std::string& viewId) {
    ViewState.BumpRevision();
    SmatchetViewsDashboardUiDetail::RequestSortReapply(d.gridPanes, viewId);
    d.viewLayoutSaveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
}

// Drag-reorderable per-key sort rows (handle + label + direction toggle + delete). Split out of
// drawViewsSortTab under the function-size cap; behaviour-identical.
void SmatchetUI::drawViewsSortRows(ViewsDashboardDrawCtx& ctx, ViewDefinition* mutableActive) {
    UiDrawSession& d = ctx.d;
    const std::shared_ptr<const std::vector<TrackerField>> availableFieldsSnapshot = ctx.app.GetAvailableFields();
    const std::vector<TrackerField>& availableFields = *availableFieldsSnapshot;

    // Promote SortSpecs into a parallel column-key list so we can reuse the
    // string-vector drag helper, then write any reorder back at end.
    std::vector<std::string> keyOrder;
    keyOrder.reserve(mutableActive->SortSpecs.size());
    for (const auto& spec : mutableActive->SortSpecs) {
        keyOrder.push_back(spec.ColumnKey);
    }
    bool reordered = false;
    for (int i = 0; i < static_cast<int>(keyOrder.size()); ++i) {
        const std::string key = keyOrder[static_cast<size_t>(i)];
        ImGui::PushID(i);
        ImGui::BeginGroup();
        SmatchetViewsDashboardUiDetail::DrawDragHandle("##h", i, "VIEWS_SORT_ROW");
        const bool selected = (d.viewsKeyboardReorderRow == i);
        const std::string label = PrettyColumnLabel(key, availableFields);
        if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowOverlap)) {
            d.viewsKeyboardReorderRow = i;
        }
        ImGui::SameLine();
        int dir = mutableActive->SortSpecs[static_cast<size_t>(i)].Direction;
        const char* dirLabel = (dir == 1) ? "Asc" : (dir == 2 ? "Desc" : "—");
        if (ImGui::SmallButton(dirLabel)) {
            dir = (dir + 1) % 3; // cycle —, Asc, Desc
            mutableActive->SortSpecs[static_cast<size_t>(i)].Direction = dir;
            commitViewsSortEdit(d, mutableActive->Id);
        }
        ImGui::SameLine();
        bool erased = false;
        if (ImGui::SmallButton("X")) {
            mutableActive->SortSpecs.erase(mutableActive->SortSpecs.begin() + i);
            keyOrder.erase(keyOrder.begin() + i);
            commitViewsSortEdit(d, mutableActive->Id);
            erased = true;
        }
        ImGui::EndGroup();
        if (erased) {
            ImGui::PopID();
            break;
        }
        // BeginDragDropTarget inside HandleRowReorder binds to the
        // group's full-row rect — entire Sort row (handle + label
        // + direction button + X) accepts drops, including over
        // another row's handle.
        if (SmatchetViewsDashboardUiDetail::HandleRowReorder(i, keyOrder, &d.viewsKeyboardReorderRow,
                                                             "VIEWS_SORT_ROW")) {
            reordered = true;
        }
        ImGui::PopID();
    }
    if (reordered) {
        // Rebuild SortSpecs in the new order.
        std::vector<ViewSortSpec> rebuilt;
        rebuilt.reserve(keyOrder.size());
        for (const auto& k : keyOrder) {
            auto it = std::find_if(mutableActive->SortSpecs.begin(), mutableActive->SortSpecs.end(),
                                   [&](const ViewSortSpec& s) { return s.ColumnKey == k; });
            if (it != mutableActive->SortSpecs.end()) {
                rebuilt.push_back(*it);
            }
        }
        mutableActive->SortSpecs = std::move(rebuilt);
        commitViewsSortEdit(d, mutableActive->Id);
    }
}

// "+ Add sort key" popup picker, scoped to the current column order (skips already-used keys). Split
// out of drawViewsSortTab under the function-size cap; behaviour-identical.
void SmatchetUI::drawViewsAddSortKeyPopup(ViewsDashboardDrawCtx& ctx, ViewDefinition* mutableActive) {
    UiDrawSession& d = ctx.d;
    const std::shared_ptr<const std::vector<TrackerField>> availableFieldsSnapshot = ctx.app.GetAvailableFields();
    const std::vector<TrackerField>& availableFields = *availableFieldsSnapshot;

    // + Add sort key (popup picker scoped to current column order).
    if (ImGui::Button("+ Add sort key")) {
        ImGui::OpenPopup("##AddSortKeyPopup");
    }
    if (ImGui::BeginPopup("##AddSortKeyPopup")) {
        if (mutableActive) {
            for (const auto& col : d.viewDraft.Columns) {
                const std::string& key = col.Key;
                const bool alreadyUsed = std::any_of(mutableActive->SortSpecs.begin(), mutableActive->SortSpecs.end(),
                                                     [&](const ViewSortSpec& s) { return s.ColumnKey == key; });
                if (alreadyUsed) {
                    continue;
                }
                const std::string label = PrettyColumnLabel(key, availableFields);
                if (ImGui::Selectable(label.c_str())) {
                    ViewSortSpec spec;
                    spec.ColumnKey = key;
                    spec.Direction = 1; // Asc by default
                    mutableActive->SortSpecs.push_back(spec);
                    commitViewsSortEdit(d, mutableActive->Id);
                    ImGui::CloseCurrentPopup();
                }
            }
        } else {
            ImGui::TextDisabled("No active view.");
        }
        ImGui::EndPopup();
    }
}

void SmatchetUI::drawViewsModals(ViewsDashboardDrawCtx& ctx) {
    // ctx.app no longer needed here: the delete-confirm handler latches instead of
    // mutating (applyPendingViewDelete owns the post-delete SyncWithCurrentView).
    UiDrawSession& d = ctx.d;
    const ViewDefinition* activeView = ctx.activeView;

    // -------- Discard-confirm modal (pending activate) --------
    if (d.viewsShowDiscardConfirm) {
        ImGui::OpenPopup("Discard changes?");
        d.viewsShowDiscardConfirm = false;
    }
    // Keys: smatchet::ui::ConfirmFooter. Saving is not destructive, so Enter saves and switches; Esc cancels.
    static smatchet::ui::DialogScopeState s_discardDialog;
    if (smatchet::ui::BeginDialog(s_discardDialog, "Discard changes?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("You have unsaved changes on this view.");
        ImGui::Spacing();
        const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::ConfirmFooter(
            s_discardDialog, smatchet::ui::UnsavedChangesFooter("Save & switch", "Discard & switch"));
        if (pick == smatchet::dialogkeys::ConfirmPick::Primary ||
            pick == smatchet::dialogkeys::ConfirmPick::Alternate) {
            // A refused save stays on this view: switching would drop the edits it did not keep.
            const bool mayLeave = pick == smatchet::dialogkeys::ConfirmPick::Alternate || ctx.applyAndSync();
            if (mayLeave && !d.viewsPendingActivateId.empty()) {
                ctx.activateView(d.viewsPendingActivateId);
            }
            d.viewsPendingActivateId.clear();
            ImGui::CloseCurrentPopup();
        } else if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
            d.viewsPendingActivateId.clear();
        }
        smatchet::ui::EndDialog(s_discardDialog);
    }

    // -------- Delete-view confirm modal --------
    if (d.viewsShowDeleteConfirm) {
        ImGui::OpenPopup("Delete view?");
        d.viewsShowDeleteConfirm = false;
    }
    // Keys: smatchet::ui::ConfirmFooter. Destructive, so Cancel takes the keyboard on open and Enter cancels.
    static smatchet::ui::DialogScopeState s_deleteDialog;
    if (smatchet::ui::BeginDialog(s_deleteDialog, "Delete view?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        // DR13b: the confirm + latch target d.viewsPendingDeleteId (the right-clicked view), which
        // may NOT be the active view. Resolve its name from the store for the prompt + toast; an
        // empty target falls back to the active view (back-compat for callers that only set the
        // show flag).
        const std::string targetId = d.viewsPendingDeleteId.empty() ? activeView->Id : d.viewsPendingDeleteId;
        const std::string targetName =
            SmatchetViewsDashboardUiDetail::FindViewName(ctx.store, targetId, activeView->Name);
        ImGui::Text("Delete view \"%s\"? This cannot be undone.", targetName.c_str());
        ImGui::Spacing();
        const smatchet::dialogkeys::ConfirmPick pick =
            smatchet::ui::ConfirmFooter(s_deleteDialog, smatchet::ui::DestructiveFooter("Delete"));
        if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
            // Defer the erase to top-of-next-frame: Views::Delete erases from store.Views — same
            // pointer-invalidation class as the create latch. Copy the name now, mutate next frame.
            // viewsPendingDeleteId carries the target through to applyPendingViewDelete.
            d.viewsPendingDeleteActive = true;
            d.viewsPendingDeleteToastName = targetName;
            ImGui::CloseCurrentPopup();
        } else if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
            d.viewsPendingDeleteId.clear();
        }
        smatchet::ui::EndDialog(s_deleteDialog);
    }
}

void SmatchetUI::drawViewsDashboardWindow(AppController& app, UiDrawSession& d, bool embedded) {
    // embedded (dual-ui slice 4): mobile Views page draws the body directly into the page
    // child; skip the show-gate + dock-window chrome. Desktop path is byte-identical below.
    if (!embedded && !d.showViewsDashboard) {
        return;
    }
    if (!embedded) {
        const bool bFocusViews = d.requestViewsDashboardFocus;
        prepareTopLevelWindow(d, "views", 880.0f, 600.0f, bFocusViews);
        const std::string backendName = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
        std::string viewsWinTitle =
            SmatchetLocalization::Format("window.views_backend", "Views - %s", backendName.c_str());
        viewsWinTitle += "###SmatchetViewsDashboard";
        SmatchetWindowExpand::BeginWindow(d, viewsWinTitle.c_str());
        ImGui::Begin(viewsWinTitle.c_str(), &d.showViewsDashboard);
        SmatchetWindowExpand::DrawToggle(d);
        repairTopLevelWindow(d, "views", 520.0f, 320.0f);
        if (bFocusViews) {
            ImGui::SetWindowFocus();
            d.requestViewsDashboardFocus = false;
        }
    }

    ViewState.EnsureLoaded(d.cfg);
    const ViewsStore& store = ViewState.GetStoreMutable();

    drawViewsConnectivityBanner(app, d);
    drawViewsJiraDomainPicker(app, d);

    const ViewDefinition* activeView = ViewState.GetActiveView();

    if (activeView) {
        SyncViewsEditorDraft(d, *activeView);
    }

    if (!activeView) {
        ImGui::TextDisabled("No views available.");
        if (!embedded) {
            ImGui::End();
        }
        return;
    }

    // Action helpers — closures so the tab bodies stay short; bodies live in the views* methods.
    auto applyAndSync = [this, &app, &d, activeView]() { return viewsApplyAndSync(app, d, activeView); };
    auto discardChanges = [this, &d]() { viewsDiscardChanges(d); };
    auto activateView = [this, &app, &d](const std::string& id) { viewsActivateView(app, d, id); };
    auto requestActivate = [this, &app, &d, activeView](const std::string& id) {
        viewsRequestActivate(app, d, activeView, id);
    };
    auto createNewView = [this, &app, &d, activeView]() { viewsCreateNewView(app, d, activeView); };

    handleViewsDashboardShortcuts(app, d, activeView);

    // ============================================================ Layout: sidebar | splitter | editor.
    float sidebarWidth = d.cfg.ViewsSidebarWidth;
    if (sidebarWidth < 140.0f) {
        sidebarWidth = 220.0f;
    }
    const float windowWidth = ImGui::GetContentRegionAvail().x;
    const float maxSidebar = (std::max)(180.0f, windowWidth - 360.0f);
    if (sidebarWidth > maxSidebar) {
        sidebarWidth = maxSidebar;
    }

    ViewsDashboardDrawCtx ctx{
        app,         d, store, activeView, sidebarWidth, applyAndSync, discardChanges, createNewView, requestActivate,
        activateView};

    // -------- Sidebar --------
    drawViewsSidebar(ctx);

    // Splitter between sidebar and editor body.
    ImGui::SameLine(0.0f, 0.0f);
    const bool resized = SmatchetViewsDashboardUiDetail::DrawHorizontalSplitter("##ViewsSidebarSplitter", &sidebarWidth,
                                                                                160.0f, maxSidebar);
    d.cfg.ViewsSidebarWidth = sidebarWidth;
    if (resized) {
        smatchet::config_save::EnqueueTrackerConfig(d.cfg);
    }
    ImGui::SameLine(0.0f, 0.0f);

    // -------- Editor pane --------
    ImGui::BeginChild("ViewsEditor", ImVec2(0, 0), false);

    // Editor header: title (inline-editable) + status strip + Apply button.
    drawViewsEditorHeader(ctx);

    // Tab bar.
    if (ImGui::BeginTabBar("##ViewsEditorTabs", ImGuiTabBarFlags_None)) {
        drawViewsFilterTab(ctx);
        drawViewsFieldsTab(ctx);
        drawViewsColumnsTab(ctx);
        drawViewsSortTab(ctx);
        ImGui::EndTabBar();
    }

    ImGui::EndChild(); // ViewsEditor

    // Embedded (the mobile Views page), the shell draws these modals every frame through
    // drawMobileViewsModals. Drawing them here as well would run each dialog twice per frame under two
    // ID stacks: the second BeginDialog finds its popup closed and resets the shared dialog state.
    if (!embedded) {
        drawViewsModals(ctx);
    }

    if (!embedded) {
        ImGui::End();
    }
}

// Tracker connectivity banner (error / warning strip above the editor). Split out of
// drawViewsDashboardWindow under the function-size cap; behaviour-identical.
void SmatchetUI::drawViewsConnectivityBanner(AppController& app, UiDrawSession& d) {
    const std::string* sessionCatalogNote = d.fieldCatalogWarning.empty() ? nullptr : &d.fieldCatalogWarning;
    const TrackerConnectivityBannerForUi jiraBanner = app.GetTrackerConnectivityBannerForUi(sessionCatalogNote);
    if (jiraBanner.Kind == TrackerConnectivityBannerForUi::Level::Error) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s", jiraBanner.Message.c_str());
        ImGui::PopStyleColor();
    } else if (jiraBanner.Kind == TrackerConnectivityBannerForUi::Level::Warning) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.92f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s", jiraBanner.Message.c_str());
        ImGui::PopStyleColor();
    }
    if (jiraBanner.Kind != TrackerConnectivityBannerForUi::Level::None) {
        ImGui::Separator();
    }
}

bool SmatchetUI::switchActiveJiraSite(AppController& app, UiDrawSession& d, const std::string& domain,
                                      bool resyncFocused) {
    if (!smatchet::jira_backends::SelectActive(d.cfg, domain)) {
        LOG_WARN("switchActiveJiraSite: no configured Jira site matches '%s'; active site unchanged", domain.c_str());
        return false;
    }
    LOG_INFO("switchActiveJiraSite: active Jira site -> '%s' (resyncFocused=%d)", d.cfg.ActiveJiraDomain.c_str(),
             resyncFocused ? 1 : 0);
    // JiraClient cfg-less paths re-read the Load cache. A queued tracker write
    // leaves that cache on the previous origin until the worker drains, so sync
    // would talk to the old host. Blocking Save matches persist-before-sync.
    ConfigManager::Save(d.cfg);
    if (resyncFocused) {
        // The catalog belongs to the focused pane: refetch only when that pane is on Jira.
        d.triggerCatalogRefetch = true;
        app.SyncWithBackend(&d.cfg, &ViewState.GetStore());
    }
    // Every other Jira pane still holds the previous site's rows and the client bound to it, while its field catalog
    // and lookups already follow the active site: sync each of them again on this site (#2446).
    app.ResyncPanesOffActiveJiraSite(d.cfg, resyncFocused);
    return true;
}

void SmatchetUI::drawViewsJiraDomainPicker(AppController& app, UiDrawSession& d) {
    if (ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType) != "Jira") {
        return;
    }
    smatchet::jira_backends::EnsureHydrated(d.cfg);
    if (d.cfg.JiraBackends.size() < 2) {
        return;
    }
    int current = 0;
    const std::string live = d.cfg.ActiveJiraDomain.empty() ? d.cfg.Domain : d.cfg.ActiveJiraDomain;
    for (std::size_t i = 0; i < d.cfg.JiraBackends.size(); ++i) {
        if (smatchet::jira_backends::HostsMatch(d.cfg.JiraBackends[i].Domain, live)) {
            current = static_cast<int>(i);
            break;
        }
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(SmatchetLocalization::T("views.jira_domain", "Domain"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(280.0f);
    const std::string& preview = d.cfg.JiraBackends[static_cast<std::size_t>(current)].Domain;
    if (ImGui::BeginCombo("##ViewsJiraDomain", preview.c_str())) {
        for (std::size_t i = 0; i < d.cfg.JiraBackends.size(); ++i) {
            const bool selected = static_cast<int>(i) == current;
            const char* label = d.cfg.JiraBackends[i].Domain.c_str();
            if (ImGui::Selectable(label, selected) && !selected) {
                // Defensive copy: the switch rewrites d.cfg; `label` must not be read after it.
                const std::string domain = d.cfg.JiraBackends[i].Domain;
                switchActiveJiraSite(app, d, domain, /*resyncFocused=*/true);
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s",
                          SmatchetLocalization::T(
                              "views.jira_domain.help",
                              "Which Jira site this view talks to. Extra sites are added in Preferences → Tracker."));
    }
}

// Commit the editor's edits (name, query, column set/order) onto the active view and sync the
// grid. Layout comes from the live saved view (MergeDraftEditsOntoSaved), so Apply never reverts
// a width/order/sort the grid autosaved while the editor was open. The draft is reloaded from
// what actually landed (ViewState normalizes on write).
bool SmatchetUI::viewsApplyAndSync(AppController& app, UiDrawSession& d, const ViewDefinition* activeView) {
    if (!activeView) {
        return false;
    }
    SyncViewsEditorDraft(d, *activeView);
    // A query that cannot be sent is neither saved nor run, whichever key or button asked; the error stays under the
    // editor and the edits stay in it.
    const bool isJql = ViewsQueryIsJql(d);
    const std::shared_ptr<const std::vector<TrackerField>> catalog = isJql ? app.GetAvailableFields() : nullptr;
    const TrackerParseExplain::ParseMessage problem = CheckViewsQuery(d.viewDraft.Jql, isJql, catalog.get());
    if (JqlQueryValidate::IsBlockingQueryError(problem)) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("gridsearch.query_refused", "Query not applied"),
                                              TrackerParseExplain::DescribeParseMessage(problem), ToastType::Warning);
        return false;
    }
    const ViewDefinition merged = MergeDraftEditsOntoSaved(d.viewDraft, *activeView);
    if (!ViewState.UpdateActive(merged)) {
        return false;
    }
    // UpdateActive persisted the whole view, including a query the grid search box applied
    // (the draft adopted it on sync), so the grid's "not saved" strip no longer applies —
    // and its pre-edit snapshot must go too, or a later strip Discard restores that stale
    // query over the one just saved.
    d.viewsDirty = false;
    d.viewsHasOriginalSnapshot = false;
    const ViewDefinition* saved = ViewState.GetActiveView();
    if (saved) {
        d.cfg.JqlQuery = saved->Jql;
        d.cfg.SelectedFields = saved->Fields;
        SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
        LoadBuffersFromView(d, *saved);
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.view_saved", "View saved"), saved->Name,
                                              ToastType::Success, 1800);
    }
    return true;
}

// Reload the draft from the store, discarding any in-progress edit. Former discardChanges
// closure. No snapshot to restore (column-view-save-simplification) — the draft never
// touches the store until Apply & Sync, so there is nothing in the store to revert.
void SmatchetUI::viewsDiscardChanges(UiDrawSession& d) {
    const ViewDefinition* a = ViewState.GetActiveView();
    if (a) {
        LoadBuffersFromView(d, *a);
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.discarded_changes", "Discarded changes"),
                                              a->Name, ToastType::Info, 1500);
    }
}

// Activate a view by id + reload buffers/grid. Former activateView closure body.
void SmatchetUI::viewsActivateView(AppController& app, UiDrawSession& d, const std::string& id, bool kickSync) {
    if (ViewState.Activate(id)) {
        const ViewDefinition* nowActive = ViewState.GetActiveView();
        if (nowActive) {
            LoadBuffersFromView(d, *nowActive);
            d.cfg.JqlQuery = nowActive->Jql;
            d.cfg.SelectedFields = nowActive->Fields;
            if (kickSync) {
                SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
            } else {
                // Pane focus switch onto an already-sync-live context (Slice 3): persist the
                // adopted identity + keep nav history, but skip the SyncWithBackend network
                // re-fetch — the pane's own GridLiveContext data is already fresh.
                // Pillar 2 (#2026): this is the `WriteConfigJson` half of the violation pair the
                // log shows on every pane show/hide (the `LoadPersistentViewsFromDisk` half is
                // ViewState.Activate's save, now also off-thread). Coalescing worker, not an
                // inline atomic whole-file rewrite on the frame thread.
                smatchet::config_save::EnqueueTrackerConfig(d.cfg);
                d.navHistory.Push(NavigationEntry{d.cfg.JqlQuery});
            }
        }
    }
}

// Request activation, guarded by the unsaved-changes confirm. Only an editor edit the user has
// not applied (name / query / column set or order) prompts — never a layout change, which is
// already saved. d.viewsDirty is the GRID's own query-strip flag, unrelated to this draft.
void SmatchetUI::viewsRequestActivate(AppController& app, UiDrawSession& d, const ViewDefinition* activeView,
                                      const std::string& id) {
    if (id == activeView->Id) {
        return;
    }
    SyncViewsEditorDraft(d, *activeView);
    if (ViewDraftHasUnsavedEdits(d.viewDraft, *activeView)) {
        d.viewsPendingActivateId = id;
        d.viewsShowDiscardConfirm = true;
    } else {
        viewsActivateView(app, d, id);
    }
}

// Create a new view from the current editing buffers. Former createNewView closure body.
// DEFERRED (Pillar 3 crash fix): a mid-frame ViewState.Create reallocates store.Views and
// dangles every ViewDefinition* resolved this frame (this window's ctx.activeView, the
// captured action lambdas, each pane's activeViewForGrid). The payload is copied while
// *activeView is still valid; applyPendingViewCreate consumes the latch next frame.
void SmatchetUI::viewsCreateNewView(AppController& app, UiDrawSession& d, const ViewDefinition* activeView) {
    (void)app;
    if (activeView) {
        SyncViewsEditorDraft(d, *activeView);
    }
    ViewDefinition created = d.viewDraft;
    created.Name = "New View";
    created.Id.clear();
    d.viewsPendingCreate = true;
    d.viewsPendingCreatePayload = std::move(created);
    d.viewsPendingCreateToastTitle = "View created";
    d.viewsPendingCreateToastMs = 1800;
    d.viewsPendingCreateAdoptCfg = false;
}

// Consume the one-frame deferred view-create latch (see UiDrawSession::viewsPendingCreate).
// Runs at the top of SmatchetUI::Draw, BEFORE any ViewDefinition* is resolved for the
// frame, so the store mutation can never invalidate a live pointer.
void SmatchetUI::applyPendingViewCreate(AppController& app, UiDrawSession& d) {
    if (!d.viewsPendingCreate) {
        return;
    }
    // Consume-once means ALL latch state — capture + reset the auxiliary fields
    // up front so no early return can leak them into a later latch cycle
    // (review M: the reset was previously split across the success path only).
    const bool adoptCfg = d.viewsPendingCreateAdoptCfg;
    const std::string toastTitle = d.viewsPendingCreateToastTitle;
    const int toastMs = d.viewsPendingCreateToastMs;
    d.viewsPendingCreateAdoptCfg = false;
    d.viewsPendingCreateToastTitle.clear();
    d.viewsPendingCreateToastMs = 1800;
    // What the grid shows. Not d.cfg: a switch by key or command leaves the query of the view before it there.
    const ViewDefinition* shown = ViewState.GetActiveView();
    const bool hadView = shown != nullptr;
    const std::string shownJql = hadView ? shown->Jql : std::string();
    const std::vector<std::string> shownFields = hadView ? shown->Fields : std::vector<std::string>();
    const ViewDefinition* nowActive = SmatchetViewsDashboardUiDetail::ApplyPendingViewCreateCore(
        ViewState, d.viewsPendingCreate, d.viewsPendingCreatePayload);
    if (!nowActive) {
        return;
    }
    LoadBuffersFromView(d, *nowActive);
    if (adoptCfg) {
        d.cfg.JqlQuery = nowActive->Jql;
        d.cfg.SelectedFields = nowActive->Fields;
        ConfigManager::Save(d.cfg);
    } else if (!hadView || shownJql != nowActive->Jql || shownFields != nowActive->Fields ||
               d.cfg.JqlQuery != nowActive->Jql || d.cfg.SelectedFields != nowActive->Fields) {
        // New from an edited query, or a copy of a view that is not the active one: the grid still holds the issues
        // of the view that was active.
        d.cfg.JqlQuery = nowActive->Jql;
        d.cfg.SelectedFields = nowActive->Fields;
        SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, ViewState.GetStore(), true);
    }
    SmatchetToastManager::Instance().Push(toastTitle, nowActive->Name, ToastType::Success, toastMs);
}

// Re-home the Views editor, the query config and the grid onto the active view, after a store change made
// another view active (a delete of the active view, or its Undo).
static void RehomeOnActiveView(AppController& app, UiDrawSession& d, Views& views) {
    const ViewDefinition* nowActive = views.GetActiveView();
    if (!nowActive) {
        return;
    }
    LoadBuffersFromView(d, *nowActive);
    d.cfg.JqlQuery = nowActive->Jql;
    d.cfg.SelectedFields = nowActive->Fields;
    SmatchetViewsDashboardUiDetail::SyncWithCurrentView(app, d, views.GetStore(), true);
}

static void PushViewRestoreRefusedToast() {
    SmatchetToastManager::Instance().Push(
        SmatchetLocalization::T("toast.view_restore_refused", "View not restored"),
        SmatchetLocalization::T("toast.view_restore_refused_body", "The tracker changed since the view was deleted."),
        ToastType::Warning);
}

// The toast of a deleted view, with Undo (docs/plans/input-ux-w2-view-delete-undo.md; INPUT_UX_AUDIT.md #90).
// Undo only latches what the delete captured (UiDrawSession::viewsPendingRestore): the store is resized at the
// top of the next frame, never from the toast's click handler. `paneIds` are the grid panes that showed the
// view; in the next frame they fall back to `fallbackId`, the view active after the delete (resolvePaneView),
// so the restore binds them to it again.
static void PushViewDeletedUndoToast(UiDrawSession& d, const std::string& name, const ViewDefinition& removed,
                                     bool wasActive, const std::vector<std::string>& paneIds,
                                     const std::string& fallbackId) {
    if (removed.Id.empty()) {
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.view_deleted", "View deleted"), name,
                                              ToastType::Info, 1800);
        return;
    }
    UiDrawSession* const dp = &d;
    const std::string backendKey = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
    const std::string focusedPaneId = d.focusedPaneId;
    SmatchetToastManager::Instance().PushUndoable(
        SmatchetLocalization::T("toast.view_deleted", "View deleted"), name, 8000,
        [dp, removed, wasActive, backendKey, paneIds, fallbackId, focusedPaneId]() {
            // Checked again when the latch is consumed; this one answers the click at once.
            if (ConfigManager::NormalizeViewsBackendKey(dp->cfg.TrackerType) != backendKey) {
                LOG_INFO("views: undo of the '%s' delete refused, the tracker changed", removed.Id.c_str());
                PushViewRestoreRefusedToast();
                return;
            }
            dp->viewsPendingRestore = true;
            dp->viewsPendingRestorePayload = removed;
            dp->viewsPendingRestoreWasActive = wasActive;
            dp->viewsPendingRestoreBackendKey = backendKey;
            dp->viewsPendingRestorePaneIds = paneIds;
            dp->viewsPendingRestoreFallbackId = fallbackId;
            dp->viewsPendingRestoreFocusedPaneId = focusedPaneId;
        },
        nullptr);
}

// Consume the view-delete Undo latch (UiDrawSession::viewsPendingRestore) at the top-of-Draw latch point. The
// restored view keeps its id unless a newer view took it. It becomes the active view again only when the pane
// focused now showed it (RestoredViewTakesFocus) and the Views editor holds no unapplied edits of the view now
// active; otherwise the user stays where they are.
static void ApplyPendingViewRestore(AppController& app, UiDrawSession& d, Views& views) {
    if (!d.viewsPendingRestore) {
        return;
    }
    d.viewsPendingRestore = false;
    const ViewDefinition payload = std::move(d.viewsPendingRestorePayload);
    d.viewsPendingRestorePayload = ViewDefinition();
    const bool wasActive = d.viewsPendingRestoreWasActive;
    d.viewsPendingRestoreWasActive = false;
    const std::string backendKey = std::move(d.viewsPendingRestoreBackendKey);
    d.viewsPendingRestoreBackendKey.clear();
    SmatchetViewsDashboardUiDetail::PaneRestoreTarget target;
    target.PaneIds = std::move(d.viewsPendingRestorePaneIds);
    d.viewsPendingRestorePaneIds.clear();
    target.FallbackId = std::move(d.viewsPendingRestoreFallbackId);
    d.viewsPendingRestoreFallbackId.clear();
    const std::string focusedAtDelete = std::move(d.viewsPendingRestoreFocusedPaneId);
    d.viewsPendingRestoreFocusedPaneId.clear();
    if (ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType) != backendKey) {
        LOG_INFO("views: undo of the '%s' delete refused, the tracker changed", payload.Id.c_str());
        PushViewRestoreRefusedToast();
        return;
    }
    // Read before Create: it appends to the store, which invalidates every ViewDefinition*.
    std::string keepActiveId;
    if (const ViewDefinition* activeBefore = views.GetActiveView()) {
        bool keep = !SmatchetViewsDashboardUiDetail::RestoredViewTakesFocus(d.gridPanes, d.focusedPaneId,
                                                                            focusedAtDelete, target.PaneIds, wasActive);
        if (!keep) {
            SyncViewsEditorDraft(d, *activeBefore);
            keep = ViewDraftHasUnsavedEdits(d.viewDraft, *activeBefore);
        }
        if (keep) {
            keepActiveId = activeBefore->Id;
        }
    }
    if (!views.Create(payload)) {
        LOG_WARN("views: undo could not re-create view '%s'", payload.Id.c_str());
        return;
    }
    const ViewDefinition* const restored = views.GetActiveView();
    const std::string restoredId = restored ? restored->Id : payload.Id;
    const std::string restoredName = restored ? restored->Name : payload.Name;
    target.BackendKey = backendKey;
    target.DeletedId = payload.Id;
    target.RestoredId = restoredId;
    if (SmatchetViewsDashboardUiDetail::RebindPanesToRestoredView(d.gridPanes, d.focusedPaneId, target)) {
        SmatchetGridPaneWindows::MarkPanesDirty(d);
    }
    if (!keepActiveId.empty() && views.Find(keepActiveId) != nullptr) {
        // Create made the restored view active; stay on the view the user is on. The editor and the grid
        // already show it.
        views.Activate(keepActiveId);
    } else {
        RehomeOnActiveView(app, d, views);
    }
    LOG_INFO("views: undo restored view '%s' (active: '%s')", restoredId.c_str(),
             keepActiveId.empty() ? restoredId.c_str() : keepActiveId.c_str());
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.view_restored", "View restored"), restoredName,
                                          ToastType::Success, 1800);
}

// Consume the one-frame deferred view-DELETE latch (see
// UiDrawSession::viewsPendingDeleteActive). Runs immediately after the create
// latch at the top of SmatchetUI::Draw — same rationale: Views::DeleteActive
// erases from store.Views, so it must never run while frame-resolved
// ViewDefinition* are live. The view-delete Undo latch is consumed here first.
void SmatchetUI::applyPendingViewDelete(AppController& app, UiDrawSession& d) {
    ApplyPendingViewRestore(app, d, ViewState);
    if (!d.viewsPendingDeleteActive) {
        return;
    }
    d.viewsPendingDeleteActive = false;
    const std::string deletedName = d.viewsPendingDeleteToastName;
    d.viewsPendingDeleteToastName.clear();
    const std::string targetId = d.viewsPendingDeleteId;
    d.viewsPendingDeleteId.clear();

    // DR13b: delete the explicitly-targeted view. An empty target (or a target that IS the active
    // view) uses the DeleteActive path so the editor + grid re-home onto the new active view.
    // Deleting a NON-active view leaves the current editing context and grid untouched.
    const ViewDefinition* activeBefore = ViewState.GetActiveView();
    const std::string activeIdBefore = activeBefore ? activeBefore->Id : std::string();
    const bool deletingActive = targetId.empty() || targetId == activeIdBefore;
    // Taken before the erase: Undo puts this definition back, and the panes that showed it.
    const ViewDefinition* const doomed = ViewState.Find(deletingActive ? activeIdBefore : targetId);
    const ViewDefinition removedView = doomed ? *doomed : ViewDefinition();
    const std::vector<std::string> paneIds =
        SmatchetViewsDashboardUiDetail::PaneIdsShowingView(d.gridPanes, removedView.Id);
    const bool ok = deletingActive ? ViewState.DeleteActive() : ViewState.Delete(targetId);
    if (!ok) {
        return;
    }
    if (deletingActive) {
        RehomeOnActiveView(app, d, ViewState);
    }
    const ViewDefinition* const fallback = ViewState.GetActiveView();
    PushViewDeletedUndoToast(d, deletedName, removedView, deletingActive, paneIds,
                             fallback ? fallback->Id : std::string());
}

// Window-level keyboard shortcuts. Ctrl+Enter (Apply & Sync) and Alt+N (new view) are the rebindable
// view.dashboard.apply / view.dashboard.new_view commands, which dispatchKeybindings runs only while this window
// had the keyboard on the last frame (Ui/ActionKeysPure.h); they leave a request here, consumed the frame this
// window draws. The window's part of the key rule is the stamp: it used to read the keys itself, with a loose
// modifier test that also fired on Ctrl+Shift+N and Ctrl+Alt+Enter, and inside text fields.
void SmatchetUI::handleViewsDashboardShortcuts(AppController& app, UiDrawSession& d, const ViewDefinition* activeView) {
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows | ImGuiFocusedFlags_RootWindow)) {
        d.viewsDashboardKeyboard.Note(ImGui::GetFrameCount());
    }
    if (d.viewsDashboardApplyRequestFrames > 0) {
        d.viewsDashboardApplyRequestFrames = 0;
        viewsApplyAndSync(app, d, activeView);
    } else if (d.viewsDashboardNewRequestFrames > 0) {
        d.viewsDashboardNewRequestFrames = 0;
        viewsCreateNewView(app, d, activeView);
    }
}
