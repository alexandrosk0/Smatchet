#include "TicketFieldEditor.h"
#include "TicketFieldEditor_detail.h"
#include "TicketFieldEditor_Worklog.h"

#include "AppController.h"
#include "ComponentOptionsPickPure.h"
#include "DataFreshnessCue.h"
#include "IssueTransitionsCacheService.h"
#include "StatusComboOptionsPure.h"
#include "Ui/BulkFieldEditPure.h"
#include "TrackerDateTimeFieldEditor.h"
#include "TrackerGridFieldDisplay.h"
#include "TrackerLabelsEditor.h"
#include "CppSyntaxHighlight.h"
#include "SmatchetFieldIconRender.h"
#include "SmatchetFieldRender.h"
#include "SmatchetThemedTextEditorPalette.h"
#include "TrackerFieldValueUtils.h"
#include "TrackerFieldValueParser.h"
#include "ProjectResolver.h"
#include "RecentSelections.h"
#include "TrackerFieldPayload.h"
#include "FilterDropdown.h"
#include "GridListEdit.h"
#include "TrackerOptionDropdown.h"
#include "MarkdownConvert.h"
#include "TicketFieldEditorLongTextPure.h"
#include "TicketFieldEditorDescriptionPure.h"
#include "Ui/FieldPreviewLinePure.h"
#include "Ui/SmatchetRequiredMark.h"
#include "TouchCellEditGesture.h"
#include "Types/ProjectComponentsTypes.h"
#include "TextEditor.h"
#include "Logger.h"
#include "JiraClient.h"
#include "SmatchetLocalization.h"
#include "StringUtil.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>
#include <fstream>
#include <sstream>

namespace {

using namespace TrackerFieldValueUtils;

// P1.3 mobile interaction model (#1018 item 23): the cell-editor open gesture (long-press on a
// touch build with no touch router, click / double-click everywhere else) lives in TouchCellEditGesture.h so all
// five cell editors share one rule — the inline text cell here plus the SingleSelect / MultiSelect / Cascading
// combos, and the Labels / DateTime editors in their own TUs. Pulled in unqualified for the call
// sites below; desktop never takes the long-press branch (TouchBuild() is constexpr-false there, outside UI-test
// builds).
using SmatchetTouchEdit::ArmThenPopupCellGate;
using SmatchetTouchEdit::ShouldOpenCellEditorOnGesture;

} // namespace

smatchet::components::ComponentOptionsPick
smatchet::components::PickProjectComponents(AppController& app, const std::string& projectKey,
                                            const TrackerField& field, const std::string& catalogProjectKey,
                                            ProjectComponentsLookup& holder) {
    holder = app.GetComponentOptionsForProject(projectKey);
    if (holder.freshness != smatchet::offline::DataFreshness::Fresh && app.EnsureProjectComponentsLoaded(projectKey)) {
        holder = app.GetComponentOptionsForProject(projectKey); // report the fetch this frame, not the next
    }
    // `catalogProjectKey` was read with the catalog `field` came from (resolved once per pane per frame by the grid,
    // captured with the field by the popup): no lookup or lock per cell, and never another catalog's scope.
    const bool catalogIsRowProject =
        !holder.options && smatchet::components::CatalogIsRowProject(catalogProjectKey, projectKey);
    return PickComponentOptions(holder, catalogIsRowProject, field.AllowedValueOptions,
                                app.GetLastTrackerConnectivityState());
}

TransitionsQuery smatchet::statuscombo::BuildStatusTransitionsQuery(const AppController& app,
                                                                    const CachedTicket& ticket,
                                                                    const TrackerField& field,
                                                                    const std::string& currentValue) {
    TransitionsQuery query;
    query.IssueId = ticket.id;
    query.ProjectKey = smatchet::ExtractIssueKeyPrefix(ticket.id);
    query.IssueTypeKey = ToLowerAsciiCopy(TrimCopy(ticket.GetFieldValue("issuetype")));
    query.FromStatusKey = TrackerFieldValueUtils::ResolveOptionId(field, currentValue);
    query.FromStatusName = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
    return query;
}

smatchet::statuscombo::TicketStatusOptions
smatchet::statuscombo::PickTicketStatusOptions(const TransitionsLookup& lookup, const TransitionsQuery& query,
                                               const TrackerField& field) {
    TicketStatusOptions result;
    if (!lookup.applicable) {
        return result;
    }
    result.Applicable = true;
    result.Freshness = lookup.freshness;
    TrackerFieldOption current;
    current.Id = query.FromStatusKey;
    current.Value = query.FromStatusName;
    if (current.Value.empty()) {
        current.Value = query.FromStatusKey;
    }
    // Live = the options came from this session's fetch, not "the tracker is reachable now": a live but empty
    // list (no valid move) must not fall back to every status once offline.
    result.Pick = PickStatusComboOptions(lookup.options, lookup.fromLive, field.AllowedValueOptions, current);
    return result;
}

// First combo row when the status list is not the live transition set (Pillar 6 freshness cue). A live list is still
// cached data once offline or stale, so it only goes without a cue while it is fresh.
void smatchet::statuscombo::DrawStatusOptionsCue(StatusOptionsSource from, smatchet::offline::DataFreshness freshness) {
    if (from == StatusOptionsSource::Live && freshness == smatchet::offline::DataFreshness::Fresh) {
        return;
    }
    const char* text = nullptr;
    if (freshness == smatchet::offline::DataFreshness::Refreshing ||
        freshness == smatchet::offline::DataFreshness::LoadingNoCache) {
        text = SmatchetLocalization::T("status.cue.checking", "Checking valid transitions\xE2\x80\xA6");
    } else if (from == StatusOptionsSource::Learned) {
        text = SmatchetLocalization::T("status.cue.cached_workflow", "Saved workflow (last seen online)");
    } else if (from == StatusOptionsSource::Live) {
        // This session's fetched moves, shown while the tracker is unreachable or its last check failed.
        text = freshness == smatchet::offline::DataFreshness::CachedOffline
                   ? SmatchetLocalization::T("status.cue.live_offline", "Valid moves as last fetched (offline)")
                   : SmatchetLocalization::T("status.cue.live_stale",
                                             "Valid moves as last fetched (the last check failed)");
    } else {
        text = SmatchetLocalization::T("status.cue.all_statuses_offline",
                                       "All statuses shown \xE2\x80\x94 an invalid move is rejected when it syncs");
    }
    ImGui::TextDisabled("%s", text);
    ImGui::Separator();
}

namespace {

PendingFieldEdit MakeEdit(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values,
                          const std::string& originalValue) {
    PendingFieldEdit edit;
    edit.IssueId = issueId;
    edit.Field = field;
    edit.Values = values;
    // Scalar conflict base (ADR-0016): the pre-edit display value, captured at the single
    // MakeEdit choke point so every scalar grid/cell editor path records a base uniformly.
    // Rich (long-text modal) edits set OriginalRichValue instead and never reach here.
    smatchet::grid::bulk::CaptureScalarBase(originalValue, edit); // shared with the bulk edit (BulkFieldEditPure.h)
    return edit;
}

} // namespace

// External linkage: the inline text editor TU queues its edits through it too (TicketFieldEditor_detail.h).
void QueueEdit(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values,
               std::vector<PendingFieldEdit>& pendingEdits, const std::string& originalValue) {
    pendingEdits.push_back(MakeEdit(issueId, field, values, originalValue));
}

void QueueOpenedEdit(const std::string& issueId, const TrackerField& field, const std::vector<std::string>& values,
                     std::vector<PendingFieldEdit>& pendingEdits, const SpreadsheetState& state,
                     const std::string& liveValue) {
    QueueEdit(issueId, field, values, pendingEdits, state.EditInitialValue);
    if (liveValue != state.EditInitialValue) {
        pendingEdits.back().ReplacedValue = liveValue;
        pendingEdits.back().HasReplacedValue = true;
    }
}

namespace {

// A tick in a cell's open tick-box dropdown: collected until it closes (GridListEdit.h). The pane is latched here,
// because the edit may leave after the pane switched its tracker.
void CollectListEdit(const AppController& app, SpreadsheetState& state, const std::string& issueId,
                     const TrackerField& field, const std::vector<std::string>& values,
                     const std::string& originalValue) {
    PendingFieldEdit edit = MakeEdit(issueId, field, values, originalValue);
    edit.Target = LatchDrawingPaneTarget(app);
    smatchet::gridlist::Collect(state, std::move(edit));
}

std::string EncodeCascadingSelection(const std::string& parentId, const std::string& childId) {
    return parentId + "\x1f" + childId;
}

// Draws the inline field-value icon (status/priority sprite) centred-vertically inside the
// [rectMin, rectMax] cell rect at frame height. Shared verbatim by the single-select preview
// and combo paths, which previously inlined identical scale-and-blit blocks.
void DrawInlineFieldIconOverlay(const SmatchetLoadedIconTexture& icon, const ImVec2& rectMin, const ImVec2& rectMax) {
    if (icon.Texture == nullptr || icon.Width <= 0 || icon.Height <= 0) {
        return;
    }
    const float maxEdge = ImGui::GetFrameHeight();
    const float iw = static_cast<float>(icon.Width);
    const float ih = static_cast<float>(icon.Height);
    const float scale = maxEdge / (std::max)(iw, ih);
    const float dw = iw * scale;
    const float dh = ih * scale;
    const float rowH = rectMax.y - rectMin.y;
    const ImVec2 overlayP0(rectMin.x + 4.0f, rectMin.y + ((rowH - dh) * 0.5f));
    const ImVec2 overlayP1(overlayP0.x + dw, overlayP0.y + dh);
    ImGui::GetWindowDrawList()->AddImage(icon.Texture->GetTexRef(), overlayP0, overlayP1, ImVec2(0.0f, 0.0f),
                                         ImVec2(1.0f, 1.0f));
}

// Shows the standard hover tooltip for a select-cell preview when its text is clipped by the
// available cell width. Caller must invoke this immediately after the Selectable/combo so
// IsItemHovered() refers to it. Shared by the single/multi/cascading editors.
void DrawClippedPreviewTooltip(bool tooltipsEnabled, const char* previewCStr, float availWidth) {
    if (!tooltipsEnabled || !ImGui::IsItemHovered()) {
        return;
    }
    const ImVec2 psz = ImGui::CalcTextSize(previewCStr);
    const bool previewClipped = (availWidth > 0.0f && psz.x > availWidth + 1.0f);
    if (!previewClipped) {
        return;
    }
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(SmatchetLocalizedImGui::TooltipWrapWidth(ImGui::GetFontSize() * 48.0f));
    ImGui::TextUnformatted(previewCStr);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

// Draws the hover preview tooltip for a display-mode text cell. Description-like fields render
// markdown (ADF rich value to markdown), callstack fields use the semantic tokenizer, and other
// fields fall back to plain wrapped text. Lifted verbatim from the text editor's tooltip block.
// The caller has already gated on tooltips-enabled plus clip / newline / description plus hover.
void DrawTextCellTooltip(const CachedTicket& ticket, const TrackerField& field, const std::string& currentValue,
                         const std::string& valueForDisplay, bool isDescriptionLike) {
    const std::string* rawTip = IsTrackerDateOrDateTimeField(field.Id, &field) ? &currentValue : nullptr;
    // Convert ADF rich value → markdown so paragraph breaks (\n\n) render as
    // separate paragraphs. Plain text currentValue uses single \n (soft break in
    // markdown) which would join paragraphs into one line.
    std::string descMd;
    if (isDescriptionLike) {
        descMd =
            TicketFieldEditorLongTextPure::RichValueToTooltipMarkdown(ticket.GetFieldRichValue(field.Id), currentValue);
    }
    const std::string& tipSource =
        isDescriptionLike ? descMd : ((rawTip && !rawTip->empty()) ? *rawTip : valueForDisplay);
    // Slice 7 of code-syntax-coloring-and-tooltips — when the field is
    // the configured callstack field, colour the tooltip via the semantic callstack tokenizer
    // (same as the cell + RenderClippedFieldText path). Without this branch the callstack
    // tooltip fell through to plain TextUnformatted while the cell was coloured.
    const bool isCallstack = IsCallstackFieldId(field.Id);
    if (tipSource.empty()) {
        return;
    }
    if (isDescriptionLike) {
        RenderMarkdownTooltip(tipSource);
        return;
    }
    ImGui::BeginTooltip();
    if (isCallstack) {
        // No wrap-pos: callstack source lines are per-line semantic tokens
        // (Module!Class::Method() [File:Line]); word-wrapping them mid-line
        // mangles the layout. Render each line full-width like the cell path.
        DrawColoredCallstackText(tipSource.c_str());
    } else {
        ImGui::PushTextWrapPos(SmatchetLocalizedImGui::TooltipWrapWidth(ImGui::GetFontSize() * 48.0f));
        ImGui::TextUnformatted(tipSource.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndTooltip();
}

void RenderTextEditor(AppController& app, const CachedTicket& ticket, const TrackerField& field,
                      const std::string& currentValue, SpreadsheetState& state,
                      std::vector<PendingFieldEdit>& pendingEdits, bool tooltipsEnabled, float availWidth,
                      bool singleClickToEdit) {
    // Widget-cell unique ID is provided by the CellIdScope pushed in RenderFieldCell
    // (ticket.id + field.Id on the ImGui ID stack). Literal short labels below stay collision-free.

    // ADF / long-text fields (Jira description/environment, Plane description, custom textarea/wiki-renderer
    // fields) are too constrained by the single-line inline editor. Route them through the modal
    // editor singleton: the cell stays in display mode, the modal owns the lifecycle. v1: plain-text round-trip.
    // v2 (see docs/plans/rich-text-editing-v2-remaining.md) layers Markdown <-> ADF/HTML fidelity on top.
    if (TrackerFieldPayload::FieldUsesAdfDocument(field)) {
        if (state.IsEditingField(ticket.id, field.Id)) {
            if (state.EditJustStarted) {
                const std::string& label = !field.Name.empty() ? field.Name : field.Id;
                const std::string richValue = ticket.GetFieldRichValue(field.Id);
                // Latched once per open: the editor's draft and its Save belong to this cell's pane (#2504).
                OpenLongTextEditor(app, LatchDrawingPaneTarget(app), app.LiveCacheBackendKeys(), ticket.id, field,
                                   label, currentValue, richValue);
                // Do NOT call ImGui::OpenPopup here — we are inside a table cell.
                // ImGui requires OpenPopup and BeginPopupModal at the same window depth.
                // RenderLongTextModal (called after EndTable) sees JustOpened=true and
                // calls OpenPopup from the stable top-level location.
            }
            // Hand the lifecycle to the modal singleton; the cell falls through to the read-only preview below.
            state.ClearEditing();
        }
        // fall through to the display branch
    } else if (state.IsEditingField(ticket.id, field.Id)) {
        RenderTextInlineEdit(ticket, field, state, pendingEdits);
        return;
    }

    const std::string valueForDisplay = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
    // First line with VISIBLE content, not literally the first line: a value opening with a
    // blank line (GitHub issue bodies routinely do) otherwise drew an empty cell for a ticket
    // that has full text. Same helper — and same rule — the read-only grid cells use in
    // RenderClippedFieldText; the tooltip below still shows the untouched value.
    const smatchet::field_preview::PreviewLine preview = smatchet::field_preview::FirstVisibleLine(valueForDisplay);
    const std::string& display = preview.Text;
    const bool hasNewlineInValue = preview.HasMoreLines;
    const float regionAvail = (availWidth > 0.0f) ? availWidth : ImGui::GetContentRegionAvail().x;
    const bool textCellClicked = ImGui::SelectableRaw(display.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick);
    if (ShouldOpenCellEditorOnGesture(textCellClicked, singleClickToEdit)) {
        state.StartEditingField(ticket.id, field.Id, currentValue);
    }
    const ImVec2 textSize = ImGui::CalcTextSize(display.c_str());
    const bool horizontallyClipped = (regionAvail > 0.0f && textSize.x > regionAvail + 1.0f);
    // GitHub body + Jira description carry markdown — render preview tooltip on
    // hover even when the cell fits in one line (no clip / no newline). Other
    // text fields keep the clip-gate so plain values don't tooltip noisily.
    const bool isDescriptionLike = IsDescriptionLikeFieldId(field.Id);
    if (tooltipsEnabled && (hasNewlineInValue || horizontallyClipped || isDescriptionLike) && ImGui::IsItemHovered()) {
        DrawTextCellTooltip(ticket, field, currentValue, valueForDisplay, isDescriptionLike);
    }
}

// The sentence shown under "No options" when the catalog was fetched without a project scope (#2146):
// it tells the user WHY the list is empty and what to change. Without it an unscoped default view
// ("assignee=currentUser()") produced silently empty version / custom-option dropdowns while the log
// said the catalog had loaded fine. Null when the catalog is scoped.
const char* UnscopedCatalogHint(bool catalogUnscoped) {
    if (!catalogUnscoped) {
        return nullptr;
    }
    return SmatchetLocalization::T("field.no_options.unscoped_hint",
                                   "This view has no single project, so project-scoped options were not loaded. "
                                   "Add `project = KEY` to the view's JQL to load them.");
}

// Draws the open single-select combo body through the shared dropdown (filter, recent picks, keyboard):
// the caller owns the begin / end combo pair and anything drawn above (the status cue).
void RenderSingleSelectComboBody(const CachedTicket& ticket, const TrackerField& field, const std::string& currentValue,
                                 std::vector<PendingFieldEdit>& pendingEdits, const std::string& recentsScope,
                                 bool catalogUnscoped, const std::vector<TrackerFieldOption>* opts = nullptr) {
    if (!opts) {
        opts = &field.AllowedValueOptions;
    }
    const std::string currentId = ResolveOptionId(field, currentValue);
    std::vector<smatchet::dropdown::Item> items;
    items.reserve(opts->size());
    for (const auto& option : *opts) {
        smatchet::dropdown::Item item = smatchet::dropdown::ItemForOption(option);
        item.Checked = !currentId.empty() && currentId == item.Id;
        items.push_back(item);
    }
    smatchet::dropdown::Options options = smatchet::dropdown::SingleSelect(recentsScope);
    options.ClearLabel = SmatchetLocalization::T("field.clear", "<clear>");
    options.EmptyHint = UnscopedCatalogHint(catalogUnscoped);
    const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, options);
    if (ev.Kind == smatchet::dropdown::EventKind::Cleared) {
        QueueEdit(ticket.id, field, {}, pendingEdits, ticket.GetFieldValue(field.Id));
    } else if (ev.Kind == smatchet::dropdown::EventKind::Picked) {
        // Guard against re-selecting the current value for status field — Jira's /transitions
        // response omits the current status, so resubmitting it would have no matching transition.
        // ev.Id is the Id-or-Value fallback (OptionPickId), so an id-less option queues its Value and
        // never {""} (a field clear) — CPP_CODE_AUDIT.md #33.
        if (!(field.Id == "status" && ev.Id == currentId && !currentId.empty())) {
            QueueEdit(ticket.id, field, {ev.Id}, pendingEdits, ticket.GetFieldValue(field.Id));
        }
    }
}

void RenderSingleSelectEditor(const AppController& app, const CachedTicket& ticket, const TrackerField& field,
                              const std::string& currentValue, SpreadsheetState& state,
                              std::vector<PendingFieldEdit>& pendingEdits, bool tooltipsEnabled, bool singleClickToEdit,
                              const std::string& cacheBackendKey) {
    const float cellAvail = ImGui::GetContentRegionAvail().x;
    SmatchetLoadedIconTexture overlayIcon{};
    std::string overlayLoadErr;
    const bool haveOverlayIcon =
        SmatchetFieldIconRender::TryGetInlineFieldIconTexture(app, field, currentValue, overlayIcon, overlayLoadErr);
    (void)overlayLoadErr;

    // Hot path: ResolveOptionId + ResolveDisplayValue both parse / linear-scan against the raw JSON
    // value blob. They're only needed when the combo opens (currentId for the selected-row check)
    // or when the visible preview text actually shows (haveOverlayIcon = false). For a 100-row
    // priority column they fired ~100×/frame and the result was discarded.
    std::string preview;
    const char* previewCStr;
    if (haveOverlayIcon) {
        previewCStr = " ";
    } else {
        preview = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
        previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
    }
    // Combo cells always render as a flat Selectable preview (no BeginCombo's blue framed
    // background). Click threshold depends on `singleClickToEdit`: single-click mode arms on
    // any click; double-click mode arms only on double-click. Once armed, the next frame
    // force-opens the combo popup via OpenPopupEx + IsPopupOpen probe; on dismiss the arm
    // clears and the cell falls back to the Selectable preview.
    const std::string editorKey = ticket.id + "::" + field.Id;
    if (!ArmThenPopupCellGate(state.EditArmedKey, state.EditArmedJustOpened, editorKey, "##singleselect", previewCStr,
                              cellAvail, singleClickToEdit)) {
        const ImVec2 selMin = ImGui::GetItemRectMin();
        const ImVec2 selMax = ImGui::GetItemRectMax();
        if (haveOverlayIcon) {
            DrawInlineFieldIconOverlay(overlayIcon, selMin, selMax);
        }
        if (tooltipsEnabled && ImGui::IsItemHovered()) {
            if (haveOverlayIcon && preview.empty()) {
                preview = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
                previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
            }
            DrawClippedPreviewTooltip(tooltipsEnabled, previewCStr, cellAvail);
        }
        return;
    }
    // ID uniqueness comes from RenderFieldCell's CellIdScope (ticket.id + field.Id on stack).
    const float comboAvailBefore = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(cellAvail);
    const bool comboOpened =
        ImGui::BeginCombo("##singleselect", previewCStr, ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_HeightLargest);
    const ImVec2 comboMin = ImGui::GetItemRectMin();
    const ImVec2 comboMax = ImGui::GetItemRectMax();
    if (comboOpened) {
        const std::vector<TrackerFieldOption>* opts = &field.AllowedValueOptions;
        std::vector<TrackerFieldOption> statusOptions;
        if (field.Id == "status") {
            // Pillar 6: never block on the live transitions fetch. Live transitions, else the workflow
            // remembered from earlier online use, else every status; the current status always shows.
            // Asked of the tracker of the pane drawing this cell, not the focused one (#2489).
            const PendingActionTarget pane = LatchDrawingPaneTarget(app);
            const TransitionsQuery query =
                smatchet::statuscombo::BuildStatusTransitionsQuery(app, ticket, field, currentValue);
            app.EnsureIssueTransitionsLoaded(query, pane);
            const TransitionsLookup lookup = app.GetAvailableTransitionsForIssue(query, pane);
            smatchet::statuscombo::TicketStatusOptions status =
                smatchet::statuscombo::PickTicketStatusOptions(lookup, query, field);
            if (status.Applicable) {
                statusOptions = std::move(status.Pick.Options);
                opts = &statusOptions;
                smatchet::statuscombo::DrawStatusOptionsCue(status.Pick.From, status.Freshness);
            }
        }
        RenderSingleSelectComboBody(ticket, field, currentValue, pendingEdits,
                                    smatchet::recents::MakeScopeKey(cacheBackendKey, field.Id),
                                    opts->empty() && app.FieldCatalogLacksProjectScope(), opts);
        ImGui::EndCombo();
    }

    if (haveOverlayIcon) {
        DrawInlineFieldIconOverlay(overlayIcon, comboMin, comboMax);
    }
    // Tooltip only fires when the combo is actually hovered — defer the clip-test text measurement
    // (and resolve the preview lazily for the icon-overlay branch where preview was skipped).
    if (tooltipsEnabled && ImGui::IsItemHovered()) {
        if (haveOverlayIcon && preview.empty()) {
            preview = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);
            previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
        }
        DrawClippedPreviewTooltip(tooltipsEnabled, previewCStr, comboAvailBefore);
    }
}

// Draws the open multi-select combo body: a freshness cue when the list is not live, then the shared
// dropdown in tick-box mode (clear-all, filter, recent picks; ticked options stay listed while a filter
// hides them). The caller owns BeginCombo/EndCombo and the effective-option resolution. `selectedSet`
// is mutated as the user toggles options, and each change is collected for the edit sent on close.
void RenderMultiSelectComboBody(const AppController& app, const CachedTicket& ticket, const TrackerField& field,
                                SpreadsheetState& state, const std::string& recentsScope,
                                const std::vector<TrackerFieldOption>* opts, smatchet::offline::DataFreshness freshness,
                                const std::string& freshnessDetail, std::unordered_set<std::string>& selectedSet,
                                bool catalogUnscoped, AppController* refreshApp = nullptr,
                                const std::string& refreshProjectKey = std::string()) {
    // Pillar 6: say when the list is saved, refreshing or not available yet instead of spinning.
    if (freshness != smatchet::offline::DataFreshness::Fresh) {
        DataFreshnessCue::Draw(freshness, freshnessDetail.empty() ? nullptr : freshnessDetail.c_str());
        // A saved list served inside its lifetime looks complete but may be out of date; a failed fetch is
        // retried at once. Not while offline (nothing to ask) or while the fetch runs.
        if (refreshApp != nullptr && !refreshProjectKey.empty() &&
            freshness == smatchet::offline::DataFreshness::CachedStale) {
            ImGui::SameLine();
            if (ImGui::SmallButton(SmatchetLocalization::T("common.refresh", "Refresh"))) {
                refreshApp->RefreshProjectComponents(refreshProjectKey);
            }
        }
        ImGui::Separator();
    }

    // SecondaryValue (a component's description) is matched by the filter, shown beside the label
    // when it fits, and always available as the tooltip.
    const std::vector<smatchet::dropdown::Item> items = smatchet::dropdown::ItemsForOptions(
        *opts, true, [&selectedSet](const char* id) { return selectedSet.find(id) != selectedSet.end(); });
    smatchet::dropdown::Options options =
        smatchet::dropdown::TickBoxes(recentsScope, SmatchetLocalization::T("field.clear_all", "<clear all>"));
    // With nothing cached the cue above already says why the list is empty. A successful fetch that
    // returned zero components is Fresh, so a genuinely empty project shows the no-options text.
    if (!smatchet::offline::ShouldRenderContent(freshness)) {
        options.EmptyText = "";
    }
    options.EmptyHint = UnscopedCatalogHint(catalogUnscoped);
    const smatchet::dropdown::Event ev = smatchet::dropdown::DrawBody(items, options);
    if (ev.Kind == smatchet::dropdown::EventKind::Cleared) {
        if (!selectedSet.empty()) {
            selectedSet.clear();
            CollectListEdit(app, state, ticket.id, field, {}, ticket.GetFieldValue(field.Id));
        }
    } else if (ev.Kind == smatchet::dropdown::EventKind::Picked) {
        if (selectedSet.erase(ev.Id) == 0) {
            selectedSet.insert(ev.Id);
        }
        std::vector<std::string> updated(selectedSet.begin(), selectedSet.end());
        std::sort(updated.begin(), updated.end());
        CollectListEdit(app, state, ticket.id, field, updated, ticket.GetFieldValue(field.Id));
    }
}

// The option list a components editor or cell uses for its row: PickProjectComponents on the row's project.
smatchet::components::ComponentOptionsPick PickRowComponents(AppController& app, const CachedTicket& ticket,
                                                             const TrackerField& field,
                                                             const std::string& catalogProjectKey,
                                                             ProjectComponentsLookup& holder) {
    return smatchet::components::PickProjectComponents(app, smatchet::ExtractIssueKeyPrefix(ticket.id), field,
                                                       catalogProjectKey, holder);
}

void RenderMultiSelectEditor(AppController& app, const CachedTicket& ticket, const TrackerField& field,
                             const std::string& currentValue, SpreadsheetState& state,
                             std::vector<PendingFieldEdit>& pendingEdits, bool tooltipsEnabled, bool singleClickToEdit,
                             const std::string& catalogProjectKey, const std::string& cacheBackendKey) {
    // The grid components MultiSelect is scoped to THIS row's own Jira project, as PickProjectComponents
    // (TicketFieldEditor.h) explains. Every other field keeps the global AllowedValueOptions.
    const std::vector<TrackerFieldOption>* opts = &field.AllowedValueOptions;
    ProjectComponentsLookup rowComponents;
    smatchet::offline::DataFreshness optionsFreshness = smatchet::offline::DataFreshness::Fresh;
    if (field.Id == "components") {
        const smatchet::components::ComponentOptionsPick pick =
            PickRowComponents(app, ticket, field, catalogProjectKey, rowComponents);
        opts = pick.Options;
        optionsFreshness = pick.Freshness;
    }
    // Resolve current selection ids against the effective option set (matters when a row's project
    // uses a per-project list distinct from the global catalog).
    TrackerField effectiveField = field;
    effectiveField.AllowedValueOptions = *opts;
    // Resolve the collapsed-cell preview against the same per-project option set as the dropdown
    // list (effectiveField). Passing the global &field here made cross-project component ids fall
    // through ResolveDisplayValueForSubmittedSelection's allowed-value scan and render the raw id.
    const std::string preview = ResolveDrawingPaneDisplayValue(app, field.Id, &effectiveField, currentValue);
    const float cellAvail = ImGui::GetContentRegionAvail().x;
    // Arm-then-popup: see RenderSingleSelectEditor. Shared scaffold in ArmThenPopupCellGate.
    const std::string editorKey = ticket.id + "::" + field.Id;
    // Match RenderSingleSelectEditor: an empty preview becomes the EmptySelectPreviewLabel placeholder
    // so the collapsed Selectable keeps a tappable width on touch (an empty cell otherwise collapses
    // to a zero-width long-press target).
    const char* previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
    if (!ArmThenPopupCellGate(state.EditArmedKey, state.EditArmedJustOpened, editorKey, "##multiselect", previewCStr,
                              cellAvail, singleClickToEdit)) {
        DrawClippedPreviewTooltip(tooltipsEnabled, previewCStr, cellAvail);
        return;
    }
    // ID uniqueness comes from RenderFieldCell's CellIdScope (ticket.id + field.Id on stack).
    const float comboAvailBefore = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##multiselect", preview.c_str(),
                          ImGuiComboFlags_NoArrowButton | ImGuiComboFlags_HeightLargest)) {
        const std::vector<std::string> selectedIds =
            smatchet::gridlist::OpenValues(state, editorKey, ResolveCurrentSelectionIds(effectiveField, currentValue),
                                           ImGui::GetFrameCount(), pendingEdits);
        std::unordered_set<std::string> selectedSet(selectedIds.begin(), selectedIds.end());
        // Components have their own per-project lazy path, so the unscoped-catalog hint would
        // mislead there; every other project-scoped multi-select (versions, custom options) gets it.
        const bool catalogUnscoped = field.Id != "components" && opts->empty() && app.FieldCatalogLacksProjectScope();
        RenderMultiSelectComboBody(
            app, ticket, field, state, smatchet::recents::MakeScopeKey(cacheBackendKey, field.Id), opts,
            optionsFreshness, rowComponents.lastError, selectedSet, catalogUnscoped,
            field.Id == "components" ? &app : nullptr,
            field.Id == "components" ? smatchet::ExtractIssueKeyPrefix(ticket.id) : std::string());
        ImGui::EndCombo();
    }
    DrawClippedPreviewTooltip(tooltipsEnabled, preview.c_str(), comboAvailBefore);
}

void RenderCascadingSelectEditor(const AppController& app, const CachedTicket& ticket, const TrackerField& field,
                                 const std::string& currentValue, std::vector<PendingFieldEdit>& pendingEdits,
                                 bool tooltipsEnabled, SpreadsheetState& state, bool singleClickToEdit) {
    std::string parentId;
    std::string childId;
    TryResolveCascadingSelection(field, currentValue, parentId, childId);
    const std::string preview = ResolveDrawingPaneDisplayValue(app, field.Id, &field, currentValue);

    const float cellAvail = ImGui::GetContentRegionAvail().x;
    // Arm-then-popup: see RenderSingleSelectEditor. Shared scaffold in ArmThenPopupCellGate.
    const std::string editorKey = ticket.id + "::" + field.Id;
    // Match RenderSingleSelectEditor: an empty preview becomes the EmptySelectPreviewLabel placeholder
    // so the collapsed Selectable keeps a tappable width on touch (an empty cell otherwise collapses
    // to a zero-width long-press target).
    const char* previewCStr = preview.empty() ? EmptySelectPreviewLabel(field) : preview.c_str();
    if (!ArmThenPopupCellGate(state.EditArmedKey, state.EditArmedJustOpened, editorKey, "##cascadeselect", previewCStr,
                              cellAvail, singleClickToEdit)) {
        DrawClippedPreviewTooltip(tooltipsEnabled, previewCStr, cellAvail);
        return;
    }
    // ID uniqueness comes from RenderFieldCell's CellIdScope (ticket.id + field.Id on stack).
    const float comboAvailBefore = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##cascadeselect", preview.c_str(), ImGuiComboFlags_NoArrowButton)) {
        if (ImGui::Selectable("<clear>", parentId.empty() && childId.empty())) {
            QueueEdit(ticket.id, field, {}, pendingEdits, ticket.GetFieldValue(field.Id));
        }
        ImGui::Separator();
        for (const auto& parent : field.AllowedValueOptions) {
            if (parent.Children.empty()) {
                const bool selected = (parent.Id == parentId && childId.empty());
                if (ImGui::Selectable(parent.Value.c_str(), selected)) {
                    QueueEdit(ticket.id, field, {EncodeCascadingSelection(parent.Id, std::string())}, pendingEdits,
                              ticket.GetFieldValue(field.Id));
                }
                continue;
            }

            if (ImGui::BeginMenu(parent.Value.c_str())) {
                const bool parentOnlySelected = (parent.Id == parentId && childId.empty());
                if (ImGui::Selectable("<parent only>", parentOnlySelected)) {
                    QueueEdit(ticket.id, field, {EncodeCascadingSelection(parent.Id, std::string())}, pendingEdits,
                              ticket.GetFieldValue(field.Id));
                }
                ImGui::Separator();
                for (const auto& child : parent.Children) {
                    const bool selected = (parent.Id == parentId && child.Id == childId);
                    if (ImGui::Selectable(child.Value.c_str(), selected)) {
                        QueueEdit(ticket.id, field, {EncodeCascadingSelection(parent.Id, child.Id)}, pendingEdits,
                                  ticket.GetFieldValue(field.Id));
                    }
                }
                ImGui::EndMenu();
            }
        }
        ImGui::EndCombo();
    }
    DrawClippedPreviewTooltip(tooltipsEnabled, preview.c_str(), comboAvailBefore);
}

/// RAII helper that pushes ticket.id + field-id onto the ImGui ID stack at cell entry, popping on
/// scope exit. Every widget inside RenderFieldCell (and the editors it dispatches to) inherits a
/// cell-unique ID without each call site re-allocating a "##TextCell_<ticket>_<field>" string.
/// Saves an estimated 4-6 std::string allocations per cell per frame across ~200 visible rows ×
/// ~30 columns.
struct CellIdScope {
    // Pushes ticket.id then fieldId — or the column index when fieldId is empty.
    // PushID("") hashes to the same value for every empty-FieldId column, which
    // would collapse synthetic / errored-catalog rows onto a single ImGui ID
    // and leak edit-state and popups between cells. The columnIndex fallback
    // keeps each cell distinct.
    CellIdScope(const char* ticketId, const char* fieldId, int columnIndex) {
        ImGui::PushID(ticketId);
        if (fieldId != nullptr && fieldId[0] != '\0') {
            ImGui::PushID(fieldId);
        } else {
            ImGui::PushID(columnIndex);
        }
    }
    ~CellIdScope() {
        ImGui::PopID();
        ImGui::PopID();
    }
    CellIdScope(const CellIdScope&) = delete;
    CellIdScope& operator=(const CellIdScope&) = delete;
};

// Opens the editor of this cell when a key asked for it (F2, Enter, a typed character on the active cell: the grid's
// cursor keys leave the request on `state` and the cell consumes it on its next draw). Each editor kind opens through
// the code that already owns it, so a keyboard open and a click open reach the same state:
// Text cells start the inline editor: F2 puts the caret at the end, Enter selects the value, and a typed character
// replaces it; a typed seed on an F2 request (F2, then a character before the cell was drawn) is appended to the
// value. Dropdown cells (single / multi select, cascading, labels) arm the popup, which opens on its next draw, and a
// typed character is handed to the dropdown's filter. Date cells open their picker.
// A typed seed counts as newer input than a value the tracker rejected: the editor opens on the live value plus the
// seed, not on the rejected value (SeedFromRejectedValue reseeds only an untouched buffer). A duration cell edits in a
// fixed buffer: a value plus seed too long for it drops the seed and F2 opens on the value alone. Text has no such
// limit. A request for another cell stays for it; the caller drops what no cell took.
void StartEditFromKey(const CachedTicket& ticket, const TicketGridColumn& column, const TrackerField& field,
                      const std::string& currentValue, SpreadsheetState& state) {
    if (state.KeyEditIssueId != ticket.id || state.KeyEditFieldId != column.FieldId) {
        return;
    }
    const GridEditStart kind = state.KeyEditKind;
    const std::string seed = state.KeyEditSeed;
    state.ClearKeyEdit();
    switch (column.Plan) {
    case TicketGridColumn::RenderPlan::TextEditor:
        if (kind == GridEditStart::Typed && !TrackerFieldPayload::FieldUsesAdfDocument(field)) {
            state.StartEditingFieldWithText(ticket.id, field.Id, currentValue, seed);
        } else if (kind == GridEditStart::CaretAtEnd && !seed.empty() &&
                   (!IsTimeDurationField(field.Id) || currentValue.size() + seed.size() < sizeof(state.EditBuffer)) &&
                   !TrackerFieldPayload::FieldUsesAdfDocument(field)) {
            // F2 then a typed character: the text is appended and the caret stays at the end.
            state.StartEditingFieldWithText(ticket.id, field.Id, currentValue, currentValue + seed);
            state.PendingGridInputTextDeselect = true;
            state.PendingGridInputTextSelectAll = false;
        } else {
            state.StartEditingField(ticket.id, field.Id, currentValue);
            // StartEditingField puts the caret at the end (F2); Enter keeps ImGui's select-all instead.
            state.PendingGridInputTextDeselect = kind != GridEditStart::SelectAll;
            state.PendingGridInputTextSelectAll = kind == GridEditStart::SelectAll;
        }
        break;
    case TicketGridColumn::RenderPlan::DateTimeEditor:
        state.StartEditingField(ticket.id, field.Id, currentValue);
        break;
    case TicketGridColumn::RenderPlan::SingleSelect:
    case TicketGridColumn::RenderPlan::MultiSelect:
    case TicketGridColumn::RenderPlan::Cascading:
    case TicketGridColumn::RenderPlan::Labels:
        state.EditArmedKey = ticket.id + "::" + field.Id;
        state.EditArmedJustOpened = true;
        if (!seed.empty()) { // a Typed seed, or one an F2 request picked up while it waited
            smatchet::dropdown::TypeIntoNextOpen(seed);
        }
        break;
    default:
        break;
    }
}

// Dispatches the "special" column render plans (attachments, watchers, votes, worklog, progress,
// issue-restriction) to their grid-field-display renderers. Returns true when the cell was drawn.
// A false result means the plan's guard did not match, so the caller falls through to its original
// break path — the worklog modal tail. The time-spent plan is intentionally NOT routed here, since
// it always draws and then falls through to the modal; the worklog plan owns its modal inline
// because it consumes the cell.
bool TryRenderSpecialColumnPlan(AppController& app, const CachedTicket& ticket, const TicketGridColumn& column,
                                const TrackerField* field, const std::string& currentValue, float availWidth,
                                bool tooltipsEnabled, TrackerGridFieldAsyncState& trackerGridAsync) {
    switch (column.Plan) {
    case TicketGridColumn::RenderPlan::SpecialAttachment:
        if (field == nullptr || IsAttachmentFieldId(field->Id)) {
            TrackerGridFieldDisplay::RenderAttachmentsField(app, currentValue, availWidth, tooltipsEnabled);
            return true;
        }
        return false;
    case TicketGridColumn::RenderPlan::SpecialWatchers:
        if (field == nullptr || TrackerGridFieldDisplay::IsWatchersColumnId(field->Id)) {
            TrackerGridFieldDisplay::RenderWatchersField(app, ticket.id, currentValue, availWidth, tooltipsEnabled,
                                                         trackerGridAsync);
            return true;
        }
        return false;
    case TicketGridColumn::RenderPlan::SpecialVotes:
        if (field == nullptr || TrackerGridFieldDisplay::IsVotesColumnId(field->Id)) {
            TrackerGridFieldDisplay::RenderVotesField(app, ticket.id, currentValue, availWidth, tooltipsEnabled,
                                                      trackerGridAsync);
            return true;
        }
        return false;
    case TicketGridColumn::RenderPlan::SpecialWorklog:
        if (field == nullptr || TrackerGridFieldDisplay::IsWorklogColumnId(field->Id)) {
            // Jira's "Log Work" column is the name users look for when they want to log hours, so
            // the cell is an action, not a read-out: clicking it opens the same time-tracking
            // dialog the `timespent` cell does (#2083). The modal is drawn here rather than via
            // RenderFieldCell's tail because this branch consumes the cell (returns true).
            if (TrackerGridFieldDisplay::RenderWorklogField(currentValue, availWidth, tooltipsEnabled)) {
                TicketFieldEditorWorklog::OpenWorklogDialog(ticket, column.FieldId);
            }
            TicketFieldEditorWorklog::RenderTimeTrackingModal(app, app, ticket, column.FieldId);
            return true;
        }
        return false;
    case TicketGridColumn::RenderPlan::SpecialProgress:
        return TrackerGridFieldDisplay::TryRenderProgressJsonField(currentValue, availWidth);
    case TicketGridColumn::RenderPlan::SpecialIssueRestriction:
        return TrackerGridFieldDisplay::TryRenderIssueRestrictionField(currentValue, availWidth, tooltipsEnabled);
    default:
        return false;
    }
}

// Renders a read-only / display-mode cell value (the fall-through for every non-editable column
// plan, and the editable plans when allowEdits is false). Date-like columns format via the date
// helper; components cells resolve names against the row's own project options; description-like
// fields get a lazy markdown hover tooltip. Extracted verbatim from RenderFieldCell's
// renderPlainText lambda; behaviour byte-identical.
void RenderPlainTextCell(AppController& app, const CachedTicket& ticket, const TicketGridColumn& column,
                         const TrackerField* field, const std::string& currentValue, float availWidth,
                         bool tooltipsEnabled, const std::string& dateFormatOption, int thresholdDays, bool disabled,
                         const std::string& catalogProjectKey) {
    std::string display;
    if (column.IsDateLike) {
        display = DisplayValueForTrackerDateField(column.FieldId, field, currentValue, dateFormatOption, thresholdDays);
    } else {
        // Components cells on cross-project views resolve their display name against this row's
        // own project options (PickRowComponents, as in RenderMultiSelectEditor). The global
        // components field has empty/wrong AllowedValueOptions cross-project, so without this the
        // collapsed cell rendered the raw numeric component id instead of its name.
        const TrackerField* displayField = field;
        TrackerField effectiveField;
        if (field != nullptr && column.FieldId == "components") {
            ProjectComponentsLookup rowComponents;
            const smatchet::components::ComponentOptionsPick pick =
                PickRowComponents(app, ticket, *field, catalogProjectKey, rowComponents);
            effectiveField = *field;
            effectiveField.AllowedValueOptions = *pick.Options;
            displayField = &effectiveField;
        }
        display = ResolveDrawingPaneDisplayValue(app, column.FieldId, displayField, currentValue);
    }
    if (disabled && display.empty()) {
        display = "-";
    }
    const bool isDescriptionField = IsDescriptionLikeFieldId(column.FieldId);
    if (isDescriptionField) {
        // Lazy: parse ADF → markdown only on actual hover, not per-cell per-frame.
        RenderClippedFieldText(display, availWidth, false, disabled, nullptr, false, &column.FieldId);
        if (tooltipsEnabled && ImGui::IsItemHovered()) {
            RenderMarkdownTooltip(TicketFieldEditorLongTextPure::RichValueToTooltipMarkdown(
                ticket.GetFieldRichValue(column.FieldId), currentValue));
        }
    } else {
        const std::string* tip = column.IsDateLike ? &currentValue : nullptr;
        RenderClippedFieldText(display, availWidth, tooltipsEnabled, disabled, tip, false, &column.FieldId);
    }
}
} // namespace

void TicketFieldEditor::RenderFieldCell(AppController& app, const CachedTicket& ticket, const TicketGridColumn& column,
                                        int columnIndex, const TrackerField* field, const std::string& currentValue,
                                        float availWidth, bool tooltipsEnabled, bool allowEdits,
                                        SpreadsheetState& state, std::vector<PendingFieldEdit>& pendingEdits,
                                        TrackerGridFieldAsyncState& trackerGridAsync,
                                        const std::string& dateFormatOption, int thresholdDays, bool singleClickToEdit,
                                        const std::string& catalogProjectKey, const std::string& cacheBackendKey) {
    SMATCHET_UI_PERF_SCOPE("RenderFieldCell");
    CellIdScope cellIds(ticket.id.c_str(), column.FieldId.c_str(), columnIndex);
    // Cached recorded-cmd-list dispatch: cache hit replays in ~5 µs / cell; miss invokes
    // the Lua provider on a recorder which builds an opcode list we cache. See
    // docs/plans/shipped/lua-recorded-cmd-list.md and AppController::TryRenderCachedLuaField.
    // Passing `allowEdits` through means draw:input_text can't bypass grid-level edit-
    // disabled states — read-only folds catalog + allowEdits, which holds the editmeta answer.
    const bool handledByLua =
        app.TryRenderCachedLuaField(column.FieldId, ticket, currentValue, availWidth, field, allowEdits);
    if (handledByLua) {
        return;
    }

    if (SmatchetFieldIconRender::TryDrawFieldValueIcon(app, column.FieldId, field, currentValue, availWidth,
                                                       tooltipsEnabled, allowEdits)) {
        return;
    }

    if (TryRenderSpecialColumnPlan(app, ticket, column, field, currentValue, availWidth, tooltipsEnabled,
                                   trackerGridAsync)) {
        return;
    }

    if (state.KeyEditKind != GridEditStart::None && allowEdits && field != nullptr) {
        StartEditFromKey(ticket, column, *field, currentValue, state);
    }

    if (DispatchEditorByPlan(app, ticket, column, field, currentValue, availWidth, tooltipsEnabled, allowEdits, state,
                             pendingEdits, dateFormatOption, thresholdDays, singleClickToEdit, catalogProjectKey,
                             cacheBackendKey)) {
        return;
    }

    TicketFieldEditorWorklog::RenderTimeTrackingModal(app, app, ticket, column.FieldId);
}

bool TicketFieldEditor::DispatchEditorByPlan(
    AppController& app, const CachedTicket& ticket, const TicketGridColumn& column, const TrackerField* field,
    const std::string& currentValue, float availWidth, bool tooltipsEnabled, bool allowEdits, SpreadsheetState& state,
    std::vector<PendingFieldEdit>& pendingEdits, const std::string& dateFormatOption, int thresholdDays,
    bool singleClickToEdit, const std::string& catalogProjectKey, const std::string& cacheBackendKey) {
    auto renderPlainText = [&](bool disabled) {
        RenderPlainTextCell(app, ticket, column, field, currentValue, availWidth, tooltipsEnabled, dateFormatOption,
                            thresholdDays, disabled, catalogProjectKey);
    };

    // A column can resolve its field to nullptr transiently when the active field catalog is
    // swapped out from under the grid — e.g. rapidly switching the focused pane between panes
    // bound to different backends (Jira<->GitHub): the column keeps its old RenderPlan but the
    // field id no longer exists in the just-activated backend's catalog. Every interactive
    // editor case below dereferences *field (RenderSingleSelectEditor -> TryGetInlineFieldIcon-
    // Texture read field.Id through the null pointer -> AV in std::hash). Fall back to a
    // read-only plain-text cell for that frame instead of crashing; the next frame resolves the
    // field against the new catalog. RenderPlainTextCell is null-field-safe.
    if (field == nullptr) {
        renderPlainText(true);
        return true;
    }

    // The armed key is empty while no cell is edited, so the string is built for the frames of an edit only.
    if (allowEdits && field->IsRequired &&
        (state.IsEditingField(ticket.id, field->Id) ||
         (!state.EditArmedKey.empty() && state.EditArmedKey == ticket.id + "::" + field->Id))) {
        smatchet::ui::DrawRequiredMark();
        ImGui::SameLine(0.0f, 4.0f);
    }

    switch (column.Plan) {
    case TicketGridColumn::RenderPlan::SpecialTimeSpent:
        TicketFieldEditorWorklog::RenderTimeSpentButton(ticket, column.FieldId, currentValue, availWidth,
                                                        tooltipsEnabled);
        return false;
    case TicketGridColumn::RenderPlan::PlainText:
        renderPlainText(column.CatalogReadOnly);
        return true;
    case TicketGridColumn::RenderPlan::Labels:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        TrackerLabelsEditor::RenderLabelsFieldEditor(
            app, app, ticket, *field, currentValue, ResolveDrawingPaneDisplayValue(app, field->Id, field, currentValue),
            [&](const std::string& issueId, const TrackerField& fld, const std::vector<std::string>& values) {
                CollectListEdit(app, state, issueId, fld, values, currentValue);
            },
            state, pendingEdits, cacheBackendKey, singleClickToEdit);
        return true;
    case TicketGridColumn::RenderPlan::Cascading:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        RenderCascadingSelectEditor(app, ticket, *field, currentValue, pendingEdits, tooltipsEnabled, state,
                                    singleClickToEdit);
        return true;
    case TicketGridColumn::RenderPlan::MultiSelect:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        RenderMultiSelectEditor(app, ticket, *field, currentValue, state, pendingEdits, tooltipsEnabled,
                                singleClickToEdit, catalogProjectKey, cacheBackendKey);
        return true;
    case TicketGridColumn::RenderPlan::SingleSelect:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        RenderSingleSelectEditor(app, ticket, *field, currentValue, state, pendingEdits, tooltipsEnabled,
                                 singleClickToEdit, cacheBackendKey);
        return true;
    case TicketGridColumn::RenderPlan::DateTimeEditor:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        TrackerDateTimeFieldEditor::RenderDateTimeFieldEditor(
            ticket, *field, currentValue, state,
            [&](const std::string& issueId, const TrackerField& fld, const std::vector<std::string>& values) {
                QueueOpenedEdit(issueId, fld, values, pendingEdits, state, currentValue);
            },
            dateFormatOption, thresholdDays, singleClickToEdit);
        return true;
    case TicketGridColumn::RenderPlan::TextEditor:
        if (!allowEdits) {
            renderPlainText(true);
            return true;
        }
        RenderTextEditor(app, ticket, *field, currentValue, state, pendingEdits, tooltipsEnabled, availWidth,
                         singleClickToEdit);
        return true;
    default:
        // The remaining special-column plans get dispatched earlier by
        // TryRenderSpecialColumnPlan and never reach this switch. Falling through
        // to the time-tracking modal preserves the prior unhandled-case behaviour.
        break;
    }
    return false;
}
