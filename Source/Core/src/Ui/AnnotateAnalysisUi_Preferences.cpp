#include "AnnotateAnalysisUi_Internal.h"

#include "CallstackParser.h" // ApplyPathRemaps — the remap Preview
#include "ConfigManager.h"
#include "Interfaces/IAppTicketMutations.h"
#include "Logger.h"
#include "Ui/PreferencesFilter.h"
#include "SmatchetFieldRender.h"
#include "SmatchetPreferencesUi_detail.h"
#include "StringUtil.h"
#include "TrackerFieldSchema.h"
#include "Tracker/TrackerInputNormalisePure.h"
#include "Ui/SmatchetInlineError.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetTheme.h"
#include "Commands/IAppThreading.h"

#include <ghc/filesystem.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization/wrapper namespace.
#define ImGui SmatchetLocalizedImGui

namespace AnnotateInternal {

namespace {

void PersistAnnotateCfg(const char* reason) {
    // Off-thread the file write (JSON encode + atomic replace) so prefs edits never block the
    // UI thread; the UI-thread-only side-effects (path-change log + callstack-field hint) stay sync.
    ScheduleAnnotateConfigSaveDetached(State().annotateCfg);
    LogAnnotateP4PathsIfChanged(reason);
    SetCallstackFieldIdHint(State().annotateCfg.CallstackTrackerFieldId);
}

// A path or URL is replaced whole and never carries edge whitespace: a click selects it and the
// commit trims it. A command template keeps its spaces (`trim` false).
SmatchetInput::TextOptions SettingFieldOptions(bool trim, const char* hint = nullptr) {
    SmatchetInput::TextOptions opts;
    opts.hint = hint;
    opts.selectAllOnFocus = true;
    opts.trimOnCommit = trim;
    return opts;
}

// One settings row: the shared text field over the form's std::string, persisted to `cfgField`
// when an edit ends with a changed value (Enter, Tab, a click away; Esc reverts and saves nothing).
void DrawSettingTextField(const char* label, std::string& text, std::string& cfgField, const char* reason, bool trim,
                          const char* hint = nullptr) {
    const std::string shown = SmatchetPreferencesUiDetail::PhoneFieldLabel(label, 0.0f);
    if (SmatchetInput::Text(shown.c_str(), text, SettingFieldOptions(trim, hint)).committed && text != cfgField) {
        cfgField = text;
        PersistAnnotateCfg(reason);
    }
}

// A path or link field the user pastes into (#82, #128): the shared text field over the form's string. When
// the edit ends, the quotes "Copy as path" adds and stray spaces come off the text; text that cannot be used
// is explained under the field and is not saved, so the config keeps the last value that worked.
template <typename NormaliseFn>
void DrawCheckedSettingField(const char* label, std::string& text, std::string& cfgField, const char* reason,
                             NormaliseFn normalise) {
    const std::string shown = SmatchetPreferencesUiDetail::PhoneFieldLabel(label, 0.0f);
    const bool committed = SmatchetInput::Text(shown.c_str(), text, SettingFieldOptions(true)).committed;
    const TrackerInputNormalise::PathParse parsed = normalise(text);
    if (!parsed.Ok) {
        smatchet::ui::DrawInlineParseError(parsed.Message);
        return;
    }
    if (!committed) {
        return;
    }
    if (parsed.Rewritten) {
        text = parsed.Value;
    }
    if (text != cfgField) {
        cfgField = text;
        PersistAnnotateCfg(reason);
    }
}

// What the worker said about one executable row (#82). File-scope: there is one Preferences window, and a
// result posted after the window closed lands here harmlessly and is shown on the next open if the value
// still matches.
struct ExecutableCheckRow {
    std::string checkedValue; // the value the last check ran for
    bool started = false;
    bool inFlight = false;
    bool ok = false;
    bool fileFound = false;
    std::string message;
};
ExecutableCheckRow s_p4ExeCheck;
ExecutableCheckRow s_p4vcExeCheck;

// Starts a check whenever the saved value differs from the one last checked (the first draw, a commit, a
// Browse pick); the existence test and `p4 -V` run on the worker, never here.
void MaybeStartExecutableCheck(const AnnotatePrefsHost& host, ExecutableCheckRow& row, const std::string& value,
                               bool runVersion) {
    // An empty value or the built-in default ("p4" / "p4vc") is the unset state: nothing to say until the user
    // picks or types a path, and no p4 spawn (and no red line) for someone who does not use Perforce.
    const AnnotateAnalysisConfig defaults;
    const bool unset = value.empty() || value == defaults.P4Executable || value == defaults.P4VcExecutable;
    if (host.threading == nullptr || unset || row.inFlight || (row.started && row.checkedValue == value)) {
        return;
    }
    row.started = true;
    row.inFlight = true;
    row.checkedValue = value;
    ExecutableCheckRow* const rowPtr = &row;
    IAppThreading* const threading = host.threading;
    const AnnotateAnalysisConfig cfgCopy = State().annotateCfg;
    try {
        threading->LaunchBackgroundTask([threading, rowPtr, cfgCopy, value, runVersion]() {
            P4ExecutableCheck check;
            try {
                check = CheckP4Executable(cfgCopy, value, runVersion);
            } catch (const std::exception& e) {
                check.Message = std::string("Could not check: ") + e.what();
            }
            threading->PostCompletionToMainThread([rowPtr, check]() {
                // One check per row at a time, so this is the answer the row is waiting for; a value saved
                // meanwhile differs from checkedValue, which starts the next check.
                rowPtr->inFlight = false;
                rowPtr->ok = check.Ok;
                rowPtr->fileFound = check.FileFound;
                rowPtr->message = check.Message;
            });
        });
    } catch (const std::exception& e) {
        // No worker: say so instead of "Checking..." forever; the next value edit tries again.
        LOG_WARN("Perforce executable check not started: %s", e.what());
        row.inFlight = false;
        row.ok = false;
        row.fileFound = false;
        row.message = "Could not check this path.";
    }
}

// The verdict line to show, or null. It is about the saved path, so it is hidden while the field holds something else
// (an edit in progress, a parse error).
const char* VerdictLine(const ExecutableCheckRow& row, const std::string& text, const std::string& cfgField) {
    if (text != cfgField) {
        return nullptr;
    }
    if (row.inFlight) {
        return "Checking...";
    }
    return row.started && row.checkedValue == cfgField && !row.message.empty() ? row.message.c_str() : nullptr;
}

// The folder Browse opens in: the saved executable's, once the worker's check has found that file. Otherwise none: the
// picker looks its start folder up on this thread, which an unreachable network path would hold.
std::string PickerStartDir(const ExecutableCheckRow& row, const std::string& cfgField) {
    if (!row.started || row.inFlight || !row.fileFound || row.checkedValue != cfgField ||
        !TrackerInputNormalise::PathHasDirectoryPart(cfgField)) {
        return std::string();
    }
    return ghc::filesystem::path(cfgField).parent_path().string();
}

// The line under an executable row: Browse (where the host has a picker) and the check's verdict.
void DrawExecutableRowTail(const AnnotatePrefsHost& host, const char* browseId, ExecutableCheckRow& row,
                           std::string& text, std::string& cfgField, const char* reason) {
    const bool drewBrowse = static_cast<bool>(host.pickFile);
    if (drewBrowse && ImGui::SmallButton(browseId)) {
        // The picker may block until it closes (Win32), then answers; a cancel answers with nothing.
        host.pickFile(PickerStartDir(row, cfgField), [&text, &cfgField, reason](std::vector<std::string> paths) {
            if (paths.empty() || !HasLiveStateInstance()) {
                return;
            }
            const TrackerInputNormalise::PathParse parsed = TrackerInputNormalise::NormaliseExecutablePath(paths[0]);
            if (!parsed.Ok) {
                return;
            }
            text = parsed.Value; // also when it is the saved path: a rejected text in the field goes
            if (parsed.Value != cfgField) {
                cfgField = parsed.Value;
                PersistAnnotateCfg(reason);
            }
        });
    }
    const char* const line = VerdictLine(row, text, cfgField);
    if (line != nullptr) {
        ImVec4 col = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        if (!row.inFlight) {
            const SmatchetThemeSemanticColors& sem = SmatchetTheme::GetActiveSemanticColors();
            col = row.ok ? sem.SuccessText : sem.ErrorText;
        }
        if (drewBrowse) {
            ImGui::SameLine();
        }
        ImGui::PushStyleColor(ImGuiCol_Text, col);
        const bool phone = SmatchetPreferencesUiDetail::PhoneFieldLayout();
        ImGui::PushTextWrapPos(phone ? 0.0f : -1.0f); // -1: no wrapping, as on the desktop so far
        ImGui::TextUnformatted(line);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
}

void DrawJiraFieldCombo(const std::vector<TrackerField>& availableFields, const IAppTicketMutations& ticketMutations,
                        const AnnotateUiThemeColors& theme, const char* label, const char* tooltip,
                        std::string& cfgField, const char* idSuffix, const char* reason) {
    std::string preview = SmatchetLocalization::T("common.none", "(none)");
    if (!cfgField.empty()) {
        const std::shared_ptr<const TrackerField> mf = ticketMutations.FindFieldSnapshotById(cfgField);
        preview = (mf && !mf->Name.empty()) ? (mf->Name + " (" + mf->Id + ")") : cfgField;
    }
    const std::string comboId = SmatchetPreferencesUiDetail::PhoneFieldLabel(label, 0.0f) + "##" + idSuffix;
    PushAnnotateLinkButtonColors(theme);
    const bool open = ImGui::BeginCombo(comboId.c_str(), preview.c_str());
    PopAnnotateLinkButtonColors();
    if (!open) {
        if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s", SmatchetLocalization::TranslateSource(tooltip));
        }
        return;
    }
    PushAnnotateLinkTextOnly(theme);
    if (ImGui::Selectable("(none)", cfgField.empty())) {
        cfgField.clear();
        PersistAnnotateCfg(reason);
    }
    PopAnnotateLinkTextOnly();
    for (const auto& f : availableFields) {
        const bool sel = (f.Id == cfgField);
        const std::string lbl = f.Name.empty() ? f.Id : (f.Name + " (" + f.Id + ")");
        const std::string lblWithId = lbl + "##" + idSuffix + "_" + f.Id;
        PushAnnotateLinkTextOnly(theme);
        if (ImGui::SelectableRaw(lblWithId.c_str(), sel)) {
            cfgField = f.Id;
            PersistAnnotateCfg(reason);
        }
        PopAnnotateLinkTextOnly();
    }
    ImGui::EndCombo();
}

} // namespace

// Defined below; drawn as the tail of the Perforce section. `filtering` = a Preferences search
// is narrowing the pane, so the leading rule (section chrome) is dropped.
void DrawAnnotatePathRemaps(bool filtering);

// Annotate > Analysis body: run limits, ignore list, changelist cache, AI hand-off URL.
// Perforce executables + command templates live in Connections > Perforce.
void DrawAnnotateAnalysisFields(PreferencesFilter& filter) {
    auto& cfg = State().annotateCfg;

    if (filter.ShowSetting("annotate.analysis.max_frames")) {
        ImGui::InputInt(SmatchetPreferencesUiDetail::PhoneFieldLabel("Max frames", 0.0f).c_str(),
                        &State().maxFramesVal);
        ImGui::SetItemTooltip("%s", SmatchetLocalization::T("annotate.max_frames.range", "1 to 500"));
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            State().maxFramesVal = std::max(1, std::min(500, State().maxFramesVal));
            cfg.DefaultMaxFrames = State().maxFramesVal;
            PersistAnnotateCfg("edit_max_frames");
        }
    }

    if (filter.ShowSetting("annotate.analysis.ignore_keywords")) {
        const std::string label =
            SmatchetPreferencesUiDetail::PhoneFieldLabel("Ignore keywords (comma or newline)", 0.0f);
        const float height =
            SmatchetPreferencesUiDetail::PhoneFieldLayout() ? ImGui::GetTextLineHeightWithSpacing() * 3.0f : 60.0f;
        ImGui::InputTextMultiline(label.c_str(), State().ignoreBuf.data(), State().ignoreBuf.size(),
                                  ImVec2(-1, height));
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            cfg.DefaultIgnoreKeywords = SplitIgnoreKeywords(std::string(State().ignoreBuf.data()));
            PersistAnnotateCfg("edit_ignore");
        }
        ImGui::TextDisabled("%s", SmatchetLocalization::T("annotate.ignore.rule",
                                                          "Hides every frame whose text, function or path contains one "
                                                          "of these, for example: Engine/Source, FMemory. Upper and "
                                                          "lower case are the same."));
    }

    if (filter.ShowSetting("annotate.analysis.cache_size")) {
        ImGui::InputInt(SmatchetPreferencesUiDetail::PhoneFieldLabel("Changelist cache size", 0.0f).c_str(),
                        &State().clCacheVal);
        const bool clCacheDirty = ImGui::IsItemDeactivatedAfterEdit();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("Max changelist-describe entries cached during annotate (clamped 16..8192).");
        }
        if (clCacheDirty) {
            State().clCacheVal = std::max(16, std::min(8192, State().clCacheVal));
            cfg.ChangelistCacheMaxEntries = State().clCacheVal;
            PersistAnnotateCfg("edit_clcache");
        }
    }

    if (filter.ShowSetting("annotate.analysis.ai_chat_url")) {
        DrawCheckedSettingField("AI chat URL (optional)", State().aiUrl, cfg.AiChatUrl, "edit_aiurl",
                                TrackerInputNormalise::ValidateHttpUrl);
    }
}

// Connections > Perforce body: p4/p4vc executables, the two command templates, and the
// path-remap rules that resolve callstack frames against a local workspace.
void DrawAnnotatePerforceFields(PreferencesFilter& filter, const AnnotatePrefsHost& host) {
    auto& cfg = State().annotateCfg;

    // #82: each executable row has Browse and says whether the file is there; for p4 the worker also runs
    // `p4 -V`, so a wrong path or a broken install shows here, not later when Annotate runs.
    if (filter.ShowSetting("connections.perforce.p4_exe")) {
        DrawCheckedSettingField("p4 executable", State().p4Exe, cfg.P4Executable, "edit_p4exe",
                                TrackerInputNormalise::NormaliseExecutablePath);
        MaybeStartExecutableCheck(host, s_p4ExeCheck, cfg.P4Executable, /*runVersion=*/true);
        DrawExecutableRowTail(host, "Browse...##p4exe", s_p4ExeCheck, State().p4Exe, cfg.P4Executable, "edit_p4exe");
    }

    if (filter.ShowSetting("connections.perforce.p4vc_exe")) {
        DrawCheckedSettingField("p4vc executable", State().p4vcExe, cfg.P4VcExecutable, "edit_p4vcexe",
                                TrackerInputNormalise::NormaliseExecutablePath);
        // p4vc is not run: `p4vc -V` can open its GUI. The file check alone.
        MaybeStartExecutableCheck(host, s_p4vcExeCheck, cfg.P4VcExecutable, /*runVersion=*/false);
        DrawExecutableRowTail(host, "Browse...##p4vcexe", s_p4vcExeCheck, State().p4vcExe, cfg.P4VcExecutable,
                              "edit_p4vcexe");
    }

    if (filter.ShowSetting("connections.perforce.timelapse_cmd")) {
        DrawSettingTextField("Timelapse command (optional)", State().timeTpl, cfg.TimelapseCommandTemplate,
                             "edit_timelapse", false, "p4vc.exe timelapse \"{file}\"");
        ImGui::TextDisabled("Placeholders: {file} {line} {cl}");
    }

    if (filter.ShowSetting("connections.perforce.change_cmd")) {
        DrawSettingTextField("Changelist command (optional)", State().changeTpl, cfg.ChangeCommandTemplate,
                             "edit_change", false, "p4vc.exe change {cl}");
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::T("annotate.change_cmd.placeholders", "Placeholders: {cl} {file} {line}"));
    }

    // One descriptor covers the whole remap-rule editor; its per-row from/to inputs are not
    // individually filterable.
    if (filter.ShowSetting("connections.perforce.path_remaps")) {
        DrawAnnotatePathRemaps(filter.Active());
    }
}

// Annotate > Tracker field mapping body: the Jira-field source combos (callstack,
// before-changelist, last-occurrences date).
void DrawAnnotateJiraFieldCombos(const std::vector<TrackerField>& availableFields,
                                 const IAppTicketMutations& ticketMutations, const AnnotateUiThemeColors& theme,
                                 PreferencesFilter& filter) {
    auto& cfg = State().annotateCfg;

    // Each combo keeps its own caption + explainer inside the gate — they describe that one
    // mapping, so a narrowed pane would be unreadable without them. Only the rule between the
    // first two blocks is section chrome.
    if (filter.ShowSetting("annotate.field_mapping.callstack_field")) {
        ImGui::TextUnformatted("Callstack from Jira");
        ImGui::TextDisabled("When set, the callstack buffer is filled from this field for the selected issue when "
                            "Annotate is shown, when the selected issue changes, or when you open Annotate for an "
                            "issue from the grid.");
        DrawJiraFieldCombo(availableFields, ticketMutations, theme, "Callstack source field",
                           "Choose which Jira field supplies callstack text for the selected issue whenever Annotate "
                           "is shown or the selection changes (including opening Annotate from the grid).",
                           cfg.CallstackTrackerFieldId, "callstacksrc", "edit_callstackfield");
    }

    if (!filter.Active()) {
        ImGui::Separator();
    }
    if (filter.ShowSetting("annotate.field_mapping.before_cl_field")) {
        ImGui::TextUnformatted("Before changelist (Jira)");
        ImGui::TextDisabled("When set, opening Annotate on an issue fills \"Before changelist\" from this field "
                            "(digits only). Autoselect matches a field named \"Last Found CL\".");
        DrawJiraFieldCombo(availableFields, ticketMutations, theme, "Before-changelist field",
                           "Jira field whose value pre-fills Before changelist when Annotate opens on an issue.",
                           cfg.LastFoundClTrackerFieldId, "lastfoundcl", "edit_lastfoundcl");
    }

    if (filter.ShowSetting("annotate.field_mapping.last_occurrences_field")) {
        ImGui::TextUnformatted("Last occurrences date (Jira)");
        ImGui::TextDisabled("When set, opening Annotate on an issue pre-fills the \"or day\" date from this field "
                            "(ISO or parseable date). Otherwise the date stays empty. Autoselect matches \"Last "
                            "Occurrences\" or \"Last Occurances\".");
        DrawJiraFieldCombo(availableFields, ticketMutations, theme, "Last-occurrences date field",
                           "Jira date field used to seed the Before-changelist day picker when Annotate opens.",
                           cfg.LastOccurrencesTrackerFieldId, "lastoccurrences", "edit_lastocc");
    }
}

namespace {

// The remap rules tried on a sample path (#131): what a crash-report frame with that path would resolve to.
// The sample is not saved. An unchanged path says so, since that is how a rule that never applies shows.
void DrawAnnotateRemapPreview(const std::vector<PathRemapRule>& remaps) {
    ImGui::SetNextItemWidth(220.f);
    const std::string label = SmatchetPreferencesUiDetail::PhoneFieldLabel(
        SmatchetLocalization::T("annotate.remap.preview", "Preview"), 0.0f);
    SmatchetInput::Text(label.c_str(), State().remapPreviewSample, SettingFieldOptions(false));
    std::string& shown = State().remapPreviewShown;
    shown.clear();
    // A path pasted from a log may carry edge whitespace that a parsed frame path does not.
    const std::string sample = TrimCopyAsciiWhitespace(State().remapPreviewSample);
    if (sample.empty()) {
        return;
    }
    const std::string remapped = ApplyPathRemaps(sample, remaps);
    shown =
        remapped != sample
            ? std::string("-> ") + remapped
            : std::string(SmatchetLocalization::T("annotate.remap.preview_no_change", "No rule changes this path."));
    if (!SmatchetPreferencesUiDetail::PhoneFieldLayout()) {
        ImGui::SameLine();
    }
    ImGui::TextDisabled("%s", shown.c_str());
}

// The last rule Remove took out, until the next Remove or the undo; index -1 = none. UI thread only.
struct RemovedRemap {
    PathRemapRule rule;
    int index = -1;
};
RemovedRemap g_removedRemap;

// What is wrong with rule `i` (#133), or null.
const char* RemapRowProblem(const std::vector<PathRemapRule>& remaps, std::size_t i) {
    switch (CheckPathRemap(remaps, i)) {
    case PathRemapProblem::NoFrom:
        return SmatchetLocalization::T("annotate.remap.no_from", "Fill in \"from\": this rule does nothing.");
    case PathRemapProblem::Repeated:
        return SmatchetLocalization::T("annotate.remap.duplicate",
                                       "A rule below has the same \"from\", so this one does nothing.");
    case PathRemapProblem::None:
        break;
    }
    return nullptr;
}

// The "from" field of a row, framed in the error colour while the rule has a problem.
bool DrawRemapFromField(std::string& from, bool bad) {
    if (bad) {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Border, SmatchetTheme::GetActiveSemanticColors().ErrorText);
    }
    const bool committed = SmatchetInput::Text("from", from, SettingFieldOptions(true, "/build/agent/src")).committed;
    if (bad) {
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }
    return committed;
}

} // namespace

// Path-remap rules editor (per-row from/to + add/remove). Keeps the per-row edit buffers in
// lockstep with the rule vector. Drawn as the tail of Connections > Perforce.
void DrawAnnotatePathRemaps(bool filtering) {
    auto& cfg = State().annotateCfg;
    if (!filtering) {
        ImGui::Separator();
    }
    ImGui::TextUnformatted("Path remaps");
    ImGui::TextDisabled("Rewrite source-path prefixes before resolving callstack frames. Longest matching "
                        "prefix wins; add rules in any order.");
    auto& remaps = cfg.PathRemaps;
    // Keep the per-row edit buffers in lockstep with the rule vector — this seeds them after
    // a config load (buffers empty, rules non-empty) and re-syncs after add/remove.
    if (State().remapBufs.size() != remaps.size()) {
        State().remapBufs.assign(remaps.size(), RemapEditBuf{});
        for (size_t i = 0; i < remaps.size(); ++i) {
            State().remapBufs[i].from = remaps[i].FromPrefix;
            State().remapBufs[i].to = remaps[i].ToPrefix;
        }
    }
    // Row whose "from" field takes the caret this frame: the row Add path remap just added, or the next row
    // Enter in a filled last "to" field adds. UI thread only, like the rest of this editor.
    static int s_focusFromRow = -1;
    int removeIdx = -1;
    bool addRow = false;
    for (size_t i = 0; i < remaps.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const bool phone =
            SmatchetPreferencesUiDetail::PhoneFieldLayout(); // there the fields stand one under the other
        const float fieldWidth =
            phone ? -(ImGui::CalcTextSize("from").x + ImGui::GetStyle().ItemInnerSpacing.x) : 220.0f;
        ImGui::SetNextItemWidth(fieldWidth);
        if (s_focusFromRow == static_cast<int>(i)) {
            ImGui::SetKeyboardFocusHere();
            s_focusFromRow = -1;
        }
        // Edge whitespace is trimmed on commit (ApplyPathRemaps ignores it anyway); a trailing separator is kept.
        const bool fromDirty = DrawRemapFromField(State().remapBufs[i].from, RemapRowProblem(remaps, i) != nullptr) &&
                               State().remapBufs[i].from != remaps[i].FromPrefix;
        if (!phone) {
            ImGui::SameLine();
        }
        ImGui::SetNextItemWidth(fieldWidth);
        const SmatchetInput::TextResult toEdit =
            SmatchetInput::Text("to", State().remapBufs[i].to, SettingFieldOptions(true, "D:/Work/Game"));
        const bool toDirty = toEdit.committed && State().remapBufs[i].to != remaps[i].ToPrefix;
        // Enter in the last row's "to", with both halves filled, starts the next rule.
        if (toEdit.enterCommitted && i + 1 == remaps.size() && !State().remapBufs[i].from.empty() &&
            !State().remapBufs[i].to.empty()) {
            addRow = true;
        }
        if (!phone) {
            ImGui::SameLine();
        }
        const bool remove = ImGui::Button("Remove");
        ImGui::PopID();
        if (const char* problem = RemapRowProblem(remaps, i)) {
            ImGui::PushStyleColor(ImGuiCol_Text, SmatchetTheme::GetActiveSemanticColors().ErrorText);
            ImGui::TextWrapped("%s", problem);
            ImGui::PopStyleColor();
        }
        if (fromDirty || toDirty) {
            remaps[i].FromPrefix = State().remapBufs[i].from;
            remaps[i].ToPrefix = State().remapBufs[i].to;
            PersistAnnotateCfg("edit_remap");
        }
        if (remove) {
            removeIdx = static_cast<int>(i);
        }
    }
    if (removeIdx >= 0) {
        g_removedRemap.rule = remaps[static_cast<std::size_t>(removeIdx)];
        g_removedRemap.index = removeIdx;
        remaps.erase(remaps.begin() + removeIdx);
        State().remapBufs.erase(State().remapBufs.begin() + removeIdx);
        PersistAnnotateCfg("remove_remap");
    }
    if (ImGui::Button("Add path remap")) {
        addRow = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", SmatchetLocalization::T("annotate.remap.enter_adds_hint",
                                                        "Enter in the last row's \"to\" field adds the next rule"));
    }
    if (addRow) {
        remaps.push_back(PathRemapRule{});
        State().remapBufs.push_back(RemapEditBuf{});
        s_focusFromRow = static_cast<int>(remaps.size()) - 1;
        PersistAnnotateCfg("add_remap");
    }
    if (g_removedRemap.index >= 0) {
        ImGui::SameLine();
        if (ImGui::Button(SmatchetLocalization::T("annotate.remap.undo_remove", "Undo remove"))) {
            const std::size_t at = (std::min)(static_cast<std::size_t>(g_removedRemap.index), remaps.size());
            RemapEditBuf row;
            row.from = g_removedRemap.rule.FromPrefix;
            row.to = g_removedRemap.rule.ToPrefix;
            State().remapBufs.insert(State().remapBufs.begin() + static_cast<std::ptrdiff_t>(at), row);
            remaps.insert(remaps.begin() + static_cast<std::ptrdiff_t>(at), g_removedRemap.rule);
            g_removedRemap = RemovedRemap();
            PersistAnnotateCfg("restore_remap");
        }
    }
    DrawAnnotateRemapPreview(remaps);
}

#if defined(SMATCHET_BUILD_UI_TESTS)
namespace {
std::vector<PathRemapRule> g_uiTestRemapStash;
} // namespace
#endif

// Annotate > Colors body. The owning PrefsSection draws the header, so the rows sit bare.
void DrawAnnotateColors(PreferencesFilter& filter) {
    auto& cfg = State().annotateCfg;
    auto colorRow = [&filter](const char* settingId, const char* label, float* c) {
        if (!filter.ShowSetting(settingId)) {
            return;
        }
        ImGui::ColorEdit4(SmatchetLocalization::LabelFromSource(label), c,
                          ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_NoInputs);
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            // Off-thread the write like every sibling persist in this file (#565): the
            // synchronous ConfigManager::SaveAnnotateAnalysis was the lone UI-thread blocker
            // here. PersistAnnotateCfg routes through the coalescing ConfigSaveWorker.
            PersistAnnotateCfg("edit_color");
        }
    };
    colorRow("annotate.colors.status_info", "Status info", cfg.UiColors.StatusInfo);
    colorRow("annotate.colors.status_error", "Status error", cfg.UiColors.StatusError);
    colorRow("annotate.colors.status_warning", "Status warning", cfg.UiColors.StatusWarning);
    colorRow("annotate.colors.find_highlight", "Find highlight", cfg.UiColors.FindHighlight);
    colorRow("annotate.colors.text_disabled", "Text disabled", cfg.UiColors.TextDisabled);
    colorRow("annotate.colors.import_existing", "Import existing", cfg.UiColors.ImportExisting);
    colorRow("annotate.colors.cl_tooltip_title", "CL tooltip title", cfg.UiColors.ClTooltipTitle);
}

} // namespace AnnotateInternal

#if defined(SMATCHET_BUILD_UI_TESTS)
// Bucket-E seams for the path-remap keyboard flow (tests/ui/gesture_keys.test.cpp). Begin stashes the live
// rules and empties the editor; End puts them back and saves, so a test run leaves the config as it found it.
extern "C" void SmatchetUiTestDrawAnnotatePathRemaps() { AnnotateInternal::DrawAnnotatePathRemaps(false); }

extern "C" void SmatchetUiTestAnnotateRemapsBegin() {
    AnnotateInternal::g_uiTestRemapStash = State().annotateCfg.PathRemaps;
    State().annotateCfg.PathRemaps.clear();
    State().remapBufs.clear();
}

extern "C" void SmatchetUiTestAnnotateRemapsEnd() {
    State().annotateCfg.PathRemaps = AnnotateInternal::g_uiTestRemapStash;
    State().remapBufs.clear(); // re-seeded from the rules on the next draw
    State().remapPreviewSample.clear();
    AnnotateInternal::g_removedRemap = AnnotateInternal::RemovedRemap();
    AnnotateInternal::g_uiTestRemapStash.clear();
    AnnotateInternal::PersistAnnotateCfg("ui_test_restore");
}

extern "C" int SmatchetUiTestAnnotateRemapCount() { return static_cast<int>(State().annotateCfg.PathRemaps.size()); }

extern "C" const char* SmatchetUiTestAnnotateRemapPreview() { return State().remapPreviewShown.c_str(); }

extern "C" const char* SmatchetUiTestAnnotateRemapTo(int i) {
    const auto& remaps = State().annotateCfg.PathRemaps;
    return i >= 0 && static_cast<std::size_t>(i) < remaps.size() ? remaps[static_cast<std::size_t>(i)].ToPrefix.c_str()
                                                                 : "";
}

extern "C" const char* SmatchetUiTestAnnotateRemapFrom(int i) {
    const auto& remaps = State().annotateCfg.PathRemaps;
    return i >= 0 && static_cast<std::size_t>(i) < remaps.size()
               ? remaps[static_cast<std::size_t>(i)].FromPrefix.c_str()
               : "";
}
#endif

#if defined(SMATCHET_BUILD_UI_TESTS)
// Bucket-E seams for the executable rows (#82, tests/ui/annotate_prefs_persist_flow.test.cpp): draw the Perforce
// block with a worker host and a fake picker that answers `pickedPath`, swap the p4 path in and out, and read the
// row's verdict once its check has come back.
namespace {
std::string g_uiTestP4ExeStash;
std::string g_uiTestP4PickerStartDir;
} // namespace

extern "C" void SmatchetUiTestDrawAnnotatePerforceFields(IAppThreading* threading, const char* pickedPath) {
    PreferencesFilter filter; // empty query: every row draws
    AnnotatePrefsHost host;
    host.threading = threading;
    const std::string picked = pickedPath != nullptr ? pickedPath : "";
    if (!picked.empty()) {
        host.pickFile = [picked](const std::string& startDir, std::function<void(std::vector<std::string>)> done) {
            g_uiTestP4PickerStartDir = startDir;
            done(std::vector<std::string>(1, picked));
        };
    }
    AnnotateInternal::DrawAnnotatePerforceFields(filter, host);
}

extern "C" void SmatchetUiTestAnnotateP4ExeBegin(const char* path) {
    g_uiTestP4ExeStash = State().annotateCfg.P4Executable;
    State().annotateCfg.P4Executable = path;
    State().p4Exe = path;
}

extern "C" void SmatchetUiTestAnnotateP4ExeEnd() {
    State().annotateCfg.P4Executable = g_uiTestP4ExeStash;
    State().p4Exe = g_uiTestP4ExeStash;
    AnnotateInternal::PersistAnnotateCfg("ui_test_restore");
}

extern "C" const char* SmatchetUiTestAnnotateP4PickerStartDir() { return g_uiTestP4PickerStartDir.c_str(); }

extern "C" const char* SmatchetUiTestAnnotateP4Exe() { return State().annotateCfg.P4Executable.c_str(); }

extern "C" const char* SmatchetUiTestAnnotateP4ExeVerdict() {
    const AnnotateInternal::ExecutableCheckRow& row = AnnotateInternal::s_p4ExeCheck;
    const char* const line = AnnotateInternal::VerdictLine(row, State().p4Exe, State().annotateCfg.P4Executable);
    return line != nullptr ? line : "";
}

// Text in the field that is not saved, as while the user types.
extern "C" void SmatchetUiTestAnnotateP4ExeSetText(const char* text) { State().p4Exe = text; }
#endif

#if defined(SMATCHET_BUILD_UI_TESTS)
// Bucket-E seams for the ignore list (tests/ui/annotate_prefs_persist_flow.test.cpp). Begin stashes the saved list and
// puts `saved` in its place with `shown` in the field, which differ when the list is longer than the field holds; End
// puts the list back and saves it.
namespace {
std::vector<std::string> g_uiTestIgnoreStash;
std::vector<char> g_uiTestIgnoreBufStash;
} // namespace

extern "C" void SmatchetUiTestDrawAnnotateAnalysisFields() {
    PreferencesFilter filter; // empty query: every row draws
    AnnotateInternal::DrawAnnotateAnalysisFields(filter);
}

extern "C" void SmatchetUiTestAnnotateIgnoreBegin(const char* saved, const char* shown) {
    g_uiTestIgnoreStash = State().annotateCfg.DefaultIgnoreKeywords;
    g_uiTestIgnoreBufStash = State().ignoreBuf;
    State().annotateCfg.DefaultIgnoreKeywords = AnnotateInternal::SplitIgnoreKeywords(saved);
    std::snprintf(State().ignoreBuf.data(), State().ignoreBuf.size(), "%s", shown);
}

extern "C" void SmatchetUiTestAnnotateIgnoreEnd() {
    State().annotateCfg.DefaultIgnoreKeywords = g_uiTestIgnoreStash;
    std::copy(g_uiTestIgnoreBufStash.begin(), g_uiTestIgnoreBufStash.end(), State().ignoreBuf.begin());
    AnnotateInternal::PersistAnnotateCfg("ui_test_restore");
}

extern "C" int SmatchetUiTestAnnotateIgnoreCount() {
    return static_cast<int>(State().annotateCfg.DefaultIgnoreKeywords.size());
}
#endif
