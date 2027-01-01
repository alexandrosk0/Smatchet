// Quick-create issue popup. See SmatchetQuickCreateIssueUi.h.
// Dual-target: no GL/GLFW here; the engine-context prefill degrades to an empty
// description when no host snapshot exists (standalone build).

#include "SmatchetQuickCreateIssueUi.h"

// SMATCHET_DEVIATION(rule=app-controller-fan-in; reason=popup needs the create pipeline (CreateOrQueueIssueAsync/GetRequiredFieldSet/BuildDraftFromLastTicket) plus SmatchetProjectPicker::Draw which takes AppController&, same facet set as the grandfathered SmatchetNewIssueDraftUi.cpp; owner=quick-create-issue-unreal-context; revisit=2027-11-30)
#include "AppController.h"
#include "Config/CacheBackendKeyPure.h"
#include "ConfigManager.h"
#include "DraftStore.h"
#include "QuickCreateDraftKeys.h"
#include "Diagnostics/EngineContextFormat.h"
#include "Diagnostics/EngineHostContext.h"
#include "FilterDropdown.h"
#include "TrackerOptionDropdown.h"
#include "IssueDraft.h"
#include "Json/BoundedJsonParse.h"
#include "Logger.h"
#include "RecentSelections.h"
#include "SmatchetLocalization.h"
#include "SmatchetProjectPicker.h"
#include "SmatchetTheme.h"
#include "SmatchetToast.h"
#include "SmatchetUiSession.h"
#include "Ui/GuardedFutureGet.h"
#include "SmatchetWindowExpand.h"
#include "StringUtil.h"
#include "Ui/NewIssueDraftPure.h"
#include "Ui/PendingActionSubmitAsync.h"
#include "Ui/SmatchetComposerAssist.h"
#include "Ui/SmatchetDialogScope.h"
#include "Ui/SmatchetInput.h"
#include "Ui/SmatchetNewIssueDraftFields.h"
#include "Ui/SmatchetSubmitKeys.h"

#include "imgui.h"
#include "imgui_internal.h"
#include "SmatchetLocalizedImGui.h"
// Routes all ImGui::* calls in this TU through the localization wrapper.
#define ImGui SmatchetLocalizedImGui

#include <cfloat>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace {

const std::size_t kSummaryBufCap = smatchet::drafts::kQuickCreateSummaryBufBytes;
const std::size_t kQcDescBufCap = smatchet::drafts::kQuickCreateDescriptionBufBytes;

// The description box's composer (Template picker, Ctrl+P preview, people popup). Session-only; reset on open and on
// close.
smatchet::ui::composer::ComposerAssistState s_quickCreateComposer;

// The tracker site this issue is for (its cache key): the one focused when the popup opened. Its project, type and
// people belong to that site, so with another one focused Create waits (#3177). Opened before a tracker was set up it
// names no site, and the first one set up is taken (AdoptFirstSite).
std::string s_quickCreateSiteKey;

// The focused grid is on another tracker than the one this issue was started for.
bool OtherTrackerFocused(const AppController& app, const UiDrawSession& d) {
    return !smatchet::cache_keys::StartedKeyCoversKey(d.cfg, s_quickCreateSiteKey, app.FocusedCacheBackendKey());
}

std::string BufText(const std::vector<char>& buf) {
    // Buffers are NUL-terminated by InputText/InputTextMultiline.
    return buf.empty() ? std::string() : std::string(buf.data());
}

// What Create waits for, naming only what is still missing: the disabled button's tooltip and the
// message a Ctrl+Enter or Enter that cannot create yet leaves in the popup.
const char* QuickCreateMissingReason(const AppController& app, const UiDrawSession& d) {
    if (OtherTrackerFocused(app, d)) {
        return SmatchetLocalization::T("quickcreate.needs_own_tracker",
                                       "Go back to the grid this issue was started on, or move the issue to the "
                                       "active tracker.");
    }
    const bool noSummary = BufText(d.quickCreateSummaryBuf).empty();
    const bool noProject = d.quickCreateDraft.ProjectKey.empty();
    if (noSummary && noProject) {
        return SmatchetLocalization::T("quickcreate.needs_summary_and_project",
                                       "Type a summary and pick a project to create the issue.");
    }
    if (noSummary) {
        return SmatchetLocalization::T("quickcreate.needs_summary", "Type a summary to create the issue.");
    }
    return SmatchetLocalization::T("quickcreate.needs_project", "Pick a project to create the issue.");
}

void AssignBuf(std::vector<char>& buf, std::size_t cap, const std::string& text) {
    buf.assign(cap, '\0');
    if (!text.empty()) {
        // Never half a character: the send refuses text that is not valid UTF-8 (#3266).
        std::memcpy(buf.data(), text.data(), Utf8PrefixLength(text, cap - 1));
    }
}

// What is typed here is kept in the draft store (DraftStore.h), so closing the window, a restart or a crash
// does not lose it (INPUT_UX_AUDIT.md #51). One popup, so one scope. Only the two texts are kept: the
// project and type come from the open's own seed. The description is kept only once the user edited it:
// the context prefill writes it otherwise, and runs again at each open.
constexpr const char* kQuickCreateSummaryDraftSurface = smatchet::drafts::kQuickCreateSummarySurface;
constexpr const char* kQuickCreateDescriptionDraftSurface = smatchet::drafts::kQuickCreateDescriptionSurface;
using smatchet::drafts::kQuickCreateMaybeCreatedSurface;
using smatchet::drafts::kQuickCreateMentionSiteSurface;
using smatchet::drafts::kQuickCreateSavedByCommandSurface;
constexpr const char* kQuickCreateDraftScope = smatchet::drafts::kQuickCreateScope;
// The kept draft was marked "may have been created" before the running create started, so a definite refusal of this
// one leaves the mark.
bool s_quickCreateMarkedBeforeSend = false;
// The type was picked for another project: its name waits for that project's catalog, which gives the id
// (ResolveCarriedType).
bool s_quickCreateTypeCarried = false;
// The window holds an issue that SeedOnOpen started, also while it is hidden with its panel: an open asked for now
// finds it there, instead of an empty window.
bool s_quickCreateHoldsIssue = false;
// How a create that failed after the popup was closed ended, shown again when the kept draft comes back.
std::string s_quickCreateClosedError;
// The host snapshot the description was filled from, and whether a newer one is replacing it unasked (the popup then
// shows no "gathering").
std::uint64_t s_quickCreateContextRevision = 0;
bool s_quickCreateContextQuiet = false;
// The prefill put new text into the description since it was last drawn.
bool s_quickCreateDescriptionReplaced = false;
ImGuiID s_quickCreateDescriptionId = 0;

// What the running create sent. "Create another" empties a field only while it still holds that text: anything else is
// the next issue, already being typed.
std::string s_sentSummary;
std::string s_sentDescription;
// The issue as it was sent: the window may already hold the next issue.
IssueDraft s_sentDraft;
ImGuiID s_summaryInputId = 0;
// The window stayed open for the next issue: the caret goes to the summary on the next draw.
bool s_focusSummaryForNextIssue = false;

// The text last handed to the draft store, to notice a change without allocating each frame.
std::string s_quickCreateSyncedSummary;
std::string s_quickCreateSyncedDescription;
// The fields were filled from a kept entry at this open (the restored line shows).
bool s_quickCreateDraftRestored = false;
// The open passed its own text (summary= / description=): the kept entry is left alone until the user edits,
// then the edited text replaces it whole (TakeOverQuickCreateDraft).
bool s_quickCreateSyncSuspended = false;
// No text was in the window since it opened, passed, shown or typed. Only then may the draft of another window that has
// ended come up: not after a Clear or a create.
bool s_quickCreateUntouched = false;

// The fields show, or showed, the draft a command saved (draft.save), not the user's own.
bool s_quickCreateShowsCommandDraft = false;

const char* BufCStr(const std::vector<char>& buf) { return buf.empty() ? "" : buf.data(); }

bool CommandDraftKept() {
    smatchet::drafts::DraftEntry note;
    return smatchet::drafts::Get(kQuickCreateSavedByCommandSurface, kQuickCreateDraftScope, note);
}

void ForgetSyncedQuickCreateText() {
    s_quickCreateShowsCommandDraft = false;
    s_quickCreateSyncedSummary.clear();
    s_quickCreateSyncedDescription.clear();
}

// Everything the store keeps for this window, in one step.
void EraseQuickCreateEntries() {
    smatchet::drafts::EraseAll(kQuickCreateDraftScope, smatchet::drafts::QuickCreateSurfaces());
    s_quickCreateClosedError.clear(); // it was about that text
    ForgetSyncedQuickCreateText();
}

// The fields were only emptied: what they showed goes. A kept text that this window never showed (the drafts file could
// be read only after the window was open) stays, and comes up in the empty fields.
void EraseShownQuickCreateEntries() {
    std::vector<std::string> shown;
    if (!s_quickCreateSyncedSummary.empty()) {
        shown.push_back(kQuickCreateSummaryDraftSurface);
    }
    if (!s_quickCreateSyncedDescription.empty()) {
        shown.push_back(kQuickCreateDescriptionDraftSurface);
        shown.push_back(kQuickCreateMentionSiteSurface);
    }
    smatchet::drafts::EraseShown(kQuickCreateDraftScope, shown, smatchet::drafts::QuickCreateTextSurfaces(),
                                 smatchet::drafts::QuickCreateNoteSurfaces());
    s_quickCreateClosedError.clear(); // it was about that text
    ForgetSyncedQuickCreateText();
}

void SyncQuickCreateDraft(const UiDrawSession& d) {
    if (d.quickCreateInFlight || s_quickCreateSyncSuspended) {
        return; // being sent (the draft is erased when it lands), or the caller's text, not yet the user's
    }
    const char* summary = BufCStr(d.quickCreateSummaryBuf);
    const char* editedDescription = d.quickCreateDescUserEdited ? BufCStr(d.quickCreateDescBuf) : "";
    if (s_quickCreateSyncedSummary == summary && s_quickCreateSyncedDescription == editedDescription) {
        return;
    }
    if (summary[0] == '\0' && editedDescription[0] == '\0') {
        // Usually nothing is kept any more then, so no note either: a later draft could be mistaken for the one it was
        // about.
        EraseShownQuickCreateEntries();
        return;
    }
    if (!s_quickCreateShowsCommandDraft && CommandDraftKept()) {
        // Saved in the very frame the user began to type: never on screen, and it must not mix with their text.
        EraseQuickCreateEntries();
    }
    if (s_quickCreateSyncedSummary != summary) {
        s_quickCreateSyncedSummary = summary;
        smatchet::drafts::Put(kQuickCreateSummaryDraftSurface, kQuickCreateDraftScope, s_quickCreateSyncedSummary);
    }
    if (s_quickCreateSyncedDescription != editedDescription) {
        s_quickCreateSyncedDescription = editedDescription;
        smatchet::drafts::Put(kQuickCreateDescriptionDraftSurface, kQuickCreateDraftScope,
                              s_quickCreateSyncedDescription);
        smatchet::drafts::Put(kQuickCreateMentionSiteSurface, kQuickCreateDraftScope,
                              s_quickCreateSyncedDescription.empty() ? std::string()
                                                                     : s_quickCreateComposer.mention.BackendKey);
    }
}

// A create of the kept text starts. The app can close or crash before its result is read, so the draft says "may have
// been created" from here on; the result takes the mark back or erases the draft (#3255). Not the caller's own text:
// the kept draft is another one, not being sent.
void MarkQuickCreateDraftSending(const UiDrawSession& d) {
    s_quickCreateMarkedBeforeSend = false;
    SyncQuickCreateDraft(d);
    if (s_quickCreateSyncSuspended) {
        return;
    }
    smatchet::drafts::DraftEntry mark;
    s_quickCreateMarkedBeforeSend =
        smatchet::drafts::Get(kQuickCreateMaybeCreatedSurface, kQuickCreateDraftScope, mark);
    smatchet::drafts::Put(kQuickCreateMaybeCreatedSurface, kQuickCreateDraftScope, "1");
}

void EraseQuickCreateDraft() {
    s_quickCreateDraftRestored = false;
    if (s_quickCreateSyncSuspended) {
        return; // the caller's text, never edited: a kept draft this open did not show stays kept
    }
    EraseQuickCreateEntries();
}

// The user edited text the open passed in: it is theirs now and replaces the kept entry whole (one popup,
// one entry). The entry is dropped here, not left to the sync: the sync only rewrites a field that differs
// from what this process last synced, and after a restart that is nothing while the store holds the draft
// read from the file, so a kept description would stay under the new summary. The marker belongs to the
// draft being replaced and goes with it. The sync at the end of this frame keeps the edited text.
void TakeOverQuickCreateDraft() {
    if (!s_quickCreateSyncSuspended) {
        return;
    }
    s_quickCreateSyncSuspended = false; // cleared first: the erase leaves a suspended entry alone
    EraseQuickCreateDraft();
}

// At open, after the seed: puts back a kept summary / description, unless the open passed its own text
// (`summary=` / `description=` arguments are what the caller wants in the fields). Then neither comes back,
// and the kept entry stays as it is until the user edits a field; then the edited text replaces it whole
// (TakeOverQuickCreateDraft). Mentions are read for the window's own site, not for the one focused now.
void RestoreQuickCreateDraft(UiDrawSession& d, bool openPassedText) {
    s_quickCreateDraftRestored = false;
    s_quickCreateShowsCommandDraft = false;
    s_quickCreateSyncSuspended = openPassedText;
    if (openPassedText) {
        return;
    }
    const std::map<std::string, std::string> kept =
        smatchet::drafts::GetAll(kQuickCreateDraftScope, smatchet::drafts::QuickCreateSurfaces());
    s_quickCreateShowsCommandDraft = kept.count(kQuickCreateSavedByCommandSurface) != 0;
    const auto summary = kept.find(kQuickCreateSummaryDraftSurface);
    if (summary != kept.end()) {
        AssignBuf(d.quickCreateSummaryBuf, kSummaryBufCap, summary->second);
        s_quickCreateDraftRestored = true;
    }
    const auto description = kept.find(kQuickCreateDescriptionDraftSurface);
    if (description != kept.end()) {
        const auto stored = kept.find(kQuickCreateMentionSiteSurface);
        std::string site = stored != kept.end() ? stored->second : std::string();
        if (smatchet::cache_keys::IsSameLinearSiteIdentified(d.cfg, site, s_quickCreateSiteKey)) {
            site = s_quickCreateSiteKey; // kept before Linear named this same user
        }
        AssignBuf(d.quickCreateDescBuf, kQcDescBufCap,
                  smatchet::ui::composer::MentionTextFromStore(description->second, site, s_quickCreateSiteKey));
        d.quickCreateDescUserEdited = true; // typed by the user: the context prefill must not replace it
        s_quickCreateDraftRestored = true;
    }
    s_quickCreateSyncedSummary = BufCStr(d.quickCreateSummaryBuf);
    s_quickCreateSyncedDescription = d.quickCreateDescUserEdited ? BufCStr(d.quickCreateDescBuf) : "";
}

// A draft can turn up while the window is open: draft.save wrote it, or the drafts file could be read only now. With
// nothing typed it comes up at once: kept unseen, it would be lost to the next text typed here. True in the frame in
// which it comes up.
bool ShowDraftSavedWhileOpen(UiDrawSession& d) {
    // The texts themselves, not "was edited" or "was restored": those stay set when the user empties a field by hand.
    const bool anyText = BufCStr(d.quickCreateSummaryBuf)[0] != '\0' ||
                         (d.quickCreateDescUserEdited && BufCStr(d.quickCreateDescBuf)[0] != '\0');
    if (anyText || d.quickCreateInFlight || s_quickCreateSyncSuspended) {
        s_quickCreateUntouched = false;
        return false;
    }
    if (s_quickCreateUntouched) {
        smatchet::drafts::TakeLeftBehindNewIssue();
    }
    smatchet::drafts::DraftEntry kept;
    if (!smatchet::drafts::Get(kQuickCreateSummaryDraftSurface, kQuickCreateDraftScope, kept) &&
        !smatchet::drafts::Get(kQuickCreateDescriptionDraftSurface, kQuickCreateDraftScope, kept)) {
        return false; // nothing kept, or a note whose text a full store dropped: the caret must stay in its field
    }
    // The caret may be in a field: ImGui's own copy would write its old text over the new one.
    SmatchetInput::DropFieldEdit(s_summaryInputId);
    SmatchetInput::DropFieldEdit(s_quickCreateComposer.inputId);
    RestoreQuickCreateDraft(d, false);
    return true;
}

void LaunchContextPrefill(AppController& app, UiDrawSession& d, bool quiet = false);

// Longer than the window is wide: wrapped, and Clear goes below it, or both would end out of sight.
void DrawWarningText(const char* text) {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(SmatchetTheme::GetActiveSemanticColors().WarningText, "%s", text);
    ImGui::PopTextWrapPos();
}

// The "restored" line with its Clear button, above the fields. Clear empties both and gathers the context
// description again, as a fresh open does.
void DrawQuickCreateDraftNotice(AppController& app, UiDrawSession& d) {
    if (!s_quickCreateDraftRestored || d.quickCreateInFlight) {
        // Hidden while a create runs: Clear would empty the text being sent, and its result settles the entry.
        return;
    }
    smatchet::drafts::DraftEntry note;
    const bool maybeCreated = smatchet::drafts::Get(kQuickCreateMaybeCreatedSurface, kQuickCreateDraftScope, note);
    if (maybeCreated) {
        DrawWarningText(SmatchetLocalization::T("quickcreate.draft_restored_maybe_created",
                                                "Restored your unsaved issue. Its last Create may have gone "
                                                "through: check the tracker before creating it again."));
    }
    if (s_quickCreateShowsCommandDraft) {
        DrawWarningText(SmatchetLocalization::T("quickcreate.draft_saved_by_command",
                                                "A command saved this issue, for example from a script or a "
                                                "connected program. Read all of it before you create it."));
    }
    if (!maybeCreated && !s_quickCreateShowsCommandDraft) {
        ImGui::TextDisabled("%s",
                            SmatchetLocalization::T("quickcreate.draft_restored", "Restored your unsaved issue."));
        ImGui::SameLine();
    }
    if (ImGui::SmallButton(SmatchetLocalization::T("quickcreate.draft_clear", "Clear"))) {
        AssignBuf(d.quickCreateSummaryBuf, kSummaryBufCap, std::string());
        AssignBuf(d.quickCreateDescBuf, kQcDescBufCap, std::string());
        d.quickCreateDescUserEdited = false;
        s_quickCreateDraftRestored = false;
        EraseShownQuickCreateEntries();
        LaunchContextPrefill(app, d);
    }
}

// Kick the engine-context prefill on a worker: read + parse the host snapshot and
// format it through the Preferences toggles, then post the markdown back. Never
// clobbers a description the user already edited.
void LaunchContextPrefill(AppController& app, UiDrawSession& d, bool quiet) {
    if (d.quickCreateCtxGenerating || d.quickCreateDescUserEdited) {
        return;
    }
    d.quickCreateCtxGenerating = true;
    s_quickCreateContextQuiet = quiet;
    s_quickCreateContextRevision = smatchet::hostctx::Revision(); // before the read: a later push asks again
    const smatchet::hostctx::EngineContextToggles toggles = smatchet::hostctx::TogglesFromConfig(d.cfg);
    app.LaunchBackgroundTask([&app, &d, toggles]() {
        const std::string snapshotJson = smatchet::hostctx::GetSnapshotJson();
        auto text = std::make_shared<std::string>();
        if (!snapshotJson.empty()) {
            std::string parseErr;
            const nlohmann::json snapshot = smatchet::json_safe::ParseBounded(snapshotJson, parseErr);
            if (parseErr.empty()) {
                *text = smatchet::hostctx::BuildEngineContextMarkdown(snapshot, toggles);
            } else {
                LOG_WARN("QuickCreateIssueUi: host context snapshot rejected: %s", parseErr.c_str());
            }
        }
        app.PostCompletionToMainThread([&d, text]() {
            if (!d.quickCreateDescUserEdited && !text->empty()) {
                AssignBuf(d.quickCreateDescBuf, kQcDescBufCap, *text);
                s_quickCreateDescriptionReplaced = true;
            }
            d.quickCreateCtxGenerating = false;
        });
    });
}

// The host pushed a newer snapshot while the description is still the prefill: it follows, so what is sent is what the
// host shows now, not what it showed when the overlay was last up (#3285).
void FollowHostContext(AppController& app, UiDrawSession& d) {
    if (!d.quickCreateDescUserEdited && !d.quickCreateInFlight && !d.quickCreateCtxGenerating &&
        smatchet::hostctx::Revision() != s_quickCreateContextRevision) {
        LaunchContextPrefill(app, d, true);
    }
}

void ClearOpenArgs(UiDrawSession& d) {
    d.quickCreateArgSummary.clear();
    d.quickCreateArgDescription.clear();
    d.quickCreateArgProject.clear();
    d.quickCreateArgIssueType.clear();
}

// Project and type as the last created issue on the focused tracker had them.
void SeedProjectAndType(const AppController& app, UiDrawSession& d) {
    s_quickCreateTypeCarried = false;
    const IssueDraft heuristics = app.BuildDraftFromLastTicket(d.cfg);
    d.quickCreateDraft = IssueDraft{};
    d.quickCreateDraft.ProjectKey = heuristics.ProjectKey;
    d.quickCreateDraft.IssueTypeId = heuristics.IssueTypeId;
    d.quickCreateDraft.IssueTypeName = heuristics.IssueTypeName;
}

// Fetches `projectKey`'s catalog, so required fields, create-meta and types cover the project before submit.
void FetchProjectCatalog(AppController& app, UiDrawSession& d, const std::string& projectKey) {
    if (projectKey.empty() || projectKey == d.quickCreateLastFetchedProjectKey) {
        return;
    }
    d.quickCreateLastFetchedProjectKey = projectKey;
    app.StartFieldCatalogRefresh(app, d.cfg, projectKey);
}

// The issue is for another project now. Its type keeps the name only, until that project's catalog gives the id.
void ChangeProject(UiDrawSession& d, const std::string& projectKey) {
    if (projectKey == d.quickCreateDraft.ProjectKey) {
        return;
    }
    d.quickCreateDraft.ProjectKey = projectKey;
    smatchet::newissue::CarryTypeByName(d.quickCreateDraft);
    s_quickCreateTypeCarried = true;
}

void ResolveQuickCreateType(const AppController& app, UiDrawSession& d) {
    if (!s_quickCreateTypeCarried || d.quickCreateInFlight || OtherTrackerFocused(app, d)) {
        return; // another site can have a project of the same key, with type ids of its own
    }
    std::string catalogProject;
    const std::shared_ptr<const std::vector<TrackerField>> catalog = app.GetAvailableFields(catalogProject);
    if (catalogProject == d.quickCreateDraft.ProjectKey) {
        s_quickCreateTypeCarried = false;
        smatchet::newissue::ResolveCarriedType(d.quickCreateDraft, *catalog);
    }
}

// The sync notices a changed text only, and the text can stay the same while its site gets another key. The text is
// written with it: the kept one can still hold the mentions of the site it was first written for, which the field shows
// as plain names. With nothing kept yet, or an emptied field, the sync writes or erases both. While a create runs the
// kept text is the one being sent, and stays with the site it was written for.
void KeepMentionSite(const UiDrawSession& d) {
    const std::string description = BufText(d.quickCreateDescBuf);
    if (d.quickCreateInFlight || !d.quickCreateDescUserEdited || s_quickCreateSyncSuspended || description.empty() ||
        s_quickCreateSyncedDescription.empty()) {
        return;
    }
    if (smatchet::drafts::Put(kQuickCreateDescriptionDraftSurface, kQuickCreateDraftScope, description)) {
        smatchet::drafts::Put(kQuickCreateMentionSiteSurface, kQuickCreateDraftScope, s_quickCreateSiteKey);
        s_quickCreateSyncedDescription = description;
    }
}

// Opened before a tracker was set up, or before Linear named the user: the site focused since is the issue's own.
void AdoptFirstSite(const AppController& app, const UiDrawSession& d) {
    const std::string focused = app.FocusedCacheBackendKey();
    if (focused != s_quickCreateSiteKey &&
        smatchet::cache_keys::StartedKeyCoversKey(d.cfg, s_quickCreateSiteKey, focused)) {
        s_quickCreateSiteKey = focused;
        smatchet::ui::composer::RelatchPane(s_quickCreateComposer, focused, app.FocusedBackendSupportsMentions());
        KeepMentionSite(d);
    }
}

// The notice's button: this issue is for the focused tracker from now on. Project and type start over, since they
// name things of the other site; the texts stay, and mentions become plain names.
void MoveToFocusedTracker(const AppController& app, UiDrawSession& d) {
    const std::string newKey = app.FocusedCacheBackendKey();
    if (!BufText(d.quickCreateDescBuf).empty()) {
        AssignBuf(
            d.quickCreateDescBuf, kQcDescBufCap,
            smatchet::ui::composer::MentionTextFromStore(BufText(d.quickCreateDescBuf), s_quickCreateSiteKey, newKey));
    }
    s_quickCreateSiteKey = newKey;
    smatchet::ui::composer::Reset(s_quickCreateComposer);
    smatchet::ui::composer::LatchPane(s_quickCreateComposer, newKey, app.FocusedBackendSupportsMentions());
    KeepMentionSite(d);
    SeedProjectAndType(app, d);
    d.quickCreateLastFetchedProjectKey = d.quickCreateDraft.ProjectKey;
    d.quickCreateError.clear();
    d.quickCreateQueueOffered = false;
}

// Shown while another tracker is focused: which one this issue is for, and the way to move it.
void DrawOtherTrackerNotice(const AppController& app, UiDrawSession& d) {
    const std::string site = smatchet::cache_keys::DescribeCacheBackendKey(s_quickCreateSiteKey);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(SmatchetTheme::GetActiveSemanticColors().WarningText, "%s",
                       SmatchetLocalization::Format("quickcreate.other_tracker",
                                                    "This issue was started for %s, but the active grid uses another "
                                                    "tracker.",
                                                    site.c_str()));
    ImGui::PopTextWrapPos();
    if (!app.FocusedCacheBackendKey().empty() &&
        ImGui::SmallButton(SmatchetLocalization::T("quickcreate.move_to_tracker", "Move to the active tracker"))) {
        MoveToFocusedTracker(app, d);
    }
}

// First-frame-open seed: allocate buffers, reset submit state, seed project/type
// from the last-ticket draft heuristics, then apply (and clear) any prefills the
// `issue.quick_create.open` command args carried.
void SeedOnOpen(AppController& app, UiDrawSession& d) {
    // The window may be open with the caret in a field: ImGui's own copy would write its old text over the new one.
    SmatchetInput::DropFieldEdit(s_summaryInputId);
    SmatchetInput::DropFieldEdit(s_quickCreateComposer.inputId);
    // Closed with the window's X (not ResetAndClose): the next open starts on the box, not the preview.
    smatchet::ui::composer::Reset(s_quickCreateComposer);
    s_quickCreateSiteKey = app.FocusedCacheBackendKey();
    smatchet::ui::composer::LatchPane(s_quickCreateComposer, s_quickCreateSiteKey,
                                      app.FocusedBackendSupportsMentions());
    SeedProjectAndType(app, d);
    d.quickCreateLastFetchedProjectKey = d.quickCreateDraft.ProjectKey;
    if (!d.quickCreateArgProject.empty()) {
        ChangeProject(d, d.quickCreateArgProject);
        FetchProjectCatalog(app, d, d.quickCreateArgProject);
    }
    if (!d.quickCreateArgIssueType.empty()) {
        // Resolve id-or-name against the catalog options; unresolved falls back to name-only
        // (the create payload builder resolves names server-side where possible).
        d.quickCreateDraft.IssueTypeId.clear();
        d.quickCreateDraft.IssueTypeName = d.quickCreateArgIssueType;
        const std::shared_ptr<const std::vector<TrackerField>> catalog = app.GetAvailableFields();
        for (const TrackerField& f : *catalog) {
            if (f.Id != "issuetype") {
                continue;
            }
            for (const TrackerFieldOption& opt : f.AllowedValueOptions) {
                if (opt.Id == d.quickCreateArgIssueType || opt.Value == d.quickCreateArgIssueType) {
                    d.quickCreateDraft.IssueTypeId = s_quickCreateTypeCarried ? std::string() : opt.Id;
                    d.quickCreateDraft.IssueTypeName = opt.Value;
                    break;
                }
            }
            break;
        }
    }
    AssignBuf(d.quickCreateSummaryBuf, kSummaryBufCap, d.quickCreateArgSummary);
    AssignBuf(d.quickCreateDescBuf, kQcDescBufCap, d.quickCreateArgDescription);
    // A description passed via args is caller content — the context prefill must not replace it.
    d.quickCreateDescUserEdited = !d.quickCreateArgDescription.empty();
    const bool openPassedText = !d.quickCreateArgSummary.empty() || !d.quickCreateArgDescription.empty();
    s_quickCreateUntouched = true; // a passed text ends it at the first look
    RestoreQuickCreateDraft(d, openPassedText);
    ClearOpenArgs(d);
    d.quickCreateError.clear();
    if (s_quickCreateDraftRestored) {
        d.quickCreateError.swap(s_quickCreateClosedError); // the text that failed is back: so is why it failed
    }
    d.quickCreateInFlight = false;
    d.quickCreateQueueOffered = false;
    d.quickCreateCtxGenerating = false;
}

smatchet::ui::DialogScopeState s_quickCreateDiscardDialog;
const char* const kDiscardPopupId = "Discard this issue?##quickcreate_discard";

// The user typed something this popup would lose: a summary, or a description they edited
// (the engine-context prefill alone is not theirs).
bool QuickCreateHasUserContent(const UiDrawSession& d) {
    return !TrimCopy(BufText(d.quickCreateSummaryBuf)).empty() ||
           (d.quickCreateDescUserEdited && !TrimCopy(BufText(d.quickCreateDescBuf)).empty());
}

// A popup was open over the quick-create window at the end of the last frame. ImGui's keyboard-nav cancel
// closes a dropdown in NewFrame and gives the keyboard back to the window before it draws, so the same Esc would
// otherwise also reach the window and close it, or open the discard question. (That question counts as a popup here
// too, but it is a modal and takes its own Esc.)
bool s_quickCreatePopupOpenLastFrame = false;

// Is a popup open that the window being drawn opened, directly or through another popup? A popup of some
// other window does not count: it must not swallow this window's next Esc. (ImGui's own Esc handling closes
// the top popup whoever owns it, but a foreign popup takes the focus, and ReadQuickCreateKeys reads no key
// unless this window has it, so one Esc cannot close both.)
bool PopupOpenOverCurrentWindow() {
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const ImGuiWindow* root = ImGui::GetCurrentWindow()->RootWindow;
    for (int i = 0; i < g.OpenPopupStack.Size; ++i) {
        for (const ImGuiWindow* w = g.OpenPopupStack[i].Window; w != nullptr; w = w->ParentWindow) {
            if (w->RootWindow == root) {
                return true;
            }
        }
    }
    return false;
}

// Keys for the popup, read before its fields draw so a field keeps its text: an InputText that
// is still active when a key reaches it acts on it itself. Only while the popup itself has the
// keyboard, and never for the Esc that just closed a dropdown.
struct QuickCreateKeys {
    bool Submit = false;
    bool Escape = false;
    /// The fields were filled in this frame: a press or click was made before the text was on screen.
    bool TextJustAppeared = false;
};

QuickCreateKeys ReadQuickCreateKeys() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    QuickCreateKeys keys;
    if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows | ImGuiFocusedFlags_NoPopupHierarchy)) {
        return keys;
    }
    keys.Submit = ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Enter) ||
                  ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_KeypadEnter);
    keys.Escape = !keys.Submit && !s_quickCreatePopupOpenLastFrame &&
                  !smatchet::ui::composer::PopupOwnsKey(s_quickCreateComposer, ImGuiKey_Escape) &&
                  ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    const bool fieldActive =
        g.ActiveId != 0 && g.ActiveIdWindow != nullptr && g.ActiveIdWindow->RootWindow == g.CurrentWindow->RootWindow;
    if (fieldActive && (keys.Submit || keys.Escape)) {
        ImGui::ClearActiveID();
    }
    if (keys.Submit) {
        g.NavActivateId = 0;
        g.NavActivateDownId = 0;
        g.NavActivatePressedId = 0;
    }
    return keys;
}

// The shortcut pressed again in an open window must not take the chosen project and type back (#3097). An open with
// arguments starts over, and so does one for another tracker while nothing is typed that a new start could lose.
bool OpenOnlyRefocuses(const AppController& app, const UiDrawSession& d) {
    const bool hasArgs = !d.quickCreateArgSummary.empty() || !d.quickCreateArgDescription.empty() ||
                         !d.quickCreateArgProject.empty() || !d.quickCreateArgIssueType.empty();
    return s_quickCreateHoldsIssue && !hasArgs && (QuickCreateHasUserContent(d) || !OtherTrackerFocused(app, d));
}

// What an open would have filled in and the open window has not (no tracker was set up yet, or its issue was created
// while its panel was hidden) is filled in now. A type picked already stays, by name: its id is another project's.
void FillOpenWindow(AppController& app, UiDrawSession& d) {
    if (d.quickCreateDraft.ProjectKey.empty() && !OtherTrackerFocused(app, d)) {
        if (d.quickCreateDraft.IssueTypeName.empty()) {
            SeedProjectAndType(app, d);
            d.quickCreateLastFetchedProjectKey = d.quickCreateDraft.ProjectKey;
        } else {
            ChangeProject(d, app.BuildDraftFromLastTicket(d.cfg).ProjectKey);
            FetchProjectCatalog(app, d, d.quickCreateDraft.ProjectKey);
        }
    }
    if (BufText(d.quickCreateDescBuf).empty()) {
        LaunchContextPrefill(app, d);
    }
}

// The window is not shown: closed, which ends its issue, or hidden with its panel, which does not (#3555).
void ForgetIssueOfClosedWindow(const UiDrawSession& d) {
    s_quickCreateHoldsIssue = s_quickCreateHoldsIssue && d.quickCreateHiddenWithPanel;
}

void ResetAndClose(UiDrawSession& d) {
    s_quickCreateHoldsIssue = false;
    smatchet::ui::composer::Reset(s_quickCreateComposer);
    d.showQuickCreateIssue = false;
    d.quickCreateDraft = IssueDraft{};
    d.quickCreateSummaryBuf.clear();
    d.quickCreateDescBuf.clear();
    d.quickCreateError.clear();
    d.quickCreateQueueOffered = false;
    d.quickCreateDescUserEdited = false;
}

// The create did not work out: the popup says why. Closed meanwhile, a toast says it, and the next open that brings the
// text back does too (#3267).
void ReportCreateFailure(UiDrawSession& d, const std::string& error) {
    d.quickCreateError = error;
    if (d.showQuickCreateIssue) {
        return;
    }
    // The caller's own text is not the kept one that comes back, and of emptied fields none does.
    if (!s_quickCreateSyncSuspended && QuickCreateHasUserContent(d)) {
        s_quickCreateClosedError = error;
    }
    SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.quick_create", "Quick create"), error,
                                          ToastType::Error);
}

// Empties a text for the next issue. False when another one than was sent is there: that stays.
bool ClearSentText(std::vector<char>& buf, std::size_t cap, ImGuiID inputId, const std::string& sent) {
    const std::string text = BufText(buf);
    if (!text.empty() && text != sent) {
        return false;
    }
    SmatchetInput::DropFieldEdit(inputId); // ImGui's own copy would write the sent text back
    AssignBuf(buf, cap, std::string());
    return true;
}

// The issue was created or queued. "Create another" keeps the window open with its project and type and empties the
// summary and the description, which starts again from the engine context, as at a fresh open. When the user has closed
// the window meanwhile, text already typed for the next issue is kept for the next open. Otherwise it ends here.
void FinishSentQuickCreate(AppController& app, UiDrawSession& d) {
    EraseQuickCreateDraft();
    if (!d.cfg.CreateAnotherIssue) {
        ResetAndClose(d);
        d.showQuickCreateIssue = d.quickCreateOpenLatch; // an open asked for meanwhile still opens
        return;
    }
    // Hidden with its panel, not closed: the next issue goes on in it (#3555).
    const bool hidden = !d.showQuickCreateIssue && s_quickCreateHoldsIssue && d.quickCreateHiddenWithPanel;
    d.quickCreateError.clear();
    d.quickCreateQueueOffered = false;
    d.quickCreateDraft.FieldValues.clear();
    const bool summaryCleared = ClearSentText(d.quickCreateSummaryBuf, kSummaryBufCap, s_summaryInputId, s_sentSummary);
    // Engine context that arrived while the create ran is not the user's text: it goes like the text that was sent.
    const std::string ownDescription = d.quickCreateDescUserEdited ? s_sentDescription : BufText(d.quickCreateDescBuf);
    const bool descriptionCleared =
        ClearSentText(d.quickCreateDescBuf, kQcDescBufCap, s_quickCreateComposer.inputId, ownDescription);
    // The next issue goes to the pane focused now. Another tracker has its own projects and people.
    // Text already typed for it stays with the tracker it was typed for, and the notice offers the move.
    const bool newTracker = OtherTrackerFocused(app, d) && summaryCleared && descriptionCleared;
    if (newTracker) {
        s_quickCreateSiteKey = app.FocusedCacheBackendKey();
        SeedProjectAndType(app, d);
        d.quickCreateLastFetchedProjectKey = d.quickCreateDraft.ProjectKey;
    }
    if (descriptionCleared) {
        smatchet::ui::composer::ResetForNextText(s_quickCreateComposer);
        if (newTracker) {
            smatchet::ui::composer::RelatchPane(s_quickCreateComposer, s_quickCreateSiteKey,
                                                app.FocusedBackendSupportsMentions());
        }
        d.quickCreateDescUserEdited = false;
        if ((d.showQuickCreateIssue || hidden) && !d.quickCreateOpenLatch) {
            LaunchContextPrefill(app, d);
        }
    }
    if (!summaryCleared || !descriptionCleared) {
        TakeOverQuickCreateDraft(); // typed while the create ran: the user's text, kept from now on
    }
    SyncQuickCreateDraft(d); // here: a closed or collapsed window does not, and a waiting open seeds the fields first
    if (!d.showQuickCreateIssue && !hidden) {
        ResetAndClose(d);
        return;
    }
    s_focusSummaryForNextIssue = !hidden && summaryCleared && descriptionCleared;
}

// The create failed: what is in the fields now is kept, also what was typed while it ran. A caller's text edited
// meanwhile is the user's from here on.
void KeepTextAfterFailedCreate(const UiDrawSession& d, bool maybeCreated) {
    if (BufText(d.quickCreateSummaryBuf) != s_sentSummary ||
        (d.quickCreateDescUserEdited && BufText(d.quickCreateDescBuf) != s_sentDescription)) {
        TakeOverQuickCreateDraft();
    }
    // MarkQuickCreateDraftSending marked the kept text. A create that may have landed keeps the mark, so a later open
    // says to check before creating it again; any other failure takes back the mark this send added. Not the caller's
    // text (sync suspended): the kept draft is another one, never sent. Emptied fields keep no mark for a later draft.
    if (!s_quickCreateSyncSuspended) {
        if (maybeCreated && QuickCreateHasUserContent(d)) {
            smatchet::drafts::Put(kQuickCreateMaybeCreatedSurface, kQuickCreateDraftScope, "1");
        } else if (maybeCreated || !s_quickCreateMarkedBeforeSend) {
            smatchet::drafts::Erase(kQuickCreateMaybeCreatedSurface, kQuickCreateDraftScope);
        }
    }
    SyncQuickCreateDraft(d);
}

// Fold the finished create future into toast / banner state. Runs even while the
// window is hidden so a submit-then-close still reports its outcome.
void PollCreateFuture(AppController& app, UiDrawSession& d) {
    if (!d.quickCreateInFlight || !d.quickCreateFuture.valid() ||
        d.quickCreateFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    d.quickCreateInFlight = false; // before the result is taken, so nothing can leave the popup waiting
    const IssueCreateResult r = smatchet::ui::GetFutureOr(d.quickCreateFuture, smatchet::ui::CreateResultForFailedTask);
    if (r.Ok) {
        std::string text = SmatchetLocalization::Format("quickcreate.created", "Created %s", r.IssueKey.c_str());
        if (HasPartialFailure(r)) {
            text += ", but " + PartialFailureSummary(r);
        }
        SmatchetToastManager::Instance().Push(SmatchetLocalization::T("toast.quick_create", "Quick create"), text,
                                              HasPartialFailure(r) ? ToastType::Warning : ToastType::Success);
        FinishSentQuickCreate(app, d);
        return;
    }
    if (r.QueuedOfflineId > 0) {
        // The tracker provably did not create it: the worker saved the draft it was sent, as it was at Create.
        const char* const waits = smatchet::ui::WaitsForSettingsText(r.HeldForAccount, r.HeldForSite);
        SmatchetToastManager::Instance().Push(
            SmatchetLocalization::T("toast.quick_create", "Quick create"),
            waits != nullptr
                ? waits
                : SmatchetLocalization::T("quickcreate.queued_offline", "Offline detected; queued for replay."),
            waits != nullptr ? ToastType::Warning : ToastType::Info);
        FinishSentQuickCreate(app, d);
        return;
    }
    const bool ambiguous = IsAmbiguousCreateFailure(r);
    KeepTextAfterFailedCreate(d, ambiguous);
    if (IsOfflineQueueableFailure(r)) {
        ReportCreateFailure(d, "Create failed (" + r.Error + ") and queue offline failed.");
        return;
    }
    // A create that may have landed is never queued: resending it could create the issue twice.
    ReportCreateFailure(d, ambiguous ? r.Error + " " + kAmbiguousCreateHint : r.Error);
    // Server-side required fields this popup doesn't render → point at the full flow.
    d.quickCreateQueueOffered = !r.MissingFieldIds.empty();
}

void OnSubmit(AppController& app, UiDrawSession& d) {
    if (OtherTrackerFocused(app, d)) {
        d.quickCreateError = QuickCreateMissingReason(app, d); // the create goes to the focused tracker
        return;
    }
    s_sentSummary = BufText(d.quickCreateSummaryBuf);
    s_sentDescription = BufText(d.quickCreateDescBuf);
    d.quickCreateDraft.FieldValues["summary"] = s_sentSummary;
    const std::string description = smatchet::ui::composer::TextForSend(s_quickCreateComposer, s_sentDescription,
                                                                        app.FocusedCacheBackendKey(), d.cfg);
    if (description.empty()) {
        d.quickCreateDraft.FieldValues.erase("description");
    } else {
        d.quickCreateDraft.FieldValues["description"] = description;
    }
    const std::vector<std::string> missing = IssueDraftHelpers::MissingRequiredFields(
        d.quickCreateDraft, app.GetRequiredFieldSet(d.quickCreateDraft.ProjectKey, d.quickCreateDraft.IssueTypeId,
                                                    d.quickCreateDraft.IssueTypeName));
    if (!missing.empty()) {
        const std::vector<std::string> names =
            IssueDraftHelpers::MapFieldIdsToNames(missing, *app.GetAvailableFields());
        d.quickCreateError = "Missing required fields: " + JoinStrings(names, ", ");
        d.quickCreateQueueOffered = true;
        return;
    }
    d.quickCreateError.clear();
    d.quickCreateQueueOffered = false;
    s_quickCreateClosedError.clear();
    MarkQuickCreateDraftSending(d);
    s_sentDraft = d.quickCreateDraft;
    // Unreachable tracker: the create worker saves the draft to the offline queue (Quality Pillar 6).
    d.quickCreateFuture =
        smatchet::newissue::LaunchCreateOrFail([&app] { return app.CreateOrQueueIssueAsync(s_sentDraft); });
    d.quickCreateInFlight = true;
}

// Project row: the shared hybrid picker; a change kicks the per-project catalog
// refetch so required-fields/create-meta cover the new project before submit.
void DrawProjectRow(AppController& app, UiDrawSession& d) {
    ImGui::TextUnformatted(SmatchetLocalization::T("quickcreate.project", "Project"));
    ImGui::SameLine(110.0f);
    ImGui::SetNextItemWidth(-FLT_MIN);
    const TrackerConfig& cfg = d.cfg;
    std::string selected = d.quickCreateDraft.ProjectKey;
    if (!SmatchetProjectPicker::Draw("quick_create_project", d.quickCreateProjectPickerState, app, cfg, selected)) {
        return;
    }
    ChangeProject(d, selected);
    FetchProjectCatalog(app, d, selected);
}

// Issue-type row: plain combo over the catalog's issuetype options; falls back to
// the seeded name (config default) when the catalog carries no options yet.
void DrawIssueTypeRow(AppController& app, UiDrawSession& d) {
    ImGui::TextUnformatted(SmatchetLocalization::T("quickcreate.type", "Type"));
    ImGui::SameLine(110.0f);
    ImGui::SetNextItemWidth(-FLT_MIN);
    // typeField points into this snapshot, so it is held for the rest of the draw.
    const std::shared_ptr<const std::vector<TrackerField>> catalog = app.GetAvailableFields();
    const TrackerField* typeField = nullptr;
    for (const TrackerField& f : *catalog) {
        if (f.Id == "issuetype") {
            typeField = &f;
            break;
        }
    }
    const std::string& preview = d.quickCreateDraft.IssueTypeName;
    if (typeField == nullptr || typeField->AllowedValueOptions.empty()) {
        ImGui::TextDisabled("%s", preview.empty()
                                      ? SmatchetLocalization::T("quickcreate.type_none", "(no issue types cached)")
                                      : preview.c_str());
        return;
    }
    if (!ImGui::BeginCombo("##quickcreate_type", preview.empty() ? "(choose)" : preview.c_str(),
                           ImGuiComboFlags_HeightLargest)) {
        return;
    }
    // The shared dropdown body; recents share the "issuetype" scope with the grid and the draft row.
    std::vector<smatchet::dropdown::Item> items;
    items.reserve(typeField->AllowedValueOptions.size());
    for (const TrackerFieldOption& opt : typeField->AllowedValueOptions) {
        smatchet::dropdown::Item item = smatchet::dropdown::ItemForOption(opt);
        item.Checked = (opt.Id == d.quickCreateDraft.IssueTypeId) || (opt.Value == preview);
        items.push_back(item);
    }
    const std::string recentsScope = smatchet::recents::MakeScopeKey(app.FocusedCacheBackendKey(), "issuetype");
    const smatchet::dropdown::Event ev =
        smatchet::dropdown::DrawBody(items, smatchet::dropdown::SingleSelect(recentsScope));
    if (ev.Kind == smatchet::dropdown::EventKind::Picked && ev.ItemIndex >= 0) {
        // `preview` aliases IssueTypeName: nothing reads it past this point.
        const TrackerFieldOption& opt = typeField->AllowedValueOptions[static_cast<size_t>(ev.ItemIndex)];
        // From another project's list the id would be that project's: the name waits for this one's.
        d.quickCreateDraft.IssueTypeId = s_quickCreateTypeCarried ? std::string() : opt.Id;
        d.quickCreateDraft.IssueTypeName = opt.Value;
    }
    ImGui::EndCombo();
}

// Why the last create failed, above the buttons.
void DrawQuickCreateError(const UiDrawSession& d) {
    if (d.quickCreateError.empty()) {
        return;
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "%s", d.quickCreateError.c_str());
    ImGui::PopTextWrapPos();
    if (d.quickCreateQueueOffered) {
        ImGui::TextDisabled(
            "%s", SmatchetLocalization::T("quickcreate.full_flow_hint",
                                          "Fields beyond this popup are required — use \"+ New issue\" in the grid."));
    }
}

// Error banner + Create/Cancel + refresh-context, with Ctrl+Enter submit / Esc cancel.
void DrawActions(AppController& app, UiDrawSession& d, const QuickCreateKeys& keys, bool summaryEnter) {
    DrawQuickCreateError(d);
    ImGui::Separator();

    const bool canSubmit = !d.quickCreateInFlight && !BufText(d.quickCreateSummaryBuf).empty() &&
                           !d.quickCreateDraft.ProjectKey.empty() && !OtherTrackerFocused(app, d);
    if (!canSubmit) {
        ImGui::BeginDisabled();
    }
    // The button names the key that does the same (Ctrl+Enter, read in ReadQuickCreateKeys above).
    const bool submitClicked =
        smatchet::ui::KeyHintButton(d.quickCreateInFlight ? SmatchetLocalization::T("quickcreate.creating", "Creating…")
                                                          : SmatchetLocalization::T("common.create", "Create"),
                                    smatchet::ui::CtrlEnterKeyName());
    if (!canSubmit) {
        ImGui::EndDisabled();
        // A disabled Create says what it is waiting for (INPUT_UX_AUDIT.md #58).
        if (!d.quickCreateInFlight && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", QuickCreateMissingReason(app, d));
        }
    }
    ImGui::SameLine();
    const bool cancelClicked = ImGui::Button(SmatchetLocalization::T("common.cancel", "Cancel"));
    ImGui::SameLine();
    const bool refreshDisabled = (d.quickCreateCtxGenerating && !s_quickCreateContextQuiet) ||
                                 d.quickCreateDescUserEdited || d.quickCreateInFlight;
    if (refreshDisabled) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button(SmatchetLocalization::T("quickcreate.refresh_context", "Refresh context"))) {
        LaunchContextPrefill(app, d);
    }
    if (refreshDisabled) {
        ImGui::EndDisabled();
        if (d.quickCreateDescUserEdited && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "%s", SmatchetLocalization::T("quickcreate.refresh_locked", "Description edited — refresh disabled."));
        }
    }

    ImGui::SameLine();
    // Unticked while a create runs, its end would close the window with the next issue's text.
    ImGui::BeginDisabled(d.quickCreateInFlight);
    SmatchetNewIssueDraft::DrawCreateAnotherCheckbox(d);
    ImGui::EndDisabled();

    // Create button, Ctrl+Enter anywhere in the popup, or Enter in Summary: one submit path. A
    // key press that cannot create yet says why, the way the disabled Create button would.
    if ((submitClicked && !keys.TextJustAppeared) || (canSubmit && (keys.Submit || summaryEnter))) {
        OnSubmit(app, d);
    } else if (!d.quickCreateInFlight && (keys.Submit || summaryEnter)) {
        d.quickCreateError = QuickCreateMissingReason(app, d);
    }
    // Cancel and Esc close an empty popup at once and ask first when something is typed.
    if (!d.quickCreateInFlight && (cancelClicked || keys.Escape)) {
        if (QuickCreateHasUserContent(d)) {
            ImGui::OpenPopup(kDiscardPopupId);
        } else {
            ResetAndClose(d);
        }
    }
    const smatchet::dialogkeys::ConfirmPick pick = smatchet::ui::DiscardQuestion(
        s_quickCreateDiscardDialog, kDiscardPopupId,
        SmatchetLocalization::T("quickcreate.discard_confirm",
                                "Discard this issue? The summary and description you typed will be lost."),
        SmatchetLocalization::T("quickcreate.discard", "Discard"),
        SmatchetLocalization::T("quickcreate.keep_editing", "Keep editing"));
    if (pick == smatchet::dialogkeys::ConfirmPick::Primary) {
        EraseQuickCreateDraft();
        ResetAndClose(d);
    }
}

// The description: the composer bar (Template picker, Preview toggle, Markdown hint) over the box or its preview.
// A template counts as the user's text, so the context prefill never overwrites it.
void DrawQuickCreateDescription(AppController& app, UiDrawSession& d) {
    namespace composer = smatchet::ui::composer;
    const auto onEdited = [&d] {
        d.quickCreateDescUserEdited = true;
        if (!d.quickCreateInFlight) {
            TakeOverQuickCreateDraft();
        }
    };
    composer::ComposerOptions opts;
    opts.templates = true;
    opts.preview = true;
    opts.mentions = true;
    if (composer::DrawBar(s_quickCreateComposer, opts, d.cfg.DescriptionTemplates, d.quickCreateDescBuf.data(),
                          d.quickCreateDescBuf.size(), d.quickCreateDraft.ProjectKey)) {
        onEdited();
    }
    const ImVec2 size(-1.0f, 240.0f);
    if (composer::PreviewActive(s_quickCreateComposer)) {
        composer::DrawPreview(s_quickCreateComposer, d.quickCreateDescBuf.data(), size);
        return;
    }
    if (composer::ConsumeFocusInput(s_quickCreateComposer)) {
        ImGui::SetKeyboardFocusHere();
    }
    if (s_quickCreateDescriptionReplaced) {
        s_quickCreateDescriptionReplaced = false;
        // With the caret in the box ImGui edits its own copy, and would write the old text back as if it was typed.
        if (ImGuiInputTextState* box = ImGui::GetInputTextState(s_quickCreateDescriptionId)) {
            box->ReloadUserBufAndKeepSelection();
        }
    }
    if (ImGui::InputTextMultiline("##quickcreate_desc", d.quickCreateDescBuf.data(), d.quickCreateDescBuf.size(), size,
                                  ImGuiInputTextFlags_CallbackAlways, composer::InputCallback(),
                                  composer::CallbackUserData(s_quickCreateComposer))) {
        onEdited();
    }
    s_quickCreateDescriptionId = ImGui::GetItemID();
    composer::NoteInput(s_quickCreateComposer);
    composer::DrawMentionPopup(app, s_quickCreateComposer, opts);
}

} // namespace

void SmatchetQuickCreateIssueUi_SettleCreateAtShutdown(UiDrawSession& d) {
    if (!d.quickCreateInFlight || !d.quickCreateFuture.valid()) {
        return;
    }
    const IssueCreateResult r = smatchet::ui::GetFutureOr(d.quickCreateFuture, smatchet::ui::CreateResultForFailedTask);
    d.quickCreateInFlight = false;
    if (!r.Ok && r.QueuedOfflineId <= 0) {
        KeepTextAfterFailedCreate(d, IsAmbiguousCreateFailure(r));
        return;
    }
    EraseQuickCreateDraft();
    if (!d.cfg.CreateAnotherIssue) {
        return;
    }
    // Text for the next issue, typed while the create ran, stays: FinishSentQuickCreate without the window.
    if (BufText(d.quickCreateSummaryBuf) == s_sentSummary) {
        d.quickCreateSummaryBuf.clear();
    }
    if (!d.quickCreateDescUserEdited || BufText(d.quickCreateDescBuf) == s_sentDescription) {
        d.quickCreateDescBuf.clear();
    }
    if (!BufText(d.quickCreateSummaryBuf).empty() || !BufText(d.quickCreateDescBuf).empty()) {
        TakeOverQuickCreateDraft();
        SyncQuickCreateDraft(d);
    }
}

void SmatchetQuickCreateIssueUi_Draw(AppController& app, UiDrawSession& d) {
    PollCreateFuture(app, d);

    if (!d.showQuickCreateIssue) {
        ForgetIssueOfClosedWindow(d);
        return;
    }
    d.quickCreateHiddenWithPanel = false;

    if (d.quickCreateOpenLatch) {
        if (s_quickCreateHoldsIssue && !smatchet::ui::AnyModalDialogOpen()) {
            ImGui::SetNextWindowFocus(); // it may be behind another tab; a dialog would be closed by this
        }
        if (d.quickCreateInFlight && d.quickCreateFuture.valid()) {
            // Reopened while its create still runs: show what was sent, as it was, and keep polling. Seeding
            // would bring the kept text back over it and drop the running create, so its result could not settle
            // the entry and a second submit could file the issue twice. The open's own arguments are dropped.
            if (!d.quickCreateArgSummary.empty() || !d.quickCreateArgDescription.empty() ||
                !d.quickCreateArgProject.empty() || !d.quickCreateArgIssueType.empty()) {
                LOG_INFO("QuickCreateIssueUi: open arguments ignored, a create is still running");
            }
            ClearOpenArgs(d);
        } else if (OpenOnlyRefocuses(app, d)) {
            FillOpenWindow(app, d);
        } else {
            SeedOnOpen(app, d);
            LaunchContextPrefill(app, d);
        }
        s_quickCreateHoldsIssue = true;
    }

    ImGui::SetNextWindowSize(ImVec2(580, 520), ImGuiCond_FirstUseEver);
    SmatchetWindowExpand::BeginWindow(d, "Quick Create Issue");
    if (!ImGui::Begin("Quick Create Issue", &d.showQuickCreateIssue)) {
        s_quickCreatePopupOpenLastFrame = false;
        d.quickCreateOpenLatch = false;
        s_quickCreateHoldsIssue = d.showQuickCreateIssue;
        ImGui::End();
        return;
    }
    SmatchetWindowExpand::DrawToggle(d);
    // First: the composer reads its keys (Ctrl+P, the people popup's) before this window's own.
    smatchet::ui::composer::BeginFrame(s_quickCreateComposer);
    QuickCreateKeys keys = ReadQuickCreateKeys();

    AdoptFirstSite(app, d);
    ResolveQuickCreateType(app, d);
    if (ShowDraftSavedWhileOpen(d) || d.quickCreateOpenLatch) {
        keys = QuickCreateKeys{}; // a kept text must not be sent unseen
        keys.TextJustAppeared = true;
    }
    FollowHostContext(app, d); // after the kept text: it never replaces that
    DrawQuickCreateDraftNotice(app, d);
    if (!d.quickCreateInFlight && OtherTrackerFocused(app, d)) {
        DrawOtherTrackerNotice(app, d);
    }
    // While a create runs every field shows what was sent (#3268), unless the next issue can be typed meanwhile
    // ("Create another": FinishSentQuickCreate keeps it). The pickers list the focused tracker's projects and types:
    // closed while the issue is for another one, too.
    ImGui::BeginDisabled(d.quickCreateInFlight && !d.cfg.CreateAnotherIssue);
    ImGui::BeginDisabled(OtherTrackerFocused(app, d));
    DrawProjectRow(app, d);
    DrawIssueTypeRow(app, d);
    ImGui::EndDisabled();

    ImGui::TextUnformatted(SmatchetLocalization::T("quickcreate.summary", "Summary"));
    ImGui::SameLine(110.0f);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (d.quickCreateSummaryBuf.size() < kSummaryBufCap) {
        d.quickCreateSummaryBuf.assign(kSummaryBufCap, '\0');
    }
    using SmatchetNewIssueDraft::NextIssueCaret;
    const NextIssueCaret caret =
        s_focusSummaryForNextIssue ? SmatchetNewIssueDraft::CaretForNextIssue() : NextIssueCaret::Leave;
    if (d.quickCreateOpenLatch || caret == NextIssueCaret::Take) {
        ImGui::SetKeyboardFocusHere();
    }
    s_focusSummaryForNextIssue = !d.quickCreateOpenLatch && caret == NextIssueCaret::Wait;
    const bool summaryEnter = ImGui::InputText("##quickcreate_summary", d.quickCreateSummaryBuf.data(),
                                               d.quickCreateSummaryBuf.size(), ImGuiInputTextFlags_EnterReturnsTrue) &&
                              !keys.TextJustAppeared;
    s_summaryInputId = ImGui::GetItemID();
    if (ImGui::IsItemEdited() && !d.quickCreateInFlight) {
        // The user's text now. Not while a create runs: its result settles the entry as it was when sent.
        TakeOverQuickCreateDraft();
    }

    ImGui::TextUnformatted(SmatchetLocalization::T("quickcreate.description", "Description"));
    if (d.quickCreateCtxGenerating && !s_quickCreateContextQuiet && BufText(d.quickCreateDescBuf).empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", SmatchetLocalization::T("quickcreate.context_generating", "(gathering context…)"));
    }
    if (d.quickCreateDescBuf.size() < kQcDescBufCap) {
        d.quickCreateDescBuf.assign(kQcDescBufCap, '\0');
    }
    DrawQuickCreateDescription(app, d);
    ImGui::EndDisabled();

    DrawActions(app, d, keys, summaryEnter);
    if (d.showQuickCreateIssue) {
        SyncQuickCreateDraft(d);
    }
    s_quickCreatePopupOpenLastFrame = PopupOpenOverCurrentWindow();

    d.quickCreateOpenLatch = false;
    s_quickCreateHoldsIssue = d.showQuickCreateIssue; // closed in this frame: an open before the next one starts over
    ImGui::End();
}

#undef ImGui
