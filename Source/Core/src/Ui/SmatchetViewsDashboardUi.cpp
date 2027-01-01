#include "SmatchetUI.h"

#include "SmatchetViewsDashboardUi_detail.h"
#include "SmatchetAutocompleteUi.h"
#include "AppController.h"
#include "Views.h"
#include "ViewColumnsPure.h"
#include "ConfigManager.h"
#include "ConfigSaveWorker.h"
#include "Config/KeybindingsConfig.h" // BoundHotkeyDisplay
#include "DataFreshnessCue.h"
#include "JiraBackendInstancesPure.h"
#include "Logger.h"
#include "SmatchetUiSession.h"
#include "SmatchetWindowExpand.h"
#include "SmatchetToast.h"
#include "SmatchetLocalization.h"
#include "Tracker/JqlQueryValidatePure.h"
#include "Ui/SmatchetInlineError.h"
#include "SmatchetTheme.h"
#include "Ui/GridSearchInputClassifier.h" // QueryEditorLabel
#include "Ui/SmatchetDestructiveButton.h"
#include "SmatchetDragCheckbox.h"
#include "StringUtil.h"
#include "TrackerFieldSchema.h"
#include "Ui/SmatchetIconButtons.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetMatchHighlight.h"
#include "Ui/SmatchetSecretInput.h"
#include "Ui/SmatchetSubmitKeys.h"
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
#include <chrono>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <string>
#include <unordered_set>
#include <memory>
#include <vector>

using SmatchetViewsDashboardUiDetail::CategorizeAvailableFields;
using SmatchetViewsDashboardUiDetail::CategorizedFields;
using SmatchetViewsDashboardUiDetail::PrettyColumnLabel;
using SmatchetViewsDashboardUiDetail::SyncViewsEditorDraft;

namespace {

// One enum value per editor tab. Persisted in UiDrawSession::viewsActiveTab.
enum ViewsEditorTab : int {
    Tab_Filter = 0,
    Tab_Fields = 1,
    Tab_Columns = 2,
    Tab_Sort = 3,
};

} // namespace

namespace {

// Asks for `view` to go at the top of the next frame (applyPendingViewDelete), where no pointer into the store is
// held. Nothing is asked: the notification's Undo brings the view back.
void LatchViewDelete(UiDrawSession& d, const ViewDefinition& view) {
    d.viewsPendingDeleteId = view.Id;
    d.viewsPendingDeleteToastName = view.Name;
    d.viewsPendingDeleteActive = true;
}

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
    }
    ImGui::Separator();
    const bool canDelete = ctx.store.Views.size() > 1;
    if (!canDelete) {
        ImGui::BeginDisabled();
    }
    if (ImGui::MenuItem("Delete view")) {
        // DR13b: delete targets the RIGHT-CLICKED view id, independent of which view is
        // active or whether the active view's editor is dirty. Deleting a non-active view
        // leaves the current editing context untouched.
        LatchViewDelete(d, view);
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
        if (smatchet::ui::KeyHelpHovered()) {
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

namespace {

bool OnPhone(const UiDrawSession& d) { return d.effectiveUiMode == EffectiveUiMode::Mobile; }

float s_editorCovered = 0.0f; ///< what the on-screen keyboard takes from the phone's editor

// The height of a tab's list. Above the phone's keyboard little is left: the list then keeps some rows, as far as it
// had them without the keyboard, and the editor scrolls.
float EditorListHeight(const UiDrawSession& d, float available) {
    if (!OnPhone(d)) {
        return available;
    }
    return (std::max)(available, (std::min)(available + s_editorCovered, ImGui::GetFrameHeightWithSpacing() * 5.0f));
}

// Call right before the editor's child. When the on-screen keyboard opens or another field gets the caret, the editor
// scrolls until the caret's line is inside it: the host lifts the picture by the caret's place, and without this a low
// field would be cut off there. It must happen before the child is drawn, from the caret of the last frame: ImGui does
// not draw a list that is cut off whole, and a field in it loses the caret. Once per change, so that the editor stays
// where a swipe takes it. `scroll` is that of the last frame.
void ScrollToCaretAboveKeyboard(float scroll, float height) {
    static ImGuiID s_field = 0;
    static float s_covered = 0.0f;
    const ImGuiContext& g = *GImGui;
    const ImGuiPlatformImeData& ime = g.PlatformImeDataPrev;
    if (s_editorCovered <= 0.0f || g.ActiveId == 0 || g.ActiveId != g.InputTextState.ID || !ime.WantVisible) {
        s_field = 0;
        return;
    }
    if (s_field == g.ActiveId && s_covered == s_editorCovered) {
        return;
    }
    s_field = g.ActiveId;
    s_covered = s_editorCovered;
    const float top = ImGui::GetCursorScreenPos().y;
    const float margin = g.Style.FramePadding.y * 2.0f;
    const float below = ime.InputPos.y + ime.InputLineHeight + margin - (top + height);
    const float above = top + margin - ime.InputPos.y;
    if (below > 0.0f) {
        ImGui::SetNextWindowScroll(ImVec2(-1.0f, scroll + below));
    } else if (above > 0.0f) {
        ImGui::SetNextWindowScroll(ImVec2(-1.0f, (std::max)(0.0f, scroll - above)));
    }
}

// A small button on the desktop, one of full height under a finger.
bool EditorSmallButton(const UiDrawSession& d, const char* label) {
    return OnPhone(d) ? ImGui::Button(label) : ImGui::SmallButton(label);
}

// SameLine, except on the phone where an item that would end past the screen starts the next row.
void SameLineIfItFits(const UiDrawSession& d, const char* label, float padding) {
    ImGui::SameLine();
    const float width =
        ImGui::CalcTextSize(SmatchetLocalization::LabelFromSource(label), nullptr, true).x + padding * 2.0f;
    if (OnPhone(d) && ImGui::GetContentRegionAvail().x < width) {
        ImGui::NewLine();
    }
}

void SameLineForButton(const UiDrawSession& d, const char* label) {
    SameLineIfItFits(d, label, ImGui::GetStyle().FramePadding.x);
}

// A hint beside its heading on the desktop, below it on the phone, where it wraps over the whole width.
void HintAfterHeading(const UiDrawSession& d, const char* hint) {
    if (!OnPhone(d)) {
        ImGui::SameLine();
    }
    ImGui::TextDisabled("%s", hint);
}

} // namespace

void SmatchetUI::drawViewsEditorHeader(ViewsDashboardDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;
    const ViewsStore& store = ctx.store;
    const ViewDefinition* activeView = ctx.activeView;

    // Derived every frame against the live saved view (the draft was synced this frame by
    // drawViewsDashboardWindow), never a stored flag.
    // A query Enter ran from here (or from the grid's search box) is already in the view but not saved.
    const bool dirty = d.viewsDirty || ViewDraftHasUnsavedEdits(d.viewDraft, *activeView);

    // Title row. The buffer is a display mirror of d.viewDraft.Name (see its doc comment) —
    // committing writes straight into the draft, no separate dirty flag to set.
    // The first frame of a rename: Rename... in the sidebar's row menu (or the mobile drawer's) leaves the
    // keyboard elsewhere, and the field only takes the caret in a focused window.
    const bool titleRenameStarted = d.viewsTitleEditing && !d.viewsTitleWasEditing;
    d.viewsTitleWasEditing = d.viewsTitleEditing;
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
        ImGui::SetNextItemWidth(OnPhone(d) ? -FLT_MIN : -260.0f);
        const SmatchetInput::TextResult title = SmatchetInput::Text("##ViewTitle", d.viewNameBuf, titleOpts);
        if (title.committed || title.reverted) {
            d.viewsTitleEditing = false;
            d.viewDraft.Name = d.viewNameBuf;
        }
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(d.viewDraft.Name.c_str());
        SameLineForButton(d, "Rename");
        if (EditorSmallButton(d, "Rename")) {
            d.viewsTitleEditing = true;
        }
        if (dirty) {
            SameLineIfItFits(d, "  unsaved", 0.0f);
            ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.20f, 1.0f), "  unsaved");
        }
    }

    // Action buttons on a separate row below the title for a more compact header. The commit action
    // comes first and the destructive one last; the ViewsEditorHeader UI test pins the order.
    // The keys named here are read from the bindings, so a rebind (or an unbound key) shows at once.
    const std::string applyKey =
        smatchet::ui::ShownKeys(BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "view.dashboard.apply"));
    const std::string newViewKey =
        smatchet::ui::ShownKeys(BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "view.dashboard.new_view"));
    const std::string applyTip =
        applyKey.empty() ? std::string(SmatchetLocalization::T("views.apply_tip", "Save the view and sync issues."))
                         : SmatchetLocalization::Format("views.apply_tip_key", "Save the view and sync issues (%s).",
                                                        applyKey.c_str());
    // Half the usual gap on the phone: fewer of the buttons need a second row.
    const ImVec2 gap = ImGui::GetStyle().ItemSpacing;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(OnPhone(d) ? gap.x * 0.5f : gap.x, gap.y));
    if (SmatchetIconLeadingButton(ICON_FA_ARROWS_ROTATE, "Apply & Sync", applyTip.c_str())) {
        ctx.applyAndSync();
    }
    SameLineForButton(d, "Discard");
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
    // The short label lets the phone keep the three buttons in one row.
    const char* const deleteLabel = OnPhone(d) ? SmatchetLocalization::T("common.delete", "Delete") : "Delete view";
    SameLineForButton(d, deleteLabel);
    const bool disableDelete = (store.Views.size() <= 1);
    if (disableDelete) {
        ImGui::BeginDisabled();
    }
    SmatchetPushDestructiveButtonColors();
    if (ImGui::Button(deleteLabel)) {
        LatchViewDelete(d, *activeView);
    }
    SmatchetPopDestructiveButtonColors();
    if (disableDelete) {
        ImGui::EndDisabled();
    }
    ImGui::PopStyleVar();

    // Sub-row: status / sync hints. Without a keyboard it would have nothing to name.
    if (!SmatchetHostHasKeyboard()) {
        ImGui::Separator();
        return;
    }
    std::string hints = "Active view";
    if (!applyKey.empty()) {
        hints += "  ·  press " + applyKey + " to save";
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
        SmatchetInput::TextOptions nameOpts;
        nameOpts.selectAllOnFocus = true;
        const SmatchetInput::TextResult name = SmatchetInput::Text("##ViewNameInput", d.viewNameBuf, nameOpts);
        if (name.edited || name.reverted) {
            d.viewDraft.Name = d.viewNameBuf;
        }

        ImGui::Spacing();
        const bool isPlane = smatchet::tracker::IsPlaneBackendType(d.cfg.TrackerType);
        ImGui::AlignTextToFramePadding();
        // Only Jira queries are JQL: the other backends take field:value filters, where an apostrophe and a word
        // such as "in" are plain text.
        const bool isJql =
            smatchet::tracker::BackendIndexFromType(d.cfg.TrackerType) == smatchet::tracker::kBackendJira;
        ImGui::TextUnformatted(
            smatchet::gridsearch::QueryEditorLabel(smatchet::gridsearch::GridSearchBackendFromKey(d.cfg.TrackerType)));
        ImGui::SameLine();
        const std::string currentJql(d.viewJqlEditor.buf);
        // No address (Plane and Linear have no search page, or nothing to search for): the button stays off.
        ImGui::BeginDisabled(app.BuildQueryBrowseUrl(d.cfg, currentJql).empty());
        if (EditorSmallButton(d, "Open in browser")) {
            // The buffer holds display names on Jira — hand the browser the id-canonical
            // query (names reverse-mapped) so the search matches what the view runs.
            app.OpenUrl(app.BuildQueryBrowseUrl(
                d.cfg, TrackerQueryAcp_CanonicalQueryForApply(d.cfg.TrackerType, *app.GetAvailableFields(),
                                                              app.GetAvailableUsers(), d.viewJqlEditor, currentJql)));
        }
        ImGui::EndDisabled();

        SmatchetViewsDashboardUiDetail::DrawJqlQueryEditorEmbedded(app, d, d.viewJqlEditor);
        // Compare content, not just length — a same-length edit ("abc" -> "xyz") still counts (#6).
        // The cosmetic id->name rewrite consumes its flag here so it never touches the draft
        // (typing needs focus, the rewrite needs no focus — the two can't co-occur in a frame).
        const bool semanticRewrite = d.viewJqlEditor.jqlBufSemanticRewrite;
        d.viewJqlEditor.jqlBufSemanticRewrite = false;
        if (!semanticRewrite && d.viewJqlEditor.buf != currentJql) {
            // The buffer holds display names on Jira — persist the id-canonical query of
            // record (names reverse-mapped to account ids) into the draft, same conversion
            // the editor's Save used to apply once at commit time (BuildUpdatedView, now
            // gone — the draft IS what gets saved, so this must happen on every edit frame).
            d.viewDraft.Jql =
                TrackerQueryAcp_CanonicalQueryForApply(d.cfg.TrackerType, *app.GetAvailableFields(),
                                                       app.GetAvailableUsers(), d.viewJqlEditor, d.viewJqlEditor.buf);
        }
        // What is wrong with the query, under the editor while the user types (#63). Checked again only when
        // the text changes: the scan is cheap but there is no reason to allocate for it every frame.
        static std::string s_checkedText;
        static std::string s_checkedTracker;
        static const void* s_checkedCatalog = nullptr;
        static std::size_t s_checkedCatalogSize = 0;
        static TrackerParseExplain::ParseMessage s_checkedProblem;
        const std::shared_ptr<const std::vector<TrackerField>> catalog = isJql ? app.GetAvailableFields() : nullptr;
        const std::size_t catalogSize = catalog ? catalog->size() : 0;
        if (s_checkedTracker != d.cfg.TrackerType || s_checkedCatalog != catalog.get() ||
            s_checkedCatalogSize != catalogSize || s_checkedText != d.viewJqlEditor.buf) {
            s_checkedTracker = d.cfg.TrackerType;
            s_checkedCatalog = catalog.get();
            s_checkedCatalogSize = catalogSize;
            s_checkedText = d.viewJqlEditor.buf;
            s_checkedProblem = SmatchetViewsDashboardUiDetail::ViewsEditorQueryProblem(app, d);
        }
        smatchet::ui::DrawInlineParseError(s_checkedProblem);
        const char* const queryHint =
            isPlane ? "field:value AND field:value  ·  Up/Down list  ·  Enter/Tab pick  ·  Esc close list"
                    : (isJql ? "JQL tokens + catalog  ·  Up/Down list  ·  Enter/Tab pick  ·  Esc close list"
                             : "Query tokens + catalog  ·  Up/Down list  ·  Enter/Tab pick  ·  Esc close list");
        smatchet::ui::KeyHelpText(SmatchetLocalization::TranslateSource(queryHint));
        const std::string applyKey =
            smatchet::ui::ShownKeys(BoundHotkeyDisplay(d.cfg.Keybindings.Bindings, "view.dashboard.apply"));
        ImGui::TextDisabled("%s",
                            SmatchetLocalization::Format("views.query_keys",
                                                         "Enter runs the query without saving it  ·  %s saves the view",
                                                         applyKey.empty() ? "Apply & Sync" : applyKey.c_str()));

        if (d.viewJqlEditor.jqlWantsApplyFromEnter) {
            d.viewJqlEditor.jqlWantsApplyFromEnter = false;
            if (JqlQueryValidate::IsBlockingQueryError(s_checkedProblem)) {
                // Enter on a query that cannot be sent: the error under the editor stays, nothing is applied.
                SmatchetToastManager::Instance().Push(
                    SmatchetLocalization::T("gridsearch.query_refused", "Query not applied"),
                    TrackerParseExplain::DescribeParseMessage(s_checkedProblem), ToastType::Warning);
            } else {
                viewsRunEditorQuery(app, d);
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
        if (EditorSmallButton(d, SmatchetLocalization::T("common.refresh", "Refresh"))) {
            d.triggerCatalogRefetch = true;
        }
        ImGui::EndDisabled();
        return;
    }
    const std::string error = app.GetFieldCatalogError();
    if (!noFields || error.empty()) {
        return;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().ErrorText);
    ImGui::TextWrapped("%s", SmatchetLocalization::Format("views.fields.catalog_failed",
                                                          "Couldn't load the field catalog: %s", error.c_str()));
    ImGui::PopStyleColor();
    if (EditorSmallButton(d, SmatchetLocalization::T("views.fields.retry", "Retry"))) {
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
        const float listHeight =
            ImGui::GetContentRegionAvail().y - (OnPhone(d) ? 0.0f : ImGui::GetFrameHeightWithSpacing());

        ImGui::BeginChild("ViewsFieldsAvailable", ImVec2(0, EditorListHeight(d, listHeight)), true);
        {
            if (!OnPhone(d)) { // the phone keeps the height for the fields
                ImGui::TextUnformatted("Available");
                ImGui::SameLine();
                ImGui::TextDisabled("(%zu)", availableFields.size());
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::InputTextWithHint("##ViewFieldSearch", "Search field id or name", d.fieldSearchBuf,
                                     sizeof(d.fieldSearchBuf));
            if (!OnPhone(d)) {
                ImGui::TextDisabled(
                    "%s", SmatchetLocalization::T("views.remove_column_hint",
                                                  "(right-click a grid column header to remove it from the view)"));
            }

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
            if (EditorSmallButton(d, "Select all visible")) {
                for (const TrackerField* field : visibleFields) {
                    if (field) {
                        selectedFieldSet.insert(field->Id);
                    }
                }
            }
            SameLineForButton(d, "Clear visible");
            if (EditorSmallButton(d, "Clear visible")) {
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
        HintAfterHeading(d, SmatchetViewsDashboardUiDetail::ColumnOrderHint(d.cfg.Keybindings.Bindings).c_str());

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
        const char* const tip = SmatchetLocalization::TranslateSource(
            "Tip: Add or remove columns from the Fields tab. Resize columns directly in the grid.");
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float tipHeight =
            OnPhone(d) ? ImGui::CalcTextSize(tip, nullptr, false, avail.x).y + ImGui::GetStyle().ItemSpacing.y
                       : ImGui::GetFrameHeightWithSpacing();
        const float listHeight = avail.y - tipHeight;
        ImGui::BeginChild("##ColumnOrderScroll", ImVec2(0, EditorListHeight(d, listHeight)), true);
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

        ImGui::TextDisabled("%s", tip);

        ImGui::EndTabItem();
    }
}

void SmatchetUI::drawViewsSortTab(ViewsDashboardDrawCtx& ctx) {
    UiDrawSession& d = ctx.d;

    if (ImGui::BeginTabItem("Sort")) {
        d.viewsActiveTab = Tab_Sort;
        ImGui::Spacing();
        ImGui::TextUnformatted("Sort order");
        HintAfterHeading(d, SmatchetLocalization::TranslateSource("— drag to reorder, click direction to toggle"));

        // We mutate the active view's SortSpecs in-place; bump revision after.
        ViewDefinition* mutableActive = ViewState.GetActiveViewMutable();
        const float listHeight = ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 2.0f;

        ImGui::BeginChild("##SortScroll", ImVec2(0, EditorListHeight(d, listHeight)), true);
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
static void CommitViewsSortEdit(Views& views, UiDrawSession& d, const ViewDefinition& view) {
    views.BumpRevision();
    SmatchetViewsDashboardUiDetail::FlagSortSpecsOfView(d, view);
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
        if (EditorSmallButton(d, dirLabel)) {
            dir = (dir + 1) % 3; // cycle —, Asc, Desc
            mutableActive->SortSpecs[static_cast<size_t>(i)].Direction = dir;
            CommitViewsSortEdit(ViewState, d, *mutableActive);
        }
        ImGui::SameLine();
        bool erased = false;
        if (EditorSmallButton(d, "X")) {
            mutableActive->SortSpecs.erase(mutableActive->SortSpecs.begin() + i);
            keyOrder.erase(keyOrder.begin() + i);
            CommitViewsSortEdit(ViewState, d, *mutableActive);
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
        CommitViewsSortEdit(ViewState, d, *mutableActive);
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
                    CommitViewsSortEdit(ViewState, d, *mutableActive);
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
    UiDrawSession& d = ctx.d;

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
            // A save refused for its query keeps this view, with the edits to fix still in the editor.
            const bool leave = pick == smatchet::dialogkeys::ConfirmPick::Alternate || ctx.applyAndSync();
            if (leave && !d.viewsPendingActivateId.empty()) {
                ctx.activateView(d.viewsPendingActivateId);
            }
            d.viewsPendingActivateId.clear();
            ImGui::CloseCurrentPopup();
        } else if (pick == smatchet::dialogkeys::ConfirmPick::Cancel) {
            d.viewsPendingActivateId.clear();
        }
        smatchet::ui::EndDialog(s_discardDialog);
    }
}

// The frame's view actions, as closures so the panels that draw them stay short; the bodies are the views* methods.
// The desktop window, the mobile drawer and the mobile dialogs share it. sidebarWidth comes from the caller because
// the mobile dialogs run outside a window, where GetContentRegionAvail must not be called.
ViewsDashboardDrawCtx SmatchetUI::buildViewsCtx(AppController& app, UiDrawSession& d, const ViewDefinition* activeView,
                                                float sidebarWidth, bool closeDrawerOnActivate) {
    auto applyAndSync = [this, &app, &d, activeView]() { return viewsApplyAndSync(app, d, activeView); };
    auto discardChanges = [this, &app, &d]() { viewsDiscardChanges(app, d); };
    auto createNewView = [this, &app, &d, activeView]() { viewsCreateNewView(app, d, activeView); };
    auto requestActivate = [this, &app, &d, activeView, closeDrawerOnActivate](const std::string& id) {
        viewsRequestActivate(app, d, activeView, id);
        // A switch away from unsaved edits first asks to discard them (#1117); the drawer stays open for that.
        if (closeDrawerOnActivate && !d.viewsShowDiscardConfirm) {
            d.mobileDrawerOpen = false;
        }
    };
    auto activateView = [this, &app, &d](const std::string& id) { viewsActivateView(app, d, id); };
    return ViewsDashboardDrawCtx{app,
                                 d,
                                 ViewState.GetStoreMutable(),
                                 activeView,
                                 sidebarWidth,
                                 applyAndSync,
                                 discardChanges,
                                 createNewView,
                                 requestActivate,
                                 activateView};
}

const ViewDefinition* SmatchetUI::drawViewsPreamble(AppController& app, UiDrawSession& d) {
    ViewState.EnsureLoaded(d.cfg);

    drawViewsConnectivityBanner(app, d);
    drawViewsJiraDomainPicker(app, d);

    const ViewDefinition* activeView = ViewState.GetActiveView();
    if (!activeView) {
        ImGui::TextDisabled("No views available.");
        return nullptr;
    }
    SyncViewsEditorDraft(d, *activeView);
    handleViewsDashboardShortcuts(app, d, activeView);
    return activeView;
}

void SmatchetUI::drawViewsDashboardWindow(AppController& app, UiDrawSession& d, bool embedded) {
    // embedded: the mobile Views page draws into the page child, without the show gate and the dock window.
    if (embedded) {
        drawViewsEditorPage(app, d);
        return;
    }
    if (!d.showViewsDashboard) {
        return;
    }
    const bool bFocusViews = d.requestViewsDashboardFocus;
    prepareTopLevelWindow(d, "views", 880.0f, 600.0f, bFocusViews);
    const std::string backendName = ConfigManager::NormalizeViewsBackendKey(d.cfg.TrackerType);
    std::string viewsWinTitle = SmatchetLocalization::Format("window.views_backend", "Views - %s", backendName.c_str());
    viewsWinTitle += "###SmatchetViewsDashboard";
    SmatchetWindowExpand::BeginWindow(d, viewsWinTitle.c_str());
    ImGui::Begin(viewsWinTitle.c_str(), &d.showViewsDashboard);
    SmatchetWindowExpand::DrawToggle(d);
    repairTopLevelWindow(d, "views", 520.0f, 320.0f);
    if (bFocusViews) {
        ImGui::SetWindowFocus();
        d.requestViewsDashboardFocus = false;
    }

    const ViewDefinition* activeView = drawViewsPreamble(app, d);
    if (!activeView) {
        ImGui::End();
        return;
    }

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

    ViewsDashboardDrawCtx ctx = buildViewsCtx(app, d, activeView, sidebarWidth, /*closeDrawerOnActivate=*/false);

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
    drawViewsEditorBody(ctx);
    ImGui::EndChild(); // ViewsEditor

    drawViewsModals(ctx);
    ImGui::End();
}

// The editor: title (inline-editable), status strip and action buttons, then the tabs.
void SmatchetUI::drawViewsEditorBody(ViewsDashboardDrawCtx& ctx) {
    drawViewsEditorHeader(ctx);
    if (ImGui::BeginTabBar("##ViewsEditorTabs", ImGuiTabBarFlags_None)) {
        drawViewsFilterTab(ctx);
        drawViewsFieldsTab(ctx);
        drawViewsColumnsTab(ctx);
        drawViewsSortTab(ctx);
        ImGui::EndTabBar();
    }
}

// The phone's Views page: the editor over the whole width. The view is picked in the tabs above the page, and the list
// with its search is in the drawer. The shell draws the modals every frame through drawMobileViewsModals; drawing them
// here as well would run each dialog twice per frame under two ID stacks, and the second BeginDialog finds its popup
// closed and resets the shared dialog state.
void SmatchetUI::drawViewsEditorPage(AppController& app, UiDrawSession& d) {
    // The editor ends above the on-screen keyboard and scrolls, with the banner and the site list in it: on a low
    // screen they would leave it no room. The page around it must not scroll too, as a swipe moves the inner of two.
    const float avail = ImGui::GetContentRegionAvail().y;
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pageBottom = ImGui::GetCursorScreenPos().y + avail;
    const float belowPage = viewport->Pos.y + viewport->Size.y - pageBottom;
    float covered = (std::max)(0.0f, SmatchetHostKeyboardHeight() - belowPage);
    if (avail - covered < ImGui::GetFrameHeightWithSpacing() * 3.0f) {
        covered = 0.0f; // a phone on its side: too little is left, so only the host's lift shows the caret's line
    }
    static float s_scroll = 0.0f;
    s_editorCovered = covered;
    ScrollToCaretAboveKeyboard(s_scroll, avail - covered);
    ImGui::BeginChild("ViewsEditor", ImVec2(0, avail - covered), false);
    s_scroll = ImGui::GetScrollY();
    if (const ViewDefinition* activeView = drawViewsPreamble(app, d)) {
        ViewsDashboardDrawCtx ctx = buildViewsCtx(app, d, activeView, 0.0f, /*closeDrawerOnActivate=*/false);
        ImGui::PushTextWrapPos(0.0f);
        drawViewsEditorBody(ctx);
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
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
    app.ResyncPanesOffActiveSite(d.cfg, resyncFocused);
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
    ImGui::SetNextItemWidth(OnPhone(d) ? -FLT_MIN : 280.0f);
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
