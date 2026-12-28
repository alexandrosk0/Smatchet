#include "AnnotateAnalysisUi_Internal.h"
#include "AnnotateAnalysisUi_Window_detail.h"

#include "AppController.h"
#include "SmatchetDockNodeIds.h"
#include "CodeColorView.h"
#include "CppSyntaxHighlight.h"
#include "CompactDateFormat.h"
#include "ConfigManager.h"
#include "Logger.h"
#include "P4Annotate.h"
#include "SmatchetHelpMarker.h"
#include "SmatchetLocalization.h"
#include "SmatchetUiSession.h" // g_ui — this TU has no UiDrawSession& parameter to thread through
#include "SmatchetWindowExpand.h"
#include "StringUtil.h"
#include "TrackerDateTimeFieldEditor.h"
#include "TrackerFieldSchema.h"
#include "Ui/GestureKeys.h"
#include "Ui/P4ClPreview.h"
#include "Ui/P4vLaunch.h"
#include "Ui/PendingActionSubmitAsync.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetSubmitKeys.h"
#include "Ui/SmatchetTheme.h"
#include "Ui/SmatchetToolWindowLayout.h"
#include "Tracker/AnnotateContextCommentPure.h"
#include "Tracker/TrackerInputNormalisePure.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using namespace AnnotateInternal;

namespace AnnotateInternal {

bool DrawAnnotateHeaderToolbar(AnnotateDrawCtx& ctx) {
    AppController& app = ctx.App;
    const AnnotateUiThemeColors& theme = ctx.Theme;

    const std::string titleIssue =
        ctx.SelectedJiraIssueKey.empty() ? std::string("(no issue selected)") : ctx.SelectedJiraIssueKey;
    ImGui::Text("Annotate: %s", titleIssue.c_str());
    ImGui::SameLine();

    const ImGuiStyle& st = ImGui::GetStyle();
    const float askW = ImGui::CalcTextSize("Ask AI").x + st.FramePadding.x * 2.f;
    const float exportJsonW = ImGui::CalcTextSize("Export JSON").x + st.FramePadding.x * 2.f;
    const float exportCsvW = ImGui::CalcTextSize("Export CSV").x + st.FramePadding.x * 2.f;
    const float closeW = ImGui::CalcTextSize("Close").x + st.FramePadding.x * 2.f;
    const float rowW = askW + exportJsonW + exportCsvW + closeW + st.ItemSpacing.x * 3.f;
    const float slack = ImGui::GetContentRegionAvail().x - rowW;
    if (slack > 0.f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + slack);
    }
    PushAnnotateLinkButtonColors(theme);
    if (ImGui::Button("Ask AI")) {
        const std::string payload = BuildAiExport();
        ImGui::SetClipboardText(payload.c_str());
        // The URL field may still show text it refused; open the last URL that worked instead.
        const std::string aiUrl = TrackerInputNormalise::AcceptedOr(
            TrackerInputNormalise::ValidateHttpUrl(State().aiUrl), State().annotateCfg.AiChatUrl);
        if (!aiUrl.empty()) {
            app.OpenUrl(aiUrl);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Copy the full annotate export to the clipboard, then open the AI chat URL (if set under "
                          "Preferences → Annotate).");
    }
    ImGui::SameLine();
    if (ImGui::Button("Export JSON")) {
        ImGui::SetClipboardText(BuildAnnotateExportJson().c_str());
        State().lastUiStatus = "Annotate JSON export copied to clipboard.";
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Copy structured annotate export JSON (entries + nearby lines) to clipboard.");
    }
    ImGui::SameLine();
    if (ImGui::Button("Export CSV")) {
        ImGui::SetClipboardText(BuildAnnotateExportCsv().c_str());
        State().lastUiStatus = "Annotate CSV export copied to clipboard.";
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Copy one-row-per-entry annotate export CSV to clipboard.");
    }
    ImGui::SameLine();
    if (ImGui::Button("Close")) {
        PopAnnotateLinkButtonColors();
        if (ctx.WantClose)
            *ctx.WantClose = true;
        return true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Close Annotate.");
    }
    PopAnnotateLinkButtonColors();
    return false;
}

void DrawAnnotateBannerAndStatus(AnnotateDrawCtx& ctx) {
    const TrackerConnectivityBannerForUi jiraBanner = ctx.App.GetTrackerConnectivityBannerForUi(nullptr);
    if (jiraBanner.Kind == TrackerConnectivityBannerForUi::Level::Error) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s", jiraBanner.Message.c_str());
        ImGui::PopStyleColor();
        ImGui::Separator();
    } else if (jiraBanner.Kind == TrackerConnectivityBannerForUi::Level::Warning) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.92f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s", jiraBanner.Message.c_str());
        ImGui::PopStyleColor();
        ImGui::Separator();
    }

    if (!State().lastUiStatus.empty()) {
        // P2-M17: failures must not read like informational notes. Setters prefix
        // errors with "Error: "; the line inherits the same red as the banner above.
        const bool isError = State().lastUiStatus.compare(0, 7, "Error: ") == 0;
        if (isError) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
        }
        ImGui::TextWrapped("%s", State().lastUiStatus.c_str());
        if (isError) {
            ImGui::PopStyleColor();
        }
        ImGui::Separator();
    }
}

namespace {

// Frame-count line + raw/table (or "Show raw callstack…") view toggle button.
void DrawCallstackViewToggle(AnnotateDrawCtx& ctx, bool streamlinedHide) {
    const AnnotateUiThemeColors& theme = ctx.Theme;
    ImGui::Text("Callstack Frames: %zu", ctx.NRow);
    const ImGuiStyle& stBtn = ImGui::GetStyle();
    const float padH = stBtn.FramePadding.x * 2.f;
    const float callstackViewBtnW = (std::max)(
        ImGui::CalcTextSize("Show Raw Text").x + padH,
        (std::max)(ImGui::CalcTextSize("Show Table").x + padH, ImGui::CalcTextSize("Show raw callstack…").x + padH));
    if (!streamlinedHide) {
        ImGui::SameLine();
        PushAnnotateLinkButtonColors(theme);
        if (State().showRaw) {
            if (ImGui::Button("Show Table", ImVec2(callstackViewBtnW, 0.f))) {
                ApplyShowRawCallstack(false);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("Return to the callstack table. The multiline field above the table becomes "
                                  "editable again (when this tab shows it).");
            }
        } else {
            if (ImGui::Button("Show Raw Text", ImVec2(callstackViewBtnW, 0.f))) {
                ApplyShowRawCallstack(true);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("Show the callstack text in a wide, horizontally scrollable box (read-only in this "
                                  "view). Use Show Table to edit the buffer in the smaller field.");
            }
        }
        PopAnnotateLinkButtonColors();
    } else {
        ImGui::SameLine();
        PushAnnotateLinkButtonColors(theme);
        if (ImGui::Button("Show raw callstack…", ImVec2(callstackViewBtnW, 0.f))) {
            ApplyShowRawCallstack(true);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Reveal the callstack text, raw/table toggle, before changelist, and Process controls "
                              "(compact layout is used when Annotate is opened from the grid until you click this).");
        }
        PopAnnotateLinkButtonColors();
    }
}

// Before-changelist / before-day inputs + Process / Cancel buttons.
void DrawCallstackProcessControls(AnnotateDrawCtx& ctx) {
    const AnnotateUiThemeColors& theme = ctx.Theme;
    ImGui::Spacing();
    ImGui::TextDisabled("Annotate options: Preferences → Annotate.");
    ImGui::SameLine();
    SmatchetHelpMarker::RenderText("Max frames and the ignore list are under Preferences → Annotate → Analysis, the "
                                   "callstack source field under Preferences → Annotate → Tracker field mapping, and "
                                   "the P4 tools under Preferences → Connections → Perforce.");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(SmatchetLocalization::T("annotate.before_changelist", "Before changelist"));
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Optional: run annotate as of this Perforce changelist.");
    }
    ImGui::SameLine();
    SmatchetHelpMarker::RenderText(
        "Optional: run annotate as of this Perforce changelist (each path is passed as `depot/path@CL`).\n\n"
        "Digits only; leave empty for the current head on each path.\n\n"
        "The date control on the right resolves a calendar day to the first submitted changelist on "
        "that day (using `p4 changes -r -m 1 -s submitted` on a server-wide `//...@start,end` range) "
        "and copies the result into this field.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100.f);
    const SmatchetInput::TextResult clField = SmatchetInput::TextBuf(
        "##before_cl_optional", State().atClBuf, sizeof(State().atClBuf), SmatchetInput::ReplaceValueOptions());
    if (clField.edited) {
        AbandonBeforeClResolve(); // a typed changelist wins over a day still being looked up
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Perforce changelist number only (decimal digits).");
    }
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(SmatchetLocalization::T("annotate.or_day", "or day"));
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Resolve a calendar day to its first submitted changelist.");
    }
    ImGui::SameLine();
    SmatchetHelpMarker::RenderText(
        "Pick a calendar day, then confirm in the calendar popup. The first submitted changelist "
        "on that day (server date window) is written into the field on the left.");
    ImGui::SameLine();
    if (TrackerDateTimeFieldEditor::RenderGenericDatePicker("##annotate_before_day", State().beforeDateIso, false,
                                                            228.f)) {
        // A new day replaces the one still being looked up. The running scan is parked, not overwritten:
        // dropping the last reference to an unready std::async state blocks until it ends (#1459, Pillar 2).
        AbandonBeforeClResolve();
        ParsedJiraDateTime parsed;
        if (TryParseJiraDateTime(State().beforeDateIso, parsed)) {
            // Pillar 2 — finding #761: the resolve does a slow server-wide `p4 changes` scan; run it
            // off the UI thread (mirror DrawClTooltipAsync) and apply the result when ready. Snapshot
            // the config into a local — never alias UI state across threads.
            const AnnotateAnalysisConfig cfgCopy = State().annotateCfg;
            const int y = parsed.Year;
            const int mo = parsed.Month;
            const int d = parsed.Day;
            const P4CancelFlag cancel = State().beforeClCancel;
            State().beforeClFut = std::async(std::launch::async, [cfgCopy, y, mo, d, cancel]() {
                                      // Encode failure as an empty changelist so the UI-thread apply
                                      // branches exactly as the old synchronous code did on `false`.
                                      Result<std::string> clResult =
                                          P4FirstSubmittedChangelistOnCalendarDay(cfgCopy, y, mo, d, cancel);
                                      if (clResult.has_value()) {
                                          return std::make_pair(clResult.value(), std::string());
                                      }
                                      return std::make_pair(std::string(), clResult.error());
                                  }).share();
            State().beforeClResolving = true; // only now: the launch may throw
            State().lastUiStatus = kBeforeClResolvingStatus;
        } else {
            State().lastUiStatus = "Error: that date couldn't be parsed - pick the date again.";
        }
    }

    // Poll the off-thread day→CL resolve (finding #761) and apply on the UI thread once ready. Not while the caret is
    // in the field: ImGui would write its own copy of the old text back over the changelist.
    if (State().beforeClResolving && !clField.active && State().beforeClFut.valid() &&
        State().beforeClFut.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        State().beforeClResolving = false;
        const std::pair<std::string, std::string> res = State().beforeClFut.get();
        const std::string& cl = res.first;
        const std::string& err = res.second;
        if (!cl.empty()) {
            std::snprintf(State().atClBuf, sizeof(State().atClBuf), "%s", cl.c_str());
            State().lastUiStatus = "Before changelist set to first submitted CL on that day: " + cl;
        } else {
            State().lastUiStatus =
                "Error: " +
                (err.empty() ? std::string("no submitted changelist found for that date - pick another day.") : err);
        }
    }

    PushAnnotateLinkButtonColors(theme);
    // Ctrl+Enter in the callstack box runs this too (DrawCallstackBufferField); the button says so.
    if (smatchet::ui::KeyHintButton("Process", smatchet::ui::CtrlEnterKeyName()) && !ctx.Busy) {
        RunAnnotateProcessFromBuffers();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort) && !ctx.Busy) {
        ImGui::SetTooltip("Parse the callstack buffer and fetch Perforce annotate for each frame (options under "
                          "Preferences → Annotate). If you opened Annotate from the grid with a callstack field, "
                          "this usually runs once automatically after the buffer fills.");
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel") && ctx.Busy) {
        State().worker.Cancel = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort) && ctx.Busy) {
        ImGui::SetTooltip("Stop the in-progress Annotate worker.");
    }
    PopAnnotateLinkButtonColors();
}

// Under the box: how many frames Process will find in it, so a paste that holds none shows before a run (#107). Counted
// again only when the text changes.
void DrawRecognisedFrameCount() {
    const char* text = State().callstackBuf;
    if (text[0] == '\0') {
        return;
    }
    if (State().countedCallstack != text) {
        State().countedCallstack = text;
        State().recognisedFrames = ParseCallstackText(State().countedCallstack).size();
    }
    if (State().recognisedFrames == 0) {
        ImGui::TextColored(SmatchetTheme::GetActiveSemanticColors().WarningText, "%s",
                           SmatchetLocalization::T("annotate.callstack_no_frames", "No callstack frames recognised."));
    } else {
        ImGui::TextDisabled("%s", SmatchetLocalization::Format("annotate.callstack_frames", "Frames recognised: %zu",
                                                               State().recognisedFrames));
    }
}

// Raw (read-only colored) or multiline editable callstack buffer field. Ctrl+Enter in the editable box
// runs Process, as the button does, unless a run is already going (`busy`).
void DrawCallstackBufferField(bool busy) {
    if (State().showRaw) {
        float rawMaxLineW = 0.f;
        for (const char* p = State().callstackBuf; *p != '\0';) {
            const char* nl = std::strchr(p, '\n');
            const char* end = nl ? nl : p + std::strlen(p);
            const ImVec2 sz = ImGui::CalcTextSize(p, end);
            rawMaxLineW = std::max(rawMaxLineW, sz.x);
            if (!nl) {
                break;
            }
            p = nl + 1;
        }
        const float cap = ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x * 2.f;
        const float rawFieldW = std::min(std::max(rawMaxLineW + ImGui::GetStyle().FramePadding.x * 2.f, 120.f), cap);

        ImGui::BeginChild("##rawcs_scroll", ImVec2(rawFieldW, 220.f), ImGuiChildFlags_None,
                          ImGuiWindowFlags_HorizontalScrollbar);
        // Slice 7 of code-syntax-coloring-and-tooltips —
        // semantic callstack tokenizer recognises the canonical
        // Module!Class::Method() [Path\File.ext:Line] shape and
        // emits per-element colours (class = Identifier,
        // method = Keyword, filename = Number, lineno =
        // Preprocessor, path = Comment). Falls back to generic
        // cpp coloring on non-callstack rows.
        DrawColoredCallstackText(State().callstackBuf);
        ImGui::EndChild();
    } else {
        const bool submitted = smatchet::ui::SubmitMultilineInput(
            "##callstackpaste", State().callstackBuf, sizeof(State().callstackBuf), ImVec2(-1.f, 120.f),
            SmatchetLocalization::T("annotate.callstack_placeholder",
                                    "Paste a callstack, then press Ctrl+Enter to process it"),
            0, /*dictation=*/false); // the buffer belongs to the AnnotateAnalysisUi instance, not static storage
        if (submitted && !busy) {
            RunAnnotateProcessFromBuffers();
        }
        DrawRecognisedFrameCount();
    }
}

// Render the "#" (index) cell of one callstack table row, including the row's
// open-Entry-tab click, right-click copy popup, and hover tooltip.
void DrawCallstackRowIndexCell(AnnotateDrawCtx& ctx, size_t i, const AnnotateRow& row) {
    const AnnotateUiThemeColors& theme = ctx.Theme;
    const float rowH = ImGui::GetTextLineHeightWithSpacing();
    ImGui::TableSetColumnIndex(0);
    char idxBuf[16];
    std::snprintf(idxBuf, sizeof(idxBuf), "%u", static_cast<unsigned>(i + 1));
    PushAnnotateLinkTextOnly(theme);
    ImGui::SelectableRaw(idxBuf, false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                         ImVec2(0.f, rowH));
    PopAnnotateLinkTextOnly();
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
        State().pendingSelectEntryIndex = static_cast<int>(i);
        EnsureDetailLoading(i, State().annotateCfg, std::string(State().atClBuf));
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        ImGui::SetNextWindowPos(ImGui::GetMousePos(), ImGuiCond_Appearing, ImVec2(0.0f, 0.0f));
        ImGui::OpenPopup("annotate_cs_row_copy");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Left-click: open the Entry tab for this frame and load its annotation.\n"
                          "Right-click: menu with Copy (this row as TSV).");
    }
    if (ImGui::BeginPopup("annotate_cs_row_copy")) {
        if (ImGui::MenuItem("Copy")) {
            ImGui::SetClipboardText(BuildCallstackRowTsv(row, i).c_str());
        }
        ImGui::EndPopup();
    }
}

// The status line for a P4V start that failed on its worker; the window may be gone by then.
void ShowP4vFailure(const std::string& status) {
    if (HasLiveStateInstance()) {
        State().lastUiStatus = status;
    }
}

// Function (col 1) + Location (col 2) cells: copy-name / open-timelapse links.
void DrawCallstackRowFnLocCells(AnnotateDrawCtx& ctx, const AnnotateRow& row) {
    const AnnotateUiThemeColors& theme = ctx.Theme;

    ImGui::TableSetColumnIndex(1);
    ImGui::SetNextItemAllowOverlap();
    {
        const char* fn = row.Parsed.Function.c_str();
        const float colAvail = ImGui::GetContentRegionAvail().x;
        const float lineH = ImGui::GetTextLineHeight();
        PushAnnotateLinkTextOnly(theme);
        if (ImGui::SelectableRaw(fn, false, ImGuiSelectableFlags_AllowOverlap, ImVec2(colAvail, lineH))) {
            /* click handled below */
        }
        PopAnnotateLinkTextOnly();
        if (ImGui::IsItemClicked()) {
            ImGui::SetClipboardText(fn);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Left-click: copy the function name to the clipboard.\n\n%s", fn);
        }
    }

    ImGui::TableSetColumnIndex(2);
    ImGui::SetNextItemAllowOverlap();
    {
        const std::string fullLoc = row.PathForP4 + ":" + std::to_string(row.Parsed.LineNumber);
        const float locCellW = ImGui::GetColumnWidth();
        const std::string shortPath = ShortenPathForDisplay(row.PathForP4, std::max(32.f, locCellW - 40.f));
        const std::string shortLoc = shortPath + ":" + std::to_string(row.Parsed.LineNumber);
        PushAnnotateLinkTextOnly(theme);
        if (ImGui::SelectableRaw(shortLoc.c_str(), false, ImGuiSelectableFlags_AllowOverlap)) {
            P4vLaunch::LaunchP4VcLikeReporting(ctx.App, State().annotateCfg, State().timeTpl, State().changeTpl, true,
                                               row.PathForP4, row.Parsed.LineNumber, row.Annotate.Changelist,
                                               ShowP4vFailure);
        }
        PopAnnotateLinkTextOnly();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Left-click: open p4vc timelapse for this file and line.\n\n%s", fullLoc.c_str());
        }
    }
}

// User (col 3) cell: Jira lookup link / assign popup trigger.
void DrawCallstackRowUserCell(AnnotateDrawCtx& ctx, const AnnotateRow& row, bool pending) {
    AppController& app = ctx.App;
    const AnnotateUiThemeColors& theme = ctx.Theme;
    ImGui::TableSetColumnIndex(3);
    ImGui::SetNextItemAllowOverlap();
    const std::string userDisp = AnnotateUiPure::PendingOrDash(pending, row.Annotate.User);
    const bool userActionable = AnnotateUiPure::RowUserIsActionable(pending, row.Annotate.User);
    const bool userDisabled = AnnotateUiPure::RowUserCellDisabled(pending, row.Annotate.User);
    if (userDisabled) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThCol(theme.TextDisabled));
    } else {
        PushAnnotateLinkTextOnly(theme);
    }
    ImGui::SelectableRaw((userDisp + "##user").c_str(), false, ImGuiSelectableFlags_AllowOverlap);
    if (userDisabled) {
        ImGui::PopStyleColor();
    } else {
        PopAnnotateLinkTextOnly();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        if (pending) {
            ImGui::SetTooltip("Waiting for Annotate results for this row.");
        } else if (userActionable) {
            ImGui::SetTooltip("Left-click: look up this Perforce user in the tracker.\n"
                              "Right-click: open the assign dialog for this row.\n%s",
                              row.Annotate.Approximate ? "\nApproximate Annotate (line may not match exact CL)." : "");
        } else {
            ImGui::SetTooltip("No Perforce user on this row.");
        }
    }
    if (!pending && ImGui::IsItemClicked() && !row.Annotate.User.empty() && row.Annotate.User != "...") {
        OpenTrackerUserProfileForP4User(app, row.Annotate.User);
    }
    if (ImGui::IsMouseClicked(1) && ImGui::IsItemHovered()) {
        PrepareAssignModal(app, row, pending ? std::string() : row.Annotate.User);
        State().openAssignModal = true;
    }
}

// CL (col 4) + Date (col 5) cells of one callstack row.
void DrawCallstackRowClDateCells(AnnotateDrawCtx& ctx, const AnnotateRow& row, bool pending) {
    const AnnotateUiThemeColors& theme = ctx.Theme;

    ImGui::TableSetColumnIndex(4);
    ImGui::SetNextItemAllowOverlap();
    {
        const std::string clDisp = AnnotateUiPure::PendingOrDash(pending, row.Annotate.Changelist);
        const bool clDisabled = AnnotateUiPure::RowClCellDisabled(pending, row.Annotate.Changelist);
        if (clDisabled) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThCol(theme.TextDisabled));
        } else {
            PushAnnotateLinkTextOnly(theme);
        }
        ImGui::SelectableRaw((clDisp + "##cl").c_str(), false, ImGuiSelectableFlags_AllowOverlap);
        if (clDisabled) {
            ImGui::PopStyleColor();
        } else {
            PopAnnotateLinkTextOnly();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            if (pending) {
                ImGui::SetTooltip("Waiting for Annotate results for this row.");
            } else if (row.Annotate.Changelist.empty()) {
                ImGui::SetTooltip("No changelist on this row.");
            } else {
                P4ClPreview::DrawClTooltipAsync(row.Annotate.Changelist, State().annotateCfg, theme);
            }
        }
        if (ImGui::IsItemClicked() && !pending && !row.Annotate.Changelist.empty()) {
            P4vLaunch::LaunchP4VcLikeReporting(ctx.App, State().annotateCfg, State().timeTpl, State().changeTpl, false,
                                               row.PathForP4, row.Parsed.LineNumber, row.Annotate.Changelist,
                                               ShowP4vFailure);
        }
    }

    ImGui::TableSetColumnIndex(5);
    ImGui::SetNextItemAllowOverlap();
    if (pending) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThCol(theme.TextDisabled));
        ImGui::TextUnformatted("-");
        ImGui::PopStyleColor();
    } else if (row.Annotate.Date.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThCol(theme.TextDisabled));
        ImGui::TextUnformatted("-");
        ImGui::PopStyleColor();
    } else {
        const std::string dd = NormalizeDateDisplay(row.Annotate.Date);
        ImGui::TextUnformatted(dd.c_str());
    }
}

// The full 6-column callstack table inside its dedicated scroll child.
void DrawCallstackTable(AnnotateDrawCtx& ctx) {
    // Keep Process / callstack editor above a dedicated scroll region. A tall in-table
    // ScrollY made the whole tab body exceed the viewport so the window scroll bar hid
    // the controls at the top (Process looked "missing").
    const float tblScrollH = std::max(ImGui::GetContentRegionAvail().y - 4.f, 80.f);
    ImGui::BeginChild("##annotate_callstack_tbl_scroll", ImVec2(0.f, tblScrollH), ImGuiChildFlags_None,
                      ImGuiWindowFlags_None);
    const float locColW = 250.f;
    // keyboard-equivalent: ui.table.column_grow, ui.table.column_shrink
    if (ImGui::BeginTable("annotate_tbl", 6,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable,
                          ImVec2(-1.f, 0.f))) {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 30.f, 0);
        ImGui::TableSetupColumn("Function", ImGuiTableColumnFlags_WidthStretch, 0.f, 1);
        ImGui::TableSetupColumn("Location", ImGuiTableColumnFlags_WidthFixed, locColW, 2);
        ImGui::TableSetupColumn("User", ImGuiTableColumnFlags_WidthFixed, 120.f, 3);
        ImGui::TableSetupColumn("CL", ImGuiTableColumnFlags_WidthFixed, 70.f, 4);
        ImGui::TableSetupColumn("Date", ImGuiTableColumnFlags_WidthFixed, 90.f, 5);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < ctx.NRow; ++i) {
            const AnnotateRow& row = ctx.RowsSnap[i];
            const bool pending = ctx.Busy && static_cast<int>(i) >= ctx.Prog;
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();

            DrawCallstackRowIndexCell(ctx, i, row);
            DrawCallstackRowFnLocCells(ctx, row);
            DrawCallstackRowUserCell(ctx, row, pending);
            DrawCallstackRowClDateCells(ctx, row, pending);

            ImGui::PopID();
        }
        ImGui::EndTable();
        smatchet::ui::ResizeTableColumnFromKeys("annotate_tbl");
    }
    ImGui::EndChild();
}

} // namespace

void DrawAnnotateCallstackTab(AnnotateDrawCtx& ctx) {
    const AnnotateUiThemeColors& theme = ctx.Theme;
    const bool streamlinedHide = State().annotateStreamlinedFromGrid && !State().showRaw;

    DrawCallstackViewToggle(ctx, streamlinedHide);

    if (!State().showRaw && ctx.NRow > 0) {
        ImGui::TextDisabled("Table: # column opens an Entry tab.");
        ImGui::SameLine();
        SmatchetHelpMarker::RenderText(
            "Left-click the # column to open that frame in an Entry tab; right-click # for a menu "
            "(Copy as TSV).");
    }

    if (!streamlinedHide) {
        DrawCallstackProcessControls(ctx);
    } else if (ctx.Busy) {
        PushAnnotateLinkButtonColors(theme);
        if (ImGui::Button("Cancel") && ctx.Busy) {
            State().worker.Cancel = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Stop the in-progress Annotate worker.");
        }
        PopAnnotateLinkButtonColors();
    }

    if (!streamlinedHide) {
        DrawCallstackBufferField(ctx.Busy);
    }

    if (!State().showRaw && ctx.NRow > 0) {
        DrawCallstackTable(ctx);
    }
}

namespace {

// Shared row-cell affordances reused after each annotate-line cell, acting on the
// last-submitted item (immediate-mode). Kept verbatim from the monolith's two
// per-row lambdas so each cell stays independently right-clickable / hoverable.
void AnnRowOpenCopyMenu() {
    if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        ImGui::SetNextWindowPos(ImGui::GetMousePos(), ImGuiCond_Appearing, ImVec2(0.0f, 0.0f));
        ImGui::OpenPopup("annotate_ann_row_copy");
    }
}
void AnnRowHoverTip() {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Right-click any cell in this row for a menu: Copy (full line as TSV). Assign... "
                          "appears only when the Perforce user can be used for assign (not '-' or '...').");
    }
}

// State carried through the per-line annotate-table loop so each cell helper reads
// the same theme / highlight color / target line / hit-height without re-deriving.
struct EntryLineCtx {
    AppController& App;
    const AnnotateUiThemeColors& Theme;
    const AnnotateRow& Row;
    int TargetLine;
    float HitH;
};

// Cols 0 (highlight mark) + 1 (line number): selectable hit targets only.
void DrawEntryLineMarkAndLineCells(const EntryLineCtx& lc, const P4AnnotatedLine& ln, bool hl) {
    const AnnotateUiThemeColors& theme = lc.Theme;

    ImGui::TableSetColumnIndex(0);
    {
        const float markW = ImGui::GetContentRegionAvail().x;
        if (hl) {
            ImGui::PushStyleColor(ImGuiCol_Text, ThCol(theme.StatusWarning));
        }
        PushAnnotateLinkTextOnly(theme);
        ImGui::SelectableRaw(hl ? ">>>" : " ", false, ImGuiSelectableFlags_AllowOverlap,
                             ImVec2((std::max)(markW, 1.f), lc.HitH));
        PopAnnotateLinkTextOnly();
        if (hl) {
            ImGui::PopStyleColor();
        }
        AnnRowOpenCopyMenu();
        AnnRowHoverTip();
    }

    ImGui::TableSetColumnIndex(1);
    {
        char lineBuf[32];
        std::snprintf(lineBuf, sizeof(lineBuf), "%d", ln.SourceLine);
        const float lineColW = ImGui::GetContentRegionAvail().x;
        PushAnnotateLinkTextOnly(theme);
        ImGui::SelectableRaw(lineBuf, false, ImGuiSelectableFlags_AllowOverlap,
                             ImVec2((std::max)(lineColW, 1.f), lc.HitH));
        PopAnnotateLinkTextOnly();
        AnnRowOpenCopyMenu();
        AnnRowHoverTip();
    }
}

// Col 2: changelist cell (dim "-" or p4vc-launch link + CL tooltip).
void DrawEntryLineClCell(const EntryLineCtx& lc, const P4AnnotatedLine& ln) {
    const AnnotateUiThemeColors& theme = lc.Theme;
    ImGui::TableSetColumnIndex(2);
    ImGui::SetNextItemAllowOverlap();
    const float clCellW = (std::max)(ImGui::GetContentRegionAvail().x, 1.f);
    if (ln.Changelist.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThCol(theme.TextDisabled));
        ImGui::SelectableRaw("-##cl", false, ImGuiSelectableFlags_AllowOverlap, ImVec2(clCellW, lc.HitH));
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("No changelist on this line. Right-click for row menu (Copy).");
        }
    } else {
        PushAnnotateLinkTextOnly(theme);
        if (ImGui::SelectableRaw(ln.Changelist.c_str(), false, ImGuiSelectableFlags_AllowOverlap,
                                 ImVec2(clCellW, lc.HitH))) {
            P4vLaunch::LaunchP4VcLikeReporting(lc.App, State().annotateCfg, State().timeTpl, State().changeTpl, false,
                                               lc.Row.PathForP4, ln.SourceLine, ln.Changelist, ShowP4vFailure);
        }
        PopAnnotateLinkTextOnly();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            P4ClPreview::DrawClTooltipAsync(ln.Changelist, State().annotateCfg, theme);
        }
    }
    AnnRowOpenCopyMenu();
}

// Col 3: user cell (dim "-" or Jira-lookup link with approximate-row tooltip note).
void DrawEntryLineUserCell(const EntryLineCtx& lc, const P4AnnotatedLine& ln, bool hl) {
    const AnnotateUiThemeColors& theme = lc.Theme;
    ImGui::TableSetColumnIndex(3);
    ImGui::SetNextItemAllowOverlap();
    const float userCellW = (std::max)(ImGui::GetContentRegionAvail().x, 1.f);
    if (ln.User.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThCol(theme.TextDisabled));
        ImGui::SelectableRaw("-##user", false, ImGuiSelectableFlags_AllowOverlap, ImVec2(userCellW, lc.HitH));
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            std::string tip = "No Perforce user on this line. Right-click for row menu (Copy).";
            if (hl && lc.Row.Annotate.Approximate) {
                tip += "\n\nApproximate row: unable to find exact CL and user.";
            }
            ImGui::SetTooltip("%s", tip.c_str());
        }
    } else {
        PushAnnotateLinkTextOnly(theme);
        ImGui::SelectableRaw(ln.User.c_str(), false, ImGuiSelectableFlags_AllowOverlap, ImVec2(userCellW, lc.HitH));
        PopAnnotateLinkTextOnly();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            std::string tip = "Left-click: look up this Perforce user in the tracker.\n"
                              "Right-click: row menu - Copy (full line as TSV); Assign... when the "
                              "user is eligible (not '-' or '...').";
            if (hl && lc.Row.Annotate.Approximate) {
                tip += "\n\nApproximate row: unable to find exact CL and user.";
            }
            ImGui::SetTooltip("%s", tip.c_str());
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
            OpenTrackerUserProfileForP4User(lc.App, ln.User);
        }
    }
    AnnRowOpenCopyMenu();
}

// Col 4 (date) + col 5 (colored code + RMB hit target).
void DrawEntryLineDateAndCodeCells(const EntryLineCtx& lc, const P4AnnotatedLine& ln) {
    const AnnotateUiThemeColors& theme = lc.Theme;

    ImGui::TableSetColumnIndex(4);
    const float dateCellW = (std::max)(ImGui::GetContentRegionAvail().x, 1.f);
    if (ln.Date.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ThCol(theme.TextDisabled));
        ImGui::SelectableRaw("-##date", false, ImGuiSelectableFlags_AllowOverlap, ImVec2(dateCellW, lc.HitH));
        ImGui::PopStyleColor();
    } else {
        const std::string dd = NormalizeDateDisplay(ln.Date);
        ImGui::SelectableRaw(dd.c_str(), false, ImGuiSelectableFlags_AllowOverlap, ImVec2(dateCellW, lc.HitH));
    }
    AnnRowOpenCopyMenu();
    AnnRowHoverTip();

    ImGui::TableSetColumnIndex(5);
    {
        const float codeColW = ImGui::GetContentRegionAvail().x;
        const ImVec2 codeCell0 = ImGui::GetCursorScreenPos();
        // Slice 5 of code-syntax-coloring-and-tooltips —
        // route the annotate line through CodeColorView with
        // language inferred from the file being annotated. .lua /
        // .py / .glsl files now render with their respective
        // LDs instead of C++-only.
        smatchet::code_color::DrawColoredCode(ln.Code.c_str(),
                                              smatchet::code_color::LangFromFilePath(lc.Row.PathForP4));
        ImGui::SetCursorScreenPos(codeCell0);
        ImGui::SelectableRaw("##ann_code_rmb", false, ImGuiSelectableFlags_AllowOverlap,
                             ImVec2((std::max)(codeColW, 1.f), lc.HitH));
        AnnRowOpenCopyMenu();
        AnnRowHoverTip();
    }
}

// Right-click row context menu (Copy / Assign...) for one annotated line.
void DrawEntryLineCopyMenu(const EntryLineCtx& lc, const P4AnnotatedLine& ln) {
    if (ImGui::BeginPopup("annotate_ann_row_copy")) {
        if (ImGui::MenuItem("Copy")) {
            ImGui::SetClipboardText(BuildAnnotatedRowTsv(ln).c_str());
        }
        const bool canAssign = AnnotateUiPure::LineCanAssign(ln.User);
        if (canAssign) {
            if (ImGui::MenuItem("Assign...")) {
                AnnotateRow br = lc.Row;
                br.Annotate.User = ln.User;
                br.Annotate.Changelist = ln.Changelist;
                br.Parsed.LineNumber = ln.SourceLine;
                br.Annotate.LineSnippet = TrimCopy(ln.Code);
                br.Annotate.Date = ln.Date;
                br.Annotate.Approximate = false;
                PrepareAssignModal(lc.App, br, ln.User);
                ImGui::CloseCurrentPopup();
                State().openAssignModal = true;
            }
        }
        ImGui::EndPopup();
    }
}

// The 6-column annotated-source table for one Entry tab.
void DrawEntryAnnotateTable(AnnotateDrawCtx& ctx, size_t ti, const AnnotateRow& row) {
    const AnnotateUiThemeColors& theme = ctx.Theme;
    ImGui::TableSetupColumn(" ", ImGuiTableColumnFlags_WidthFixed, 30.f);
    ImGui::TableSetupColumn("Line", ImGuiTableColumnFlags_WidthFixed, 60.f);
    ImGui::TableSetupColumn("CL", ImGuiTableColumnFlags_WidthFixed, 70.f);
    ImGui::TableSetupColumn("User", ImGuiTableColumnFlags_WidthFixed, 120.f);
    ImGui::TableSetupColumn("Date", ImGuiTableColumnFlags_WidthFixed, 100.f);
    ImGui::TableSetupColumn("Code", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableHeadersRow();
    const int targetLine = row.Parsed.LineNumber;
    const std::vector<P4AnnotatedLine>& lines = State().detailData[ti].Lines;
    const float annRowHitH = ImGui::GetTextLineHeightWithSpacing();
    const ImU32 hlU32 = ImGui::ColorConvertFloat4ToU32(ThCol(theme.FindHighlight));
    EntryLineCtx lc{ctx.App, theme, row, targetLine, annRowHitH};
    for (size_t lineIdx = 0; lineIdx < lines.size(); ++lineIdx) {
        const P4AnnotatedLine& ln = lines[lineIdx];
        ImGui::PushID(static_cast<int>(lineIdx));
        ImGui::TableNextRow();
        const bool hl = (ln.SourceLine == targetLine);
        if (hl) {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, hlU32);
        }

        DrawEntryLineMarkAndLineCells(lc, ln, hl);
        DrawEntryLineClCell(lc, ln);
        DrawEntryLineUserCell(lc, ln, hl);
        DrawEntryLineDateAndCodeCells(lc, ln);
        DrawEntryLineCopyMenu(lc, ln);

        if (hl && ti < State().detailScrolled.size() && !State().detailScrolled[ti]) {
            ImGui::SetScrollHereY(0.5f);
            State().detailScrolled[ti] = true;
        }

        ImGui::PopID();
    }
    ImGui::EndTable();
}

} // namespace

void DrawAnnotateEntryTab(AnnotateDrawCtx& ctx, size_t ti) {
    const AnnotateUiThemeColors& theme = ctx.Theme;
    EnsureDetailLoading(ti, State().annotateCfg, std::string(State().atClBuf));
    AnnotateRow row = ctx.RowsSnap[ti];
    ImGui::Text("File: %s", row.PathForP4.c_str());
    ImGui::Text("Target Line: %d", row.Parsed.LineNumber);

    int phase = 0;
    if (ti < State().detailPhase.size()) {
        phase = State().detailPhase[ti];
    }
    if (phase == 1) {
        ImGui::TextUnformatted("Loading annotated file...");
    } else if (ti < State().detailData.size() && !State().detailData[ti].Error.empty()) {
        ImGui::TextColored(ThCol(theme.StatusError), "%s", State().detailData[ti].Error.c_str());
    } else if (ti < State().detailData.size() &&
               ImGui::BeginTable("ann", 6,
                                 // keyboard-equivalent: ui.table.column_grow, ui.table.column_shrink
                                 ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                                     ImGuiTableFlags_ScrollY,
                                 ImVec2(0, ImGui::GetContentRegionAvail().y - 8.f))) {
        DrawEntryAnnotateTable(ctx, ti, row);
        smatchet::ui::ResizeTableColumnFromKeys("ann");
    }
}

namespace {

// The Annotate-context comment for `row`, as Markdown (the shared Tracker/ builder).
std::string AnnotateContextCommentFor(const AnnotateRow& row) {
    smatchet::tracker::AnnotateContextFields fields;
    fields.P4User = row.Annotate.User;
    fields.FunctionName = row.Parsed.Function;
    fields.FilePath = row.PathForP4;
    fields.LineNumber = row.Parsed.LineNumber;
    fields.Changelist = row.Annotate.Changelist;
    fields.Date = row.Annotate.Date;
    fields.Approximated = row.Annotate.Approximate;
    fields.CodeSnippet = row.Annotate.LineSnippet;
    return smatchet::tracker::BuildAnnotateContextCommentMarkdown(fields);
}

// Runs an Annotate tracker write — an assign, a comment, or both — off the UI thread (Pillar 2): sent
// now, or saved offline and sent on reconnect (Quality Pillar 6). The status line says what actually
// happened: `statusFor(result)` for a sent or queued result, the error for a failed one.
template <typename SubmitFn, typename StatusFn>
void RunAnnotateTrackerWrite(AppController& app, SubmitFn submit, StatusFn statusFor,
                             const std::string& failedFallback) {
    State().assignCommitInFlight = true;
    State().lastUiStatus = "Posting...";
    try {
        smatchet::ui::SubmitPendingActionAsync(
            app, submit, [statusFor, failedFallback](const PendingActionSubmitResult& result) {
                if (!HasLiveStateInstance()) {
                    return;
                }
                State().assignCommitInFlight = false;
                if (result.K == PendingActionSubmitResult::Kind::Failed) {
                    State().lastUiStatus = "Error: " + (result.Error.empty() ? failedFallback : result.Error);
                    LOG_ERROR("Annotate UI: %s", State().lastUiStatus.c_str());
                    return;
                }
                State().lastUiStatus = statusFor(result);
            });
    } catch (const std::exception& ex) {
        LOG_WARN("Annotate UI: could not start sending the change: %s", ex.what());
        State().assignCommitInFlight = false;
        State().lastUiStatus = "Error: could not start sending the change. Try again.";
    }
}

// Status for a single write: `sentText` when it reached the tracker, `queuedText` when it was saved offline.
std::function<std::string(const PendingActionSubmitResult&)> SentOrQueuedStatus(const std::string& sentText,
                                                                                const std::string& queuedText) {
    return [sentText, queuedText](const PendingActionSubmitResult& result) {
        if (result.K == PendingActionSubmitResult::Kind::Sent) {
            return sentText;
        }
        return std::string(smatchet::ui::QueuedWriteText(result, queuedText.c_str()));
    };
}

const char* const kCommentQueuedStatus = "Saved offline; the comment will post when the tracker is reachable.";

// "Assign issue to user" action row (off-UI dispatch; queued offline like a grid edit).
void DrawAssignIssueAction(AnnotateDrawCtx& ctx, bool readOnlyMode, bool commitInFlight, bool hasJiraAccount) {
    AppController& app = ctx.App;
    const std::string& selectedJiraIssueKey = ctx.SelectedJiraIssueKey;
    ImGui::BeginDisabled(readOnlyMode || commitInFlight);
    if (ImGui::Selectable("Assign issue to user", false)) {
        const std::shared_ptr<const TrackerField> f = app.FindFieldSnapshotById("assignee");
        if (!hasJiraAccount) {
            LOG_ERROR("Annotate UI: assign skipped — no tracker account match for this Perforce user.");
            State().lastUiStatus =
                State().assignNoAccountReason.empty()
                    ? std::string("Error: couldn't match this Perforce user to a tracker account - assign the issue "
                                  "manually in the grid.")
                    : "Error: " + State().assignNoAccountReason;
        } else if (!f) {
            LOG_ERROR("Annotate UI: assignee field not in catalog.");
            State().lastUiStatus = "Error: the assignee field isn't in the loaded field catalog - refresh the catalog "
                                   "(Save & Sync in Preferences > Tracker) and retry.";
        } else {
            // Pillar 2 — finding #7: the assign blocks on the network, so it runs off the UI thread, bound
            // to the pane latched here (#2260) and queued offline like any field edit (Quality Pillar 6).
            AppController* appPtr = &app;
            const PendingActionTarget target = app.LatchPendingActionTarget();
            const std::string capturedIssueKey = selectedJiraIssueKey;
            const std::string capturedAccountId = State().assignAccountId;
            const TrackerField fieldCopy = *f;
            RunAnnotateTrackerWrite(
                app,
                [appPtr, target, capturedIssueKey, capturedAccountId, fieldCopy]() {
                    return appPtr->AssignPersonOrQueue(target, capturedIssueKey, fieldCopy, capturedAccountId);
                },
                SentOrQueuedStatus("Assignee updated.",
                                   "Saved offline; the assignee will update when the tracker is reachable."),
                "the assignee update failed.");
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndDisabled();
}

// "Add Annotate context comment" action row (the comment goes through the pending-action queue).
void DrawAssignContextCommentAction(AnnotateDrawCtx& ctx, bool readOnlyMode, bool commitInFlight) {
    AppController& app = ctx.App;
    ImGui::BeginDisabled(readOnlyMode || commitInFlight);
    if (ImGui::Selectable("Add Annotate context comment", false)) {
        AppController* appPtr = &app;
        const PendingActionTarget target = app.LatchPendingActionTarget();
        const std::string capturedIssueKey = ctx.SelectedJiraIssueKey;
        const std::string body = AnnotateContextCommentFor(State().assignRow);
        RunAnnotateTrackerWrite(
            app,
            [appPtr, target, capturedIssueKey, body]() {
                return appPtr->SubmitOrQueueComment(target, capturedIssueKey, body);
            },
            SentOrQueuedStatus("Annotate context comment posted.", kCommentQueuedStatus),
            "the comment failed to post.");
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
}

// "Quick comment templates" selectable list (each comment goes through the pending-action queue).
void DrawAssignQuickCommentTemplates(AnnotateDrawCtx& ctx, const TrackerConfig& jiraCfg, bool readOnlyMode,
                                     bool commitInFlight) {
    AppController& app = ctx.App;
    const std::string& selectedJiraIssueKey = ctx.SelectedJiraIssueKey;
    ImGui::Separator();
    ImGui::TextDisabled("Quick comment templates");
    ImGui::BeginDisabled(readOnlyMode || commitInFlight);
    {
        int annotateTplIndex = 0;
        for (const auto& t : jiraCfg.AnnotateCommentTemplates) {
            if (!t.Id.empty()) {
                ImGui::PushID(t.Id.c_str());
            } else {
                ImGui::PushID(annotateTplIndex);
            }
            if (ImGui::SelectableRaw(t.Title.c_str(), false)) {
                AppController* appPtr = &app;
                const PendingActionTarget target = app.LatchPendingActionTarget();
                const std::string capturedIssueKey = selectedJiraIssueKey;
                const std::string commentBody = BuildAnnotateQuickCommentTemplate(
                    selectedJiraIssueKey, t.Id, State().assignRow, jiraCfg.AnnotateCommentTemplates);
                RunAnnotateTrackerWrite(
                    app,
                    [appPtr, target, capturedIssueKey, commentBody]() {
                        return appPtr->SubmitOrQueueComment(target, capturedIssueKey, commentBody);
                    },
                    SentOrQueuedStatus("Posted '" + t.Title + "' comment.", kCommentQueuedStatus),
                    "failed to post the comment.");
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            ++annotateTplIndex;
        }
    }
    ImGui::EndDisabled();
    if (readOnlyMode && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Disabled while read-only mode is on.");
    }
}

// "Assign and add Annotate context" combined action (chained off-UI calls).
void DrawAssignAndContextAction(AnnotateDrawCtx& ctx, bool readOnlyMode, bool commitInFlight, bool hasJiraAccount) {
    AppController& app = ctx.App;
    const AnnotateUiThemeColors& theme = ctx.Theme;
    const std::string& selectedJiraIssueKey = ctx.SelectedJiraIssueKey;
    if (hasJiraAccount) {
        PushAnnotateLinkTextOnly(theme);
    }
    ImGui::BeginDisabled(!hasJiraAccount || readOnlyMode || commitInFlight);
    if (ImGui::Selectable("Assign and add Annotate context", false)) {
        const std::shared_ptr<const TrackerField> f = app.FindFieldSnapshotById("assignee");
        if (!f) {
            State().lastUiStatus = "Error: the assignee field isn't in the loaded field catalog - refresh the catalog "
                                   "(Save & Sync in Preferences > Tracker) and retry.";
        } else {
            // One worker runs the assign and then the comment (Pillar 2), so the user clicks once. Both go
            // to the pane latched here (#2260), and each is queued offline when the tracker is unreachable
            // (Quality Pillar 6). `assignQueued` tells the status line which of the two is still waiting.
            AppController* appPtr = &app;
            const PendingActionTarget target = app.LatchPendingActionTarget();
            const std::string capturedIssueKey = selectedJiraIssueKey;
            const std::string capturedAccountId = State().assignAccountId;
            const TrackerField fieldCopy = *f;
            const std::string body = AnnotateContextCommentFor(State().assignRow);
            const std::shared_ptr<std::atomic<bool>> assignQueued = std::make_shared<std::atomic<bool>>(false);
            RunAnnotateTrackerWrite(
                app,
                [appPtr, target, capturedIssueKey, capturedAccountId, fieldCopy, body, assignQueued]() {
                    const PendingActionSubmitResult assigned =
                        appPtr->AssignPersonOrQueue(target, capturedIssueKey, fieldCopy, capturedAccountId);
                    if (assigned.K == PendingActionSubmitResult::Kind::Failed) {
                        return assigned;
                    }
                    assignQueued->store(assigned.K == PendingActionSubmitResult::Kind::Queued);
                    PendingActionSubmitResult commented = appPtr->SubmitOrQueueComment(target, capturedIssueKey, body);
                    if (commented.K == PendingActionSubmitResult::Kind::Failed) {
                        commented.Error =
                            std::string(assignQueued->load()
                                            ? "the assignment was saved offline, but the comment failed: "
                                            : "assigned, but the comment failed: ") +
                            (commented.Error.empty() ? std::string("the tracker did not accept it.") : commented.Error);
                    }
                    return commented;
                },
                [assignQueued](const PendingActionSubmitResult& commented) {
                    const bool commentQueued = commented.K == PendingActionSubmitResult::Kind::Queued;
                    if (commented.HeldForAccount || commented.HeldForSite) {
                        return (assignQueued->load() ? std::string() : std::string("Assigned; comment: ")) +
                               smatchet::ui::QueuedWriteText(commented, "");
                    }
                    if (assignQueued->load()) {
                        return std::string(commentQueued ? "Saved offline; the assignment and the comment are sent "
                                                           "when the tracker is reachable."
                                                         : "Commented; the assignment will be sent when the tracker "
                                                           "is reachable.");
                    }
                    return std::string(commentQueued ? "Assigned; the comment will post when the tracker is reachable."
                                                     : "Assigned and commented.");
                },
                "the assign-and-comment failed.");
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndDisabled();
    if (hasJiraAccount) {
        PopAnnotateLinkTextOnly();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        if (hasJiraAccount) {
            ImGui::SetTooltip("Assign the issue, then add a comment summarizing Annotate context "
                              "(user, function, path, line, CL, date).");
        } else if (!State().assignNoAccountReason.empty()) {
            ImGui::SetTooltip("%s", State().assignNoAccountReason.c_str());
        } else {
            ImGui::SetTooltip("Enable this action by matching the Perforce user to a tracker account.");
        }
    }
}

// The assign-modal body shown once a Jira issue is selected (all action rows). Assigns and comments stay
// usable offline (they are queued), so only the Read-only preference blocks them.
void DrawAssignModalBody(AnnotateDrawCtx& ctx, const TrackerConfig& cfg, bool readOnly) {
    const AnnotateUiThemeColors& theme = ctx.Theme;
    const bool hasJiraAccount = State().assignHasJiraAccount && !State().assignAccountId.empty();
    const bool commitInFlight = State().assignCommitInFlight;
    PushAnnotateLinkTextOnly(theme);
    DrawAssignIssueAction(ctx, readOnly, commitInFlight, hasJiraAccount);
    PopAnnotateLinkTextOnly();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            "Assign the selected issue to the tracker user matched from the Perforce user on the Annotate row you "
            "used (callstack table or Entry tab row menu).\n"
            "Where an issue can have several assignees, the others stay.\n"
            "Requires a matching tracker account; otherwise an error is shown.");
    }
    DrawAssignContextCommentAction(ctx, readOnly, commitInFlight);
    DrawAssignQuickCommentTemplates(ctx, cfg, readOnly, commitInFlight);
    DrawAssignAndContextAction(ctx, readOnly, commitInFlight, hasJiraAccount);
}

// Keys (smatchet::ui dialog contract) of the assign and profile dialogs: the keyboard starts on Close, so
// Enter straight away posts nothing, and Esc closes. Arrows reach the actions above Close.
smatchet::ui::DialogScopeState s_assignDialog;
smatchet::ui::DialogScopeState s_profileDialog;
// The Annotate window itself: an Esc that closes one of the dialogs above is not also the window's.
smatchet::ui::DialogScopeState s_windowKeys;

// Esc closes the dialog. Read before any item of the dialog.
void CloseOnEsc(smatchet::ui::DialogScopeState& s) {
    if (smatchet::ui::EscCloses(s)) {
        ImGui::CloseCurrentPopup();
    }
}

} // namespace

void DrawAnnotateAssignModal(AnnotateDrawCtx& ctx) {
    AppController& app = ctx.App;
    const AnnotateUiThemeColors& theme = ctx.Theme;
    if (State().openAssignModal) {
        ImGui::OpenPopup("annotate_assign");
        State().openAssignModal = false;
    }
    if (!smatchet::ui::BeginDialog(s_assignDialog, "annotate_assign", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    CloseOnEsc(s_assignDialog);
    const TrackerConnectivityBannerForUi jiraBanner = app.GetTrackerConnectivityBannerForUi(nullptr);
    const TrackerConfig& cfg = g_ui.cfg; // the session's copy: this runs every frame, so no disk read here
    ImGui::TextUnformatted(State().assignTitle.c_str());
    ImGui::Separator();
    if (cfg.ReadOnlyMode) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.82f, 0.22f, 1.0f));
        ImGui::TextWrapped("Read-only mode is enabled in Preferences.");
        ImGui::PopStyleColor();
        ImGui::TextDisabled("Assign and comment actions stay disabled until read-only mode is turned off.");
        ImGui::Separator();
    }
    if (jiraBanner.Kind == TrackerConnectivityBannerForUi::Level::Error) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.35f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s", jiraBanner.Message.c_str());
        ImGui::PopStyleColor();
        ImGui::TextDisabled("Assigns and comments still work: offline they are saved and sent on reconnect.");
        ImGui::Separator();
    } else if (jiraBanner.Kind == TrackerConnectivityBannerForUi::Level::Warning) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.92f, 0.35f, 1.0f));
        ImGui::TextWrapped("%s", jiraBanner.Message.c_str());
        ImGui::PopStyleColor();
        ImGui::Separator();
    }
    if (ctx.SelectedJiraIssueKey.empty()) {
        ImGui::TextDisabled("Select an issue in the grid.");
    } else {
        DrawAssignModalBody(ctx, cfg, cfg.ReadOnlyMode);
    }
    PushAnnotateLinkButtonColors(theme);
    smatchet::ui::DialogFocusHere(s_assignDialog);
    if (ImGui::Button("Close")) {
        ImGui::CloseCurrentPopup();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Close this dialog without making further changes.");
    }
    PopAnnotateLinkButtonColors();
    smatchet::ui::EndDialog(s_assignDialog);
}

void DrawAnnotateProfileModal(AnnotateDrawCtx& ctx) {
    const AnnotateUiThemeColors& theme = ctx.Theme;
    if (State().openProfileModal) {
        ImGui::OpenPopup("User profile");
        State().openProfileModal = false;
    }
    if (!smatchet::ui::BeginDialog(s_profileDialog, "User profile", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }
    CloseOnEsc(s_profileDialog);
    if (!State().profileErr.empty() && State().profileName.empty()) {
        ImGui::TextUnformatted(State().profileErr.c_str());
    } else {
        ImGui::Text("Name: %s", State().profileName.c_str());
        ImGui::Text("Email: %s", State().profileEmail.c_str());
        if (!State().profileErr.empty()) {
            ImGui::TextDisabled("%s", State().profileErr.c_str());
        }
        ImGui::Separator();
        ImGui::TextUnformatted("Groups (best effort):");
        if (State().profileGroups.empty()) {
            ImGui::TextDisabled("(none or not permitted)");
        } else {
            for (const auto& gname : State().profileGroups) {
                ImGui::BulletText("%s", gname.c_str());
            }
        }
    }
    PushAnnotateLinkButtonColors(theme);
    smatchet::ui::DialogFocusHere(s_profileDialog);
    if (ImGui::Button("Close")) {
        ImGui::CloseCurrentPopup();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("Close the user profile dialog.");
    }
    PopAnnotateLinkButtonColors();
    smatchet::ui::EndDialog(s_profileDialog);
}

} // namespace AnnotateInternal

void AnnotateAnalysisUi::DrawWindow(AppController& app, bool* pOpen, const std::string& selectedJiraIssueKey) {
    if (!pOpen || !*pOpen) {
        s_windowKeys = smatchet::ui::DialogScopeState();
        // An Esc-hide with work in flight keeps the pasted callstack / results alive for
        // reopen (P2-H5); every other closed state still runs the full teardown.
        if (pOpen && !State().annotateHidePreservesState)
            CloseAnnotateModal(pOpen);
        return;
    }
    constexpr ImGuiWindowFlags kPanelFlags = ImGuiWindowFlags_NoCollapse;
    // No-op when the bottom panel is gone — see EnsureDockSlotAlive.
    SmatchetDockNodeIds::DockNextWindowOnFirstUse(SmatchetDockNodeIds::kBottomPanel);
    ImGui::SetNextWindowSize(ImVec2(640.0f, 480.0f), ImGuiCond_FirstUseEver);
    SmatchetWindowExpand::BeginWindow(g_ui, "Annotate###AnnotateAnalysisModal");
    if (!ImGui::Begin("Annotate###AnnotateAnalysisModal", pOpen, kPanelFlags)) {
        s_windowKeys = smatchet::ui::DialogScopeState(); // collapsed or behind another tab
        if (!*pOpen) {
            CloseAnnotateModal(pOpen);
        }
        ImGui::End();
        return;
    }
    SmatchetToolWindowLayout::FitOnAppear(g_ui);
    SmatchetWindowExpand::DrawToggle(g_ui);
    if (!*pOpen) {
        CloseAnnotateModal(pOpen);
        ImGui::End();
        return;
    }
    // Visible again: a subsequent explicit close (title-bar X / Close button) must wipe.
    State().annotateHidePreservesState = false;
    if (smatchet::ui::EscCloses(s_windowKeys)) {
        // Esc is a reflexive "get this out of my way" — it must not destroy a pasted
        // callstack or computed annotation rows (P2-H5). With work present the window
        // just hides; the destructive reset stays on the explicit close paths.
        bool hasRows = false;
        {
            std::lock_guard<std::mutex> lk(State().displayMutex);
            hasRows = !State().displayRows.empty();
        }
        const bool hasWork = State().callstackBuf[0] != '\0' || hasRows;
        if (hasWork) {
            State().annotateHidePreservesState = true;
            *pOpen = false;
        } else {
            CloseAnnotateModal(pOpen);
        }
        ImGui::End();
        return;
    }
    bool wantClose = false;
    DrawContent(app, &wantClose, selectedJiraIssueKey);
    if (wantClose)
        CloseAnnotateModal(pOpen);
    smatchet::ui::RememberWindowKeys(s_windowKeys);
    ImGui::End();
}

#if defined(SMATCHET_BUILD_UI_TESTS)
// Bucket-E seams (tests/ui/window_escape_keys.test.cpp): both dialogs open from an annotated row, which needs a p4
// server.
extern "C" void SmatchetUiTestOpenAnnotateProfileDialog() { State().openProfileModal = true; }
extern "C" void SmatchetUiTestOpenAnnotateAssignDialog() { State().openAssignModal = true; }
#endif

void AnnotateAnalysisUi::DrawContent(AppController& app, bool* wantClose, const std::string& selectedJiraIssueKey) {
    ensureSettingsBuffersLoaded();

    const std::shared_ptr<const std::vector<TrackerField>> availableFields = app.GetAvailableFields();
    MaybeAutoselectCallstackTrackerField(*availableFields);
    MaybeAutoselectLastFoundClTrackerField(*availableFields);
    MaybeAutoselectLastOccurrencesTrackerField(*availableFields);

    const bool justOpened = !annotateOpenPrev_;
    annotateOpenPrev_ = true;
    if (justOpened) {
        // Re-seed the raw/table toggle from persisted config on each open (the close handler
        // resets the runtime flag to false; the persisted preference wins on reopen).
        State().showRaw = State().annotateCfg.ShowRawCallstack;
    }
    if (justOpened || selectedJiraIssueKey != State().lastCallstackIssueKey) {
        State().lastCallstackIssueKey = selectedJiraIssueKey;
        AbandonBeforeClResolve();
        TryFillCallstackFromJira(app, selectedJiraIssueKey);
        TryFillBeforeChangelistAndDateFromJira(app, selectedJiraIssueKey);
    }

    if (State().annotatePendingAutoProcess && !State().worker.Running.load()) {
        RunAnnotateProcessFromBuffers();
        State().annotatePendingAutoProcess = false;
    }

    const AnnotateUiThemeColors& theme = State().annotateCfg.UiColors;

    std::vector<AnnotateRow> rowsSnap;
    size_t nrow = 0;
    {
        std::lock_guard<std::mutex> lk(State().displayMutex);
        rowsSnap = State().displayRows;
        nrow = rowsSnap.size();
    }

    const bool busy = State().worker.Running.load();
    const int prog = State().worker.Progress.load();

    AnnotateDrawCtx ctx{app, wantClose, selectedJiraIssueKey, theme, rowsSnap, nrow, busy, prog};

    if (DrawAnnotateHeaderToolbar(ctx)) {
        return;
    }
    ImGui::Separator();
    DrawAnnotateBannerAndStatus(ctx);

    if (ImGui::BeginTabBar("annotate_main_tabs", ImGuiTabBarFlags_None)) {
        if (ImGui::BeginTabItem("Callstack")) {
            DrawAnnotateCallstackTab(ctx);
            ImGui::EndTabItem();
        }

        for (size_t ti = 0; ti < nrow; ++ti) {
            char tabName[80];
            std::snprintf(tabName, sizeof(tabName), "Entry %zu##AnnotateEntry%zu", ti + 1, ti);
            ImGuiTabItemFlags tflags = ImGuiTabItemFlags_None;
            if (State().pendingSelectEntryIndex == static_cast<int>(ti)) {
                tflags = ImGuiTabItemFlags_SetSelected;
            }
            if (ImGui::BeginTabItem(tabName, nullptr, tflags)) {
                if (State().pendingSelectEntryIndex == static_cast<int>(ti)) {
                    State().pendingSelectEntryIndex = -1;
                }
                DrawAnnotateEntryTab(ctx, ti);
                ImGui::EndTabItem();
            }
        }

        ImGui::EndTabBar();
    }

    DrawAnnotateAssignModal(ctx);
    DrawAnnotateProfileModal(ctx);
}

#if defined(SMATCHET_BUILD_UI_TESTS)
// Bucket-E seams for the callstack box (tests/ui/annotate_before_cl_cue.test.cpp): draw it in a test window with no run
// possible, swap its text, and read how many frames the line under it reports.
extern "C" void SmatchetUiTestDrawAnnotateCallstackField() { DrawCallstackBufferField(/*busy=*/true); }

extern "C" const char* SmatchetUiTestAnnotateCallstackText() { return State().callstackBuf; }

extern "C" void SmatchetUiTestAnnotateSetCallstackText(const char* text) {
    std::snprintf(State().callstackBuf, sizeof(State().callstackBuf), "%s", text);
}

extern "C" int SmatchetUiTestAnnotateRecognisedFrames() { return static_cast<int>(State().recognisedFrames); }
#endif
